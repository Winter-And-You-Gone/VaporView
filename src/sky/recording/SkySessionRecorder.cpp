#include "SkySessionRecorder.h"
#include "ppk/PpkProcessor.h"
#include "geo/CoordinateTransform.h"
#include "shared/session/SessionManifest.h"
#include "shared/session/SessionPackageInitializer.h"
#include "shared/session/SessionPackageLayout.h"
#include "shared/session/SessionSensorCsv.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/CalibrationRuntime.h"
#include "FpgaHarmonics.h"
#include <QJsonDocument>
#include <QSaveFile>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <thread>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QTextStream>
#include "shared/session/RecordingStorage.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace VaporView
{
namespace
{
bool hasUsableEpsilonLlh(const EpsilonData& data)
{
    return std::isfinite(data.latitude_deg) &&
           std::isfinite(data.longitude_deg) &&
           std::isfinite(data.height_m) &&
           data.latitude_deg >= -90.0 &&
           data.latitude_deg <= 90.0 &&
           data.longitude_deg >= -180.0 &&
           data.longitude_deg <= 180.0 &&
           (std::abs(data.latitude_deg) > 1.0e-9 ||
            std::abs(data.longitude_deg) > 1.0e-9 ||
            std::abs(data.height_m) > 1.0e-9);
}

bool resolveEpsilonEcefFromLlh(EpsilonData& data)
{
    if (Geo::isPlausibleEcef(data.ecef_x_m, data.ecef_y_m, data.ecef_z_m))
    {
        return true;
    }
    if (!hasUsableEpsilonLlh(data))
    {
        return false;
    }

    Geo::EcefPoint derived;
    if (!Geo::deriveEcefFromLlh(data.latitude_deg, data.longitude_deg, data.height_m, derived))
    {
        return false;
    }
    data.ecef_x_m = derived.xM;
    data.ecef_y_m = derived.yM;
    data.ecef_z_m = derived.zM;
    return true;
}

quint64 nowUs()
{
    return static_cast<quint64>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000ULL;
}

QString timestampForSessionName()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
}

QString boolText(bool value)
{
    return value ? QStringLiteral("true") : QStringLiteral("false");
}

QString csvEscape(const QString& value)
{
    QString escaped = value;
    escaped.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    if (escaped.contains(',') || escaped.contains('"') || escaped.contains('\n') || escaped.contains('\r'))
    {
        escaped = QStringLiteral("\"%1\"").arg(escaped);
    }
    return escaped;
}

QByteArray encodeLittleEndianFloatPayload(const QVector<float>& samples)
{
    if (samples.size() > std::numeric_limits<int>::max() / static_cast<int>(sizeof(float)))
    {
        return QByteArray();
    }

    QByteArray payload;
    payload.resize(samples.size() * static_cast<int>(sizeof(float)));
    char *cursor = payload.data();
    for (float sample : samples)
    {
        quint32 bits = 0;
        std::memcpy(&bits, &sample, sizeof(bits));
        const quint32 littleEndianBits = qToLittleEndian(bits);
        std::memcpy(cursor, &littleEndianBits, sizeof(littleEndianBits));
        cursor += sizeof(littleEndianBits);
    }
    return payload;
}

struct TcpWavePeakSummary
{
    float value = std::numeric_limits<float>::quiet_NaN();
    int index = -1;
    quint32 point_count = 0;
};

TcpWavePeakSummary summarizeTcpWavePeakSamples(const QByteArray& payload, TcpFloatEncoding encoding)
{
    TcpWavePeakSummary summary;
    if (payload.isEmpty() || payload.size() % static_cast<int>(sizeof(float)) != 0)
    {
        return summary;
    }

    const int sampleCount = payload.size() / static_cast<int>(sizeof(float));
    summary.point_count = static_cast<quint32>(sampleCount);
    const TcpFloatEncoding effectiveEncoding = encoding == TcpFloatEncoding::Unknown
        ? autoDetectTcpFloatEncoding(payload)
        : encoding;

    bool hasPeak = false;
    float peakValue = std::numeric_limits<float>::lowest();
    int peakIndex = -1;
    const char *samples = payload.constData();
    for (int index = 0; index < sampleCount; ++index)
    {
        const float value = decodeTcpFloatSample(samples + index * static_cast<int>(sizeof(float)), effectiveEncoding);
        if (!std::isfinite(value))
        {
            continue;
        }
        if (!hasPeak || value > peakValue)
        {
            hasPeak = true;
            peakValue = value;
            peakIndex = index;
        }
    }

    if (hasPeak)
    {
        summary.value = peakValue;
        summary.index = peakIndex;
    }
    return summary;
}

QString peakValueCsvText(float value)
{
    return std::isfinite(value)
        ? QString::number(static_cast<double>(value), 'g', 9)
        : QString();
}

QString applicationSoftwareVersion()
{
    return QCoreApplication::applicationVersion().isEmpty()
        ? QStringLiteral("dev")
        : QCoreApplication::applicationVersion();
}

}  // namespace

// QFile creation, writes, flush and destruction all stay on this worker.
// Queue overflow fails the session explicitly; complete harmonic cycles are never silently dropped.
struct SkySessionRecorder::HarmonicWriter
{
    struct Record { quint64 timestamp; quint16 kind; QByteArray bytes; std::optional<FpgaWave::NormalizedFeature> feature; };
    static constexpr qsizetype kQueueBudget = 16 * 1024 * 1024;
    std::function<bool(const Record&)> write;
    std::atomic_bool failed{false};
    std::atomic<quint64> count{0};
    std::atomic<quint64> featureCount{0};
    std::atomic<quint32> points{0};
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Record> queue;
    qsizetype queuedBytes = 0;
    bool stopping = false, flushRequested = false, busy = false;
    std::thread worker;

    explicit HarmonicWriter(std::function<bool(const Record&)> w)
        : write(std::move(w)), worker([this] { run(); }) {}
    ~HarmonicWriter() { finish(); }
    bool finish() {
        if (!worker.joinable()) return !failed;
        { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
        changed.notify_all();
        worker.join();
        return !failed;
    }
    bool enqueue(quint64 timestamp, quint16 kind, const QByteArray& bytes, std::optional<FpgaWave::NormalizedFeature> feature = {}) {
        std::lock_guard<std::mutex> lock(mutex);
        if (failed || stopping) return false;
        const qsizetype size = bytes.size() + 64;
        if (size > kQueueBudget - queuedBytes) { failed = true; changed.notify_all(); return false; }
        queue.push_back({timestamp, kind, bytes, feature}); queuedBytes += size;
        changed.notify_all();
        return true;
    }
    bool drain() {
        if (!worker.joinable()) return !failed;
        std::unique_lock<std::mutex> lock(mutex);
        flushRequested = true;
        changed.notify_all();
        changed.wait(lock, [this] { return queue.empty() && !busy && !flushRequested; });
        return !failed;
    }
    void run() {
        for (;;) {
            Record record{};
            bool hasRecord = false, flush = false, finish = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return stopping || flushRequested || !queue.empty(); });
                busy = true;
                if (!queue.empty()) {
                    record = std::move(queue.front()); queue.pop_front();
                    queuedBytes -= record.bytes.size() + 64; hasRecord = true;
                } else { flush = flushRequested || stopping; finish = stopping; }
            }
            if (hasRecord && !failed) {
                if (!write(record)) failed = true;
                else if (record.kind == SessionRawDat::kRecordTypeHarmonicPair) {
                    Session::HarmonicLayout layout;
                    Session::parseHarmonicLayout(record.bytes, quint32(record.bytes.size()), layout);
                    points.store(layout.originalPoints);
                }
            }
            if (flush && !write({0, 0, {}})) failed = true;
            {
                std::lock_guard<std::mutex> lock(mutex);
                busy = false;
                if (flush) flushRequested = false;
            }
            changed.notify_all();
            if (finish) return;
        }
    }
};

