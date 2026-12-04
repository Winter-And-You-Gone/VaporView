#include "RemoteCalibrationWaveform.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>

namespace VaporView::Ground::SessionUi {

using Devices::RemoteSkyController;

RemoteCalibrationWaveform::RemoteCalibrationWaveform(RemoteSkyController *remote, const QString& name)
    : filename(name), remote_(remote)
{
    connect(remote, &RemoteSkyController::linkOpenChanged, this, [this](bool open) {
        // A quick reopen can suppress the queued disconnect from the previous link.
        if (open && state_ != State::Disconnected && remote_->linkGeneration() == request_generation_) return;
        setState(open ? State::Connected : State::Disconnected);
        if (open && page_.samples.isEmpty()) retry();
    });
    connect(remote, &QObject::destroyed, this, [this] { setState(State::Disconnected); });
    connect(remote, &RemoteSkyController::deviceOperationTimedOut, this, [this](quint32 id) {
        if (id && id == pending_request_id_) setState(State::Timeout);
    });
    connect(remote, &RemoteSkyController::deviceOperationRejected, this, [this](quint32 id, const CommandAck& ack) {
        if (!id || id != pending_request_id_) return;
        error_code_ = ack.error_code;
        setState(State::Error);
    });
    connect(remote, &RemoteSkyController::deviceOperationResponseReceived, this, &RemoteCalibrationWaveform::receive);
}

void RemoteCalibrationWaveform::setState(State state)
{
    if (state != State::Reading) pending_request_id_ = 0;
    state_ = state;
    emit changed();
}

void RemoteCalibrationWaveform::request(RemoteWaveLocation location)
{
    if (pending_request_id_ || !remote_ || !remote_->isOpen()) return;
    requested_ = location;
    request_generation_ = remote_->linkGeneration();
    error_.clear();
    error_code_ = CommandErrorCode::Ok;
    const QJsonObject args{{"category", "calibration_evidence"}, {"name", filename}, {"wave_frame", location.frame},
                           {"first", location.first}, {"component", location.component}};
    pending_request_id_ = remote_->inspectStorage(QJsonDocument(args).toJson(QJsonDocument::Compact));
    setState(pending_request_id_ ? State::Reading : State::Error);
}

QString RemoteCalibrationWaveform::errorText(bool english) const
{
    if (!error_.isEmpty()) return error_;
    if (error_code_ != CommandErrorCode::Ok) return commandErrorCodeText(error_code_, english);
    return english ? QStringLiteral("Unable to read the requested waveform.") : QStringLiteral("无法读取请求的波形。");
}

void RemoteCalibrationWaveform::receive(const DeviceOperationResponse& response)
{
    if (!pending_request_id_ || response.request_id != pending_request_id_ || response.device_id != SkyDeviceId::All ||
        response.operation != DeviceOperation::InspectStorage) return;
    const auto data = QJsonDocument::fromJson(response.payload).object();
    const auto samples = data["samples"].toArray();
    RemoteWavePage next;
    next.location = {data["frame"].toInt(-1), data["first"].toInt(-1), data["component"].toString()};
    next.points = data["points"].toInt();
    for (const auto& channel : data["channels"].toArray()) next.channels.append(channel.toString());
    if (response.error_code != CommandErrorCode::Ok || !data["ok"].toBool() || samples.isEmpty() ||
        next.location.frame != requested_.frame || next.location.first != requested_.first ||
        next.location.first < 0 || next.location.first >= next.points || samples.size() > next.points - next.location.first || !next.channels.contains(next.location.component)) {
        error_ = response.error_message.isEmpty() ? data["error"].toString() : response.error_message;
        error_code_ = response.error_code;
        setState(State::Error);
        return;
    }
    next.cycle = data["cycle"].toInteger();
    next.moreFrames = data["more_frames"].toBool();
    next.pageSize = next.location.first == 0 ? int(samples.size()) : page_.pageSize;
    for (const auto& sample : samples) {
        const double v = sample.toDouble(std::numeric_limits<double>::quiet_NaN());
        next.samples.append(v);
        if (std::isfinite(v)) {
            next.minimum = std::fmin(next.minimum, v);
            next.maximum = std::fmax(next.maximum, v);
        }
    }
    page_ = std::move(next);
    setState(State::Connected);
}

} // namespace VaporView::Ground::SessionUi
