#include "CalibrationService.h"
#include "FpgaHarmonics.h"
#include <QDir>
#include <QJsonDocument>

namespace VaporView::Ground::Calibration
{
namespace {
QJsonObject numericSettings(const QJsonObject& source, std::initializer_list<const char*> keys)
{
    QJsonObject result;
    for (const auto key : keys) {
        const auto value = source.value(key);
        if (value.isDouble() || value.isBool()) result.insert(key, value);
    }
    return result;
}

QJsonObject acquisitionSettings(const QJsonObject& source)
{
    const auto config = source.value("configuration").toObject();
    auto desired = numericSettings(config, {"adcRateHz", "adcCnvTicks", "adcBusyTimeoutTicks", "dacConnectorVoltage"});
    QJsonArray channels;
    for (const auto channel : config.value("channels").toArray()) {
        const auto c = channel.toObject();
        channels.append(QJsonObject{
            {"ADC", numericSettings(c, {"expectedPoints", "voltsPerCode", "polarity", "calibrated"})},
            {"WMS", numericSettings(c, {"scanMilliHz", "sineMilliHz", "updateRateHz", "scanAmplitude", "sineAmplitude", "bias", "phase", "phaseMode"})},
            {"DLIA", numericSettings(c, {"referenceMilliHz", "phase1", "phase2", "outputRateHz", "mode", "fragmentPoints", "cutoffHz"})},
            {"DAC", numericSettings(c.value("dac").toObject(), {"deviceCtrl", "clearCode", "minCode", "maxCode", "spiClockHz", "gain", "offset"})}});
    }
    if (!channels.isEmpty()) desired.insert("channels", channels);

    // Only configuration and active readbacks, excluding FIFO levels, counters and IDs.
    const auto registers = source.value("registers").toObject();
    QJsonObject readback;
    for (int lane = 0; lane < 2; ++lane) {
        const auto copy = [&](int address) {
            address += lane * 0x100;
            const auto value = registers.value(QString::number(address));
            if (value.isDouble()) readback.insert("0x" + QString::number(address, 16), value);
        };
        for (int offset : {4, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x40, 0x4c, 0x50}) copy(0x2000 + offset); // WMS
        for (int offset : {4, 0x10, 0x14, 0x18, 0x1c, 0x24, 0x34, 0x38, 0x3c}) copy(0x3000 + offset); // DAC
        for (int offset : {4, 0x10, 0x14, 0x18, 0x1c, 0x30, 0x34, 0x3c}) copy(0x4000 + offset); // ADC
        for (int offset : {4, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x40, 0x4c, 0x50, 0x58, 0x5c, 0xfc}) copy(0x5000 + offset);
        for (int offset = 0x60; offset <= 0xec; offset += 4) copy(0x5000 + offset); // DLIA SOS order, coefficients and rates
    }
    return {{"desired", desired}, {"register_readback", readback}};
}
}

void CalibrationService::recordAcquisitionSettings(const QJsonObject& acquisition)
{
    auto& history = state_.project.stages[evidenceStage_].acquisitionSettings;
    const auto settings = acquisitionSettings(acquisition);
    const auto previous = history.isEmpty() ? QJsonObject{} : history.last().toObject();
    if (previous.value("run") == runId_ && previous.value("settings") == settings) return;
    history.append(QJsonObject{{"run", runId_}, {"utc", calibrationUtcNow()}, {"settings", settings}});
    dirty_ = true;
}

QString CalibrationService::evidenceDirectory() const
{
    return QDir(store_.directory()).filePath("evidence");
}

bool CalibrationService::evidenceEvent(QJsonObject event)
{
    event["utc"] = calibrationUtcNow();
    event["monotonic_ms"] = QString::number(clock_());
    const auto line = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    if (journal_.write(line) != line.size() || !journal_.flush())
        journalFailed_ = true;
    return !journalFailed_;
}

void CalibrationService::waveControl(bool enabled)
{
    leaseSent_ = clock_();
    emit remoteWaveControl({{"op", "calibration_waves"},
                            {"run", runId_},
                            {"wavelength", state_.project.wavelengthNm},
                            {"enabled", enabled}});
}

void CalibrationService::recordAdc(quint64 host, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard lock(mutex_);
    if (evidenceStage_ < 0 || remoteEvidence_ || journalFailed_ ||
        stream.source != (state_.project.wavelengthNm == 816 ? 0x21 : 0x20)) return;
    QString error;
    if (!waves_.appendAdc(host, stream, error)) {
        evidenceEvent({{"event", "adc_write_error"}, {"reason", error}});
        journalFailed_ = true;
    }
}

bool CalibrationService::beginEvidence(int index, const QString& gas)
{
    auto& p = state_.project;
    auto& stage = p.stages[index];
    QString error;
    runId_ = calibrationUuid();
    remoteEvidence_ = remoteTransport_;
    remoteReady_ = false;
    journalFailed_ = false;
    journal_.setFileName(QDir(evidenceDirectory()).filePath(runId_ + ".jsonl"));
    if (!QDir().mkpath(evidenceDirectory()) || !journal_.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        error = journal_.errorString();
    else if (!remoteEvidence_)
        waves_.open(evidenceDirectory(), runId_, error);
    const QJsonObject header{{"event", "begin"},
                             {"schema", 1},
                             {"run", runId_},
                             {"task", p.id},
                             {"stage", stage.id},
                             {"wavelength_nm", p.wavelengthNm},
                             {"gas_reference", gas},
                             {"stage_note", stage.note},
                             {"configured_ms", QString::number(stage.configuredMs)},
                             {"concentration", stage.concentration},
                             {"unit", p.stageUnit()},
                             {"cell_effective_path_m", p.cellPathM},
                             {"software_version", p.softwareVersion},
                             {"configuration", remoteEvidence_ ? remoteConfiguration_ : localConfiguration_},
                             {"wave_location", remoteEvidence_ ? "sky" : "ground"}};
    if (error.isEmpty() && !evidenceEvent(header))
        error = journal_.errorString();
    if (!error.isEmpty()) {
        waves_.close();
        journal_.close();
        message(QStringLiteral("无法开始定标原始记录 %1").arg(error), true);
        return false;
    }
    evidenceStage_ = index;
    recordAcquisitionSettings(remoteEvidence_ ? remoteConfiguration_ : localConfiguration_);
    stage.evidenceRuns.append(runId_);
    stage.adcFiles.append(runId_ + ".adc.dat");
    dirty_ = true;
    if (remoteEvidence_)
        waveControl(true);
    else emit localRecordingRaw(true);
    return true;
}

void CalibrationService::endEvidence(const QString& event, const QString& reason)
{
    if (evidenceStage_ < 0)
        return;
    evidenceEvent({{"event", event}, {"reason", reason}});
    if (remoteEvidence_)
        waveControl(false);
    else emit localRecordingRaw(false);
    closeAfter_ = 0;
    waves_.close();
    journal_.close();
    evidenceStage_ = -1;
    runId_.clear();
}

void CalibrationService::beginGasSwitch(int index, const QString& gas)
{
    submit([this, index, gas] {
        if (!editable())
            return;
        const auto error = preflight();
        if (!error.isEmpty()) {
            message(error, true);
            return;
        }
        if (index < 0 || index >= state_.project.stages.size()) {
            message(QStringLiteral("请先选择浓度阶段"), true);
            return;
        }
        const auto& s = state_.project.stages[index];
        if (s.status == "complete" || s.status == "abandoned") {
            message(QStringLiteral("请选择待采或暂停的阶段"), true);
            return;
        }
        if (!beginEvidence(index, gas))
            return;
        if (!evidenceEvent({{"event", "gas_switch"}})) {
            pause(QStringLiteral("换气事件写入失败"));
            return;
        }
        if (persist())
            message(QStringLiteral("已开始记录换气过程，稳定后可开始计时"));
    });
}

bool CalibrationService::recordingSensorDetails(bool remote) const
{
    std::lock_guard lock(mutex_);
    return evidenceStage_ >= 0 && remote == remoteEvidence_;
}

void CalibrationService::noteConfiguration(bool remote, const QJsonObject& configuration)
{
    std::lock_guard lock(mutex_);
    auto& latest = remote ? remoteConfiguration_ : localConfiguration_;
    auto acquisition = configuration;
    if (acquisition["configuration"].isObject()) {
        auto settings = acquisition["configuration"].toObject();
        settings.remove("backend");
        acquisition["configuration"] = settings;
    }
    if (latest == acquisition)
        return;
    latest = acquisition;
    if (evidenceStage_ >= 0 && remote == remoteEvidence_) {
        recordAcquisitionSettings(latest);
        evidenceEvent({{"event", "configuration"}, {"data", latest}});
    }
}

void CalibrationService::replayWaves(const QString& directory, int first, int end)
{
    submit([this, directory, first, end] {
        if (!editable() || (dirty_ && !persist()))
            return;
        if (first < 0 || end < 0 || (end == 0 ? first != 0 : end <= first)) {
            message(QStringLiteral("取峰窗口无效"), true);
            return;
        }
        auto project = state_.project;
        const QString root = directory.isEmpty() ? evidenceDirectory() : directory;
        QString error = outsideStateLock([&]() -> QString {
            int count = 0;
            for (auto& stage : project.stages)
                for (auto& lane : stage.samples)
                    for (auto& row : lane) {
                        if (row.rawWave.isEmpty())
                            return QStringLiteral("此任务含有仅保存峰值的旧周期，无法从波形重算");
                        auto& f = row.feature;
                        FpgaWave::CompletedStream stream;
                        QString detail;
                        if (!VaporView::Session::CalibrationWaves::read(root, row.rawWave, f.hostTimeUs,
                                                                        stream, detail))
                            return detail;
                        if (stream.source != f.channel || stream.cycleId != f.cycleId ||
                            stream.timestamp != f.fpgaTick || stream.totalPoints != f.originalPoints)
                            return QStringLiteral("原始波形的通道或周期标识不匹配");
                        auto feature = FpgaWave::normalizedCycleFeature(stream);
                        if (end && !(feature.quality & 28)) {
                            if (quint32(end) > stream.totalPoints)
                                return QStringLiteral("取峰窗口超出周期点数");
                            feature = FpgaWave::normalizedCycleFeature(stream, first, end);
                        }
                        f.peak = feature.peak;
                        f.peakIndex = feature.peakIndex;
                        f.validPoints = feature.validPoints;
                        f.qualityFlags =
                            feature.quality | (f.qualityFlags & 16); // Preserve link continuity observations.
                        ++count;
                    }
            return count ? QString() : QStringLiteral("当前任务没有已采集的周期");
        });
        if (!error.isEmpty()) {
            message(error, true);
            return;
        }
        project.id = calibrationUuid();
        project.createdUtc = calibrationUtcNow();
        project.replayFirst = first;
        project.replayEnd = end;
        project.invalidateFits();
        if (!outsideStateLock([&] { return store_.saveDraft(project, &error); })) {
            message(error, true);
            return;
        }
        state_.project = std::move(project);
        state_.activeStage = -1;
        draftBudgetBytes_ = store_.draftStorageBytes();
        dirty_ = false;
        listFiles();
        message(QStringLiteral("已从原始波形创建新草稿，可审核、拟合并生成文件"));
    });
}
} // namespace VaporView::Ground::Calibration