SkySessionRecorder::SkySessionRecorder(std::shared_ptr<RecordingStorage> storage)
    : storage_(storage ? std::move(storage) : std::make_shared<RecordingStorage>())
{
}

SkySessionRecorder::~SkySessionRecorder()
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    storage_failure_callback_ = {};
    closeFiles();
}
bool SkySessionRecorder::setCalibrationSnapshot(const QJsonObject& snapshot,QString *error)
{
    std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
    if(isRecording() || isPaused()) {
        if(snapshot==calibration_snapshot_)return true;
        if(error)*error=QStringLiteral("Session 已锁定定标参数，暂停期间也不能切换");return false;
    }
    const auto e=Session::validateSessionRuntimeSnapshot(snapshot, true);
    if(!e.isEmpty()){if(error)*error=e;return false;}
    calibration_snapshot_=snapshot;return true;
}
bool SkySessionRecorder::hasCalibrationSnapshot() const
{std::lock_guard<std::recursive_mutex> lock(recording_mutex_);return !calibration_snapshot_.isEmpty();}
bool SkySessionRecorder::hasRecoveredCalibrationLock() const
{std::lock_guard<std::recursive_mutex> lock(recording_mutex_);return recovered_calibration_lock_;}
void SkySessionRecorder::restoreCalibrationLock(const QString& baseDirectory)
{
    std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
    calibration_lock_file_=QDir(baseDirectory).filePath(".calibration-session-lock.json");
    QFile file(calibration_lock_file_);if(!file.exists())return;
    recovered_calibration_lock_=true;recording_state_=2;
    if(file.open(QIODevice::ReadOnly)) {
        const auto j=QJsonDocument::fromJson(file.readAll()).object();
        session_directory_=j["session_directory"].toString();session_metadata_filename_=j["metadata_file"].toString();
        const auto snapshot=j["snapshot"].toObject();
        if(Session::validateSessionRuntimeSnapshot(snapshot, true).isEmpty())calibration_snapshot_=snapshot;
    }
}

bool SkySessionRecorder::storageFailed() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return storage_failed_ || (harmonic_writer_ && harmonic_writer_->failed.load());
}

quint64 SkySessionRecorder::rawFpgaRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return 0; // Legacy protocol archives are read-only; new sessions store source-5 harmonics.
}

void SkySessionRecorder::setFpgaConfiguration(const FpgaControlConfig& configuration, bool enabled)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    fpga_configuration_ = configuration;
    fpga_recording_enabled_ = enabled;
    if (isRecording()) recordFpgaBoundary(QStringLiteral("configuration"));
}

QJsonObject SkySessionRecorder::fpgaRecordingStatistics() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return harmonic_writer_ ? QJsonObject{{"format", "harmonics_v1"}, {"waveform_frames", QString::number(harmonic_writer_->featureCount.load())},
        {"waveform_points", int(harmonic_writer_->points.load())},
        {"normalized_features", QString::number(harmonic_writer_->featureCount.load())}} : QJsonObject{};
}

bool SkySessionRecorder::enqueueFpga(quint64 timestamp, quint16 kind, const QByteArray& bytes, std::optional<FpgaWave::NormalizedFeature> feature)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording()) return false;
    if (!harmonic_writer_->enqueue(timestamp, kind, bytes, feature)) { markStorageFailure(); return false; }
    return true;
}

bool SkySessionRecorder::recordFpgaAdc(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
    if (!isRecording() || !isTimestampInsideRecordingWindow(timestamp, recording_start_time_us_, recording_end_time_us_) ||
        (stream.firstHostTimeUs && stream.firstHostTimeUs < fpga_segment_start_us_)) return false;
    const auto bytes = Session::encodeAdc(stream, fpga_segment_);
    if (bytes.isEmpty()) { markStorageFailure(); return false; }
    fpga_recording_enabled_ = true;
    return enqueueFpga(timestamp, SessionRawDat::kRecordTypeAdc, bytes);
}
bool SkySessionRecorder::recordFpgaHarmonics(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !isTimestampInsideRecordingWindow(timestamp, recording_start_time_us_, recording_end_time_us_)) return false;
    if (stream.firstHostTimeUs && stream.firstHostTimeUs < fpga_segment_start_us_) return false;
    const auto payload = Session::encodeHarmonics(stream, fpga_segment_);
    if (payload.isEmpty()) return false;
    fpga_recording_enabled_ = true;
    return enqueueFpga(timestamp, SessionRawDat::kRecordTypeHarmonicPair, payload,
        stream.normalizedFeature ? stream.normalizedFeature : std::optional(FpgaWave::normalizedCycleFeature(stream)));
}
bool SkySessionRecorder::recordFpgaSnapshot(quint64 timestamp, const QJsonObject& snapshot)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    fpga_snapshot_ = snapshot;
    if (!isRecording()) return false;
    auto document = snapshot;
    if (snapshot.value("event") != "firmware_event") {
        ++fpga_segment_; fpga_segment_start_us_ = Session::harmonicReceptionTimeUs();
    }
    document.insert("segment_id", QString::number(fpga_segment_));
    document.insert("waveform_processing", Session::harmonicProcessingMetadata());
    return enqueueFpga(timestamp, 3, QJsonDocument(document).toJson(QJsonDocument::Compact));
}

void SkySessionRecorder::recordFpgaBoundary(const QString& event)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!fpga_recording_enabled_) return;
    auto snapshot = fpga_snapshot_;
    snapshot.insert(QStringLiteral("event"), event);
    snapshot.insert(QStringLiteral("configuration"), fpga_configuration_.toJson());
    snapshot.insert(QStringLiteral("host_timestamp_us"), QString::number(nowUs()));
    recordFpgaSnapshot(nowUs(), snapshot);
}

void SkySessionRecorder::markStorageFailure()
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (storage_failed_) return;
    storage_failed_ = true;
    recording_elapsed_ms_ = recordingElapsedMs();
    active_segment_timer_.invalidate();
    if (recording_state_ == 1) recording_state_ = 2;
    if (storage_failure_callback_) storage_failure_callback_();
}

bool SkySessionRecorder::start(const QString& baseDirectory,
                               const QString& telemetryPort,
                               int telemetryBaud,
                               QString *errorMessage)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return start(baseDirectory,
                 telemetryPort,
                 telemetryBaud,
                 errorMessage,
                 QStringLiteral("serial"),
                 telemetryPort);
}

