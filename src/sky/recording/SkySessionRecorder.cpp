#include "EpsilonProtocol.h"
#include "shared/session/Tec103Session.h"
#include <QScopeGuard>
#include "SkySessionRecorder.h"
#include "ppk/PpkProcessor.h"
#include "EpsilonRawSatellite.h"
#include "geo/CoordinateTransform.h"
#include "shared/session/SessionManifest.h"
#include "shared/session/SessionPackageInitializer.h"
#include "shared/session/SessionPackageLayout.h"
#include "shared/session/SessionSensorCsv.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/FpgaRecordingContinuity.h"
#include "shared/session/CalibrationRuntime.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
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

QByteArray encodeCsvRow(const QStringList& fields)
{
    QString row;
    for (qsizetype i = 0; i < fields.size(); ++i) {
        if (i) row += ',';
        row += csvEscape(fields.at(i));
    }
    row += '\n';
    return row.toUtf8();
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
        ? autoDetectTcpFloatEncoding(QByteArray::fromRawData(payload.constData(),
              std::min<qsizetype>(payload.size(), 1024 * static_cast<qsizetype>(sizeof(float)))))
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
    struct Record { quint64 timestamp; quint16 kind; QByteArray bytes; std::optional<FpgaWave::NormalizedFeature> feature; Session::HarmonicLayout layout; };
    Session::FpgaRecordingContinuity continuity;
    static constexpr qsizetype kQueueBudget = 16 * 1024 * 1024;
    std::function<bool(const Record&)> write;
    std::atomic_bool failed{false};
    std::atomic<quint64> count{0};
    std::atomic<quint64> harmonicCount{0};
    std::atomic<quint64> featureCount{0};
    quint64 derivedSequence = quint64(1) << 63; // No DAT counterpart: keep IDs distinct from stored frames.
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
    bool enqueue(quint64 timestamp, quint16 kind, const QByteArray& bytes, std::optional<FpgaWave::NormalizedFeature> feature,
                 const Session::HarmonicLayout& layout) {
        std::lock_guard<std::mutex> lock(mutex);
        if (failed || stopping) return false;
        const qsizetype size = bytes.size() + qsizetype(sizeof(Record));
        if (size > kQueueBudget - queuedBytes) { failed = true; changed.notify_all(); return false; }
        queue.push_back({timestamp, kind, bytes, feature, layout}); queuedBytes += size;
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
        preferEfficiencyCoresForRecordingThread();
        for (;;) {
            Record record{};
            bool hasRecord = false, flush = false, finish = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return stopping || flushRequested || !queue.empty(); });
                busy = true;
                if (!queue.empty()) {
                    record = std::move(queue.front()); queue.pop_front();
                    queuedBytes -= record.bytes.size() + qsizetype(sizeof(Record)); hasRecord = true;
                } else { flush = flushRequested || stopping; finish = stopping; }
            }
            if (hasRecord && !failed) {
                if (!write(record)) failed = true;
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
void SkySessionRecorder::discardPendingCalibration()
{
    std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
    if (!recording_state_) calibration_snapshot_ = {};
}
void SkySessionRecorder::recoverInterruptedSession(const QString& baseDirectory)
{
    const auto marker = QDir(baseDirectory).filePath(".calibration-session-lock.json");
    const auto error = Session::SessionRecovery::recover(marker, Session::RecordingOrigin::Sky);
    if (!error.isEmpty()) qWarning() << error;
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
    return harmonic_writer_ ? QJsonObject{{"format", "harmonics_v1"}, {"waveform_frames", QString::number(harmonic_writer_->harmonicCount.load())},
        {"waveform_points", int(harmonic_writer_->points.load())},
        {"continuity", harmonic_writer_->continuity.statistics()},
        {"normalized_features", QString::number(harmonic_writer_->featureCount.load())}} : QJsonObject{};
}

bool SkySessionRecorder::enqueueFpga(quint64 timestamp, quint16 kind, const QByteArray& bytes,
                                     std::optional<FpgaWave::NormalizedFeature> feature, const Session::HarmonicLayout& layout)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording()) return false;
    if (!harmonic_writer_->enqueue(timestamp, kind, bytes, feature, layout)) { markStorageFailure(); return false; }
    return true;
}

