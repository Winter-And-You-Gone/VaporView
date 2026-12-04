#include "RemoteCalibrationWaveform.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <QTimer>

namespace VaporView::Ground::SessionUi {

using Devices::RemoteSkyController;

RemoteCalibrationWaveform::RemoteCalibrationWaveform(RemoteSkyController *remote, const QString& name)
    : filename(name), remote_(remote)
{
    connect(remote, &RemoteSkyController::linkOpenChanged, this, [this](bool open) {
        // A quick reopen can suppress the queued disconnect from the previous link.
        if (open && state_ != State::Disconnected && remote_->linkGeneration() == request_generation_) return;
        discardPending_ = background_ = false;
        partial_ = {};
        setState(open ? State::Connected : State::Disconnected);
        if (open && combined) advance();
        else if (open && page_.samples.isEmpty()) retry();
    });
    connect(remote, &QObject::destroyed, this, [this] { setState(State::Disconnected); });
    connect(remote, &RemoteSkyController::deviceOperationTimedOut, this, [this](quint32 id) {
        if (id && id == pending_request_id_) failed(State::Timeout);
    });
    connect(remote, &RemoteSkyController::deviceOperationRejected, this, [this](quint32 id, const CommandAck& ack) {
        if (!id || id != pending_request_id_) return;
        error_code_ = ack.error_code;
        failed(State::Error);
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
    if (location.cycle >= 0 || location.component == "AUTO") args["stride"] = strideFor(location.component);
    pending_request_id_ = remote_->inspectStorage(QJsonDocument(args).toJson(QJsonDocument::Compact));
    if (!pending_request_id_) failed(State::Error);
    else if (!background_) setState(State::Reading);
}

int RemoteCalibrationWaveform::strideFor(const QString& component) const
{
    if (component == "ADC" || component == "AUTO") return adcStride_;
    return pair.startsWith(component + " &") ? primaryStride_ : secondaryStride_;
}

QStringList RemoteCalibrationWaveform::needed() const
{
    QStringList names;
    if (hasAdc) names << "ADC";
    if (hasDlia) names << pair.split(" & ");
    return names;
}

QVector<qint64> RemoteCalibrationWaveform::window() const
{
    QVector<qint64> result{currentCycle};
    qint64 left = currentCycle, right = currentCycle;
    for (int distance = 1; distance <= 25 && result.size() < 50; ++distance) {
        if (!cycles_.isEmpty()) {
            left = cycles_.value(ordinal-distance,-1);
            right = cycles_.value(ordinal+distance,-1);
        } else {
            left = neighbors_.value(left,{-1,-1}).first;
            right = neighbors_.value(right,{-1,-1}).second;
        }
        if (right >= 0 && !result.contains(right)) result.append(right);
        if (left >= 0 && result.size()<50 && !result.contains(left)) result.append(left);
        if (left < 0 && right < 0) break;
    }
    return result;
}

int RemoteCalibrationWaveform::cachedFrames() const
{
    int count = 0;
    const auto names = needed();
    for (auto cycle : window())
        if (std::all_of(names.begin(),names.end(),[&](const auto& name){return cache_.contains({cycle,name,strideFor(name)});})) ++count;
    return count;
}

QString RemoteCalibrationWaveform::progress(bool english) const
{
    return QString(english ? "Reading cycle %1 · %2 %3/%4 points…" : "正在读取周期 %1 · %2 %3/%4 点…")
        .arg(currentCycle).arg(requested_.component).arg(partial_.samples.size()).arg(partial_.points);
}

void RemoteCalibrationWaveform::interrupt()
{
    discardPending_ = pending_request_id_ != 0;
    background_ = false;
    searchDirection_ = 0;
    partial_ = {};
}

void RemoteCalibrationWaveform::selectCycle(qint64 cycle, int frame, QString selectedPair)
{
    const bool promote = background_ && pending_request_id_ && requested_.cycle == cycle &&
                         selectedPair.isEmpty() && partial_.samples.isEmpty() && requested_.first == 0;
    if (promote) background_ = false;
    else interrupt();
    if (!selectedPair.isEmpty()) pair = selectedPair;
    currentCycle = cycle;
    ordinal = frame;
    advance();
}

void RemoteCalibrationWaveform::selectPair(const QString& selectedPair)
{
    selectCycle(currentCycle, ordinal, selectedPair);
}

void RemoteCalibrationWaveform::setComponentStrides(int adc, int primary, int secondary)
{
    if (adcStride_ == adc && primaryStride_ == primary && secondaryStride_ == secondary) return;
    adcStride_ = adc;
    primaryStride_ = primary;
    secondaryStride_ = secondary;
    if (combined) selectCycle(currentCycle, ordinal);
}

void RemoteCalibrationWaveform::reloadCycle()
{
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (std::get<0>(it.key()) == currentCycle) it = cache_.erase(it);
        else ++it;
    }
    selectCycle(currentCycle, ordinal);
}

void RemoteCalibrationWaveform::selectSegment(int first)
{
    request({ordinal,first,"ADC",currentCycle});
}

void RemoteCalibrationWaveform::storePage(RemoteWavePage page)
{
    cache_.insert({page.cycle,page.location.component,page.stride},page);
    if (cache_.size() > 240) {
        const auto activeCycles = window();
        const auto activeComponents = needed();
        auto farthest = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            const auto& [cycle, name, stride] = it.key();
            if (activeCycles.contains(cycle) && activeComponents.contains(name) && stride == strideFor(name)) continue;
            if (farthest == cache_.end() || qAbs(cycle-currentCycle) > qAbs(std::get<0>(farthest.key())-currentCycle)) farthest = it;
        }
        cache_.erase(farthest);
    }
}

void RemoteCalibrationWaveform::prefetch()
{
    if (state_ != State::Connected || pending_request_id_ || !remote_ || !remote_->isOpen()) return;
    for (auto cycle : window()) {
        for (const auto& name : needed()) {
            if (cache_.contains({cycle,name,strideFor(name)})) continue;
            background_ = true;
            request({int(std::max<qsizetype>(0,cycles_.indexOf(cycle))),0,name,cycle});
            return;
        }
    }
}

void RemoteCalibrationWaveform::advance()
{
    const auto names = combined ? needed() : QStringList{"ADC"};
    QHash<QString,RemoteWavePage> ready;
    for (const auto& name : names) {
        auto it = cache_.constFind({currentCycle,name,strideFor(name)});
        if (it == cache_.cend()) {
            if (pending_request_id_) setState(State::Reading);
            else request({ordinal,0,name,currentCycle});
            return;
        }
        ready.insert(name,it.value());
    }
    const auto primary = ready.value(pair.section(" & ",0,0));
    if (primary.missing && !primary.channels.isEmpty() && !primary.channels.contains(pair.section(" & ",0,0))) {
        pair = primary.channels.contains("H1") ? "H1 & H2" : "I1 & Q1";
        advance();
        return;
    }
    components = std::move(ready);
    displayedPair = pair;
    const auto channels = components.value(pair.section(" & ",0,0)).channels;
    if (!channels.isEmpty()) {
        pairs.clear();
        if (channels.contains("H1")) pairs << "H1 & H2";
        if (channels.contains("I1")) pairs << "I1 & Q1" << "I2 & Q2";
    }
    const auto adjacent = neighbors_.value(currentCycle,{-1,-1});
    previousCycle = adjacent.first;
    nextCycle = adjacent.second;
    page_ = components.value("ADC");
    if (page_.samples.isEmpty()) page_ = components.value(pair.section(" & ",0,0));
    page_.location.frame = ordinal;
    page_.location.cycle = page_.cycle = currentCycle;
    page_.moreFrames = nextCycle >= 0;
    state_ = State::Connected;
    emit changed();
    QTimer::singleShot(0,this,&RemoteCalibrationWaveform::prefetch);
}

void RemoteCalibrationWaveform::failed(State state)
{
    pending_request_id_ = 0;
    if (discardPending_) { discardPending_ = false; advance(); return; }
    if (background_) { background_ = false; partial_ = {}; return; }
    setState(state);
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
    auto complete = [&](RemoteWavePage page) {
        pending_request_id_ = 0;
        partial_ = {};
        storePage(std::move(page));
        if (background_) {
            background_ = false;
            emit cacheUpdated();
            QTimer::singleShot(0,this,&RemoteCalibrationWaveform::prefetch);
        } else advance();
    };
    auto missing = [&] {
        RemoteWavePage page;
        page.location = requested_;
        page.cycle = requested_.cycle;
        page.stride = strideFor(requested_.component);
        page.missing = true;
        complete(std::move(page));
    };
    if (discardPending_) {
        discardPending_ = false;
        pending_request_id_ = 0;
        advance();
        return;
    }
    if (requested_.cycle >= 0 && !data.contains("has_adc") && !data.contains("not_found") &&
        (legacyPair_ || (data["ok"].toBool() && data.contains("cycle")))) {
        legacyPair_ = combined = true;
        hasAdc = hasDlia = true;

        const auto received = data["cycle"].toInteger(-1);
        if (!data["ok"].toBool() || received != requested_.cycle) {
            pending_request_id_ = 0;
            auto location = requested_;
            const int direction = received < requested_.cycle ? 1 : -1;
            if (data["ok"].toBool() && (direction > 0 ? data["more_frames"].toBool() : location.frame > 0) &&
                (!searchDirection_ || searchDirection_ == direction)) {
                searchDirection_ = direction;
                location.frame += direction;
                request(location);
                return;
            }
            searchDirection_ = 0;
            missing();
            return;
        }
        searchDirection_ = 0;
    }
    if (data.contains("has_adc")) {
        combined = true;
        hasAdc = data["has_adc"].toBool();
        hasDlia = data["has_dlia"].toBool();
        const auto cycle = data["cycle"].toInteger(-1);
        neighbors_.insert(cycle,{data["previous_cycle"].toInteger(-1),data["next_cycle"].toInteger(-1)});
        if (data["not_found"].toBool() && cycle == requested_.cycle) {
            pending_request_id_ = 0;
            missing();
            return;
        }
    }
    if (response.error_code != CommandErrorCode::Ok || !data["ok"].toBool() || samples.isEmpty() ||
        (requested_.cycle < 0 && next.location.frame != requested_.frame) ||
        (requested_.cycle >= 0 && data["cycle"].toInteger(-1) != requested_.cycle) || next.location.first != requested_.first ||
        next.location.first < 0 || next.location.first >= next.points || samples.size() > next.points - next.location.first || !next.channels.contains(next.location.component)) {
        error_ = response.error_message.isEmpty() ? data["error"].toString() : response.error_message;
        error_code_ = response.error_code;
        failed(State::Error);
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
        if (currentCycle < 0) currentCycle = next.cycle;
        // A capture may change format between cycles. A peer returns its first
        // available channel when it cannot supply the requested one.
        if (requested_.component != "AUTO" && !requested_.component.isEmpty() &&
            next.location.component != requested_.component && !next.channels.contains(requested_.component)) {
            if (background_ && requested_.component != "ADC") {
                RemoteWavePage unavailable;
                unavailable.cycle = requested_.cycle;
                unavailable.location = requested_;
                unavailable.stride = strideFor(requested_.component);
                unavailable.channels = next.channels;
                unavailable.missing = true;
                complete(std::move(unavailable));
                return;
            }
            if (requested_.component != "ADC")
                pair = next.channels.contains("H1") ? "H1 & H2" : "I1 & Q1";
        }
        const int wanted = strideFor(next.location.component);
        const int wireStride = data["stride"].toInt(1);
        if (wireStride != wanted && wireStride != 1) {
            partial_ = {};
            request({next.location.frame,0,next.location.component,next.cycle});
            return;
        }
        next.originalPoints = data["original_points"].toInt(next.points);
        if (next.points <= 0 || next.originalPoints > (1 << 20) || next.originalPoints <= 0 ||
            wireStride < 1 || wireStride > 1000 || next.points != (next.originalPoints + wireStride - 1)/wireStride ||
            (partial_.points && (partial_.points != next.points || partial_.cycle != next.cycle ||
                                  partial_.location.component != next.location.component))) {
            failed(State::Error);
            return;
        }
        if (requested_.first == 0) {
            partial_ = next;
            partial_.samples.clear();
            partial_.stride = wireStride;
        }
        if (partial_.samples.size() != requested_.first) { failed(State::Error); return; }
        partial_.samples += next.samples;
        if (partial_.samples.size() < next.points) {
            request({next.location.frame,int(partial_.samples.size()),next.location.component,next.cycle});
            return;
        }
        if (wireStride != wanted) {
            QVector<double> sampled;
            for (int i=0; i<partial_.samples.size(); i+=wanted) sampled.append(partial_.samples[i]);
            partial_.samples = std::move(sampled);
        }
        partial_.stride = wanted;
        partial_.points = partial_.samples.size();
        partial_.minimum = partial_.maximum = std::numeric_limits<double>::quiet_NaN();
        for (double v : partial_.samples) {
            partial_.minimum = std::fmin(partial_.minimum,v);
            partial_.maximum = std::fmax(partial_.maximum,v);
        }
        if (!background_ && next.location.component != "ADC") {
            pairs.clear();
            if (next.channels.contains("H1")) pairs << "H1 & H2";
            if (next.channels.contains("I1")) pairs << "I1 & Q1" << "I2 & Q2";
            if (!pairs.isEmpty() && !pairs.contains(pair)) pair = pairs.first();
        }
        complete(std::move(partial_));
        return;
    }
    page_ = std::move(next);
    setState(State::Connected);
}

} // namespace VaporView::Ground::SessionUi