bool SkySessionRecorder::start(const QString& baseDirectory,
                               const QString& telemetryPort,
                               int telemetryBaud,
                               QString *errorMessage,
                               const QString& telemetryTransport,
                               const QString& telemetryEndpoint)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if(recording_state_==0 && QFileInfo::exists(QDir(baseDirectory).filePath(".calibration-session-lock.json")))restoreCalibrationLock(baseDirectory);
    if(recovered_calibration_lock_){if(errorMessage)*errorMessage=QStringLiteral("已恢复异常 Session 定标锁；请先停止异常会话，再开始新的 Session，不能伪装恢复丢失的记录区间");return false;}
    if (recording_state_ == 2 && !session_directory_.isEmpty())
    {
        if (storageFailed())
        {
            if (errorMessage) *errorMessage = QStringLiteral("Recording has a storage failure; stop this session before starting another.");
            return false;
        }
        active_segment_timer_.start();
        recording_end_time_us_ = 0;
        recording_state_ = 1;
        navigation_status_gate_.reset();
        recordFpgaBoundary(QStringLiteral("resume"));
        return true;
    }

    closeFiles();
    harmonic_writer_.reset();

    const QString baseSessionName = QStringLiteral("session_%1").arg(timestampForSessionName());
    storage_failed_ = false;
    session_start_time_utc_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    telemetry_port_ = telemetryPort;
    telemetry_baud_ = telemetryBaud;
    telemetry_transport_ = telemetryTransport.trimmed().isEmpty() ? QStringLiteral("serial") : telemetryTransport.trimmed();
    telemetry_endpoint_ = telemetryEndpoint.trimmed().isEmpty() ? telemetryPort : telemetryEndpoint.trimmed();
    recording_start_time_us_ = nowUs();
    active_segment_timer_.start();
    recording_end_time_us_ = 0;

    VaporView::Session::SessionPackageInitOptions initOptions;
    initOptions.origin = VaporView::Session::RecordingOrigin::Sky;
    initOptions.sessionName = baseSessionName;
    initOptions.outputDirectory = baseDirectory;
    initOptions.softwareVersion = applicationSoftwareVersion();
    initOptions.startTimeUtc = session_start_time_utc_;
    initOptions.startTimeUs = recording_start_time_us_;
    initOptions.sensorExportRateHz = 0;
    initOptions.otherDevicesExportRateHz = 0;
    initOptions.waveformExportRateHz = 0;
    initOptions.waveformPointsPerFrame = 0;
    fpga_segment_ = 1;
    fpga_segment_start_us_ = Session::harmonicReceptionTimeUs();
    if (fpga_recording_enabled_) {
        initOptions.deviceConfig.fpgaConfiguration = fpga_configuration_.toJson();
        initOptions.deviceConfig.waveformProcessing = Session::harmonicProcessingMetadata();
    }
    initOptions.capture.telemetryTransport = telemetry_transport_;
    initOptions.capture.telemetryEndpoint = telemetry_endpoint_;
    initOptions.capture.telemetryPort = telemetry_port_;
    initOptions.capture.telemetryBaud = telemetry_baud_ > 0 ? QString::number(telemetry_baud_) : QString();
    const VaporView::Session::SessionPackageInitResult initResult =
        VaporView::Session::initializeSessionPackage(initOptions);
    if (!initResult.success)
    {
        if (errorMessage) *errorMessage = initResult.error;
        return false;
    }

    session_name_ = initResult.sessionName;
    session_directory_ = initResult.sessionDirectory;
    if(!calibration_snapshot_.isEmpty()) {
        QSaveFile file(QDir(session_directory_).filePath("calibration_snapshot.json"));const auto bytes=QJsonDocument(calibration_snapshot_).toJson(QJsonDocument::Compact);
        if(!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit()) {
            if(errorMessage)*errorMessage=QStringLiteral("无法写入 Sky Session 定标快照");return false;
        }
        concentration_file_.setFileName(QDir(session_directory_).filePath("calibration_concentrations.jsonl"));
        if(!concentration_file_.open(QIODevice::WriteOnly)){if(errorMessage)*errorMessage=concentration_file_.errorString();return false;}
    }
    Ppk::PpkConfig ppkConfig;
    ppkConfig.imuToAntennaBodyM = imu_to_main_antenna_body_m_;
    if(!Ppk::PpkProcessor::saveConfig(session_directory_,ppkConfig,errorMessage))return false;
    const VaporView::Session::SessionPackageLayout& packageLayout = initResult.layout;
    session_metadata_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.manifestPath);
    if(!calibration_snapshot_.isEmpty()) {
        calibration_lock_file_=QDir(baseDirectory).filePath(".calibration-session-lock.json");
        QSaveFile lockFile(calibration_lock_file_);lockFile.setDirectWriteFallback(false);
        const auto lockBytes=QJsonDocument(QJsonObject{{"snapshot",calibration_snapshot_},{"session_directory",session_directory_},{"metadata_file",session_metadata_filename_}}).toJson(QJsonDocument::Compact);
        if(!lockFile.open(QIODevice::WriteOnly) || lockFile.write(lockBytes)!=lockBytes.size() || !lockFile.commit()){
            if(errorMessage)*errorMessage=QStringLiteral("无法持久化 Sky Session 定标锁：%1").arg(lockFile.errorString());return false;}
    }
    sensor_summary_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.sensorSummaryCsvPath);
    feature_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.waveformFeaturesCsvPath);
    temperature_controller_filename_ = VaporView::Session::sessionPackageFilePath(
        session_directory_,
        packageLayout.laserTemperatureControllerCsvPath);
    ai8_temperature_controller_filename_ = VaporView::Session::sessionPackageFilePath(
        session_directory_,
        packageLayout.systemTemperatureControllerCsvPath);
    basic_record_file_.setFileName(sensor_summary_filename_);
    navigation_status_file_.setFileName(VaporView::Session::sessionPackageFilePath(
        session_directory_, packageLayout.navigationStatusCsvPath));
    feature_record_file_.setFileName(feature_filename_);
    temperature_controller_record_file_.setFileName(temperature_controller_filename_);
    ai8_temperature_controller_record_file_.setFileName(ai8_temperature_controller_filename_);
    navigation_raw_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.navigationRawPath);
    pressure_raw_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.pressureRawPath);
    temperature_humidity_raw_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.temperatureHumidityRawPath);
    distance_raw_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.distanceRawPath);
    waveform_raw_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.waveformRawPath);
    laser_temperature_controller_raw_filename_ = VaporView::Session::sessionPackageFilePath(
        session_directory_,
        packageLayout.laserTemperatureControllerRawPath);
    system_temperature_controller_raw_filename_ = VaporView::Session::sessionPackageFilePath(
        session_directory_,
        packageLayout.systemTemperatureControllerRawPath);
    waveform_peaks_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.waveformPeaksCsvPath);
    waveform_peaks_file_.setFileName(waveform_peaks_filename_);
    event_log_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.eventLogPath);
    error_log_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.errorLogPath);
    event_log_file_.setFileName(event_log_filename_);
    error_log_file_.setFileName(error_log_filename_);

    if (!navigation_status_file_.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append) ||
        !basic_record_file_.open(QIODevice::WriteOnly | QIODevice::Text) ||
        !feature_record_file_.open(QIODevice::WriteOnly | QIODevice::Text) ||
        !temperature_controller_record_file_.open(QIODevice::WriteOnly | QIODevice::Text) ||
        !ai8_temperature_controller_record_file_.open(QIODevice::WriteOnly | QIODevice::Text) ||
        !waveform_peaks_file_.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
        !event_log_file_.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append) ||
        !error_log_file_.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append) ||
        !openRawDatFile(navigation_raw_file_, navigation_raw_filename_, SessionRawDat::kSourceNavigation, errorMessage) ||
        !openRawDatFile(pressure_raw_file_, pressure_raw_filename_, SessionRawDat::kSourcePressure, errorMessage) ||
        !openRawDatFile(temperature_humidity_raw_file_, temperature_humidity_raw_filename_, SessionRawDat::kSourceTemperatureHumidity, errorMessage) ||
        !openRawDatFile(distance_raw_file_, distance_raw_filename_, SessionRawDat::kSourceDistance, errorMessage) ||
        !openRawDatFile(waveform_raw_file_, waveform_raw_filename_, SessionRawDat::kSourceWaveform, errorMessage) ||
        !openRawDatFile(laser_temperature_controller_raw_file_,
                        laser_temperature_controller_raw_filename_,
                        SessionRawDat::kSourceLaserTemperatureController,
                        errorMessage) ||
        !openRawDatFile(system_temperature_controller_raw_file_,
                        system_temperature_controller_raw_filename_,
                        SessionRawDat::kSourceSystemTemperatureController,
                        errorMessage))
    {
        if (errorMessage && errorMessage->isEmpty()) *errorMessage = QStringLiteral("cannot open session files");
        closeFiles();
        return false;
    }

    RecordingOutputDevice basicOutput(*storage_, basic_record_file_);
    QTextStream basicOut(&basicOutput);
    basicOut << SessionSensorCsv::header();

    RecordingOutputDevice featureOutput(*storage_, feature_record_file_);
    QTextStream featureOut(&featureOutput);
    featureOut << VaporView::Session::waveformFeaturesCsvHeader();

    RecordingOutputDevice temperatureOutput(*storage_, temperature_controller_record_file_);
    QTextStream temperatureOut(&temperatureOutput);
    temperatureOut << VaporView::Session::laserTemperatureControllerCsvHeader();

    RecordingOutputDevice ai8Output(*storage_, ai8_temperature_controller_record_file_);
    QTextStream ai8TemperatureOut(&ai8Output);
    ai8TemperatureOut << VaporView::Session::systemTemperatureControllerCsvHeader();

    RecordingOutputDevice peakOutput(*storage_, waveform_peaks_file_);
    QTextStream peakIndexOut(&peakOutput);
    peakIndexOut << VaporView::Session::waveformPeaksCsvHeader();
    peakIndexOut.flush();
    basicOut.flush();
    featureOut.flush();
    temperatureOut.flush();
    ai8TemperatureOut.flush();
    if (basicOut.status() != QTextStream::Ok || featureOut.status() != QTextStream::Ok ||
        temperatureOut.status() != QTextStream::Ok || ai8TemperatureOut.status() != QTextStream::Ok ||
        peakIndexOut.status() != QTextStream::Ok)
    {
        markStorageFailure();
        if (errorMessage) *errorMessage = QStringLiteral("cannot write session headers");
        closeFiles();
        writeSessionMetadata();
        return false;
    }

    recording_elapsed_ms_ = 0;
    telemetry_row_count_ = 0;
    navigation_status_rows_ = 0;
    navigation_status_gate_.reset();
    waveform_feature_count_ = 0;
    temperature_controller_count_ = 0;
    ai8_temperature_controller_count_ = 0;
    waveform_file_count_ = 0;
    waveform_points_per_frame_ = 0;
    raw_navigation_record_count_ = 0;
    raw_pressure_record_count_ = 0;
    raw_temperature_humidity_record_count_ = 0;
    raw_distance_record_count_ = 0;
    raw_waveform_record_count_ = 0;
    raw_laser_temperature_controller_record_count_ = 0;
    raw_system_temperature_controller_record_count_ = 0;
    native_raw_waveform_record_count_ = 0;
    event_row_count_ = 0;
    error_row_count_ = 0;
    recording_state_ = 1;
    harmonic_writer_ = std::make_unique<HarmonicWriter>([this](const HarmonicWriter::Record& record) {
        // Never acquire recording_mutex_ here: pause/stop hold it while draining this worker.
        std::lock_guard<std::mutex> lock(files_mutex_);
        if (record.kind == 0) {
            for (QFile *file : {&waveform_raw_file_, &feature_record_file_, &event_log_file_})
                if (file->isOpen() && !storage_->flush(*file)) return false;
            return true;
        }
        if (record.kind == 3) {
            const QByteArray row = (csvEscape(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)) + ',' +
                QString::number(record.timestamp) + ",INFO," +
                csvEscape(QStringLiteral("fpga.snapshot ") + QString::fromUtf8(record.bytes)) + '\n').toUtf8();
            if (storage_->write(event_log_file_, row.constData(), row.size()) != row.size()) return false;
            ++event_row_count_; return true;
        }
        SessionRawDat::RawRecordHeader header;
        header.hostTimestampUs = record.timestamp; header.sourceId = SessionRawDat::kSourceWaveform;
        header.recordType = record.kind;
        header.sequence = raw_waveform_record_count_ + harmonic_writer_->count.load();
        RecordingOutputDevice output(*storage_, waveform_raw_file_);
        if (!SessionRawDat::writeRecord(output, header, record.bytes)) return false;
        ++harmonic_writer_->count;
        if (record.kind == SessionRawDat::kRecordTypeAdc) return true;
        Session::HarmonicLayout layout;
        Session::parseHarmonicLayout(record.bytes,quint32(record.bytes.size()),layout);
        const auto row = record.feature ? Session::harmonicFeatureCsv(record.timestamp,header.sequence,layout,*record.feature)
            : Session::harmonicFeatureCsv(record.timestamp, header.sequence, record.bytes);
        if(!calibration_snapshot_.isEmpty() && record.feature) {
            const auto value=Session::calculateRuntimeConcentration(calibration_snapshot_["runtime"].toObject(),session_directory_,record.timestamp,header.sequence,layout,*record.feature);
            const auto bytes=QJsonDocument(value).toJson(QJsonDocument::Compact)+'\n';
            if(concentration_file_.write(bytes)!=bytes.size() || !concentration_file_.flush())return false;
        }
        if (row.isEmpty() || storage_->write(feature_record_file_, row.constData(), row.size()) != row.size() ||
            !storage_->flush(feature_record_file_)) return false;
        ++harmonic_writer_->featureCount;
        return true;
    });
    recordFpgaBoundary(QStringLiteral("connected"));
    if (!harmonic_writer_->drain()) markStorageFailure();
    if (!writeSessionMetadata(QString(), errorMessage))
    {
        recording_state_ = 0;
        closeFiles();
        return false;
    }
    return !storage_failed_;
}