bool SkySessionRecorder::recordFpgaAdc(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
    if (!isRecording() || !isTimestampInsideRecordingWindow(timestamp, recording_start_time_us_, recording_end_time_us_)) return false;
    if ((stream.source == 0x20 && !selection_.adc0) || (stream.source == 0x21 && !selection_.adc1)) return true;
    if (harmonic_writer_->continuity.crossesBoundary(stream, fpga_segment_start_us_)) return false;
    const auto bytes = Session::encodeAdc(stream, fpga_segment_);
    if (bytes.isEmpty()) { markStorageFailure(); return false; }
    fpga_recording_enabled_ = true;
    if (!enqueueFpga(timestamp, SessionRawDat::kRecordTypeAdc, bytes)) return false;
    harmonic_writer_->continuity.admitted(stream, fpga_segment_);
    return true;
}
bool SkySessionRecorder::recordFpgaHarmonics(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording() || !isTimestampInsideRecordingWindow(timestamp, recording_start_time_us_, recording_end_time_us_)) return false;
    if (stream.source != 0x30 && stream.source != 0x31) return false;
    const bool saveWave = stream.source == 0x30 ? selection_.harmonics0 : selection_.harmonics1;
    const bool saveFeature = stream.source == 0x30 ? selection_.features0 : selection_.features1;
    const bool derive = saveFeature || (selection_.concentration && !calibration_snapshot_.isEmpty());
    if (!saveWave && !derive) return true;
    if (harmonic_writer_->continuity.crossesBoundary(stream, fpga_segment_start_us_)) return false;
    Session::HarmonicLayout layout;
    QByteArray payload;
    if (saveWave) {
        payload = Session::encodeHarmonics(stream, fpga_segment_);
        if (!Session::parseHarmonicLayout(payload, quint32(payload.size()), layout)) return false;
    } else {
        // Peaks and concentrations only need cycle identity, not the H1/H2 buffers.
        if (stream.preview || stream.format > 2 || !stream.totalPoints) return false;
        layout.channel = stream.source;
        layout.cycle = stream.cycleId;
        layout.originalPoints = stream.totalPoints;
        layout.fpgaTick = stream.timestamp;
        layout.segment = fpga_segment_;
    }
    fpga_recording_enabled_ = true;
    std::optional<FpgaWave::NormalizedFeature> feature;
    if (derive) feature = stream.normalizedFeature ? *stream.normalizedFeature : FpgaWave::normalizedCycleFeature(stream);
    if (!enqueueFpga(timestamp, SessionRawDat::kRecordTypeHarmonicPair, payload, feature, layout)) return false;
    harmonic_writer_->continuity.admitted(stream, fpga_segment_);
    return true;
}
bool SkySessionRecorder::recordFpgaSnapshot(quint64 timestamp, const QJsonObject& snapshot)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!isRecording()) return false;
    if (Session::startsFpgaSegment(snapshot)) {
        ++fpga_segment_; fpga_segment_start_us_ = Session::harmonicReceptionTimeUs();
    }
    if (!selection_.fpgaSnapshots) return true;
    fpga_snapshot_ = snapshot;
    auto document = snapshot;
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
                               const QString& telemetryEndpoint,
                               const Session::RecordingSelection& selection)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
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
    selection_ = selection;
    fpga_snapshot_ = {};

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
        if (selection_.fpgaSnapshots) initOptions.deviceConfig.fpgaConfiguration = fpga_configuration_.toJson();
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
    auto abandonStart = qScopeGuard([this] { recovery_.finish(); });
    if(!calibration_snapshot_.isEmpty()) {
        const auto marker = QDir(baseDirectory).filePath(".calibration-session-lock.json");
        const auto reason = recovery_.begin(marker, Session::RecordingOrigin::Sky, session_directory_);
        if (!reason.isEmpty()) {
            if (errorMessage) *errorMessage = reason;
            return false;
        }
        QSaveFile file(QDir(session_directory_).filePath("calibration_snapshot.json"));const auto bytes=QJsonDocument(calibration_snapshot_).toJson(QJsonDocument::Compact);
        if(!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit()) {
            if(errorMessage)*errorMessage=QStringLiteral("无法写入 Sky Session 定标快照");return false;
        }
        concentration_file_.setFileName(QDir(session_directory_).filePath("calibration_concentrations.jsonl"));
        // History opens this companion even when no concentration rows were selected.
        if(!concentration_file_.open(QIODevice::WriteOnly)){if(errorMessage)*errorMessage=concentration_file_.errorString();return false;}
    }
    Ppk::PpkConfig ppkConfig;
    ppkConfig.imuToAntennaBodyM = imu_to_main_antenna_body_m_;
    if(!Ppk::PpkProcessor::saveConfig(session_directory_,ppkConfig,errorMessage))return false;
    const VaporView::Session::SessionPackageLayout& packageLayout = initResult.layout;
    session_metadata_filename_ = VaporView::Session::sessionPackageFilePath(session_directory_, packageLayout.manifestPath);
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
    native_tcp_frame_seen_ = false;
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
        const bool adc = record.kind == SessionRawDat::kRecordTypeAdc;
        const auto& layout = record.layout;
        quint64 sequence;
        if (!record.bytes.isEmpty()) {
            SessionRawDat::RawRecordHeader header;
            header.hostTimestampUs = record.timestamp; header.sourceId = SessionRawDat::kSourceWaveform;
            header.recordType = record.kind;
            sequence = raw_waveform_record_count_ + harmonic_writer_->count.load();
            header.sequence = sequence;
            RecordingOutputDevice output(*storage_, waveform_raw_file_);
            if (!SessionRawDat::writeRecord(output, header, record.bytes)) return false;
            ++harmonic_writer_->count;
            if (adc) return true;
            ++harmonic_writer_->harmonicCount;
            harmonic_writer_->points.store(layout.originalPoints);
        } else {
            sequence = harmonic_writer_->derivedSequence++;
        }
        if (!record.feature) return true;
        if (selection_.concentration && !calibration_snapshot_.isEmpty()) {
            const auto value = Session::calculateRuntimeConcentration(calibration_snapshot_["runtime"].toObject(),
                session_directory_, record.timestamp, sequence, layout, *record.feature);
            const auto bytes=QJsonDocument(value).toJson(QJsonDocument::Compact)+'\n';
            if(concentration_file_.write(bytes)!=bytes.size() || !concentration_file_.flush())return false;
        }
        if (!(layout.channel == 0x30 ? selection_.features0 : selection_.features1)) return true;
        const auto row = Session::harmonicFeatureCsv(record.timestamp, sequence, layout, *record.feature);
        if (row.isEmpty() || storage_->write(feature_record_file_, row.constData(), row.size()) != row.size() ||
            !storage_->flush(feature_record_file_)) return false;
        ++harmonic_writer_->featureCount;
        return true;
    });
    recordFpgaBoundary(QStringLiteral("connected"));
    if (!harmonic_writer_->drain()) markStorageFailure();
    if (!writeSessionMetadata(QString(), errorMessage) || storage_failed_)
    {
        recording_state_ = 0;
        closeFiles();
        return false;
    }
    abandonStart.dismiss();
    return !storage_failed_;
}

