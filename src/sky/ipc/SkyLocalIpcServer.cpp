#include "SkyLocalIpcServer.h"
#include "FpgaTelemetry.h"
#include "LogService.h"

#include <QAbstractSocket>
#include <QCoreApplication>
#include <QDateTime>
#include <QHostAddress>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QPointer>

namespace VaporView
{
namespace
{
bool shouldBroadcastRuntimeFrame(MsgType type)
{
    switch (type)
    {
    case MsgType::TelemetryBasic:
    case MsgType::FpgaStatus:
    case MsgType::FpgaSensor:
    case MsgType::EpsilonObservationEpoch:
    case MsgType::FpgaWaveformPreview:
    case MsgType::FpgaCycleFeature:
    case MsgType::WaveformDownsampled:
    case MsgType::WaveformFeature:
    case MsgType::TelemetryStatus:
    case MsgType::SkyConfig:
    case MsgType::SkyConfigApplyResult:
    case MsgType::TemperatureControllerStatus:
    case MsgType::Ai8TemperatureControllerStatus:
    case MsgType::Heartbeat:
    case MsgType::LogEvent:
    case MsgType::Error:
        return true;
    case MsgType::Command:
    case MsgType::CommandAck:
    case MsgType::SkyConfigContext:
        return false;
    }
    return false;
}

}  // namespace

SkyLocalIpcServer::SkyLocalIpcServer(SkyRuntime *runtime, QObject *parent)
    : QObject(parent)
    , runtime_(runtime)
    , server_(new QTcpServer(this))
{
    connect(server_, &QTcpServer::newConnection, this, &SkyLocalIpcServer::onNewConnection);
    connect(&status_timer_, &QTimer::timeout, this, &SkyLocalIpcServer::onStatusTimer);
    status_timer_.setInterval(500);
    status_timer_.setTimerType(Qt::CoarseTimer);

    LogService::withCurrentInstance([this](LogService& logService) {
        connect(&logService, &LogService::recordPublished, this,
                [this](const LogRecord& record) {
                    if (record.source == QStringLiteral("SkyTui"))
                    {
                        return;
                    }
                    broadcastFrame(MsgType::LogEvent, TelemetryCodec::serializeLogRecord(record));
                });
    });

    if (runtime_)
    {
        connect(runtime_, &SkyRuntime::telemetryFrameReady, this, &SkyLocalIpcServer::broadcastRuntimeFrame);
    }
}

SkyLocalIpcServer::~SkyLocalIpcServer()
{
    close();
}

void SkyLocalIpcServer::publishIpcLog(LogLevel level,
                                      const QString& event,
                                      const QString& message,
                                      QVariantMap fields, const QString& correlationId, const QString& sessionId,
                                      const char *file, const char *function, int line)
{
    fields.insert(QStringLiteral("event"), event);
    if (level >= LogLevel::Error &&
        !fields.contains(QStringLiteral("error_code")) &&
        !fields.contains(QStringLiteral("reason_code")))
    {
        fields.insert(QStringLiteral("error_code"), QStringLiteral("SKY_IPC_ERROR"));
    }

    LogRecord record;
    record.level = level;
    record.source = QStringLiteral("SkyCore");
    record.category = QStringLiteral("ipc");
    record.message = message;
    record.correlation_id = correlationId;
    record.session_id = sessionId;
    record.fields = fields;
    LogService::addCallLocation(record, file, function, line);
    const bool published = LogService::withCurrentInstance([&](LogService& logService) {
        logService.publish(record);
    });
    emit logRecordGenerated(record);
    if (published)
    {
        return;
    }
    LogService::writeLogFallback(record);
    broadcastFrame(MsgType::LogEvent, TelemetryCodec::serializeLogRecord(record));
}

bool SkyLocalIpcServer::listen(const QString& host, quint16 port)
{
    close();

    QHostAddress address(host);
    if (address.isNull())
    {
        address = QHostAddress::LocalHost;
    }

    if (!server_->listen(address, port))
    {
        publishIpcLog(LogLevel::Error,
                      QStringLiteral("sky_ipc_listen_failed"),
                      QStringLiteral("本地 IPC 服务监听失败。"),
                      {{QStringLiteral("error_code"), QStringLiteral("SKY_IPC_LISTEN_FAILED")},
                       {QStringLiteral("host"), address.toString()},
                       {QStringLiteral("port"), port},
                       {QStringLiteral("system_error"), server_->errorString()}});
        return false;
    }

    status_timer_.start();
    const QString listeningHost = server_->serverAddress().toString();
    const quint16 listeningPort = server_->serverPort();
    publishIpcLog(LogLevel::Info,
                  QStringLiteral("sky_ipc_listening"),
                  QStringLiteral("本地 IPC 服务已开始监听：%1:%2。")
                      .arg(listeningHost)
                      .arg(listeningPort),
                  {{QStringLiteral("host"), listeningHost},
                   {QStringLiteral("port"), listeningPort}});
    return true;
}

void SkyLocalIpcServer::close()
{
    status_timer_.stop();
    if (server_->isListening())
    {
        server_->close();
    }

    const QVector<ClientState*> clients = clients_;
    for (ClientState *state : clients)
    {
        if (state && state->socket)
        {
            if (runtime_)
                runtime_->cancelClientDeviceOperation(QByteArray("ipc:") + QByteArray::number(state->connection_id));
            state->socket->disconnect(this);
            state->socket->disconnectFromHost();
        }
        delete state;
    }
    clients_.clear();
}

bool SkyLocalIpcServer::isListening() const
{
    return server_->isListening();
}

quint16 SkyLocalIpcServer::serverPort() const
{
    return server_->serverPort();
}

void SkyLocalIpcServer::onNewConnection()
{
    while (QTcpSocket *socket = server_->nextPendingConnection())
    {
        auto *state = new ClientState;
        state->socket = socket;
        state->connection_id = next_connection_id_++;
        clients_.push_back(state);

        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
            onReadyRead(socket);
        });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
            removeClient(socket);
        });
        connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
            publishIpcLog(LogLevel::Warning,
                          QStringLiteral("sky_ipc_client_error"),
                          QStringLiteral("本地 IPC 客户端连接异常。"),
                          {{QStringLiteral("reason_code"), QStringLiteral("SKY_IPC_CLIENT_SOCKET_ERROR")},
                           {QStringLiteral("socket_error"), static_cast<int>(error)},
                           {QStringLiteral("system_error"), socket->errorString()}});
        });

        publishIpcLog(LogLevel::Info,
                      QStringLiteral("sky_ipc_client_connected"),
                      QStringLiteral("本地 IPC 客户端已连接。"),
                      {{QStringLiteral("peer_host"), socket->peerAddress().toString()},
                       {QStringLiteral("peer_port"), socket->peerPort()}});
        if (runtime_)
        {
            sendStatus(socket);
            sendSkyConfig(socket);
            sendFrame(socket, MsgType::FpgaStatus, FpgaRemote::encodeStatus(runtime_->currentFpgaStatus()));
        }
    }
}