void SkySessionRecorder::pause()
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if(recovered_calibration_lock_)return;
    if (isRecording()) recordFpgaBoundary(QStringLiteral("pause"));
    if (recording_state_ == 1)
    {
        recording_elapsed_ms_ = recordingElapsedMs();
        active_segment_timer_.invalidate();
        recording_state_ = 2;
    }
    else if (recording_state_ != 0)
    {
        recording_state_ = 2;
    }
    if (harmonic_writer_ && !harmonic_writer_->drain()) markStorageFailure();
    if (!session_directory_.isEmpty()) writeSessionMetadata();
}

bool SkySessionRecorder::stop(QString *errorMessage)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if(recovered_calibration_lock_) {
        if(!session_metadata_filename_.isEmpty()) {
            QFile file(session_metadata_filename_);if(!file.open(QIODevice::ReadOnly)){if(errorMessage)*errorMessage=file.errorString();return false;}
            auto j=QJsonDocument::fromJson(file.readAll()).object();file.close();
            if(j.isEmpty()){if(errorMessage)*errorMessage=QStringLiteral("异常 Session 元数据损坏，请先恢复元数据");return false;}
            if(j["state"]!="complete")j["state"]="incomplete";
            QSaveFile save(session_metadata_filename_);const auto bytes=QJsonDocument(j).toJson();
            if(!save.open(QIODevice::WriteOnly) || save.write(bytes)!=bytes.size() || !save.commit()){if(errorMessage)*errorMessage=save.errorString();return false;}
        }
        if(!QFile::remove(calibration_lock_file_)){if(errorMessage)*errorMessage=QStringLiteral("无法解除 Sky 异常 Session 锁，请检查录制目录写权限");return false;}
        recovered_calibration_lock_=false;recording_state_=0;calibration_snapshot_={};return true;
    }
    if (isRecording()) recordFpgaBoundary(QStringLiteral("stop"));
    recording_elapsed_ms_ = recordingElapsedMs();
    active_segment_timer_.invalidate();
    recording_end_time_us_ = nowUs();
    closeFiles();
    const bool metadataWritten = writeSessionMetadata(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
                                                      errorMessage);
    recording_state_ = 0;
    calibration_snapshot_={};
    if(!calibration_lock_file_.isEmpty() && QFileInfo::exists(calibration_lock_file_) && !QFile::remove(calibration_lock_file_)){
        recovered_calibration_lock_=true;recording_state_=2;if(errorMessage)*errorMessage=QStringLiteral("Session 已停止，但持久化定标锁无法删除，请检查目录权限");return false;}
    if (storage_failed_ && errorMessage && errorMessage->isEmpty())
        *errorMessage = QStringLiteral("Recording is incomplete because data could not be written or flushed.");
    return metadataWritten && !storage_failed_;
}