void SkySessionRecorder::pause()
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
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
    if (isRecording()) recordFpgaBoundary(QStringLiteral("stop"));
    recording_elapsed_ms_ = recordingElapsedMs();
    active_segment_timer_.invalidate();
    recording_end_time_us_ = nowUs();
    closeFiles();
    const bool metadataWritten = writeSessionMetadata(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
                                                      errorMessage);
    recording_state_ = 0;
    calibration_snapshot_={};
    recovery_.finish();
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
    if (!selection_.logs) return true;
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
    epsilon.system_status_bits = VaporView::EpsilonProtocol::systemStatus(data.status_bits);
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
    if (!selection_.navigationStatus) return true;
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
    if (!selection_.sensors) return;
    if (!isRecording() || !basic_record_file_.isOpen())
    {
        return;
    }

    EpsilonData resolvedEpsilon = epsilon;
    if (hasEpsilon && resolvedEpsilon.valid)
    {
        resolveEpsilonEcefFromLlh(resolvedEpsilon);
    }

    const QByteArray row = SessionSensorCsv::formatRow(
        hostTimeUs,
        epsilonHostTimeUs,
        resolvedEpsilon,
        hasEpsilon && resolvedEpsilon.valid,
        ptb,
        hasPtb && ptb.valid,
        hc2a,
        hasHc2a && hc2a.valid,
        lidar,
        hasLidar && lidar.valid).toUtf8();
    if (storage_->write(basic_record_file_, row.constData(), row.size()) != row.size()) {
        markStorageFailure();
        return;
    }
    ++telemetry_row_count_;
}