void SkyLocalIpcServer::onStatusTimer()
{
    if (runtime_)
        broadcastFrame(MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus(runtime_->currentStatus()));
}

SkyLocalIpcServer::ClientState *SkyLocalIpcServer::stateFor(QTcpSocket *socket) const
{
    for (ClientState *state : clients_)
    {
        if (state && state->socket == socket)
        {
            return state;
        }
    }
    return nullptr;
}

void SkyLocalIpcServer::removeClient(QTcpSocket *socket)
{
    for (int i = 0; i < clients_.size(); ++i)
    {
        ClientState *state = clients_.at(i);
        if (state && state->socket == socket)
        {
            if (runtime_)
                runtime_->cancelClientDeviceOperation(QByteArray("ipc:") + QByteArray::number(state->connection_id));
            clients_.removeAt(i);
            publishIpcLog(LogLevel::Info,
                          QStringLiteral("sky_ipc_client_disconnected"),
                          QStringLiteral("本地 IPC 客户端已断开。"));
            socket->deleteLater();
            delete state;
            return;
        }
    }
}

void SkyLocalIpcServer::onReadyRead(QTcpSocket *socket)
{
    ClientState *state = stateFor(socket);
    if (!state)
    {
        return;
    }

    const quint64 connectionId = state->connection_id;
    const QVector<TelemetryFrame> frames = state->codec.feedBytes(socket->readAll());
    for (const TelemetryFrame& frame : frames)
    {
        const ClientState *current = stateFor(socket);
        if (!current || current->connection_id != connectionId) break;
        dispatchClientFrame(socket, frame);
    }
}