bool SkySessionRecorder::isRecording() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return recording_state_ == 1;
}

bool SkySessionRecorder::isPaused() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return recording_state_ == 2;
}

quint8 SkySessionRecorder::recordingState() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return recording_state_;
}

QString SkySessionRecorder::sessionName() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return session_name_;
}

QString SkySessionRecorder::sessionDirectory() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return session_directory_;
}

quint64 SkySessionRecorder::recordingStartTimeUs() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return recording_start_time_us_;
}

quint64 SkySessionRecorder::recordingElapsedMs() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (recording_end_time_us_ != 0)
    {
        return recording_elapsed_ms_;
    }
    if (recording_state_ != 1 || recording_start_time_us_ == 0)
    {
        return recording_elapsed_ms_;
    }
    return recording_elapsed_ms_ + (active_segment_timer_.isValid()
        ? static_cast<quint64>(active_segment_timer_.elapsed()) : 0);
}

quint64 SkySessionRecorder::telemetryRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return telemetry_row_count_;
}

quint64 SkySessionRecorder::waveformFeatureRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return waveform_feature_count_ + (harmonic_writer_ ? harmonic_writer_->featureCount.load() : 0);
}

quint64 SkySessionRecorder::temperatureControllerRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return temperature_controller_count_;
}

quint64 SkySessionRecorder::ai8TemperatureControllerRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return ai8_temperature_controller_count_;
}

quint64 SkySessionRecorder::waveformSnapshotRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_waveform_record_count_ + (harmonic_writer_ ? harmonic_writer_->count.load() : 0);
}

quint64 SkySessionRecorder::rawNavigationRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_navigation_record_count_;
}

quint64 SkySessionRecorder::rawPressureRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_pressure_record_count_;
}

quint64 SkySessionRecorder::rawTemperatureHumidityRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_temperature_humidity_record_count_;
}

quint64 SkySessionRecorder::rawDistanceRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_distance_record_count_;
}

quint64 SkySessionRecorder::rawWaveformRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_waveform_record_count_ + (harmonic_writer_ ? harmonic_writer_->count.load() : 0);
}

quint64 SkySessionRecorder::rawLaserTemperatureControllerRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_laser_temperature_controller_record_count_;
}

quint64 SkySessionRecorder::rawSystemTemperatureControllerRecordCount() const
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    return raw_system_temperature_controller_record_count_;
}

bool SkySessionRecorder::isTimestampInsideRecordingWindow(quint64 timestampUs,
                                                          quint64 startTimeUs,
                                                          quint64 endTimeUs)
{
    return timestampUs >= startTimeUs && (endTimeUs == 0 || timestampUs <= endTimeUs);
}

bool SkySessionRecorder::appendEvent(const LogRecord& record)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    std::lock_guard<std::mutex> lock(files_mutex_);
    if (!record.session_id.isEmpty() && record.session_id != session_directory_)
    {
        return true;
    }
    if (!event_log_file_.isOpen())
    {
        return false;
    }
    QTextStream out(&event_log_file_);
    out.setEncoding(QStringConverter::Utf8);
    out << SessionSensorCsv::escape(record.timestamp_utc.isEmpty()
                                        ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
                                        : record.timestamp_utc)
        << ',' << (record.timestamp_us == 0 ? nowUs() : record.timestamp_us)
        << ',' << SessionSensorCsv::escape(logLevelName(record.level))
        << ',' << SessionSensorCsv::escape(record.message) << '\n';
    out.flush();
    const bool ok = out.status() == QTextStream::Ok && event_log_file_.flush();
    if (ok)
    {
        ++event_row_count_;
    }
    return ok;
}

bool SkySessionRecorder::appendError(const LogRecord& record)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    std::lock_guard<std::mutex> lock(files_mutex_);
    if (!record.session_id.isEmpty() && record.session_id != session_directory_)
    {
        return true;
    }
    if (!error_log_file_.isOpen())
    {
        return false;
    }
    QTextStream out(&error_log_file_);
    out.setEncoding(QStringConverter::Utf8);
    out << '[' << (record.timestamp_utc.isEmpty()
                        ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
                        : record.timestamp_utc)
        << "] " << record.message << '\n';
    out.flush();
    const bool ok = out.status() == QTextStream::Ok && error_log_file_.flush();
    if (ok)
    {
        ++error_row_count_;
    }
    return ok;
}