void SkySessionRecorder::recordWaveformFeature(const WaveformFeature& feature)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!selection_.tcpPeaks) return;
    if (!isRecording() ||
        !feature_record_file_.isOpen() ||
        !isTimestampInsideRecordingWindow(feature.host_time_us,
                                          recording_start_time_us_,
                                          recording_end_time_us_))
    {
        return;
    }
    const QByteArray row = QByteArray::number(feature.host_time_us) + ','
        + QByteArray::number(feature.epsilon_time_us) + ','
        + QByteArray::number(feature.original_point_count) + ','
        + QByteArray::number(feature.search_start_index) + ','
        + QByteArray::number(feature.search_end_index) + ','
        + QByteArray::number(feature.channel_id) + ','
        + QByteArray::number(feature.peak, 'f', 6) + ','
        + QByteArray::number(feature.mean, 'f', 6) + ','
        + QByteArray::number(feature.rms, 'f', 6) + ','
        + QByteArray::number(feature.peak_index, 'f', 6) + ','
        + QByteArray::number(feature.peak_x, 'f', 6) + ','
        + QByteArray::number(feature.min_value, 'f', 6) + ','
        + QByteArray::number(feature.max_value, 'f', 6) + ','
        + QByteArray::number(feature.quality_flags) + ",tcp,harmonic,,,,,\n";
    std::unique_lock<std::mutex> filesLock(files_mutex_);
    const bool failed = storage_->write(feature_record_file_, row.constData(), row.size()) != row.size();
    filesLock.unlock();
    if (failed) { markStorageFailure(); return; }
    ++waveform_feature_count_;
}

void SkySessionRecorder::recordTemperatureControllerStatus(quint64 hostTimeUs, const TemperatureControllerData& data)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!selection_.laserStatus) return;
    if (!isRecording() || !temperature_controller_record_file_.isOpen())
    {
        return;
    }

    QStringList row;
    row.reserve(34);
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
    VaporView::Session::appendTec103Fields(row, data);

    const QByteArray bytes = encodeCsvRow(row);
    if (storage_->write(temperature_controller_record_file_, bytes.constData(), bytes.size()) != bytes.size()) {
        markStorageFailure();
        return;
    }
    ++temperature_controller_count_;
}

void SkySessionRecorder::recordAi8TemperatureControllerStatus(
    quint64 hostTimeUs,
    const Ai8TemperatureControllerProtocol::LiveData& data)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!selection_.ai8Status) return;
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

    const QByteArray bytes = encodeCsvRow(row);
    if (storage_->write(ai8_temperature_controller_record_file_, bytes.constData(), bytes.size()) != bytes.size()) {
        markStorageFailure();
        return;
    }
    ++ai8_temperature_controller_count_;
}

void SkySessionRecorder::recordWaveformSnapshot(quint64 hostTimeUs,
                                                quint64 epsilonTimeUs,
                                                const QVector<float>& rawSamples,
                                                const QVector<float>& harmonicSamples)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    Q_UNUSED(epsilonTimeUs);
    if ((!selection_.tcpWave && !selection_.tcpPeaks) || !isRecording() || (rawSamples.isEmpty() && harmonicSamples.isEmpty()) || native_tcp_frame_seen_)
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
    if (selection_.observations && isRecording() && packetId == 0x50 && !ppk_attitudes_.appendSystemState(session_directory_, hostTimeUs, frame))
        markStorageFailure();
    if (!selection_.rawEpsilon) return;
    const auto filtered = Ppk::filteredStatusFrame(frame.constData(), frame.size());
    writeRawRecord(navigation_raw_file_,
                   raw_navigation_record_count_,
                   SessionRawDat::kSourceNavigation,
                   packetId,
                   serialNumber,
                   hostTimeUs,
                   filtered.empty() ? frame.constData() : reinterpret_cast<const char *>(filtered.data()),
                   frame.size());
}

