#include "SimulatorSounding.h"
#include "CalibrationService.h"
#include "FpgaHarmonics.h"
#include "shared/WaterCalibrationUnits.h"
#include "shared/session/CalibrationRuntime.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/SessionManifest.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>

namespace VaporView::Ground::Calibration
{
namespace
{
constexpr quint64 StreamGapMs=2000;
quint64 waveBytes(const PeakRecord& r)
{
    return r.incomingWave ? quint64(r.incomingWave->dliaPoints.size())*sizeof(FpgaWave::CompletedStream::DliaPoint)+r.incomingWave->pointBytes.size() : 0;
}
quint64 monotonicMs() { return quint64(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
quint64 monotonicNs() { return quint64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
bool atomicJson(const QString& filename,const QJsonObject& j,QString *error)
{
    QDir().mkpath(QFileInfo(filename).absolutePath());QSaveFile file(filename);file.setDirectWriteFallback(false);
    const auto b=QJsonDocument(j).toJson(QJsonDocument::Compact);
    if(!file.open(QIODevice::WriteOnly) || file.write(b)!=b.size() || !file.commit()) { *error=QStringLiteral("无法保存定标锁/快照 %1：%2").arg(filename,file.errorString());return false; }return true;
}
QString measurementFileError(const CalibrationFile& file)
{
    if (file.project.replayEnd) return QStringLiteral("此文件使用离线取峰窗口，在线测量采用全周期取峰");
    for (int wavelength : file.project.wavelengths()) {
        if (file.project.outputUnit(wavelength) != WaterCalibrationUnits::integratedColumn)
            return QStringLiteral("请选择输出单位为 ppmv·m 的定标文件");
    }
    return {};
}
double measurementPathScale(const CalibrationProject& project, int wavelength)
{
    return wavelength == 1368 && project.origin != "manual_formula" ? 0.10 / project.cellPathM : 1.0;
}
QJsonObject runtimeParameters(const CalibrationFile& f, bool integrated = true)
{
    QJsonObject channels;
    for(int w:f.project.wavelengths()) {
        const auto& p=f.project.fits[w].parameters;
        const auto scale = integrated ? measurementPathScale(f.project,w) : 1.0;
        QJsonObject channel{{"wavelength",w},{"channel",int(channelForWavelength(w))},{"unit",integrated ? WaterCalibrationUnits::integratedColumn : f.project.outputUnit(w)},
            {"model",p.model},{"model_version",p.modelVersion},{"parameter_id",p.id},{"a",p.a*scale},{"b",p.b*scale}};
        if (f.project.origin != "manual_formula") {
            QJsonObject statistics{{"r_min",p.rMin},{"r_max",p.rMax},{"c_min",p.cMin*scale},{"c_max",p.cMax*scale},
            {"sample_count",p.sampleCount},{"concentration_count",p.concentrationCount},{"r_squared",p.rSquared},{"rmse",p.rmse*scale}};
            for (auto it = statistics.begin(); it != statistics.end(); ++it) channel.insert(it.key(), it.value());
        }
        channels[QString::number(w)] = channel;
    }
    bool softwareTest=f.project.origin=="software_test";
    for(const auto& oldFit:f.project.legacyFits)for(const auto& sample:oldFit.dataset.samples)softwareTest|=sample.origin=="software_test";
    QJsonObject runtime{{"schema_version",1},{"kind","water_runtime_parameters"},{"file_id",f.id},{"file_sha256",f.sha256},
        {"task_id",f.project.id},{"task_name",f.project.name},{"filename",QFileInfo(f.filename).fileName()},
        {"created_utc",f.createdUtc},{"hardware_mapping",f.project.hardwareMapping},
        {"software_version",f.project.softwareVersion},{"origin",softwareTest?QStringLiteral("software_test"):f.project.origin},{"source_origin",f.project.origin},{"channels",channels},
        {"peak_algorithm","h2_over_cycle_mean_h1_v2"},{"model","validation_linear_v1"},{"compensation","unconfigured"}};
    if (integrated) runtime["temperature_pressure_factor"] = 1.0;
    if (f.project.cellPathM > 0 && f.project.unit == WaterCalibrationUnits::integratedColumn) runtime["cell_effective_path_m"] = f.project.cellPathM;
    if(f.project.wavelengthNm) runtime["wavelength_nm"]=f.project.wavelengthNm;
    runtime["sha256"]=QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(runtime));return runtime;
}
QJsonObject selectedRuntime(const CalibrationFile& primary, const CalibrationFile& companion, bool integrated = true)
{
    auto runtime = runtimeParameters(primary, integrated);
    if (companion.valid) {
        runtime.remove("sha256");
        runtime["companion"] = runtimeParameters(companion, integrated);
        runtime["sha256"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(runtime));
    }
    return runtime;
}
HarmonicPeakFeature simulationFeature(int wavelength, double peak, quint64 sequence)
{
    HarmonicPeakFeature feature;
    feature.streamIdentity = QStringLiteral("vaporview-fpga-simulator-calibration");
    feature.waveformSequence = sequence;
    feature.hostTimeUs = 1700000000000000ULL + sequence * 1000;
    feature.fpgaTick = sequence * 100000;
    feature.segmentId = 1;
    feature.channel = channelForWavelength(wavelength);
    feature.cycleId = quint32(sequence);
    feature.qualityFlags = 0;
    feature.originalPoints = 3;
    feature.validPoints = 3;
    feature.peakIndex = 1;
    feature.peak = peak;
    feature.id = QString::fromLatin1(QCryptographicHash::hash(
        (feature.streamIdentity + '|' + QString::number(feature.channel) + '|' +
         QString::number(feature.waveformSequence)).toUtf8(), QCryptographicHash::Sha256).toHex());
    return feature;
}
CalibrationProject simulationProject()
{
    auto project = CalibrationProject::create(QStringLiteral("FPGA 模拟双波长定标"), WaterCalibrationUnits::integratedColumn, 10.0);
    project.origin = QStringLiteral("software_test");
    const auto stamp = calibrationUtcNow();
    quint64 sequence = 1;
    for (double concentration : {100.0, 150.0, 200.0}) {
        auto stage = ConcentrationStage::create(concentration, 1000);
        stage.status = QStringLiteral("complete");
        stage.startedUtc = stamp;
        stage.completedUtc = stamp;
        stage.effectiveMs = stage.configuredMs;
        stage.wallMs = stage.configuredMs;
        for (const int wavelength : {816, 1368}) {
            PeakRecord record;
            record.taskId = project.id;
            record.stageId = stage.id;
            record.alignment = QStringLiteral("unavailable");
            record.feature = simulationFeature(wavelength, concentration*project.cellPathM /
                (wavelength == 1368 ? Sounding::kSimulatedInSitu1368Slope : Sounding::kSimulatedColumn816Slope), sequence++);
            stage.samples[wavelength].append(record);
        }
        project.stages.append(stage);
    }
    project.fit();
    return project;
}
}
CalibrationService::CalibrationService(QString root,Clock clock,QObject *parent)
    :QObject(parent),store_(root),clock_(clock?std::move(clock):Clock(monotonicMs))
{
    worker_=std::thread([this]{run();});
    submit([this]{restoreSelection();listFiles();});
}
CalibrationService::~CalibrationService()
{
    {std::lock_guard lock(mutex_);stopping_=true;wake_.notify_all();}
    if(worker_.joinable())worker_.join();
}
qint64 CalibrationService::liveAgeMs(int wavelength, quint64 now) const
{
    const auto received = liveReceivedMs_.constFind(wavelength);
    if (received == liveReceivedMs_.cend() || now < *received || now - *received > StreamGapMs) return -1;
    return qint64(now - *received);
}

QString CalibrationView::selectionNames() const
{
    const auto name = QFileInfo(selected.filename).fileName();
    return companion.valid ? name + QStringLiteral(" + ") + QFileInfo(companion.filename).fileName() : name;
}

QJsonObject CalibrationService::previewRuntime() const
{
    std::lock_guard lock(mutex_);
    return state_.selected.valid ? selectedRuntime(state_.selected, state_.companion) : QJsonObject{};
}

LiveWaterSnapshot CalibrationService::liveSnapshot() const
{
    std::lock_guard lock(mutex_);
    LiveWaterSnapshot snapshot;
    const auto& selected = state_.selected;
    snapshot.connected = state_.connected;
    snapshot.calibrationSelected = !selected.filename.isEmpty();
    snapshot.calibrationValid = selected.valid;
    snapshot.calibrationSha256 = state_.selectionKey();
    snapshot.calibrationName = state_.selectionNames();
    if (selected.valid) {
        snapshot.unit = WaterCalibrationUnits::integratedColumn;
        snapshot.inSituUnit = WaterCalibrationUnits::integratedColumn;
    }
    snapshot.warning = state_.error ? state_.message : QString();
    if (!snapshot.connected || !snapshot.calibrationValid) return snapshot;

    const auto now = clock_();
    const auto reading = [&](int wavelength) {
        LiveWaterChannelReading result;
        const auto live = state_.live.constFind(wavelength);
        const qint64 age = liveAgeMs(wavelength, now);
        if (live == state_.live.cend() || age < 0) return result;
        result.hostTimeUs = live->input.feature.hostTimeUs;
        result.id = live->input.feature.id;
        result.status = live->status;
        result.unit = WaterCalibrationUnits::integratedColumn;
        result.origin = live->origin;
        if (live->valid) {
            result.valid = true;
            result.value = live->value;
            result.ageMs = age;
        }
        return result;
    };
    snapshot.inSitu1368 = reading(1368);
    snapshot.column816 = reading(816);
    return snapshot;
}

CalibrationView CalibrationService::view() const
{
    std::lock_guard lock(mutex_);
    auto view = state_;
    view.locked |= externalSessionOpen_;
    if (!view.connected) return view;

    const auto monotonicNow = clock_();
    for (auto it = state_.live.cbegin(); it != state_.live.cend(); ++it) {
        const auto age = liveAgeMs(it.key(), monotonicNow);
        if (age < 0) view.live.remove(it.key());
        else if (it->valid) view.liveAgeMs.insert(it.key(), age);
    }

    const auto now = VaporView::Session::harmonicReceptionTimeUs();
    auto useReadings = [&](const char *temperatureKey, const char *pressureKey, const char *pressureField,
                           const char *temperatureValid, const char *pressureValid, double pressureDivisor,
                           const QString& source) {
        const auto temperatureReading = sensorReadings_.value(QLatin1String(temperatureKey)).toObject();
        const auto pressureReading = sensorReadings_.value(QLatin1String(pressureKey)).toObject();
        const auto timestamp = [](const QJsonObject& reading) {
            return reading.value("host_received_utc_us").toString().toULongLong();
        };
        const auto temperatureAt = timestamp(temperatureReading), pressureAt = timestamp(pressureReading);
        const auto fresh = [now](quint64 at) { return at && at <= now && now - at <= EnvironmentWindowUs; };
        const auto temperature = temperatureReading.value("temperature_c").toDouble(qQNaN());
        const auto pressure = pressureReading.value(QLatin1String(pressureField)).toDouble(qQNaN()) / pressureDivisor;
        if (!fresh(temperatureAt) || !fresh(pressureAt) ||
            !temperatureReading.value(QLatin1String(temperatureValid)).toBool() ||
            !pressureReading.value(QLatin1String(pressureValid)).toBool() ||
            !std::isfinite(temperature) || temperature <= -273.15 || !std::isfinite(pressure) || pressure <= 0)
            return false;
        view.compensationEnvironment = {temperature, pressure, std::max(temperatureAt, pressureAt),
                                        std::max(temperatureAt, pressureAt) - std::min(temperatureAt, pressureAt), source};
        return true;
    };
    if (remoteTransport_) {
        if (!useReadings("remote_HC2A", "remote_PTB210", "pressure_pa", "valid", "valid", 100,
                         QStringLiteral("远程 FPGA · HC2A / PTB210")))
            useReadings("remote_environment", "remote_environment", "pressure_hpa", "temperature_valid",
                        "pressure_valid", 1, QStringLiteral("天空端环境遥测"));
    } else if (!useReadings("HC2A", "PTB210", "pressure_pa", "valid", "valid", 100,
                            QStringLiteral("本机 FPGA · HC2A / PTB210"))) {
        useReadings("serial_humidity", "serial_pressure", "pressure_hpa", "valid", "valid", 1,
                    QStringLiteral("直连 HC2A / PTB210"));
    }
    return view;
}
QJsonObject CalibrationService::diagnostics() const
{
    std::lock_guard lock(mutex_);
    QJsonObject lanes;
    for(int wave:{816,1368})lanes[QString::number(wave)]=QJsonObject{
        {"processed",QString::number(laneProcessedCount_.value(wave))},
        {"maximum_latency_ns",QString::number(laneMaximumLatencyNs_.value(wave))}};
    return {{"input", QString::number(inputCount_)}, {"processed", QString::number(processedCount_)},
        {"valid", QString::number(validCount_)}, {"invalid", QString::number(invalidCount_)},
        {"duplicate", QString::number(duplicateCount_)}, {"dropped", QString::number(droppedCount_)},
        {"recorded", QString::number(recordedCount_)}, {"abandoned_after_admission", QString::number(abandonedCount_)},
        {"mailbox_current", int(peaks_.size())}, {"mailbox_peak", QString::number(queuePeak_)}, {"mailbox_capacity", 4096},
        {"maximum_latency_ns", QString::number(maximumLatencyNs_)},
        {"mean_latency_ns", QString::number(processedCount_ ? totalLatencyNs_ / processedCount_ : 0)},
        {"maximum_admission_ns", QString::number(maximumAdmissionNs_)},
        {"save_count", QString::number(saveCount_)}, {"save_failures", QString::number(saveFailureCount_)},
        {"maximum_save_ns", QString::number(maximumSaveNs_)}, {"lanes",lanes},
        {"automatic_pauses",QString::number(autoPauseCount_)},{"last_automatic_pause",lastAutoPauseReason_}};
}
bool CalibrationService::submit(std::function<void()> job)
{
    std::lock_guard lock(mutex_);
    if(commands_.size()>=32) {message(QStringLiteral("定标操作队列繁忙，请稍后重试"),true);return false;}
    if(stopping_)return false;
    commands_.push_back({std::move(job),admittedSerial_});wake_.notify_all();
    return true;
}
void CalibrationService::synchronize()
{
    auto done=std::make_shared<std::promise<void>>();auto future=done->get_future();
    {
        std::unique_lock lock(mutex_);
        wake_.wait(lock,[this]{return stopping_ || commands_.size()<32;});
        if(stopping_)return;
        commands_.push_back({[this,done]{tick();if(dirty_)persist(true);done->set_value();},admittedSerial_});wake_.notify_all();
    }
    future.wait();
}
void CalibrationService::run()
{
    std::unique_lock lock(mutex_);
    while(true) {
        if(peaks_.empty() && commands_.empty() && !stopping_)
            wake_.wait_for(lock,std::chrono::milliseconds(100),[this]{return stopping_ || !peaks_.empty() || !commands_.empty();});
        if(overflowed_){overflowed_=false;pause(QStringLiteral("峰值队列达到上限，已暂停采集，请检查磁盘或数据速率"));}
        int batch=0;
        while(!peaks_.empty() || !commands_.empty()) {
            // A command sees exactly the peaks admitted before it. Continuous
            // input cannot starve pause/shutdown, or move old peaks to a new stage.
            if(commands_.empty() || (!peaks_.empty() && peaks_.front().serial<=commands_.front().throughPeak)) {
                auto p=std::move(peaks_.front());peaks_.pop_front();waveQueueBytes_-=waveBytes(p.record);process(p);
                if(closeAfter_ && closeAfter_==p.serial)endEvidence(closingEvent_,closingReason_);
            } else {
                auto command=std::move(commands_.front());commands_.pop_front();wake_.notify_all();command.work();emit changed();
            }
            if(++batch==64) {
                batch=0;tick();lock.unlock();std::this_thread::yield();lock.lock();
                if(overflowed_){overflowed_=false;pause(QStringLiteral("峰值队列达到上限，已暂停采集，请检查磁盘或数据速率"));}
            }
        }
        tick();
        if(stopping_) {if(evidenceStage_>=0 || state_.acquiring)pause(QStringLiteral("应用退出，阶段已暂停"));if(dirty_)persist();break;}
    }
}
void CalibrationService::message(const QString& s,bool error) {++state_.messageRevision;state_.message=s;state_.error=error;emit changed();}
void CalibrationService::offer(const PeakRecord& r)
{
    const auto offeredNs = monotonicNs();
    std::lock_guard lock(mutex_);
    ++inputCount_;
    maximumAdmissionNs_ = std::max(maximumAdmissionNs_, monotonicNs() - offeredNs);
    auto input=r;
    const bool selected=evidenceStage_>=0 && !closeAfter_ && r.feature.channel==channelForWavelength(state_.project.wavelengthNm);
    if(!selected)input.incomingWave.reset();
    const auto bytes=waveBytes(input);
    if(stopping_ || peaks_.size()>=4096 || waveQueueBytes_+bytes>128ULL*1024*1024) {++droppedCount_;overflowed_=!stopping_;wake_.notify_all();return;}
    const auto stageId=state_.acquiring && r.feature.channel==channelForWavelength(state_.project.wavelengthNm)?state_.project.stages[state_.activeStage].id:QString();
    waveQueueBytes_+=bytes;peaks_.push_back({std::move(input),clock_(),offeredNs,++admittedSerial_,stageId,selected?runId_:QString()});
    queuePeak_ = std::max(queuePeak_, quint64(peaks_.size()));wake_.notify_all();
}
void CalibrationService::setDevice(bool connected,const QString& transport)
{
    submit([this,connected,remote = transport == "remote_fpga"]{
        if((state_.acquiring || evidenceStage_>=0) && !connected)pause(QStringLiteral("设备断开，请核对后重新确认稳定并继续"));
        if(state_.connected!=connected || remoteTransport_ != remote) {
            latestValid_.clear();liveReceivedMs_.clear();sensorReadings_={};state_.live.clear();state_.recentPeaks.clear();environment_={};alignment_="unavailable";
        }
        state_.connected=connected;remoteTransport_=remote;
    });
}
void CalibrationService::ensureSimulationFile()
{
    submit([this]{
        if (state_.locked || externalSessionOpen_ || state_.acquiring) return;
        const auto simulated=[](const CalibrationFile& f) {
            return f.project.origin=="software_test" && QFileInfo(f.filename).completeBaseName().startsWith(QStringLiteral("FPGA模拟双波长定标"));
        };
        const auto current=[](const CalibrationFile& f) {
            return qFuzzyCompare(f.project.calculationFit(1368).a,Sounding::kSimulatedInSitu1368Slope)
                && qFuzzyCompare(f.project.calculationFit(816).a,Sounding::kSimulatedColumn816Slope);
        };
        if (state_.selected.valid && (!simulated(state_.selected) || current(state_.selected))) return;
        const auto paths=outsideStateLock([this]{return store_.files();});
        bool hasValidRealFile=false;
        for (const auto& path : paths) {
            QString readError;
            const auto file=outsideStateLock([&]{return store_.read(path,false,&readError);});
            if (!file.valid || !measurementFileError(file).isEmpty()) continue;
            if (simulated(file)) {
                if (!current(file)) continue;
                QString error;
                if (!atomicJson(QDir(store_.directory()).filePath("selection.json"),
                                {{"filename",file.filename},{"sha256",file.sha256}},&error)) {
                    message(error,true);return;
                }
                setSelectedFile(file);
                message(QStringLiteral("已选择 FPGA 模拟定标文件：%1").arg(QFileInfo(file.filename).fileName()));
                return;
            }
            hasValidRealFile=true;
        }
        if (hasValidRealFile && !state_.selected.valid) return;
        auto project=simulationProject();
        QString error;CalibrationFile file;
        if (!outsideStateLock([&]{return store_.generate(project,QStringLiteral("FPGA模拟双波长定标"),file,&error);})){message(error,true);return;}
        if (!atomicJson(QDir(store_.directory()).filePath("selection.json"),
                        {{"filename",file.filename},{"sha256",file.sha256}},&error)) {
            message(error,true);return;
        }
        setSelectedFile(file);
        listFiles();
        message(QStringLiteral("已创建并选择 FPGA 模拟定标文件：%1").arg(QFileInfo(file.filename).fileName()));
    });
}
void CalibrationService::setEnvironment(const Environment& e,const QString& a)
{ submit([this,e,a]{environment_=e;alignment_=a;
    if(evidenceStage_>=0)evidenceEvent({{"event","environment"},{"reading",e.toJson()},{"alignment",a}});
}); }
void CalibrationService::setExternalSessionOpen(bool open)
{
    submit([this,open]{externalSessionOpen_=open;applyNextSelectionWhenIdle();if(open && (state_.acquiring || evidenceStage_>=0))pause(QStringLiteral("远程 Session 已开始或暂停，定标采集已停止计时"));});
}
void CalibrationService::noteSensor(const QString& source,const QJsonObject& reading)
{
    std::lock_guard lock(mutex_);// Keep full telemetry once in the sidecar and only the usual compact environment in each peak.
    if(!source.contains("fpga_")) {
        auto compact=reading;
        for(const auto* key:{"raw_base64","values","validity"})compact.remove(QLatin1String(key));
        sensorReadings_[source]=compact;
    }
    if(evidenceStage_>=0 && source.startsWith("remote_")==remoteEvidence_)
        evidenceEvent({{"event","sensor"},{"source",source},{"reading",reading}});
}
bool CalibrationService::editable()
{
    if(evidenceStage_>=0 || state_.acquiring || state_.locked || externalSessionOpen_) {message(QStringLiteral("采集或 Session 锁定期间不能修改任务"),true);return false;}return true;
}
void CalibrationService::createProject(const QString& name,const QString& unit,int wavelengthNm,double cellPathM)
{
    submit([this,name,unit,wavelengthNm,cellPathM]{if(!editable())return;if(dirty_ && !persist())return;
        if(wavelengthNm!=816 && wavelengthNm!=1368){message(QStringLiteral("请选择定标波长"),true);return;}
        auto p=CalibrationProject::create(name,unit,wavelengthNm==1368 ? 0.10 : cellPathM);p.wavelengthNm=wavelengthNm;const auto error=p.validate();if(!error.isEmpty()){message(error,true);return;}
        activeDraftName_.clear();
        state_.project=p;state_.activeStage=-1;recordedIds_.clear();dirty_=true;if(persist())message(QStringLiteral("新任务已创建并保存草稿"));listFiles();});
}
void CalibrationService::addStage(double c,quint64 ms,const QString& note)
{
    submit([this,c,ms,note]{if(!editable())return;
        if(state_.project.id.isEmpty() || !std::isfinite(c) || c<0 || !ms){message(QStringLiteral("请先创建任务并填写非负浓度及采集时长"),true);return;}
        auto s=ConcentrationStage::create(c,ms);s.note=note;state_.project.stages.append(s);state_.project.invalidateFits();dirty_=true;persist();});
}
void CalibrationService::editStage(const QString& stageId,double c,quint64 ms,const QString& note)
{
    submit([this,stageId,c,ms,note]{
        const int i = state_.project.stageIndex(stageId);
        if (!editable() || i < 0) return;
        auto& s=state_.project.stages[i];if(s.status!="pending"){message(QStringLiteral("已开始的阶段不能修改浓度/时长，请新建阶段或废弃后重采"),true);return;}
        if(!std::isfinite(c) || c<0 || !ms){message(QStringLiteral("浓度或时长无效"),true);return;}
        s.concentration=c;s.configuredMs=ms;s.note=note;state_.project.invalidateFits();dirty_=true;persist();});
}
void CalibrationService::moveStage(const QString& stageId,int delta)
{
    submit([this,stageId,delta]{if(!editable())return;
        const int i = state_.project.stageIndex(stageId);
        const int j = i + delta;
        if(i<0 || j<0 || i>=state_.project.stages.size() || j>=state_.project.stages.size())return;
        state_.project.stages.swapItemsAt(i,j);state_.activeStage=-1;state_.project.invalidateFits();dirty_=true;persist();});
}
void CalibrationService::removeStage(const QString& stageId)
{
    submit([this,stageId]{
        const int i = state_.project.stageIndex(stageId);
        if (!editable() || i < 0) return;
        if(state_.project.stages[i].status=="pending")state_.project.stages.removeAt(i);
        else {state_.project.stages[i].status="abandoned";message(QStringLiteral("阶段已废弃，原始记录保留；请添加新阶段重采"));}
        state_.activeStage=-1;state_.project.invalidateFits();dirty_=true;persist();});
}
QString CalibrationService::preflight() const
{
    if(state_.locked || externalSessionOpen_)return QStringLiteral("普通 Session 正在录制或暂停");
    if(state_.acquiring)return QStringLiteral("已有定标采集运行");
    if(!state_.connected)return QStringLiteral("设备未连接");
    const int w=state_.project.wavelengthNm;
    if(state_.project.replayEnd)return QStringLiteral("窗口重算任务仅用于离线分析");
    if(!w)return QStringLiteral("采集前请创建单波长定标任务");
    if(!latestValid_.contains(w) || clock_()-latestValid_[w]>StreamGapMs)
        return QStringLiteral("%1 nm 未产生近期完整有效周期，请启动对应的 DLIA 通道并检查 FPGA 数据链路").arg(w);
    return state_.project.validate();
}
void CalibrationService::startStage(int index, const QString& confirmedStageId)
{
    submit([this,index,confirmedStageId]{
        const int i = confirmedStageId.isEmpty() ? index : state_.project.stageIndex(confirmedStageId);
        auto error=preflight();if(!error.isEmpty()){message(error,true);return;}
        if(i<0 || i>=state_.project.stages.size())return;
        auto& s=state_.project.stages[i];if(s.status=="complete" || s.status=="abandoned"){message(QStringLiteral("阶段已完成/废弃；如需重采请新建阶段"),true);return;}
        if(evidenceStage_>=0){message(QStringLiteral("正在结束上一段原始记录，请稍后再开始"),true);return;}
        if(!beginEvidence(i))return;
        if(!evidenceEvent({{"event","stable_start"}})){pause(QStringLiteral("无法写入定标事件"));return;}
        if(state_.activeStage==i && s.status=="paused")s.wallMs+=clock_()-wallCursor_;
        else if(!s.startedUtc.isEmpty())s.wallMs=std::max(s.wallMs,quint64(std::max<qint64>(0,QDateTime::fromString(s.startedUtc,Qt::ISODateWithMs).msecsTo(QDateTime::currentDateTimeUtc()))));
        state_.activeStage=i;
        if(s.startedUtc.isEmpty())s.startedUtc=calibrationUtcNow();
        waitingForValidCycle_=false;
        s.status="acquiring";state_.acquiring=true;state_.project.invalidateFits();
        cursor_=wallCursor_=clock_();latestValid_[state_.project.wavelengthNm]=cursor_;dirty_=true;
        if(!persist())return;
        message(QStringLiteral("正在采集 %1，有效时间按该通道累计").arg(WaterCalibrationUnits::opticalChannel(state_.project.wavelengthNm == 816 ? 1 : 0)));
    });
}
void CalibrationService::pause(const QString& why,bool stopped,bool automatic)
{
    if(automatic && state_.acquiring){++autoPauseCount_;lastAutoPauseReason_=why;}
    if(state_.activeStage>=0 && state_.activeStage<state_.project.stages.size() &&
       (state_.acquiring || state_.project.stages[state_.activeStage].status=="paused")) {
        auto& s=state_.project.stages[state_.activeStage];const auto now=clock_();s.wallMs+=now-wallCursor_;wallCursor_=now;
        s.status=stopped?"incomplete":"paused";dirty_=true;
    }
    if(evidenceStage_>=0 && !closeAfter_) {
        // Preserve selected cycles already admitted when a quality/queue fault pauses the timer.
        const auto last=std::find_if(peaks_.crbegin(),peaks_.crend(),[&](const auto& peak){return peak.run==runId_;});
        if(last!=peaks_.crend() && !journalFailed_) {
            closeAfter_=last->serial;closingEvent_=stopped?"stop":"pause";closingReason_=why;
        } else endEvidence(stopped?"stop":"pause",why);
    }
    state_.acquiring=false;cursor_=0;message(why,automatic);
}
void CalibrationService::pauseStage(bool stopped)
{submit([this,stopped]{pause(stopped?QStringLiteral("已停止，未完成阶段和原始数据已保留"):QStringLiteral("阶段已暂停"),stopped,false);persist();});}
void CalibrationService::process(const PendingPeak& p)
{
    ++processedCount_;
    const auto latency = monotonicNs() - p.offeredNs;
    maximumLatencyNs_ = std::max(maximumLatencyNs_, latency);totalLatencyNs_ += latency;
    const auto& r=p.record;const int w=r.feature.channel==0x31?816:1368;
    if(!r.feature.sourceError().isEmpty() || !state_.connected)return;
    ++laneProcessedCount_[w];laneMaximumLatencyNs_[w]=std::max(laneMaximumLatencyNs_[w],latency);
    if(recordedIds_.contains(r.feature.id)){++duplicateCount_;return;}
    const bool valid=r.feature.invalidReason().isEmpty();
    if(valid)++validCount_;else ++invalidCount_;
    state_.recentPeaks[w]=r.feature.peak;
    const bool previousCycleValid=latestValid_.contains(w);
    if(valid)latestValid_[w]=p.time;else latestValid_.remove(w);
    const auto& file = state_.fileFor(w);
    if(file.valid && file.project.fits.contains(w)) {
        Sample sample;sample.feature=r.feature;sample.environment=r.environment;
        sample.origin=file.project.origin=="software_test"?"software_test":"unverified";
        if (r.remotePreview) {
            ConcentrationResult remote;
            remote.input = sample;
            remote.wavelengthNm = w;
            remote.origin = sample.origin;
            remote.unit = WaterCalibrationUnits::integratedColumn;
            const bool matches = r.waterFileSha == file.sha256;
            remote.valid = matches && std::isfinite(r.waterIntegral);
            remote.value = remote.initial = remote.valid ? r.waterIntegral : qQNaN();
            remote.status = matches ? r.waterStatus : QStringLiteral("等待机载端应用本通道定标");
            state_.live[w] = remote;
        } else {
            auto fit=file.project.calculationFit(w);
            const double scale = measurementPathScale(file.project,w);
            fit.a *= scale;
            fit.b *= scale;
            fit.dataset.unit = WaterCalibrationUnits::integratedColumn;
            state_.live[w]=calculate(sample,w,&fit, file.project.origin == "manual_formula" ? PredictionPolicy::ManualFormula : PredictionPolicy::Extrapolate);
        }
        liveReceivedMs_[w] = p.time;
        const auto& result=state_.live[w];
        emit waterSample(w,state_.selectionKey(),r.feature.id,r.feature.hostTimeUs,result.valid ? result.value : qQNaN(),
                         result.valid ? QString() : result.status);
    }
    QJsonObject reference;
    if(evidenceStage_>=0 && p.run==runId_ && w==state_.project.wavelengthNm) {
        QString error;
        if(remoteEvidence_) {
            if(r.rawWave["run"]==runId_){
                if(!remoteReady_ && state_.acquiring)cursor_=p.time;
                reference=r.rawWave;remoteReady_=true;
            }
            else if(!remoteReady_)return; // In-flight cycles before SkyCore opened this run.
            else error=QStringLiteral("天空端原始波形写入中断");
        } else if(r.incomingWave)reference=outsideStateLock([&]{return waves_.append(r.feature.hostTimeUs,*r.incomingWave,error);});
        else error=QStringLiteral("当前周期缺少原始波形");
        if(reference.isEmpty() || !evidenceEvent({{"event","cycle"},{"phase","collecting"},
            {"feature",r.feature.toJson()},{"raw_wave",reference}})) {
            pause(error.isEmpty()?QStringLiteral("定标原始索引写入失败"):error);return;
        }
    }
    const bool sameStage=!p.stageId.isEmpty() && state_.activeStage>=0 &&
        state_.activeStage<state_.project.stages.size() &&
        p.stageId==state_.project.stages[state_.activeStage].id;
    const bool admittedBeforePause=sameStage &&
        (state_.project.stages[state_.activeStage].status=="paused" || state_.project.stages[state_.activeStage].status=="incomplete");
    if(!sameStage || (!state_.acquiring && !admittedBeforePause)){if(!p.stageId.isEmpty())++abandonedCount_;return;}
    auto& s=state_.project.stages[state_.activeStage];auto stored=r;stored.taskId=state_.project.id;stored.stageId=s.id;
    if(reference.isEmpty()){++abandonedCount_;return;}
    stored.incomingWave.reset();stored.rawWave=reference;
    auto readings=stored.sensorReadings();
    for(auto i=sensorReadings_.begin();i!=sensorReadings_.end();++i) {
        const bool remote=r.remotePreview;
        if(i.key().startsWith("remote_")!=remote)continue;
        auto reading=i.value().toObject();const auto receipt=reading.value(remote && reading.contains("host_timestamp_us") ? "host_timestamp_us" : "host_received_utc_us").toString().toULongLong();
        const auto delta=receipt>r.feature.hostTimeUs?receipt-r.feature.hostTimeUs:r.feature.hostTimeUs-receipt;
        if(receipt && delta<=EnvironmentWindowUs) {reading["peak_delta_us"]=QString::number(delta);readings[i.key()]=reading;stored.alignment="host_receipt_uncertain";}
    }
    stored.setSensorReadings(readings);
    // Host reception summaries do not assert sensor sample-time alignment.
    if(stored.alignment=="unavailable" && environment_.snapshotTimeUs) {
        const auto delta=r.feature.hostTimeUs>environment_.snapshotTimeUs?r.feature.hostTimeUs-environment_.snapshotTimeUs:environment_.snapshotTimeUs-r.feature.hostTimeUs;
        if(delta<=EnvironmentWindowUs){stored.environment=environment_;stored.environment.deltaUs=delta;stored.alignment=alignment_;}
    }
    s.samples[w].append(stored);recordedIds_.insert(r.feature.id);++recordedCount_;dirty_=true;
    if(!state_.acquiring)return; // Preserve admitted raw peaks without crediting a paused interval.
    // A bad cycle breaks the credited interval but leaves the last good time for the watchdog.
    if(!valid)return;
    if(waitingForValidCycle_) {
        waitingForValidCycle_=false;
        message(QStringLiteral("已收到完整有效周期，继续累计本阶段有效时间"));
    } else if(previousCycleValid && p.time>cursor_ && p.time-cursor_<=StreamGapMs)
        s.effectiveMs+=std::min(p.time-cursor_,s.configuredMs-s.effectiveMs);
    cursor_=p.time;
    if(s.effectiveMs==s.configuredMs) {
        s.wallMs+=p.time-wallCursor_;s.status="complete";s.completedUtc=calibrationUtcNow();state_.acquiring=false;wallCursor_=p.time;
        endEvidence("complete");
        if(journalFailed_){persist(true);message(QStringLiteral("波形已记录，阶段结束事件写入失败，请检查原始记录目录"),true);return;}
        if(persist(true))message(QStringLiteral("当前浓度阶段已完成；更换标气并确认稳定后再开始下一阶段"));
    }
}
void CalibrationService::tick()
{
    const auto now=clock_();
    if(evidenceStage_>=0 && journalFailed_)pause(QStringLiteral("原始记录索引写入失败"));
    if(evidenceStage_>=0 && remoteEvidence_) {
        if(!remoteReady_ && now-leaseSent_>5000)pause(QStringLiteral("未收到天空端原始波形索引，请检查天空端版本及磁盘"));
        else if(remoteReady_ && now-leaseSent_>=5000)waveControl(true);
    }
    for (int wavelength : {1368, 816}) {
        if (state_.live.contains(wavelength) && liveAgeMs(wavelength, now) < 0) {
            state_.live.remove(wavelength);
            liveReceivedMs_.remove(wavelength);
        }
    }
    if(!state_.acquiring && state_.activeStage>=0 && state_.project.stages[state_.activeStage].status=="paused") {
        state_.project.stages[state_.activeStage].wallMs+=now-wallCursor_;wallCursor_=now;
    }
    if(state_.acquiring) {
        auto& s=state_.project.stages[state_.activeStage];
        // A checkpoint can leave several seconds of received peaks waiting in the FIFO.
        // Advance stage time only as far as the next receipt until the worker catches up.
        const auto through = peaks_.empty() ? now : peaks_.front().time;
        if (through > wallCursor_) {
            s.wallMs += through - wallCursor_;
            wallCursor_ = through;
            dirty_ = true;
        }
        const bool streamTimedOut = through > cursor_ && through - cursor_ > StreamGapMs;
        if ((!remoteEvidence_ || remoteReady_) && streamTimedOut && !waitingForValidCycle_) {
            waitingForValidCycle_=true;
            message(QStringLiteral("所选通道超过 2 秒未收到有效周期，等待恢复后自动继续计时"));
        }
    }
    if(dirty_ && now-lastSaveAttempt_>=1000) {persist(true);emit changed();}
    if(now-lastNotify_>=500){lastNotify_=now;emit changed();}
}
bool CalibrationService::persist(bool acquisitionProgress)
{
    if(state_.project.id.isEmpty())return true;
    const auto snapshot=state_.project;QString error;bool saved=false;
    const auto saveStarted = monotonicNs();
    lastSaveAttempt_=clock_();
    dirty_=false; // Preserve a settings update received during the unlocked write.
    {mutex_.unlock();const auto restore=qScopeGuard([this]{mutex_.lock();});saved=acquisitionProgress
        ? store_.saveAcquisitionProgress(snapshot,&error) : store_.saveDraft(snapshot,&error);}
    maximumSaveNs_ = std::max(maximumSaveNs_, monotonicNs() - saveStarted);
    if(!saved) {dirty_=true;++saveFailureCount_;pause(error);return false;}
    activeDraftName_ = QFileInfo(store_.draftPath(snapshot.id)).fileName();
    ++saveCount_;lastSave_=clock_();return true;
}
void CalibrationService::exclude(const QString& stage,int w,const QSet<QString>& ids,bool excluded,const QString& reason)
{submit([this,stage,w,ids,excluded,reason]{if(!editable())return;QString e;if(!state_.project.exclude(stage,w,ids,excluded,reason,&e)){message(e,true);return;}dirty_=true;if(persist())message(QStringLiteral("审核记录已保存，统计已更新；请重新拟合"));});}
void CalibrationService::confirmReview()
{
    submit([this] {
        if (!editable()) return;
        if (!state_.project.allStagesCollected()) {
            message(QStringLiteral("请先完成各浓度阶段的采集"), true);
            return;
        }
        if (state_.project.reviewComplete) return;
        state_.project.reviewComplete = true;
        dirty_ = true;
        if (persist()) {
            message(QStringLiteral("已确认当前数据审核完成"));
        } else {
            state_.project.reviewComplete = false;
        }
    });
}
void CalibrationService::fitProject(const QSet<QString>& stages)
{
    submit([this, stages] {
        if (!editable()) return;
        auto project = state_.project;
        const auto errors = outsideStateLock([&] {
            return project.fit(stages, [this](int done, int total) { emit fitProgress(done, total); });
        });
        if (!errors.isEmpty()) { message(errors.values().join('\n'), true); return; }
        state_.project = project;
        dirty_ = true;
        if (persist()) message(QStringLiteral("所选阶段拟合完成"));
    });
}
void CalibrationService::submitDraft(const QString& request, std::function<void()> job)
{
    const bool accepted = submit([this, request, job = std::move(job)] {
        if (editable() && (!dirty_ || persist())) job();
        if (!request.isEmpty()) emit draftFinished(request, state_.message, state_.error);
    });
    if (!accepted && !request.isEmpty()) emit draftFinished(request, QStringLiteral("定标服务暂时无法接受操作，请稍后重试"), true);
}
void CalibrationService::combineDrafts(const QStringList& filenames, const QString& request)
{
    submitDraft(request, [this, filenames, request] {
        auto paths = filenames;
        paths.removeDuplicates();
        if (paths.size() < 2) { message(QStringLiteral("请选择至少两份草稿"), true); return; }
        CalibrationProject combined;
        QSet<QString> stageIds, recordIds;
        const QString error = outsideStateLock([&]() -> QString {
            int index = 0;
            for (const auto& path : paths) {
                QString detail;
                const auto name = QFileInfo(path).fileName();
                emit draftProgress(request, QStringLiteral("正在读取第 %1 / %2 份草稿 · %3").arg(++index).arg(paths.size()).arg(name));
                const auto file = store_.read(path, true, &detail);
                if (!file.valid) return name + " · " + detail;
                const auto& source = file.project;
                if (combined.id.isEmpty()) {
                    combined = CalibrationProject::create(QStringLiteral("跨草稿联合拟合"), source.unit, source.cellPathM);
                    combined.wavelengthNm = source.wavelengthNm;
                    combined.legacyColumnOnly = source.legacyColumnOnly;
                    combined.replayFirst = source.replayFirst;
                    combined.replayEnd = source.replayEnd;
                } else if (source.wavelengthNm != combined.wavelengthNm || source.unit != combined.unit ||
                           source.legacyColumnOnly != combined.legacyColumnOnly ||
                           (source.unit == WaterCalibrationUnits::integratedColumn && source.cellPathM != combined.cellPathM) ||
                           source.replayFirst != combined.replayFirst || source.replayEnd != combined.replayEnd) {
                    return QStringLiteral("%1 的波长、浓度单位、积分光程或取峰窗口与首份草稿不同").arg(name);
                }
                const auto before = combined.stages.size();
                for (auto stage : source.stages) {
                    if (stage.status != "complete") continue;
                    if (stageIds.contains(stage.id)) return QStringLiteral("%1 与已选草稿包含同一采集阶段，请选择独立来源").arg(name);
                    stageIds.insert(stage.id);
                    for (const auto& lane : std::as_const(stage.samples))
                        for (const auto& row : lane) recordIds.insert(row.feature.id);
                    if (stage.sourceDraft.isEmpty()) stage.sourceDraft = name;
                    combined.stages.append(std::move(stage));
                }
                if (combined.stages.size() == before) return QStringLiteral("%1 没有已完成的采集阶段").arg(name);
                combined.revision = std::max(combined.revision, source.revision);
            }
            QString saveError;
            emit draftProgress(request, QStringLiteral("正在保存联合草稿，共 %1 个阶段").arg(combined.stages.size()));
            if (!store_.saveDraft(combined, &saveError)) return saveError;
            return {};
        });
        if (!error.isEmpty()) { message(error, true); return; }
        state_.project = std::move(combined);
        activeDraftName_ = QFileInfo(store_.draftPath(state_.project.id)).fileName();
        state_.activeStage = -1;
        recordedIds_ = std::move(recordIds);
        dirty_ = false;
        listFiles();
        message(QStringLiteral("联合草稿已保存，请勾选参与拟合的阶段"));
    });
}
void CalibrationService::updateMeasurementFiles(const QStringList& paths)
{
    QMap<QString, QPair<qint64, qint64>> stamps;
    QMap<QString, int> waves;
    QStringList changed;
    for (const auto& path : paths) {
        const QFileInfo info(path);
        const auto stamp = qMakePair(info.size(), info.lastModified().toMSecsSinceEpoch());
        stamps.insert(path, stamp);
        if (measurementFileStamps_.value(path) != stamp) changed.append(path);
        else if (state_.measurementWavelengths.contains(path))
            waves.insert(path, state_.measurementWavelengths.value(path));
    }
    for (const auto& file : outsideStateLock([&] { return recordingFiles(changed); }))
        waves.insert(file.filename, file.wavelengthNm);
    measurementFileStamps_ = std::move(stamps);
    state_.measurementWavelengths = std::move(waves);
    state_.files = paths;
}

void CalibrationService::listFiles()
{
    const auto paths = outsideStateLock([this] { return qMakePair(store_.files(), store_.drafts()); });
    const auto dates = outsideStateLock([&] {
        QMap<QString, QString> result;
        for (const auto& path : paths.second) result.insert(path, CalibrationFileStore::draftCreatedUtc(path));
        return result;
    });
    updateMeasurementFiles(paths.first);
    state_.drafts = paths.second;
    state_.draftCreatedUtc = dates;
}
void CalibrationService::refreshFiles() {submit([this]{listFiles();});}
QString CalibrationService::storageLockReason(const QString& category, const QString& name) const
{
    std::lock_guard lock(mutex_);
    if (category == "calibration_evidence" && !runId_.isEmpty() && name.contains(runId_, Qt::CaseInsensitive))
        return QStringLiteral("定标采集中，禁止删除");
    if (category == "calibration_drafts" && !activeDraftName_.isEmpty() &&
        (name.compare(activeDraftName_, Qt::CaseInsensitive) == 0 ||
         name.compare(activeDraftName_ + ".parts", Qt::CaseInsensitive) == 0))
        return QStringLiteral("当前定标任务正在使用此草稿，禁止删除");
    return {};
}
QString CalibrationService::checkSelectedFile(const QString& path, const CalibrationFile& actual, QString error)
{
    for (const auto *active : {&state_.selected, &state_.companion}) {
        if (!active->valid || QFileInfo(active->filename) != QFileInfo(path)) continue;
        if (!actual.valid && error.isEmpty()) error = QStringLiteral("无法验证定标文件");
        if (actual.valid && actual.sha256 != active->sha256)
            error = QStringLiteral("所选定标文件已变化，请重新选择并核对");
        const auto key = qMakePair(active->filename, active->sha256);
        if (error.isEmpty()) state_.selectionFileErrors.remove(key);
        else state_.selectionFileErrors.insert(key, error);
        break;
    }
    return error;
}
bool CalibrationService::inspectFile(const QString& filename, const QString& request, bool announce)
{
    return submit([this, filename, request, announce] {
        QString error;
        const auto file = outsideStateLock([&] { return store_.read(filename, false, &error); });
        if (!file.valid && error.isEmpty()) error = QStringLiteral("无法验证定标文件");
        checkSelectedFile(filename, file, error);
        emit inspectionFinished(request, file.summary, file.valid ? file.sha256 : QString{}, error);
        if (announce)
            message(file.valid ? QStringLiteral("文件完整性及波长参数已校验：%1").arg(filename) : error, !file.valid);
    });
}
bool CalibrationService::generateManualFile(const QString& name, int wavelength, const QString& formula, const QString& request)
{
    return submit([this, name, wavelength, formula, request] {
        QString error;
        const auto project = CalibrationProject::fromManualFormula(name, wavelength, formula, &error);
        CalibrationFile file;
        if (!error.isEmpty() || !outsideStateLock([&] { return store_.generate(project, name, file, &error); })) {
            emit manualFileFinished(request, {});
            message(error, true);
            return;
        }
        updateMeasurementFiles(outsideStateLock([this] { return store_.files(); }));
        emit manualFileFinished(request, file.filename);
        message(QStringLiteral("手动定标文件已生成：%1").arg(file.filename));
    });
}
bool CalibrationService::generateFile(const QString& name, std::optional<FitSelection> selection, const QString& request)
{
    return submit([this, name, selection = std::move(selection), request] {
        QString writtenPath;
        const auto notify = qScopeGuard([&] {
            if (!request.isEmpty()) emit fittedFileFinished(request, writtenPath);
        });
        if (!editable() || (dirty_ && !persist())) return;
        auto project = state_.project;
        if (selection && (selection->taskId != project.id || selection->revision != project.revision)) {
            message(QStringLiteral("拟合任务或修订已变化，请重新预览"), true);
            return;
        }
        const auto& chosen = selection ? selection->fits : project.fits;
        if (!project.hasCurrentFitGroup(chosen)) {
            message(QStringLiteral("所选浓度阶段的拟合已失效或两路组合不一致，请重新拟合"), true);
            return;
        }
        if (selection) project.fits = chosen;
        QString error;
        CalibrationFile file;
        if (!outsideStateLock([&] { return store_.generate(project, name, file, &error); })) {
            message(error, true);
            return;
        }
        writtenPath = file.filename;
        listFiles();
        const auto generated = QStringLiteral("定标文件已生成：%1").arg(file.filename);
        if (selection || !state_.project.fileGenerated) {
            state_.project.fits = project.fits;
            state_.project.fileGenerated = true;
            dirty_ = true;
            if (!persist()) {
                message(generated + QStringLiteral("\n生成进度未保存到草稿：") + state_.message, true);
                return;
            }
        }
        message(generated);
    });
}
void CalibrationService::openProject(const QString& filename, bool draft, const QString& request)
{
    submitDraft(request, [this, filename, draft, request] {
        QString e;
        const auto name = QFileInfo(filename).fileName();
        emit draftProgress(request, QStringLiteral("正在读取 %1").arg(name));
        const auto phase = [&](const char* step) {
            if (qstrcmp(step, "file_read") == 0) emit draftProgress(request, QStringLiteral("正在校验并解析 %1").arg(name));
            if (qstrcmp(step, "validated") == 0) emit draftProgress(request, QStringLiteral("正在恢复已保存的采集进度"));
        };
        auto f = outsideStateLock([&]{ return store_.read(filename, draft, &e, phase); });
        if (!draft) checkSelectedFile(filename, f, e);
        if(!f.valid){message(e,true);return;}auto p=f.project;
        if (p.origin == "manual_formula") { message(QStringLiteral("请使用“导入手动公式”创建新的手动定标文件"), true); return; }
        if(!draft){p.parentFileId=f.id;p.id=calibrationUuid();p.createdUtc=calibrationUtcNow();
            if(p.origin!="legacy_import")p.invalidateFits();}
        activeDraftName_ = draft ? QFileInfo(store_.draftPath(p.id)).fileName() : QString();
        state_.project=p;state_.activeStage=-1;recordedIds_.clear();
        for(int i=0;i<p.stages.size();++i){auto& s=state_.project.stages[i];
            for(const auto& rows:s.samples)for(const auto& r:rows)recordedIds_.insert(r.feature.id);
            if(s.status=="acquiring")s.status="paused";
            if(s.status=="paused" || s.status=="incomplete")s.wallMs=std::max(s.wallMs,quint64(std::max<qint64>(0,QDateTime::fromString(s.startedUtc,Qt::ISODateWithMs).msecsTo(QDateTime::currentDateTimeUtc()))));
        }
        emit draftProgress(request, QStringLiteral("正在保存恢复后的任务状态"));
        dirty_=true;if(persist())message(QStringLiteral("已加载 %1，共 %2 个阶段。继续采集前请核对标气稳定状态").arg(name).arg(p.stages.size()));
    });
}
void CalibrationService::selectFile(const QString& filename,
                                    std::function<void(const QString&)> completion, const QString& expectedSha256)
{
    const bool accepted = submit([this, filename, completion, expectedSha256] {
        const QString error = selectFileImpl(filename, expectedSha256, 0);
        if (!error.isEmpty()) message(error, true);
        if (completion) completion(error);
    });
    if (!accepted && completion)
        completion(QStringLiteral("定标服务当前不可用或操作队列繁忙，请稍后重试"));
}

QList<RecordingCalibrationFile> CalibrationService::recordingFiles(const QStringList& paths)
{
    CalibrationFileStore store;
    QList<RecordingCalibrationFile> options;
    for (const auto& path : paths) {
        QString error;
        const auto file = store.read(path, false, &error);
        if (file.valid && measurementFileError(file).isEmpty())
            options.append({file.filename, file.sha256, file.project.wavelengthNm});
    }
    return options;
}

void CalibrationService::selectRecordingFiles(const QMap<int, RecordingCalibrationFile>& choices,
                                              std::function<void(const QString&)> completion)
{
    if (!submit([this, choices, completion] { completion(applyRecordingFiles(choices)); }))
        completion(QStringLiteral("定标服务当前不可用或操作队列繁忙，请稍后重试"));
}

void CalibrationService::selectWaveFile(int wavelength, const QString& path, std::function<void(const QString&)> completion)
{
    if (!submit([this, wavelength, path, completion] {
        QString error;
        if (state_.locked || externalSessionOpen_ || state_.acquiring || evidenceStage_ >= 0)
            error = QStringLiteral("采集或录制期间不能更改当前测量定标");
        else if (wavelength != 1368 && wavelength != 816)
            error = QStringLiteral("未知定标光路");
        else if (!path.isEmpty())
            error = selectFileImpl(path, {}, wavelength);
        else {
            const int opposite = wavelength == 1368 ? 816 : 1368;
            const auto& other = state_.fileFor(opposite);
            error = saveSelection(other.project.wavelengthNm == opposite ? CalibrationFile(other) : CalibrationFile{}, {});
        }
        if (!error.isEmpty()) message(error, true);
        completion(error);
    })) completion(QStringLiteral("定标服务当前不可用或操作队列繁忙"));
}

QString CalibrationService::applyRecordingFiles(const QMap<int, RecordingCalibrationFile>& choices)
{
    if (choices.isEmpty()) return QStringLiteral("请至少选择一路定标文件");
    if (evidenceStage_ >= 0 || state_.acquiring || state_.locked || externalSessionOpen_)
        return QStringLiteral("定标采集或活动 Session 期间禁止切换定标文件");
    if (!state_.connected) return QStringLiteral("请先连接 FPGA，再开始正式记录。");

    CalibrationFile primary, companion;
    for (auto it = choices.cbegin(); it != choices.cend(); ++it) {
        const auto& choice = it.value();
        if (QFileInfo(choice.filename).absolutePath() != QFileInfo(store_.directory()).absoluteFilePath())
            return QStringLiteral("请先将外部 .vcal 导入定标文件库");
        if (primary.valid && primary.filename == choice.filename && primary.sha256 == choice.sha256 &&
            primary.project.wavelengths().contains(it.key())) continue;
        QString error;
        auto file = outsideStateLock([&] { return store_.read(choice.filename, false, &error); });
        if (!file.valid) return error;
        if (file.sha256 != choice.sha256)
            return QStringLiteral("%1 nm 定标文件已变化，请重新打开确认框核对").arg(it.key());
        if (!file.project.wavelengths().contains(it.key()))
            return QStringLiteral("定标文件与 %1 nm 光路不匹配").arg(it.key());
        if (!file.project.wavelengthNm &&
            (choices.size() != 2 || choices.value(816).filename != choices.value(1368).filename))
            return QStringLiteral("双波长定标文件须同时用于两路");
        error = measurementFileError(file);
        if (!error.isEmpty()) return error;
        if (!primary.valid) primary = std::move(file);
        else companion = std::move(file);
    }
    const auto error = VaporView::Session::validateRuntimeCalibration(selectedRuntime(primary, companion));
    return error.isEmpty() ? saveSelection(primary, companion) : error;
}

void CalibrationService::setSelectedFile(const CalibrationFile& file)
{
    state_.selected = file;
    state_.companion = {};
    state_.live.clear();
    liveReceivedMs_.clear();
}

void CalibrationService::applyNextSelectionWhenIdle()
{
    if (state_.locked || externalSessionOpen_ || !nextPrimary_.valid) return;
    setSelectedFile(nextPrimary_);
    state_.companion = nextCompanion_;
    nextPrimary_ = {};
    nextCompanion_ = {};
    state_.nextSelectionName.clear();
}

QString CalibrationService::selectFileImpl(const QString& filename, const QString& expectedSha256, int wavelength)
{
    if (evidenceStage_>=0 || state_.acquiring)
        return QStringLiteral("定标采集或活动 Session 期间禁止切换定标文件");
    if (QFileInfo(filename).absolutePath() != QFileInfo(store_.directory()).absoluteFilePath())
        return QStringLiteral("请先将外部 .vcal 导入安装目录 calibrations，再选择用于测量");

    QString error;
    const auto file = outsideStateLock([&] { return store_.read(filename, false, &error); });
    checkSelectedFile(filename, file, error);
    if (!file.valid) return error.isEmpty() ? QStringLiteral("无法验证定标文件") : error;
    if (!expectedSha256.isEmpty() && file.sha256 != expectedSha256)
        return QStringLiteral("当前定标文件已变化，请刷新并核对文件后重新选用");
    if (wavelength && !file.project.wavelengths().contains(wavelength))
        return QStringLiteral("文件与所选光路不匹配，请刷新文件库");
    error = measurementFileError(file);
    if (!error.isEmpty()) return error;

    CalibrationFile other;
    if (file.project.wavelengthNm) {
        const int opposite = file.project.wavelengthNm == 816 ? 1368 : 816;
        const auto& candidate = nextPrimary_.valid
            ? (nextPrimary_.project.wavelengthNm == opposite ? nextPrimary_ : nextCompanion_)
            : state_.fileFor(opposite);
        if (candidate.valid && candidate.project.wavelengthNm == opposite &&
            QFileInfo(candidate.filename) != QFileInfo(file.filename)) other = candidate;
    }
    return saveSelection(file, other);
}

QString CalibrationService::saveSelection(const CalibrationFile& file, const CalibrationFile& other)
{
    QString error;
    QJsonObject selection{{"filename",file.filename},{"sha256",file.sha256}};
    if (other.valid) {
        selection["companion_filename"] = other.filename;
        selection["companion_sha256"] = other.sha256;
    }
    if (!atomicJson(QDir(store_.directory()).filePath("selection.json"), selection, &error)) return error;
    state_.selectionFileErrors.remove({file.filename, file.sha256});
    if (state_.locked || externalSessionOpen_) {
        nextPrimary_ = file;
        nextCompanion_ = other;
        state_.nextSelectionName = QFileInfo(file.filename).fileName();
        if (other.valid) state_.nextSelectionName += " + " + QFileInfo(other.filename).fileName();
        message(QStringLiteral("下次录制将使用 %1").arg(state_.nextSelectionName));
        return {};
    }
    setSelectedFile(file);
    state_.companion = other;
    message(file.valid ? QStringLiteral("已选择 %1；验证用线性模型，使用默认温压补偿").arg(state_.selectionNames())
                       : QStringLiteral("两路均未选用定标文件"));
    return {};
}
void CalibrationService::copyFile(const QString& filename,const QString& name)
{submit([this,filename,name]{QString e;CalibrationFile f;if(!outsideStateLock([&]{return store_.copy(filename,name,f,&e);}))message(e,true);else{listFiles();message(QStringLiteral("已另存为：%1").arg(f.filename));}});}
void CalibrationService::removeFile(const QString& filename,bool archive)
{submit([this,filename,archive]{QString e;const auto locked=(state_.locked || externalSessionOpen_)?(state_.companion.filename==filename?state_.companion.sha256:state_.selected.sha256):QString();
    if(!(archive?store_.archive(filename,locked,&e):store_.remove(filename,locked,&e)))message(e,true);
    else {
        if (nextPrimary_.valid && (nextPrimary_.filename == filename || nextCompanion_.filename == filename)) {
            const auto remaining = nextPrimary_.filename == filename ? nextCompanion_ : nextPrimary_;
            nextPrimary_ = remaining.valid ? remaining : state_.selected;
            nextCompanion_ = remaining.valid ? CalibrationFile{} : state_.companion;
            QJsonObject selection{{"filename", nextPrimary_.filename}, {"sha256", nextPrimary_.sha256}};
            state_.nextSelectionName = QFileInfo(nextPrimary_.filename).fileName();
            if (nextCompanion_.valid) {
                selection["companion_filename"] = nextCompanion_.filename;
                selection["companion_sha256"] = nextCompanion_.sha256;
                state_.nextSelectionName += " + " + QFileInfo(nextCompanion_.filename).fileName();
            }
            if (!atomicJson(QDir(store_.directory()).filePath("selection.json"),selection,&e)) { listFiles(); message(e,true); return; }
        } else if (state_.selected.filename==filename || state_.companion.filename==filename) {
            const CalibrationFile remaining = state_.selected.filename==filename ? state_.companion : state_.selected;
            setSelectedFile(remaining);
            if (!atomicJson(QDir(store_.directory()).filePath("selection.json"),
                    {{"filename",remaining.filename},{"sha256",remaining.sha256}},&e)) { listFiles(); message(e,true); return; }
        }
        listFiles(); message(archive?QStringLiteral("文件已归档"):QStringLiteral("文件已删除"));
    }
});}

void CalibrationService::importLegacy(const QString& filename,const QString& a,const QString& b)
{submit([this,filename,a,b]{if(!editable())return;Library library;QString e;if(!Store(filename).load(library,&e)){message(e,true);return;}
    const Fit *fa=nullptr,*fb=nullptr;for(const auto& f:library.fits){if(f.id==a)fa=&f;if(f.id==b)fb=&f;}
    if(!fa || !fb){message(QStringLiteral("请选择两路原始 Fit ID，不能用一路补齐另一路"),true);return;}
    auto p=CalibrationProject::importLegacy(*fa,*fb,&e);if(!e.isEmpty()){message(e,true);return;}
    activeDraftName_.clear();
    state_.project=p;state_.activeStage=-1;recordedIds_.clear();dirty_=true;if(persist())message(QStringLiteral("旧版参数已导入；缺失的采集阶段未伪造，原始 library.json 保留"));});}
QString CalibrationService::recoveryMarker() const
{
    return QDir(store_.draftsDirectory()).filePath("session_lock.json");
}
void CalibrationService::restoreSelection()
{
    const auto error = VaporView::Session::SessionRecovery::recover(recoveryMarker(), VaporView::Session::RecordingOrigin::Ground);
    if (!error.isEmpty()) message(error, true);
    QFile selection(QDir(store_.directory()).filePath("selection.json"));
    if(selection.open(QIODevice::ReadOnly)) {
        const auto j=QJsonDocument::fromJson(selection.readAll()).object();QString e;auto f=store_.read(j["filename"].toString(),false,&e);
        if(f.valid && measurementFileError(f).isEmpty() && f.sha256==j["sha256"].toString()) {
            state_.selected=f;
            if(j.contains("companion_filename")) {
                auto other=store_.read(j["companion_filename"].toString(),false,&e);
                if(other.valid && measurementFileError(other).isEmpty() && other.sha256==j["companion_sha256"].toString() && f.project.wavelengthNm &&
                   other.project.wavelengthNm==(f.project.wavelengthNm==816 ? 1368 : 816)) state_.companion=other;
                else { state_.selected={}; message(QStringLiteral("配对定标文件缺失或已变化，请重新选择两路文件"),true); }
            }
        }
    }
}
bool CalibrationService::prepare(QJsonObject& snapshot,QString *error)
{
    auto done=std::make_shared<std::promise<bool>>();auto future=done->get_future();QString localError;auto *message=error?error:&localError;
    synchronize();
    {std::unique_lock lock(mutex_);wake_.wait(lock,[this]{return stopping_ || commands_.size()<32;});
        if(stopping_){*message=QStringLiteral("定标服务正在退出");return false;}
        commands_.push_back({[this,&snapshot,message,done]{done->set_value(prepareImpl(snapshot,message));},admittedSerial_});wake_.notify_all();}
    return future.get();
}
bool CalibrationService::prepareImpl(QJsonObject& snapshot,QString *error)
{
    if (state_.locked) {
        *error = QStringLiteral("已有录制会话。请先停止当前录制（含暂停状态），再开始新录制。");
        return false;
    }
    if (externalSessionOpen_) {
        *error = QStringLiteral("机载录制会话尚未结束。请先停止机载记录（含暂停状态），再开始新录制。");
        return false;
    }
    if (state_.acquiring || evidenceStage_>=0) {
        *error = QStringLiteral("水汽定标正在采集。请先在水汽定标页点击“暂停”或“停止并保留未完成阶段”，再开始正式录制。");
        return false;
    }
    if (!state_.connected) {
        *error = QStringLiteral("用于水汽测量的 FPGA 未连接。请先连接 FPGA，等水汽定标页显示“设备在线”后再开始录制。");
        return false;
    }
    if (!state_.selected.valid) {
        *error = QStringLiteral("尚未选择有效的 .vcal 定标文件。请在水汽定标页的“定标文件管理”中选择文件后再开始录制。");
        return false;
    }
    const auto selectedFilename = state_.selected.filename;
    const auto f = outsideStateLock([&] { return store_.read(selectedFilename, false, error); });
    *error = checkSelectedFile(selectedFilename, f, f.valid ? QString{} : *error);
    if (!error->isEmpty()) return false;
    sessionSnapshot_={{"kind","vaporview_session_calibration"},{"schema_version",1},{"file_id",f.id},{"file_sha256",f.sha256},
        {"filename",QFileInfo(f.filename).fileName()},{"task_name",f.project.name},{"vcal_document",f.document()}};
    if (state_.companion.valid) {
        const auto other = store_.read(state_.companion.filename, false, error);
        *error = checkSelectedFile(state_.companion.filename, other, other.valid ? QString{} : *error);
        if (!error->isEmpty()) return false;
        sessionSnapshot_["companion_document"] = other.document();
        sessionSnapshot_["companion_filename"] = other.filename;
    }
    const auto runtime=selectedRuntime(f,state_.companion);
    *error=VaporView::Session::validateRuntimeCalibration(runtime);if(!error->isEmpty())return false;
    sessionSnapshot_["runtime"]=runtime;
    sessionDirectory_.clear();state_.locked=true;snapshot=sessionSnapshot_;
    if (!remoteTransport_) emit localRecordingRaw(true);
    emit changed();return true;
}
bool CalibrationService::bindSession(const QString& directory,QString *error)
{
    std::lock_guard lock(mutex_);
    const auto absolute=QFileInfo(directory).absoluteFilePath();
    if(!state_.locked || sessionSnapshot_.isEmpty() || directory.trimmed().isEmpty() ||
        (!sessionDirectory_.isEmpty() && QFileInfo(sessionDirectory_).absoluteFilePath()!=absolute)) {
        if(error)*error=QStringLiteral("定标锁未准备或已绑定另一 Session，不能共享或覆盖锁");return false;
    }
    if (sessionDirectory_ == absolute) return true;
    const auto reason = recovery_.begin(recoveryMarker(), VaporView::Session::RecordingOrigin::Ground, absolute);
    if (!reason.isEmpty()) {
        if (error) *error = reason;
        return false;
    }
    sessionDirectory_ = absolute;
    return true;
}
void CalibrationService::finish()
{
    std::lock_guard lock(mutex_);
    recovery_.finish();
    if (state_.locked && !remoteTransport_) emit localRecordingRaw(false);
    state_.locked=false;sessionDirectory_.clear();sessionSnapshot_={};
    applyNextSelectionWhenIdle();
    emit changed();
}
QJsonObject CalibrationService::concentration(quint64 host,quint64 sequence,const VaporView::Session::HarmonicLayout& l,const FpgaWave::NormalizedFeature& n)
{
    std::lock_guard lock(mutex_);if(!state_.locked || sessionSnapshot_.isEmpty())return {};
    return VaporView::Session::calculateRuntimeConcentration(sessionSnapshot_["runtime"].toObject(),sessionDirectory_,host,sequence,l,n);
}
}