void SkySessionRecorder::recordBasicTelemetry(const TelemetryBasic& data)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    const bool hasEpsilon = (data.validity_flags & (BasicHasEpsilonTime | BasicHasPosition | BasicHasEcef)) != 0;
    const bool hasLidar = (data.validity_flags & BasicHasLidar) != 0;
    const bool hasTemperatureHumidity =
        (data.validity_flags & BasicHasTemperature) != 0 &&
        (data.validity_flags & BasicHasHumidity) != 0;
    const bool hasPressure = (data.validity_flags & BasicHasPressure) != 0;

    EpsilonData epsilon;
    epsilon.valid = hasEpsilon;
    epsilon.device_timestamp_us = data.epsilon_time_us;
    epsilon.utc_unix_s = data.epsilon_time_us / 1'000'000ULL;
    epsilon.utc_microseconds = static_cast<quint32>(data.epsilon_time_us % 1'000'000ULL);
    epsilon.latitude_deg = data.latitude_deg;
    epsilon.longitude_deg = data.longitude_deg;
    epsilon.height_m = data.height_m;
    epsilon.ecef_x_m = data.ecef_x_m;
    epsilon.ecef_y_m = data.ecef_y_m;
    epsilon.ecef_z_m = data.ecef_z_m;
    epsilon.system_status_bits = data.status_bits;
    epsilon.filter_status_bits = data.filter_status_bits;
    epsilon.update_status_bits = data.update_status_bits;
    epsilon.gnss_fix_code = data.gnss_fix_code;
    epsilon.gnss_fix_text = std::to_string(data.gnss_fix_code);

    PtbData ptb;
    ptb.valid = hasPressure;
    ptb.pressure_hpa = data.pressure_hpa;

    Hc2aData hc2a;
    hc2a.valid = hasTemperatureHumidity;
    hc2a.temperature = data.temperature_c;
    hc2a.humidity = data.humidity_percent;

    LidarData lidar;
    lidar.valid = hasLidar;
    lidar.distance_m = data.lidar_distance_m;

    recordDeviceSnapshot(data.host_time_us,
                         data.host_time_us,
                         epsilon,
                         hasEpsilon,
                         ptb,
                         hasPressure,
                         hc2a,
                         hasTemperatureHumidity,
                         lidar,
                         hasLidar);
}

bool SkySessionRecorder::recordNavigationStatus(const Session::NavigationStatusRecord& record)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    std::lock_guard<std::mutex> lock(files_mutex_);
    if (!isRecording() || !navigation_status_file_.isOpen() ||
        !isTimestampInsideRecordingWindow(record.timestampUs, recording_start_time_us_, recording_end_time_us_))
        return false;
    if (!navigation_status_gate_.accept(record)) return true;
    const QByteArray row = Session::navigationStatusCsvRow(record).toUtf8();
    if (storage_->write(navigation_status_file_, row.constData(), row.size()) != row.size() ||
        !storage_->flush(navigation_status_file_))
    {
        markStorageFailure();
        return false;
    }
    ++navigation_status_rows_;
    return true;
}

void SkySessionRecorder::recordDeviceSnapshot(quint64 hostTimeUs,
                                              quint64 epsilonHostTimeUs,
                                              const EpsilonData& epsilon,
                                              bool hasEpsilon,
                                              const PtbData& ptb,
                                              bool hasPtb,
                                              const Hc2aData& hc2a,
                                              bool hasHc2a,
                                              const LidarData& lidar,
                                              bool hasLidar)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !basic_record_file_.isOpen())
    {
        return;
    }

    EpsilonData resolvedEpsilon = epsilon;
    if (hasEpsilon && resolvedEpsilon.valid)
    {
        resolveEpsilonEcefFromLlh(resolvedEpsilon);
    }

    RecordingOutputDevice output(*storage_, basic_record_file_);
    QTextStream out(&output);
    out << SessionSensorCsv::formatRow(
        hostTimeUs,
        epsilonHostTimeUs,
        resolvedEpsilon,
        hasEpsilon && resolvedEpsilon.valid,
        ptb,
        hasPtb && ptb.valid,
        hc2a,
        hasHc2a && hc2a.valid,
        lidar,
        hasLidar && lidar.valid);
    out.flush();
    if (out.status() != QTextStream::Ok) { markStorageFailure(); return; }
    ++telemetry_row_count_;
}

void SkySessionRecorder::recordWaveformFeature(const WaveformFeature& feature)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() ||
        !feature_record_file_.isOpen() ||
        !isTimestampInsideRecordingWindow(feature.host_time_us,
                                          recording_start_time_us_,
                                          recording_end_time_us_))
    {
        return;
    }
    std::unique_lock<std::mutex> filesLock(files_mutex_);
    RecordingOutputDevice output(*storage_, feature_record_file_);
    QTextStream out(&output);
    out << feature.host_time_us << ','
        << feature.epsilon_time_us << ','
        << feature.original_point_count << ','
        << feature.search_start_index << ','
        << feature.search_end_index << ','
        << feature.channel_id << ','
        << QString::number(feature.peak, 'f', 6) << ','
        << QString::number(feature.mean, 'f', 6) << ','
        << QString::number(feature.rms, 'f', 6) << ','
        << QString::number(feature.peak_index, 'f', 6) << ','
        << QString::number(feature.peak_x, 'f', 6) << ','
        << QString::number(feature.min_value, 'f', 6) << ','
        << QString::number(feature.max_value, 'f', 6) << ','
        << feature.quality_flags << ",tcp,harmonic,,,,,\n";
    out.flush();
    const bool failed = out.status() != QTextStream::Ok;
    filesLock.unlock();
    if (failed) { markStorageFailure(); return; }
    ++waveform_feature_count_;
}

void SkySessionRecorder::recordTemperatureControllerStatus(quint64 hostTimeUs, const TemperatureControllerData& data)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !temperature_controller_record_file_.isOpen())
    {
        return;
    }

    QStringList row;
    row.reserve(24);
    row << QString::number(hostTimeUs)
        << boolText(data.valid)
        << (std::isfinite(data.internal_temperature_c) ? QString::number(data.internal_temperature_c, 'f', 6) : QString())
        << QString::number(data.error_code);
    for (const TemperatureControllerChannelData& channel : data.channels)
    {
        row << (std::isfinite(channel.target_temperature_c) ? QString::number(channel.target_temperature_c, 'f', 6) : QString())
            << (std::isfinite(channel.measured_temperature_c) ? QString::number(channel.measured_temperature_c, 'f', 6) : QString())
            << (std::isfinite(channel.output_percent) ? QString::number(channel.output_percent, 'f', 6) : QString())
            << (std::isfinite(channel.output_current_a) ? QString::number(channel.output_current_a, 'f', 6) : QString())
            << boolText(channel.output_enabled)
            << QString::number(channel.output_mode)
            << QString::number(channel.max_output_percent)
            << QString::number(channel.kp)
            << QString::number(channel.ki)
            << QString::number(channel.kd);
    }

    RecordingOutputDevice output(*storage_, temperature_controller_record_file_);
    QTextStream out(&output);
    for (int i = 0; i < row.size(); ++i)
    {
        if (i > 0)
        {
            out << ',';
        }
        out << csvEscape(row.at(i));
    }
    out << '\n';
    out.flush();
    if (out.status() != QTextStream::Ok) { markStorageFailure(); return; }
    ++temperature_controller_count_;
}