void SkySessionRecorder::recordEpsilonObservationEpoch(const QByteArray& encodedEpoch)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!selection_.observations) return;
    if (!isRecording()) return;
    Ppk::RawSatelliteEpoch epoch;
    if (!Ppk::decodeEpoch(encodedEpoch, epoch) || !ppk_observations_.append(session_directory_, epoch))
        markStorageFailure();
}

void SkySessionRecorder::recordRawPtbResponse(quint64 hostTimeUs, const QByteArray& response)
{
    std::lock_guard<std::recursive_mutex> recordingLock(recording_mutex_);
    if (!selection_.rawPtb) return;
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
    if (!selection_.rawHc2a) return;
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
    if (!selection_.rawLidar) return;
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
    if (!selection_.rawLaser) return;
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
    if (!selection_.rawAi8) return;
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
        native_tcp_frame_seen_ = true;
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

    if (!selection_.tcpWave) {
        if (selection_.tcpPeaks) appendTcpWavePeakIndexLine(hostTimeUs, harmonicPayload, floatEncoding);
        return selection_.tcpPeaks;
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

    if (selection_.tcpPeaks) appendTcpWavePeakIndexLine(hostTimeUs, harmonicPayload, floatEncoding);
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

    const QByteArray row = QByteArray::number(hostTimeUs) + ','
        + peakValueCsvText(summary.value).toUtf8() + ','
        + QByteArray::number(summary.index) + ','
        + QByteArray::number(summary.point_count) + ",0,0\n";
    const bool failed = storage_->write(waveform_peaks_file_, row.constData(), row.size()) != row.size();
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
    const quint64 fpgaFrames = harmonic_writer_ ? harmonic_writer_->count.load() : 0;
    manifest.waveformFileCount = fpgaFrames ? 1 : waveform_file_count_;
    if (fpga_recording_enabled_) {
        manifest.waveformProcessing = Session::harmonicProcessingMetadata();
        if (harmonic_writer_) manifest.waveformProcessing.insert("continuity", harmonic_writer_->continuity.statistics());
        manifest.waveformValueType = QStringLiteral("per_record_int32_or_float64");
        manifest.waveformPointsPerFrame = 0;
    }
    if (!selection_.all()) {
        manifest.waveformProcessing.insert("recording_selection", selection_.toJson());
        manifest.waveformProcessing.insert("waveform_sequence_rule", "DAT sequence or 2^63 + zero-based derived-only cycle ordinal");
    }
    manifest.capture.telemetryTransport = telemetry_transport_;
    manifest.capture.telemetryEndpoint = telemetry_endpoint_;
    manifest.capture.telemetryPort = telemetry_port_;
    manifest.capture.telemetryBaud = telemetry_baud_ > 0 ? QString::number(telemetry_baud_) : QString();
    manifest.counts.sensorRows = telemetry_row_count_;
    manifest.counts.navigationStatusRows = navigation_status_rows_;
    manifest.counts.laserTemperatureControllerRows = temperature_controller_count_;
    manifest.counts.systemTemperatureControllerRows = ai8_temperature_controller_count_;
    manifest.counts.waveformFrames = raw_waveform_record_count_ + fpgaFrames;
    manifest.counts.waveformFeatureRows = waveform_feature_count_ + (harmonic_writer_ ? harmonic_writer_->featureCount.load() : 0);
    manifest.counts.eventRows = event_row_count_;
    manifest.counts.errorRows = error_row_count_;
    manifest.rawRecords.navigation = raw_navigation_record_count_;
    manifest.rawRecords.pressure = raw_pressure_record_count_;
    manifest.rawRecords.temperatureHumidity = raw_temperature_humidity_record_count_;
    manifest.rawRecords.distance = raw_distance_record_count_;
    manifest.rawRecords.waveform = raw_waveform_record_count_ + fpgaFrames;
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
