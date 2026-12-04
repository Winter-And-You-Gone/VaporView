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
    QJsonObject args{{"category", "calibration_evidence"}, {"name", filename}, {"wave_frame", location.frame},
                           {"first", location.first}, {"component", location.component}};
    if (legacyPair_ && location.component == "ADC" && filename.endsWith(".waves"))
        args["name"] = filename.chopped(6) + ".adc.dat";
    if (location.cycle >= 0 && !legacyPair_) args["wave_cycle"] = location.cycle;
    pending_request_id_ = remote_->inspectStorage(QJsonDocument(args).toJson(QJsonDocument::Compact));
    setState(pending_request_id_ ? State::Reading : State::Error);
}

void RemoteCalibrationWaveform::selectCycle(qint64 cycle, int frame, QString selectedPair)
{
    if (!selectedPair.isEmpty()) pair = selectedPair;
    if (pending_request_id_) {
        queuedCycle_ = cycle;
        queuedOrdinal_ = frame;
        return;
    }
    if (cycle != currentCycle) {
        components.clear();
        currentCycle = cycle;
        ordinal = frame;
    }
    pending_request_id_ = 0;
    if (!combined) request({frame,0,"ADC",cycle});
    else advance();
}

void RemoteCalibrationWaveform::selectPair(const QString& selectedPair)
{
    pair = selectedPair;
    advance();
}

void RemoteCalibrationWaveform::selectSegment(int first)
{
    request({ordinal,first,"ADC",currentCycle});
}

void RemoteCalibrationWaveform::advance()
{
    const auto names = pair.split(" & ");
    QStringList needed;
    if (hasAdc) needed << "ADC";
    if (hasDlia) needed << names;
    for (const auto& name : needed) {
        if (!components.contains(name)) { request({ordinal,0,name,currentCycle}); return; }
    }
    page_ = components.value("ADC");
    if (page_.samples.isEmpty()) page_ = components.value(names.first());
    page_.location.frame = ordinal;
    page_.location.cycle = currentCycle;
    page_.cycle = currentCycle;
    page_.moreFrames = nextCycle >= 0;
    setState(State::Connected);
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
    if (queuedCycle_ >= 0) {
        pending_request_id_ = 0;
        const auto cycle = queuedCycle_;
        queuedCycle_ = -1;
        selectCycle(cycle, queuedOrdinal_);
        return;
    }
    if (requested_.cycle >= 0 && !data.contains("has_adc") && !data.contains("not_found") &&
        (legacyPair_ || (data["ok"].toBool() && data.contains("cycle")))) {
        legacyPair_ = combined = true;
        hasAdc = hasDlia = true;
        currentCycle = requested_.cycle;
        const auto received = data["cycle"].toInteger(-1);
        if (!data["ok"].toBool() || received != currentCycle) {
            pending_request_id_ = 0;
            auto location = requested_;
            const int direction = received < currentCycle ? 1 : -1;
            if (data["ok"].toBool() && (direction > 0 ? data["more_frames"].toBool() : location.frame > 0) &&
                (!searchDirection_ || searchDirection_ == direction)) {
                searchDirection_ = direction;
                location.frame += direction;
                request(location);
                return;
            }
            searchDirection_ = 0;
            components.insert(location.component,{});
            advance();
            return;
        }
        searchDirection_ = 0;
    }
    if (data.contains("has_adc")) {
        combined = true;
        hasAdc = data["has_adc"].toBool();
        hasDlia = data["has_dlia"].toBool();
        previousCycle = data["previous_cycle"].toInteger(-1);
        nextCycle = data["next_cycle"].toInteger(-1);
        if (data["not_found"].toBool() && data["cycle"].toInteger(-1) == currentCycle) {
            pending_request_id_ = 0;
            components.insert(requested_.component, {});
            advance();
            return;
        }
    }
    if (response.error_code != CommandErrorCode::Ok || !data["ok"].toBool() || samples.isEmpty() ||
        (requested_.cycle < 0 && next.location.frame != requested_.frame) ||
        (requested_.cycle >= 0 && data["cycle"].toInteger(-1) != requested_.cycle) || next.location.first != requested_.first ||
        next.location.first < 0 || next.location.first >= next.points || samples.size() > next.points - next.location.first || !next.channels.contains(next.location.component)) {
        error_ = response.error_message.isEmpty() ? data["error"].toString() : response.error_message;
        error_code_ = response.error_code;
        setState(State::Error);
        return;
    }
    next.cycle = data["cycle"].toInteger();
    next.moreFrames = data["more_frames"].toBool();
    next.pageSize = combined ? 512 : next.location.first == 0 ? int(samples.size()) : page_.pageSize;
    for (const auto& sample : samples) {
        const double v = sample.toDouble(std::numeric_limits<double>::quiet_NaN());
        next.samples.append(v);
        if (std::isfinite(v)) {
            next.minimum = std::fmin(next.minimum, v);
            next.maximum = std::fmax(next.maximum, v);
        }
    }
    if (combined) {
        pending_request_id_ = 0;
        currentCycle = next.cycle;
        components[next.location.component] = next;
        if (next.location.component != "ADC") {
            pairs.clear();
            if (next.channels.contains("H1")) pairs << "H1 & H2";
            if (next.channels.contains("I1")) pairs << "I1 & Q1" << "I2 & Q2";
            if (!pairs.isEmpty() && !pairs.contains(pair)) pair = pairs.first();
        }
        advance();
        return;
    }
    page_ = std::move(next);
    setState(State::Connected);
}

} // namespace VaporView::Ground::SessionUi