void SkySessionRecorder::recordAi8TemperatureControllerStatus(
    quint64 hostTimeUs,
    const Ai8TemperatureControllerProtocol::LiveData& data)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !ai8_temperature_controller_record_file_.isOpen())
    {
        return;
    }

    QStringList row;
    row.reserve(27);
    row << QString::number(hostTimeUs)
        << boolText(data.valid);
    for (double measured : data.measuredC)
    {
        row << (std::isfinite(measured) ? QString::number(measured, 'f', 6) : QString());
    }
    row << boolText(data.controlStatesValid);
    for (Ai8TemperatureControllerProtocol::ChannelControlState state : data.controlStates)
    {
        row << QString::number(static_cast<quint8>(state));
    }
    row << boolText(data.alarmStatusValid);
    for (quint16 alarmRegister : data.alarmStatusRegisters)
    {
        row << QString::number(alarmRegister);
    }
    row << boolText(data.mainStatusValid)
        << QString::number(data.mainStatusRaw)
        << data.errorMessage;

    RecordingOutputDevice output(*storage_, ai8_temperature_controller_record_file_);
    QTextStream out(&output);
    for (int i = 0; i < row.size(); ++i)
    {
        if (i > 0)
        {
            out << ',';
        }
        out << csvEscape(row.at(i));
    }
    out << '\n';
    out.flush();
    if (out.status() != QTextStream::Ok) { markStorageFailure(); return; }
    ++ai8_temperature_controller_count_;
}

void SkySessionRecorder::recordWaveformSnapshot(quint64 hostTimeUs,
                                                quint64 epsilonTimeUs,
                                                const QVector<float>& rawSamples,
                                                const QVector<float>& harmonicSamples)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    Q_UNUSED(epsilonTimeUs);
    if (!isRecording() || (rawSamples.isEmpty() && harmonicSamples.isEmpty()) || native_raw_waveform_record_count_ > 0)
    {
        return;
    }

    const QByteArray rawPayload = encodeLittleEndianFloatPayload(rawSamples);
    const QByteArray harmonicPayload = encodeLittleEndianFloatPayload(harmonicSamples);
    if ((!rawSamples.isEmpty() && rawPayload.isEmpty()) ||
        (!harmonicSamples.isEmpty() && harmonicPayload.isEmpty()))
    {
        return;
    }

    writeRawTcpWavePayload(hostTimeUs,
                           rawPayload,
                           harmonicPayload,
                           TcpFloatEncoding::LittleEndian);
}

void SkySessionRecorder::recordRawEpsilonFrame(quint64 hostTimeUs,
                                               quint8 packetId,
                                               quint8 serialNumber,
                                               const QByteArray& frame)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (isRecording() && packetId == 0x50 && !ppk_attitudes_.appendSystemState(session_directory_, hostTimeUs, frame))
        markStorageFailure();
    writeRawRecord(navigation_raw_file_,
                   raw_navigation_record_count_,
                   SessionRawDat::kSourceNavigation,
                   packetId,
                   serialNumber,
                   hostTimeUs,
                   frame.constData(),
                   frame.size());
}

void SkySessionRecorder::recordEpsilonObservationEpoch(const QByteArray& encodedEpoch)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording()) return;
    Ppk::RawSatelliteEpoch epoch;
    if (!Ppk::decodeEpoch(encodedEpoch, epoch) || !ppk_observations_.append(session_directory_, epoch))
        markStorageFailure();
}

void SkySessionRecorder::recordRawPtbResponse(quint64 hostTimeUs, const QByteArray& response)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    writeRawRecord(pressure_raw_file_,
                   raw_pressure_record_count_,
                   SessionRawDat::kSourcePressure,
                   SessionRawDat::kRecordTypePressureResponse,
                   0u,
                   hostTimeUs,
                   response.constData(),
                   response.size());
}

void SkySessionRecorder::recordRawHc2aResponse(quint64 hostTimeUs, const QByteArray& response)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    writeRawRecord(temperature_humidity_raw_file_,
                   raw_temperature_humidity_record_count_,
                   SessionRawDat::kSourceTemperatureHumidity,
                   SessionRawDat::kRecordTypeTemperatureHumidityRoAsciiResponse,
                   0u,
                   hostTimeUs,
                   response.constData(),
                   response.size());
}

void SkySessionRecorder::recordRawLidarFrame(quint64 hostTimeUs, quint16 protocol, const QByteArray& frame)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    writeRawRecord(distance_raw_file_,
                   raw_distance_record_count_,
                   SessionRawDat::kSourceDistance,
                   protocol,
                   0u,
                   hostTimeUs,
                   frame.constData(),
                   frame.size());
}

void SkySessionRecorder::recordRawLaserTemperatureControllerResponse(quint64 hostTimeUs,
                                                                     quint16 recordType,
                                                                     const QByteArray& response)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    writeRawRecord(laser_temperature_controller_raw_file_,
                   raw_laser_temperature_controller_record_count_,
                   SessionRawDat::kSourceLaserTemperatureController,
                   recordType,
                   0u,
                   hostTimeUs,
                   response.constData(),
                   response.size());
}

void SkySessionRecorder::recordRawSystemTemperatureControllerResponse(quint64 hostTimeUs,
                                                                      quint16 recordType,
                                                                      const QByteArray& response)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    writeRawRecord(system_temperature_controller_raw_file_,
                   raw_system_temperature_controller_record_count_,
                   SessionRawDat::kSourceSystemTemperatureController,
                   recordType,
                   0u,
                   hostTimeUs,
                   response.constData(),
                   response.size());
}

void SkySessionRecorder::recordRawTcpWaveFrame(quint64 hostTimeUs,
                                               const QByteArray& rawPayload,
                                               const QByteArray& harmonicPayload,
                                               TcpFloatEncoding floatEncoding)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (writeRawTcpWavePayload(hostTimeUs, rawPayload, harmonicPayload, floatEncoding))
    {
        ++native_raw_waveform_record_count_;
    }
}

bool SkySessionRecorder::openRawDatFile(QFile& file, const QString& filename, quint16 sourceId, QString *errorMessage)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    file.setFileName(filename);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        if (errorMessage) *errorMessage = QStringLiteral("cannot open raw DAT file: %1").arg(filename);
        return false;
    }

    RecordingOutputDevice output(*storage_, file);
    if (!SessionRawDat::writeFileHeader(output, sourceId, errorMessage) || !storage_->flush(file))
    {
        file.close();
        return false;
    }
    return true;
}

bool SkySessionRecorder::writeRawRecord(QFile& file,
                                        quint64& recordCount,
                                        quint16 sourceId,
                                        quint16 recordType,
                                        quint32 flags,
                                        quint64 hostTimeUs,
                                        const void *payload,
                                        qsizetype payloadSize)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !file.isOpen() || (payloadSize > 0 && !payload) ||
        payloadSize > static_cast<qsizetype>(SessionRawDat::kMaxPayloadSize))
    {
        return false;
    }

    std::unique_lock<std::mutex> lock(files_mutex_);
    if (!file.isOpen())
    {
        return false;
    }

    const quint64 sequence = recordCount + (sourceId == SessionRawDat::kSourceWaveform && harmonic_writer_ ? harmonic_writer_->count.load() : 0);
    SessionRawDat::RawRecordHeader header;
    header.hostTimestampUs = hostTimeUs;
    header.sourceId = sourceId;
    header.recordType = recordType;
    header.flags = flags;
    header.sequence = sequence;
    const QByteArrayView payloadView = payloadSize > 0
        ? QByteArrayView(static_cast<const char *>(payload), payloadSize)
        : QByteArrayView();
    RecordingOutputDevice output(*storage_, file);
    if (!SessionRawDat::writeRecord(output, header, payloadView))
    {
        lock.unlock();
        markStorageFailure();
        return false;
    }
    ++recordCount;
    return true;
}