void SkyLocalIpcServer::dispatchClientFrame(QTcpSocket *socket, const TelemetryFrame& frame)
{
    if (frame.type != MsgType::Command)
    {
        return;
    }

    CommandMessage command;
    if (!TelemetryCodec::parseCommand(frame.payload, command))
    {
        CommandAck ack;
        ack.command_id = CommandId::RequestStatus;
        ack.command_seq = 0;
        ack.result = 1;
        ack.error_code = CommandErrorCode::InvalidPayload;
        sendFrame(socket, MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
        return;
    }
    handleCommand(socket, command);
}

void SkyLocalIpcServer::handleCommand(QTcpSocket *socket, const CommandMessage& command)
{
    if (command.command_id == CommandId::ShutdownCore)
    {
        CommandAck ack;
        ack.command_id = command.command_id;
        ack.command_seq = command.command_seq;
        ack.result = 0;
        ack.error_code = CommandErrorCode::Ok;
        ack.correlation_id = command.correlation_id;
        ack.session_id = runtime_ ? runtime_->activeSessionId() : QString();
        ack.extended_ack_context_allowed = command.extended_ack_context_requested;
        sendFrame(socket, MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
        if (socket)
        {
            socket->flush();
        }
        publishIpcLog(LogLevel::Info,
                      QStringLiteral("sky_ipc_shutdown_requested"),
                      QStringLiteral("已收到本地 IPC 停止请求。"),
                      {{QStringLiteral("command_id"), static_cast<quint16>(command.command_id)},
                       {QStringLiteral("command_seq"), command.command_seq}}, command.correlation_id, ack.session_id);
        QTimer::singleShot(100, QCoreApplication::instance(), []() {
            QCoreApplication::quit();
        });
        return;
    }

    if (!runtime_)
    {
        CommandAck ack;
        ack.command_id = command.command_id;
        ack.command_seq = command.command_seq;
        ack.result = 1;
        ack.error_code = CommandErrorCode::InternalError;
        ack.correlation_id = command.correlation_id;
        ack.extended_ack_context_allowed = command.extended_ack_context_requested;
        sendFrame(socket, MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
        return;
    }

    const ClientState *state = stateFor(socket);
    if (!state) return;
    const quint64 connectionId = state->connection_id;
    const QPointer<SkyLocalIpcServer> self(this);
    const QPointer<QTcpSocket> peer(socket);
    runtime_->submitCommand(command, [self, peer](const SkyCommandResult& result) {
        if (!self || !peer) return;
        self->sendFrame(peer, MsgType::CommandAck, TelemetryCodec::serializeCommandAck(result.ack));
        self->sendCommandResultFrames(peer, result);
    }, QByteArray("ipc:") + QByteArray::number(connectionId));
}

void SkyLocalIpcServer::sendCommandResultFrames(QTcpSocket *socket, const SkyCommandResult& result)
{
    if (result.send_status)
    {
        broadcastFrame(MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus(runtime_->currentStatus()));
    }
    if (result.send_sky_config)
    {
        if (result.sky_config_context.isEmpty()) sendSkyConfig(socket);
        else sendFrame(socket, MsgType::SkyConfigContext, result.sky_config_context);
    }
    if (result.send_config_apply_result)
    {
        sendConfigApplyResult(socket, result.config_apply_result);
        if (!result.config_apply_result_context.isEmpty())
            sendFrame(socket, MsgType::SkyConfigApplyResultContext, result.config_apply_result_context);
    }
    if (result.send_one_waveform)
    {
        sendCurrentWaveforms(socket);
    }
    if (result.send_device_operation_response)
    {
        const bool contextual = result.ack.typed_response_context_supported;
        sendFrame(socket,
                  contextual ? MsgType::DeviceOperationResponseContext : MsgType::DeviceOperationResponse,
                  contextual ? result.device_operation_response_context
                             : TelemetryCodec::serializeDeviceOperationResponse(result.device_operation_response));
    }
}

void SkyLocalIpcServer::sendStatus(QTcpSocket *socket)
{
    sendFrame(socket, MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus(runtime_->currentStatus()));
}

void SkyLocalIpcServer::sendSkyConfig(QTcpSocket *socket)
{
    sendFrame(socket,
              MsgType::SkyConfig,
              QJsonDocument(runtime_->currentConfig().toJson()).toJson(QJsonDocument::Compact));
}

void SkyLocalIpcServer::sendConfigApplyResult(QTcpSocket *socket, const QJsonObject& result)
{
    sendFrame(socket, MsgType::SkyConfigApplyResult, QJsonDocument(result).toJson(QJsonDocument::Compact));
}

void SkyLocalIpcServer::sendCurrentWaveforms(QTcpSocket *socket)
{
    const QVector<DownsampledWaveform> waveforms = runtime_->currentDownsampledWaveforms();
    for (const DownsampledWaveform& waveform : waveforms)
    {
        sendFrame(socket, MsgType::WaveformDownsampled, TelemetryCodec::serializeDownsampledWaveform(waveform));
    }
}

void SkyLocalIpcServer::broadcastRuntimeFrame(MsgType type, const QByteArray& payload)
{
    if (shouldBroadcastRuntimeFrame(type))
    {
        broadcastFrame(type, payload);
    }
}

void SkyLocalIpcServer::broadcastFrame(MsgType type, const QByteArray& payload)
{
    const QVector<ClientState*> clients = clients_;
    for (ClientState *state : clients)
    {
        if (state && state->socket && state->socket->state() == QAbstractSocket::ConnectedState)
        {
            sendFrame(state->socket, type, payload);
        }
    }
}

void SkyLocalIpcServer::sendFrame(QTcpSocket *socket, MsgType type, const QByteArray& payload)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState ||
        socket->property("vaporviewSlowPeer").toBool())
    {
        return;
    }
    const QByteArray frame = encoder_.encodeFrame(type, payload, next_frame_seq_++, currentTimestampUs());
    constexpr qint64 maximumPendingBytes = 4 * 1024 * 1024;
    if (frame.size() > maximumPendingBytes ||
        socket->bytesToWrite() > maximumPendingBytes - frame.size())
    {
        socket->setProperty("vaporviewSlowPeer", true);
        // Disconnect outside the broadcast traversal: disconnected removes
        // ClientState and publishes another IPC log synchronously.
        QMetaObject::invokeMethod(socket, [socket]() { socket->abort(); }, Qt::QueuedConnection);
        return;
    }
    socket->write(frame);
}

quint64 SkyLocalIpcServer::currentTimestampUs() const
{
    return static_cast<quint64>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000ULL;
}

}  // namespace VaporView
