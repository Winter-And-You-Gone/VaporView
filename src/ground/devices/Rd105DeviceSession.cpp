#include "ground/devices/Rd105DeviceSession.h"
#include <QPointer>

#include "TelemetryCodec.h"
#include "ground/devices/RemoteSkyController.h"

#include <utility>

namespace VaporView::Ground::Devices
{
Rd105DeviceSession::~Rd105DeviceSession()
{
    fpga_worker_thread_.requestInterruption();fpga_worker_thread_.quit();fpga_worker_thread_.wait();delete fpga_worker_;
}
void Rd105DeviceSession::setFpgaTransport(FpgaInstrumentCall call,bool available)
{
    if(bool(call)==bool(fpga_call_) && available==fpga_available_)return;
    if(bool(call)!=bool(fpga_call_)) {++session_generation_;failActive(Rd105OperationOutcome::Disconnected,QStringLiteral("设备传输路径已切换。"));}
    fpga_call_=std::move(call);fpga_available_=available;refreshAvailability();
}

namespace
{

CommandErrorCode localErrorCode(LocalTemperatureCommandStatus status)
{
    switch (status)
    {
    case LocalTemperatureCommandStatus::Confirmed:
        return CommandErrorCode::Ok;
    case LocalTemperatureCommandStatus::Rejected:
        return CommandErrorCode::ConfigApplyFailed;
    case LocalTemperatureCommandStatus::NotConnected:
        return CommandErrorCode::DeviceNotConnected;
    }
    return CommandErrorCode::InternalError;
}

}  // namespace

Rd105DeviceSession::Rd105DeviceSession(LocalAdapter localAdapter,
                                       RemoteSkyController *remoteController,
                                       QObject *parent)
    : QObject(parent)
    , local_adapter_(std::move(localAdapter))
    , remote_controller_(remoteController)
{
    if (!remote_controller_)
    {
        return;
    }

    connect(remote_controller_, &RemoteSkyController::commandAckReceived,
            this, [this](const CommandAck& ack) {
                const auto requestId = remote_sequence_to_request_.value(ack.command_seq);
                const auto pendingIt = pending_commands_.find(requestId);
                if (pendingIt == pending_commands_.end() || pendingIt->command != ack.command_id ||
                    pendingIt->backend != Rd105Backend::Remote ||
                    pendingIt->session_generation != session_generation_ ||
                    pendingIt->link_generation != remote_controller_->linkGeneration())
                    return;
                const PendingCommand pending = pendingIt.value();
                remote_sequence_to_request_.remove(ack.command_seq);
                pending_commands_.erase(pendingIt);
                const bool ok = ack.result == 0 && ack.error_code == CommandErrorCode::Ok;
                finishPending(pending,
                              ok ? Rd105OperationOutcome::Success
                                 : Rd105OperationOutcome::Failed,
                              ack.error_code,
                              ok ? QString() : commandErrorCodeText(ack.error_code, english_));
            });
    connect(remote_controller_, &RemoteSkyController::commandTimedOut,
            this, [this](CommandId command, quint16 sequence) {
                const auto requestId = remote_sequence_to_request_.value(sequence);
                const auto pendingIt = pending_commands_.find(requestId);
                if (pendingIt == pending_commands_.end() || pendingIt->command != command ||
                    pendingIt->backend != Rd105Backend::Remote ||
                    pendingIt->session_generation != session_generation_ ||
                    pendingIt->link_generation != remote_controller_->linkGeneration())
                    return;
                const PendingCommand pending = pendingIt.value();
                remote_sequence_to_request_.remove(sequence);
                pending_commands_.erase(pendingIt);
                finishPending(pending,
                              Rd105OperationOutcome::Timeout,
                              CommandErrorCode::InternalError,
                              english_ ? QStringLiteral("Remote Sky TEC103 request timed out.")
                                       : QStringLiteral("天空端 TEC103 请求超时。"));
            });
    connect(remote_controller_, &RemoteSkyController::linkOpenChanged,
            this, [this](bool open) {
                if (!open)
                {
                    remote_endpoints_ = 0;
                    failActive(Rd105OperationOutcome::Disconnected,
                               english_ ? QStringLiteral("Remote Sky disconnected during the TEC103 command.")
                                        : QStringLiteral("TEC103 命令执行期间天空端链路已断开。"));
                }
                refreshAvailability();
            });
}

void Rd105DeviceSession::setEnglish(bool english)
{
    english_ = english;
    refreshAvailability();
}

void Rd105DeviceSession::setBackend(Rd105Backend backend)
{
    if (backend_ == backend)
    {
        refreshAvailability();
        return;
    }
    failActive(Rd105OperationOutcome::Disconnected,
               english_ ? QStringLiteral("The TEC103 backend changed before the command completed.")
                        : QStringLiteral("TEC103 后端已切换，未完成的命令已取消。"));
    ++session_generation_;
    backend_ = backend;
    refreshAvailability();
}

Rd105Backend Rd105DeviceSession::backend() const
{
    return backend_;
}

void Rd105DeviceSession::setLocalAvailable(bool available, const QString& detail)
{
    local_available_ = available;
    local_detail_ = detail;
    if (!available && backend_ == Rd105Backend::Local)
    {
        failActive(Rd105OperationOutcome::Disconnected,
                   english_ ? QStringLiteral("Local TEC103 disconnected during the command.")
                            : QStringLiteral("命令执行期间本地 TEC103 已断开。"));
    }
    refreshAvailability();
}

void Rd105DeviceSession::setRemoteAvailable(bool available, const QString& detail)
{
    setRemoteEndpoints(available, available, detail);
}

void Rd105DeviceSession::setRemoteEndpoints(bool inSitu, bool remote, const QString& detail)
{
    remote_endpoints_ = (inSitu ? 1 : 0) | (remote ? 2 : 0);
    remote_detail_ = detail;
    if (backend_ == Rd105Backend::Remote && !fpga_call_) {
        const auto pending = pending_commands_.values();
        for (const auto& command : pending) {
            const auto id = command.payload.device_id;
            if (id == SkyDeviceId::Tec103Remote ? remote : id == SkyDeviceId::Tec103InSitu ? inSitu : remote_endpoints_ != 0)
                continue;
            if (!pending_commands_.remove(command.request_id)) continue;
            remote_sequence_to_request_.remove(command.remote_sequence);
            finishPending(command, Rd105OperationOutcome::Disconnected, CommandErrorCode::DeviceNotConnected,
                          english_ ? QStringLiteral("Remote Sky TEC103 is disconnected or stale.")
                                   : QStringLiteral("天空端 TEC103 已断开或数据已过期。"));
        }
    }
    refreshAvailability();
}

bool Rd105DeviceSession::operationsAvailable(SkyDeviceId device) const
{
    for (const auto& pending : pending_commands_) {
        if (fpga_call_ || device == SkyDeviceId::TemperatureController ||
            pending.payload.device_id == SkyDeviceId::TemperatureController ||
            pending.payload.device_id == device)
            return false;
    }
    if(fpga_call_)return fpga_available_;
    if (backend_ == Rd105Backend::Local)
    {
        return local_available_ && local_adapter_.sendCommand;
    }
    const int mask = device == SkyDeviceId::Tec103Remote ? 2 : device == SkyDeviceId::Tec103InSitu ? 1 : 3;
    return (remote_endpoints_ & mask) && remote_controller_ && remote_controller_->isOpen();
}

bool Rd105DeviceSession::operationPending() const
{
    return !pending_commands_.isEmpty();
}

quint64 Rd105DeviceSession::sendCommand(
    CommandId command,
    const TemperatureControllerCommand& payload)
{
    PendingCommand pending;
    pending.request_id = next_request_id_++;
    pending.session_generation = session_generation_;
    pending.backend = backend_;
    pending.command = command;
    pending.payload = payload;

    if (!operationsAvailable(payload.device_id))
    {
        finishPending(pending,
                      Rd105OperationOutcome::Disconnected,
                      CommandErrorCode::DeviceNotConnected,
                      unavailableReason());
        return pending.request_id;
    }

    pending_commands_.insert(pending.request_id, pending);
    emit operationStarted(pending.request_id, command, payload);

    if(fpga_call_) {
        if(!fpga_worker_) {
            fpga_worker_=new QObject;fpga_worker_->moveToThread(&fpga_worker_thread_);fpga_worker_thread_.start();
        }
        const auto call=fpga_call_;QPointer<Rd105DeviceSession> guard(this);
        QMetaObject::invokeMethod(fpga_worker_,[guard,call,pending] {
            const auto result=sendFpgaTemperatureCommand(call,pending.command,pending.payload);
            if(guard)QMetaObject::invokeMethod(guard,[guard,pending,result] {
                if(!guard || pending.session_generation!=guard->session_generation_ || !guard->pending_commands_.remove(pending.request_id))return;
                guard->finishPending(pending,result.status==LocalTemperatureCommandStatus::Confirmed?Rd105OperationOutcome::Success:result.unverified?Rd105OperationOutcome::Timeout:Rd105OperationOutcome::Failed,
                    result.status==LocalTemperatureCommandStatus::Confirmed?CommandErrorCode::Ok:CommandErrorCode::ConfigApplyFailed,
                    result.message,result.latestData,result.latestData.valid);
                guard->refreshAvailability();
            },Qt::QueuedConnection);
        },Qt::QueuedConnection);
        return pending.request_id;
    }

    if (backend_ == Rd105Backend::Local)
    {
        LocalTemperatureCommandResult localResult =
            local_adapter_.sendCommand(command, payload);
        pending_commands_.remove(pending.request_id);
        finishPending(pending,
                      localResult.status == LocalTemperatureCommandStatus::Confirmed
                          ? Rd105OperationOutcome::Success
                          : localResult.status == LocalTemperatureCommandStatus::NotConnected
                              ? Rd105OperationOutcome::Disconnected
                              : Rd105OperationOutcome::Failed,
                      localErrorCode(localResult.status),
                      QString(),
                      localResult.latestData,
                      localResult.status != LocalTemperatureCommandStatus::NotConnected);
        return pending.request_id;
    }

    pending.link_generation = remote_controller_->linkGeneration();
    const quint16 sequence = remote_controller_->sendCommand(
        command, TelemetryCodec::serializeTemperatureControllerCommand(payload));
    if (sequence == 0)
    {
        pending_commands_.remove(pending.request_id);
        finishPending(pending,
                      Rd105OperationOutcome::Disconnected,
                      CommandErrorCode::DeviceNotConnected,
                      unavailableReason());
        return pending.request_id;
    }
    pending.remote_sequence = sequence;
    pending_commands_[pending.request_id] = pending;
    remote_sequence_to_request_.insert(sequence, pending.request_id);
    refreshAvailability();
    return pending.request_id;
}

void Rd105DeviceSession::finishPending(
    const PendingCommand& pending,
    Rd105OperationOutcome outcome,
    CommandErrorCode errorCode,
    const QString& message,
    const TemperatureControllerData& latestData,
    bool hasLatestData)
{
    Rd105SessionResult result;
    result.request_id = pending.request_id;
    result.command = pending.command;
    result.payload = pending.payload;
    result.backend = pending.backend;
    result.outcome = outcome;
    result.error_code = errorCode;
    result.message = message;
    result.latest_data = latestData;
    result.has_latest_data = hasLatestData;
    emit operationFinished(result);
    refreshAvailability();
}

void Rd105DeviceSession::failActive(Rd105OperationOutcome outcome, const QString& message)
{
    const auto pending = pending_commands_.values();
    pending_commands_.clear();
    remote_sequence_to_request_.clear();
    for (const PendingCommand& command : pending)
    {
        finishPending(command,
                      outcome,
                      outcome == Rd105OperationOutcome::Timeout
                          ? CommandErrorCode::InternalError
                          : CommandErrorCode::DeviceNotConnected,
                      message);
    }
}

void Rd105DeviceSession::refreshAvailability()
{
    emit availabilityChanged(operationsAvailable(), unavailableReason());
}

QString Rd105DeviceSession::unavailableReason() const
{
    if (!pending_commands_.isEmpty())
    {
        return english_ ? QStringLiteral("Waiting for the TEC103 command to complete.")
                        : QStringLiteral("正在等待 TEC103 命令完成。");
    }
    if (backend_ == Rd105Backend::Local)
    {
        if (!local_detail_.isEmpty()) return local_detail_;
        return english_ ? QStringLiteral("Local TEC103 is not connected.")
                        : QStringLiteral("本地 TEC103 尚未连接。");
    }
    if (!remote_detail_.isEmpty()) return remote_detail_;
    return english_ ? QStringLiteral("Remote Sky TEC103 is disconnected or stale.")
                    : QStringLiteral("天空端 TEC103 未连接或数据已过期。");
}

}  // namespace VaporView::Ground::Devices