bool SkySessionRecorder::writeRawTcpWavePayload(quint64 hostTimeUs,
                                                const QByteArray& rawPayload,
                                                const QByteArray& harmonicPayload,
                                                TcpFloatEncoding floatEncoding)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() ||
        static_cast<quint64>(rawPayload.size()) > std::numeric_limits<quint32>::max() ||
        static_cast<quint64>(harmonicPayload.size()) > std::numeric_limits<quint32>::max())
    {
        return false;
    }

    QByteArray payload;
    if (!SessionRawDat::encodeWaveformPayload(rawPayload, harmonicPayload, &payload))
    {
        return false;
    }

    if (!writeRawRecord(waveform_raw_file_,
                        raw_waveform_record_count_,
                        SessionRawDat::kSourceWaveform,
                        SessionRawDat::kRecordTypeWaveformPayload,
                        SessionRawDat::kWaveformCombinedPayloadFlag | tcpFloatEncodingToRawDatFlags(floatEncoding),
                        hostTimeUs,
                        payload.constData(),
                        payload.size()))
    {
        return false;
    }

    appendTcpWavePeakIndexLine(hostTimeUs, harmonicPayload, floatEncoding);
    waveform_file_count_ = 1;
    if (harmonicPayload.size() > 0 && harmonicPayload.size() % static_cast<int>(sizeof(float)) == 0)
    {
        waveform_points_per_frame_ = static_cast<quint64>(harmonicPayload.size() / static_cast<int>(sizeof(float)));
    }
    return true;
}

void SkySessionRecorder::appendTcpWavePeakIndexLine(quint64 hostTimeUs,
                                                    const QByteArray& harmonicPayload,
                                                    TcpFloatEncoding floatEncoding)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    const TcpWavePeakSummary summary = summarizeTcpWavePeakSamples(harmonicPayload, floatEncoding);

    std::unique_lock<std::mutex> lock(files_mutex_);
    if (!waveform_peaks_file_.isOpen())
    {
        return;
    }

    RecordingOutputDevice output(*storage_, waveform_peaks_file_);
    QTextStream out(&output);
    out << hostTimeUs << ','
        << peakValueCsvText(summary.value) << ','
        << summary.index << ','
        << summary.point_count << ",0,0\n";
    out.flush();
    const bool failed = out.status() != QTextStream::Ok;
    lock.unlock();
    if (failed) markStorageFailure();
}

bool SkySessionRecorder::writeSessionMetadata(const QString& endTimeUtc, QString *errorMessage)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (session_metadata_filename_.isEmpty() || session_directory_.isEmpty())
    {
        if (errorMessage) *errorMessage = QStringLiteral("session metadata path is empty");
        return false;
    }

    const quint64 endTimeUs = endTimeUtc.isEmpty()
        ? 0
        : (recording_end_time_us_ == 0 ? nowUs() : recording_end_time_us_);
    VaporView::Session::SessionManifest manifest;
    manifest.recordingOrigin = VaporView::Session::RecordingOrigin::Sky;
    manifest.sessionName = session_name_;
    manifest.state = storage_failed_ ? VaporView::Session::SessionState::Incomplete : endTimeUtc.isEmpty()
        ? VaporView::Session::SessionState::Recording
        : VaporView::Session::SessionState::Complete;
    manifest.startTimeUtc = session_start_time_utc_;
    manifest.endTimeUtc = endTimeUtc;
    manifest.startTimeUs = recording_start_time_us_;
    manifest.endTimeUs = endTimeUs;
    manifest.elapsedMs = recordingElapsedMs();
    manifest.softwareVersion = applicationSoftwareVersion();
    manifest.rawDatFormatVersion = static_cast<int>(SessionRawDat::kCurrentFormatVersion);
    manifest.sensorExportRateHz = 0;
    manifest.otherDevicesExportRateHz = 0;
    manifest.waveformExportRateHz = 0;
    manifest.waveformPointsPerFrame = static_cast<int>(std::min<quint64>(
        waveform_points_per_frame_,
        static_cast<quint64>(std::numeric_limits<int>::max())));
    const quint64 harmonicCount = harmonic_writer_ ? harmonic_writer_->count.load() : 0;
    manifest.waveformFileCount = harmonicCount ? 1 : waveform_file_count_;
    if (fpga_recording_enabled_) {
        manifest.waveformProcessing = Session::harmonicProcessingMetadata();
        manifest.waveformValueType = QStringLiteral("per_record_int32_or_float64");
        manifest.waveformPointsPerFrame = 0;
    }
    manifest.capture.telemetryTransport = telemetry_transport_;
    manifest.capture.telemetryEndpoint = telemetry_endpoint_;
    manifest.capture.telemetryPort = telemetry_port_;
    manifest.capture.telemetryBaud = telemetry_baud_ > 0 ? QString::number(telemetry_baud_) : QString();
    manifest.counts.sensorRows = telemetry_row_count_;
    manifest.counts.navigationStatusRows = navigation_status_rows_;
    manifest.counts.laserTemperatureControllerRows = temperature_controller_count_;
    manifest.counts.systemTemperatureControllerRows = ai8_temperature_controller_count_;
    manifest.counts.waveformFrames = raw_waveform_record_count_ + harmonicCount;
    manifest.counts.waveformFeatureRows = waveform_feature_count_ + (harmonic_writer_ ? harmonic_writer_->featureCount.load() : 0);
    manifest.counts.eventRows = event_row_count_;
    manifest.counts.errorRows = error_row_count_;
    manifest.rawRecords.navigation = raw_navigation_record_count_;
    manifest.rawRecords.pressure = raw_pressure_record_count_;
    manifest.rawRecords.temperatureHumidity = raw_temperature_humidity_record_count_;
    manifest.rawRecords.distance = raw_distance_record_count_;
    manifest.rawRecords.waveform = raw_waveform_record_count_ + harmonicCount;
    manifest.rawRecords.laserTemperatureController = raw_laser_temperature_controller_record_count_;
    manifest.rawRecords.systemTemperatureController = raw_system_temperature_controller_record_count_;
    return VaporView::Session::writeSessionManifestAtomically(session_metadata_filename_,
                                                              manifest,
                                                              errorMessage);
}

void SkySessionRecorder::closeFiles()
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (harmonic_writer_ && !harmonic_writer_->finish()) markStorageFailure();
    // Observation close publishes a log that can synchronously appendEvent().
    ppk_observations_.close();
    ppk_attitudes_.close();
    bool failed = false;
    std::unique_lock<std::mutex> lock(files_mutex_);
    for (QFile *file : {&concentration_file_, &basic_record_file_,
                        &navigation_status_file_,
                        &feature_record_file_,
                        &temperature_controller_record_file_,
                        &ai8_temperature_controller_record_file_,
                        &navigation_raw_file_,
                        &pressure_raw_file_,
                        &temperature_humidity_raw_file_,
                        &distance_raw_file_,
                        &waveform_raw_file_,
                        &laser_temperature_controller_raw_file_,
                        &system_temperature_controller_raw_file_,
                        &waveform_peaks_file_,
                        &event_log_file_,
                        &error_log_file_})
    {
        if (file->isOpen())
        {
            if (!storage_->flush(*file)) failed = true;
            file->close();
        }
    }
    lock.unlock();
    if (failed) markStorageFailure();
}

}  // namespace VaporView
