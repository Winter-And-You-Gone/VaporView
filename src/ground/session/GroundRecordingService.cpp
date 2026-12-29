#include "shared/session/Tec103Session.h"
#include "ground/session/GroundRecordingService.h"
#include "ground/session/SessionCalibrationPolicy.h"
#include "ppk/PpkProcessor.h"
#include "EpsilonRawSatellite.h"
#include "ppk/ObservationStore.h"
#include "ppk/AttitudeStore.h"

#include "ground/session/RecordingSessionLayout.h"
#include "shared/session/SessionDeviceConfig.h"
#include "shared/session/SessionManifest.h"
#include "shared/session/SessionPackageInitializer.h"
#include "shared/session/SessionPackageLayout.h"
#include "shared/session/SessionSensorCsv.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/session/RecordingStorage.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/FpgaRecordingContinuity.h"
#include "FpgaHarmonics.h"
#include <QJsonDocument>
#include "shared/concurrency/BoundedByteQueue.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include "shared/config/SettingsWriteBarrier.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace VaporView::Ground::Session
{
namespace
{

constexpr qint64 kTcpRecordingStatusRefreshMs = 500;
constexpr quint64 kTcpRawRecordQueueWarningBytes = 32ULL * 1024ULL * 1024ULL;
constexpr quint64 kTcpRawRecordQueueMaxBytes = 256ULL * 1024ULL * 1024ULL;
constexpr qint64 kTcpRawRecordQueueWarningIntervalMs = 5000;
constexpr quint64 kDeviceRawRecordQueueWarningBytes = 2ULL * 1024ULL * 1024ULL;
constexpr quint64 kDeviceRawRecordQueueMaxBytes = 8ULL * 1024ULL * 1024ULL;
constexpr qint64 kDeviceRawRecordQueueWarningIntervalMs = 5000;
using VaporView::Session::RecordingSelection;
constexpr quint64 kDerivedSequenceBase = quint64(1) << 63;

struct TcpWavePeakSummary
{
    float value = std::numeric_limits<float>::quiet_NaN();
    int index = -1;
    quint32 pointCount = 0;
};

struct TcpRawRecord
{
    VaporView::Session::HarmonicLayout harmonic;
    TcpWavePeakSummary tcpPeak;
    bool writeWave = true;
    bool writeFeature = false;
    std::optional<FpgaWave::NormalizedFeature> normalizedFeature;
    quint64 timestampUs = 0;
    quint32 flags = 0;
    quint16 recordType = SessionRawDat::kRecordTypeWaveformPayload;
    QByteArray payload;

    quint64 queuedBytes() const { return sizeof(*this) + payload.size(); }
};

struct DeviceRawRecord
{
    quint64 timestampUs = 0;
    quint16 sourceId = 0;
    quint16 recordType = 0;
    quint32 flags = 0;
    QByteArray payload;
    std::optional<TemperatureControllerData> temperatureController;
};

QString timestampUtc()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString sessionDirectoryTimestamp()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
}

TcpWavePeakSummary summarizeTcpWavePeakSamples(const char *samples,
                                               qsizetype byteCount,
                                               TcpFloatEncoding encoding)
{
    TcpWavePeakSummary summary;
    if (!samples || byteCount <= 0 || byteCount % static_cast<qsizetype>(sizeof(float)) != 0)
    {
        return summary;
    }

    const qsizetype sampleCount = byteCount / static_cast<qsizetype>(sizeof(float));
    summary.pointCount = static_cast<quint32>(std::min<quint64>(
        static_cast<quint64>(sampleCount),
        static_cast<quint64>(std::numeric_limits<quint32>::max())));
    const TcpFloatEncoding effectiveEncoding = encoding == TcpFloatEncoding::Unknown
        ? autoDetectTcpFloatEncoding(QByteArray::fromRawData(samples, std::min<qsizetype>(byteCount, 1024 * sizeof(float))))
        : encoding;

    bool hasPeak = false;
    float peakValue = std::numeric_limits<float>::lowest();
    const int scanCount = static_cast<int>(std::min<quint64>(
        static_cast<quint64>(sampleCount),
        static_cast<quint64>(std::numeric_limits<int>::max())));
    for (int index = 0; index < scanCount; ++index)
    {
        const float value = decodeTcpFloatSample(
            samples + index * static_cast<int>(sizeof(float)),
            effectiveEncoding);
        if (!std::isfinite(value))
        {
            continue;
        }
        if (!hasPeak || value > peakValue)
        {
            hasPeak = true;
            peakValue = value;
            summary.index = index;
        }
    }
    if (hasPeak)
    {
        summary.value = peakValue;
    }
    return summary;
}

TcpWavePeakSummary summarizeTcpWavePeakRecordPayload(const QByteArray& payload, quint32 flags)
{
    SessionRawDat::WaveformPayloadLayout layout;
    if (!SessionRawDat::parseWaveformPayloadLayout(
            QByteArrayView(payload).first(std::min(
                payload.size(),
                static_cast<qsizetype>(SessionRawDat::kWaveformPayloadPrefixSize))),
            static_cast<quint32>(payload.size()),
            &layout) ||
        layout.harmonicSize == 0 ||
        layout.harmonicSize % static_cast<quint32>(sizeof(float)) != 0)
    {
        return {};
    }

    return summarizeTcpWavePeakSamples(
        payload.constData() + layout.harmonicOffset,
        static_cast<qsizetype>(layout.harmonicSize),
        tcpFloatEncodingFromRawDatFlags(flags));
}

QString peakValueCsvText(float value)
{
    return std::isfinite(value)
        ? QString::number(static_cast<double>(value), 'g', 9)
        : QString();
}

VaporView::Session::DeviceConnectionConfig sessionDeviceConnectionConfig(
    const GroundRecordingSerialConfig& config)
{
    VaporView::Session::DeviceConnectionConfig result;
    result.port = config.port;
    result.baud = config.baud;
    result.rateHz = config.rateHz;
    result.slaveAddress = config.slaveAddress;
    result.configured = !config.port.trimmed().isEmpty();
    return result;
}

QString applicationSoftwareVersion()
{
    return QCoreApplication::applicationVersion().isEmpty()
        ? QStringLiteral("dev")
        : QCoreApplication::applicationVersion();
}

RecordingSessionLayout groundLayoutFromPackage(const VaporView::Session::SessionPackageInitResult& init)
{
    const auto& packageLayout = init.layout;
    RecordingSessionLayout layout;
    layout.sessionName = init.sessionName;
    layout.sessionDirectory = init.sessionDirectory;
    layout.sensorSummaryFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.sensorSummaryCsvPath);
    layout.navigationStatusFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.navigationStatusCsvPath);
    layout.laserTemperatureControllerFilename = VaporView::Session::sessionPackageFilePath(
        init.sessionDirectory,
        packageLayout.laserTemperatureControllerCsvPath);
    layout.systemTemperatureControllerFilename = VaporView::Session::sessionPackageFilePath(
        init.sessionDirectory,
        packageLayout.systemTemperatureControllerCsvPath);
    layout.waveformFeaturesFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.waveformFeaturesCsvPath);
    layout.navigationRawFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.navigationRawPath);
    layout.pressureRawFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.pressureRawPath);
    layout.temperatureHumidityRawFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.temperatureHumidityRawPath);
    layout.distanceRawFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.distanceRawPath);
    layout.waveformRawFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.waveformRawPath);
    layout.laserTemperatureControllerRawFilename = VaporView::Session::sessionPackageFilePath(
        init.sessionDirectory,
        packageLayout.laserTemperatureControllerRawPath);
    layout.systemTemperatureControllerRawFilename = VaporView::Session::sessionPackageFilePath(
        init.sessionDirectory,
        packageLayout.systemTemperatureControllerRawPath);
    layout.waveformPeaksFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.waveformPeaksCsvPath);
    layout.rawDatDocumentFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.rawFormatDocumentPath);
    layout.sessionMetadataFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.manifestPath);
    layout.eventLogFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.eventLogPath);
    layout.errorLogFilename = VaporView::Session::sessionPackageFilePath(init.sessionDirectory, packageLayout.errorLogPath);
    return layout;
}

}  // namespace

class GroundRecordingService::Impl
{
public:
    explicit Impl(std::shared_ptr<VaporView::RecordingStorage> suppliedStorage)
        : storage(suppliedStorage ? std::move(suppliedStorage) : std::make_shared<VaporView::RecordingStorage>())
        , steadyClockAnchor(std::chrono::steady_clock::now())
        , systemClockAnchor(std::chrono::system_clock::now())
    {
    }

    ~Impl()
    {
        stop();
    }

    bool start(const GroundRecordingOptions& requestedOptions,
               GroundRecordingStartError *startError,
               QString *errorMessage)
    {
        if (startError) *startError = GroundRecordingStartError::None;
        if (isSessionOpen())
        {
            if (writeFailed.load())
            {
                if (errorMessage) *errorMessage = QStringLiteral("Recording has a storage failure; stop this session before starting another.");
                return false;
            }
            if (!paused.load())
            {
                return true;
            }
            navigationStatusGate.reset();
            startWorkers();
            notifyStatus();
            return true;
        }

        options = requestedOptions;
        QJsonObject calibrationSnapshot;
        bool calibrationBound = false, calibrationPrepared = false;
        const auto rollbackCalibration = qScopeGuard([&] {
            if (calibrationPolicy && calibrationPrepared && !calibrationBound) calibrationPolicy->finish();
        });
        if (calibrationPolicy && !calibrationPolicy->prepare(calibrationSnapshot, errorMessage)) return false;
        calibrationPrepared = bool(calibrationPolicy);
        writeFailed.store(false);
        storageFailureReported.store(false);
        options.exportRateHz = std::clamp(options.exportRateHz, 1, 200);
        const QString sessionName = QStringLiteral("session_%1").arg(sessionDirectoryTimestamp());

        sessionStartTimeUtc = timestampUtc();
        sessionStartTimeUs = GroundRecordingService::currentTimestampUs();
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            activeSegmentTimer.start();
        }

        VaporView::Session::SessionPackageInitOptions initOptions;
        initOptions.origin = VaporView::Session::RecordingOrigin::Ground;
        initOptions.sessionName = sessionName;
        initOptions.outputDirectory = options.baseDirectory;
        initOptions.softwareVersion = applicationSoftwareVersion();
        initOptions.startTimeUtc = sessionStartTimeUtc;
        initOptions.startTimeUs = sessionStartTimeUs;
        initOptions.sensorExportRateHz = options.exportRateHz;
        initOptions.otherDevicesExportRateHz = options.exportRateHz;
        initOptions.waveformExportRateHz = 0;
        initOptions.waveformPointsPerFrame = 0;
        initOptions.capture.telemetryTransport = QStringLiteral("tcp_wave");
        initOptions.capture.telemetryEndpoint = options.deviceConfig.waveformHost;
        initOptions.capture.telemetryPort = QString::number(options.deviceConfig.waveformPort);
        if (options.selection.fpgaSnapshots) initOptions.deviceConfig.fpgaConfiguration = options.fpgaConfiguration;
        if (!options.fpgaConfiguration.isEmpty())
            initOptions.deviceConfig.waveformProcessing = VaporView::Session::harmonicProcessingMetadata();
        initOptions.deviceConfig.waveformHost = options.deviceConfig.waveformHost;
        initOptions.deviceConfig.waveformPort = options.deviceConfig.waveformPort;
        initOptions.deviceConfig.epsilon = sessionDeviceConnectionConfig(options.deviceConfig.epsilon);
        initOptions.deviceConfig.ptb = sessionDeviceConnectionConfig(options.deviceConfig.ptb);
        initOptions.deviceConfig.hc2a = sessionDeviceConnectionConfig(options.deviceConfig.hc2a);
        initOptions.deviceConfig.lidar = sessionDeviceConnectionConfig(options.deviceConfig.lidar);
        initOptions.deviceConfig.laserTemperatureController =
            sessionDeviceConnectionConfig(options.deviceConfig.laserTemperatureController);
        initOptions.deviceConfig.systemTemperatureController =
            sessionDeviceConnectionConfig(options.deviceConfig.systemTemperatureController);

        const VaporView::Session::SessionPackageInitResult initResult =
            VaporView::Session::initializeSessionPackage(initOptions);
        if (!initResult.success)
        {
            if (startError) *startError = GroundRecordingStartError::CreateSessionLayout;
            if (errorMessage) *errorMessage = initResult.error;
            return false;
        }
        layout = groundLayoutFromPackage(initResult);
        if (calibrationPolicy) {
            const auto path=QDir(layout.sessionDirectory).filePath("calibration_snapshot.json");
            QSaveFile file(path);const auto bytes=QJsonDocument(calibrationSnapshot).toJson(QJsonDocument::Compact);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit() ||
                !calibrationPolicy->bindSession(layout.sessionDirectory,errorMessage)) {
                if(startError)*startError=GroundRecordingStartError::WriteSessionMetadata;
                if(errorMessage && errorMessage->isEmpty())*errorMessage=QStringLiteral("无法保存 Session 定标快照");
                return false;
            }
            // Snapshot readers open the companion JSONL even when it has zero rows.
            concentrationFile=std::make_unique<QFile>(QDir(layout.sessionDirectory).filePath("calibration_concentrations.jsonl"));
            if(!concentrationFile->open(QIODevice::WriteOnly)) {
                if(errorMessage)*errorMessage=concentrationFile->errorString();return false;
            }
        }
        Ppk::PpkConfig ppkConfig;
        ppkConfig.imuToAntennaBodyM = options.imuToMainAntennaBodyM;
        if(!Ppk::PpkProcessor::saveConfig(layout.sessionDirectory,ppkConfig,errorMessage))
        {
            if(startError)*startError=GroundRecordingStartError::WriteSessionMetadata;
            return false;
        }

        sensorSummaryFile = std::make_unique<QFile>(layout.sensorSummaryFilename);
        navigationStatusFile = std::make_unique<QFile>(layout.navigationStatusFilename);
        temperatureControllerFile = std::make_unique<QFile>(layout.laserTemperatureControllerFilename);
        ai8TemperatureControllerFile = std::make_unique<QFile>(layout.systemTemperatureControllerFilename);
        waveformFeaturesFile = std::make_unique<QFile>(layout.waveformFeaturesFilename);
        eventLogFile = std::make_unique<QFile>(layout.eventLogFilename);
        errorLogFile = std::make_unique<QFile>(layout.errorLogFilename);
        waveformPeaksFile = std::make_unique<QFile>(layout.waveformPeaksFilename);
        if (!navigationStatusFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append) ||
            !sensorSummaryFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !temperatureControllerFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !ai8TemperatureControllerFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !waveformFeaturesFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !eventLogFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !errorLogFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !waveformPeaksFile->open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate) ||
            !openRawFile(navigationRawFile, layout.navigationRawFilename, SessionRawDat::kSourceNavigation) ||
            !openRawFile(pressureRawFile, layout.pressureRawFilename, SessionRawDat::kSourcePressure) ||
            !openRawFile(temperatureHumidityRawFile, layout.temperatureHumidityRawFilename, SessionRawDat::kSourceTemperatureHumidity) ||
            !openRawFile(distanceRawFile, layout.distanceRawFilename, SessionRawDat::kSourceDistance) ||
            !openRawFile(waveformRawFile, layout.waveformRawFilename, SessionRawDat::kSourceWaveform) ||
            !openRawFile(laserTemperatureControllerRawFile,
                         layout.laserTemperatureControllerRawFilename,
                         SessionRawDat::kSourceLaserTemperatureController) ||
            !openRawFile(systemTemperatureControllerRawFile,
                         layout.systemTemperatureControllerRawFilename,
                         SessionRawDat::kSourceSystemTemperatureController))
        {
            if (startError) *startError = GroundRecordingStartError::OpenSessionFiles;
            if (errorMessage) *errorMessage = QStringLiteral("failed to open session files");
            closeFiles();
            resetFiles();
            layout = {};
            return false;
        }

        resetCurrentCounts();
        {
            VaporView::RecordingOutputDevice output(*storage, *eventLogFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << VaporView::Session::eventLogCsvHeader();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        {
            VaporView::RecordingOutputDevice output(*storage, *waveformPeaksFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << VaporView::Session::waveformPeaksCsvHeader();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        {
            VaporView::RecordingOutputDevice output(*storage, *sensorSummaryFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << SessionSensorCsv::header();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        {
            VaporView::RecordingOutputDevice output(*storage, *temperatureControllerFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << VaporView::Session::laserTemperatureControllerCsvHeader();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        {
            VaporView::RecordingOutputDevice output(*storage, *ai8TemperatureControllerFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << VaporView::Session::systemTemperatureControllerCsvHeader();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        {
            VaporView::RecordingOutputDevice output(*storage, *waveformFeaturesFile);
            QTextStream out(&output);
            out.setEncoding(QStringConverter::Utf8);
            out << VaporView::Session::waveformFeaturesCsvHeader();
            out.flush();
            if (out.status() != QTextStream::Ok) markWriteFailure();
        }
        if (writeFailed.load())
        {
            if (startError) *startError = GroundRecordingStartError::OpenSessionFiles;
            if (errorMessage) *errorMessage = QStringLiteral("failed to write session headers");
            closeFiles();
            writeSessionMetadata();
            resetFiles();
            layout = {};
            return false;
        }
        QString metadataError;
        if (!writeSessionMetadata(QString(), &metadataError))
        {
            if (startError) *startError = GroundRecordingStartError::WriteSessionMetadata;
            if (errorMessage) *errorMessage = metadataError;
            closeFiles();
            resetFiles();
            layout = {};
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(filesMutex);
            fileSessionDirectory = layout.sessionDirectory;
        }
        {
            std::lock_guard<std::mutex> lock(warningSessionMutex);
            warningSessionDirectory = layout.sessionDirectory;
        }
        startWorkers();
        calibrationBound = true;
        notifyStatus();
        return true;
    }

    bool enqueueFpgaSnapshot(quint64 timestamp, QJsonObject snapshot)
    {
        std::lock_guard<std::mutex> admission(admissionMutex);
        if (!workerRunning.load() || paused.load() || writeFailed.load()) return false;
        return enqueueFpgaSnapshotLocked(timestamp, std::move(snapshot));
    }

    bool enqueueFpgaSnapshotLocked(quint64 timestamp, QJsonObject snapshot)
    {
        if (VaporView::Session::startsFpgaSegment(snapshot)) {
            ++fpgaSegment; fpgaSegmentStartUs.store(VaporView::Session::harmonicReceptionTimeUs());
        }
        // Snapshots can be omitted, but boundaries still separate cycles.
        fpgaSeen.store(true);
        if (!options.selection.fpgaSnapshots) return true;
        snapshot.insert("segment_id", QString::number(fpgaSegment.load()));
        snapshot.insert("waveform_processing", VaporView::Session::harmonicProcessingMetadata());
        DeviceRawRecord record;
        record.timestampUs = timestamp;
        record.sourceId = SessionRawDat::kSourceFpga;
        record.payload = QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
        const auto size = quint64(record.payload.size());
        const auto result = deviceRawQueue.push(std::move(record), size);
        if (result.status != VaporView::BoundedByteQueue<DeviceRawRecord>::PushStatus::Enqueued) {
            markWriteFailure(); return false;
        }
        return true;
    }

    void writeFpgaRecord(const DeviceRawRecord& record)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        if (writeFailed.load() || !eventLogFile || !eventLogFile->isOpen()) return;
        const QString message = QStringLiteral("fpga.snapshot ") + QString::fromUtf8(record.payload);
        const QByteArray row = (SessionSensorCsv::escape(timestampUtc()) + ',' +
            QString::number(record.timestampUs) + ",INFO," + SessionSensorCsv::escape(message) + '\n').toUtf8();
        if (storage->write(*eventLogFile, row.constData(), row.size()) != row.size()) markWriteFailure();
        else ++eventRows;
    }

    bool pause()
    {
        if (!isSessionOpen() || paused.load())
        {
            return false;
        }
        stopWorkers(true);
        if (!writeSessionMetadata())
        {
            warn(GroundRecordingWarning::MetadataUpdateFailed, 0);
        }
        notifyStatus();
        return true;
    }

    GroundRecordingStopSummary stop()
    {
        GroundRecordingStopSummary summary;
        summary.hadOpenSession = isSessionOpen();
        stopWorkers();
        if (!summary.hadOpenSession)
        {
            notifyStatus();
            return summary;
        }

        summary.sessionDirectory = layout.sessionDirectory;
        summary.sensorRows = sensorRows.load();
        summary.waveformFrames = waveformFrames.load();
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            lastStatus = currentStatus();
            lastStatus.sessionOpen = false;
            lastStatus.active = false;
            lastStatus.paused = false;
        }

        closeFiles();
        const bool metadataWritten = writeSessionMetadata(timestampUtc());
        if (!metadataWritten) markWriteFailure();
        summary.writeFailed = writeFailed.load();
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            lastStatus.writeFailed = summary.writeFailed;
        }
        if (!metadataWritten) warn(GroundRecordingWarning::MetadataUpdateFailed, 0);
        resetFiles();
        concentrationFile.reset();
        if(calibrationPolicy)calibrationPolicy->finish();
        resetCurrentCounts();
        {
            std::lock_guard<std::mutex> lock(warningSessionMutex);
            warningSessionDirectory.clear();
        }
        layout = {};
        sessionStartTimeUtc.clear();
        sessionStartTimeUs = 0;
        notifyStatus(&summary.sessionDirectory);
        return summary;
    }

    GroundRecordingStatus status() const
    {
        std::lock_guard<std::mutex> lock(statusSnapshotMutex);
        return isSessionOpen() ? currentStatus() : lastStatus;
    }

    // The caller holds statusSnapshotMutex. Layout is published with sessionOpenFlag.
    GroundRecordingStatus currentStatus() const
    {
        GroundRecordingStatus result;
        result.writeFailed = writeFailed.load();
        result.sessionOpen = isSessionOpen();
        result.paused = paused.load();
        result.active = workerRunning.load() && !result.paused && !result.writeFailed;
        result.sessionName = layout.sessionName;
        result.sessionDirectory = layout.sessionDirectory;
        result.recordingElapsedMs = result.paused ? recordingElapsedMs : elapsedRecordingMs();
        result.sensorRows = sensorRows.load();
        result.waveformFrames = waveformFrames.load();
        result.rawNavigationRecords = rawNavigationRecordCount.load();
        result.rawPressureRecords = rawPressureRecordCount.load();
        result.rawTemperatureHumidityRecords = rawTemperatureHumidityRecordCount.load();
        result.rawDistanceRecords = rawDistanceRecordCount.load();
        result.rawWaveformRecords = rawWaveformRecordCount.load();
        result.rawLaserTemperatureControllerRecords = rawLaserTemperatureControllerRecordCount.load();
        result.rawSystemTemperatureControllerRecords = rawSystemTemperatureControllerRecordCount.load();
        result.fpgaStatistics = {{"format", "harmonics_v1"}, {"waveform_frames", QString::number(harmonicWaveCount.load())},
            {"adc_frames", QString::number(adcWaveCount.load())},
            {"continuity", fpgaContinuity.statistics()},
            {"waveform_points", int(waveformPointsPerFrame.load())},
            {"normalized_features", QString::number(harmonicFrameCount.load())}};
        return result;
    }

    bool isSessionOpen() const
    {
        return sessionOpenFlag.load();
    }

    bool recordRaw(bool RecordingSelection::*selected,
                   quint16 sourceId,
                   quint16 recordType,
                   quint32 flags,
                   quint64 timestampUs,
                   const void *data,
                   size_t size)
    {
        std::lock_guard<std::mutex> admission(admissionMutex);
        if (!workerRunning.load() || writeFailed.load()) return false;
        const bool attitude = sourceId == SessionRawDat::kSourceNavigation && recordType == 0x50 &&
                              options.selection.observations;
        if (!(options.selection.*selected) && !attitude) return true;
        if (size > static_cast<size_t>(std::numeric_limits<int>::max()) ||
            size > static_cast<size_t>(std::numeric_limits<quint32>::max()) ||
            (size > 0 && !data))
        {
            return false;
        }

        DeviceRawRecord record;
        record.timestampUs = timestampUs;
        record.sourceId = sourceId;
        record.recordType = recordType;
        record.flags = flags;
        if (size > 0)
        {
            record.payload = QByteArray(reinterpret_cast<const char *>(data), static_cast<int>(size));
        }

        return enqueueDeviceRecord(std::move(record), static_cast<quint64>(size));
    }

    bool recordTemperatureControllerStatus(quint64 timestampUs, const TemperatureControllerData& data)
    {
        std::lock_guard<std::mutex> admission(admissionMutex);
        if (!workerRunning.load() || paused.load() || writeFailed.load()) return false;
        if (!options.selection.laserStatus) return true;
        DeviceRawRecord record;
        record.timestampUs = timestampUs;
        record.temperatureController = data;
        return enqueueDeviceRecord(std::move(record), sizeof(data) + data.error_message.size());
    }

    bool enqueueDeviceRecord(DeviceRawRecord record, quint64 bytes)
    {
        const auto result = deviceRawQueue.push(std::move(record), bytes);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (result.status == VaporView::BoundedByteQueue<DeviceRawRecord>::PushStatus::Full)
        {
            qint64 lastWarningMs = lastDeviceQueueWarningMs.load();
            if ((lastWarningMs <= 0 ||
                 nowMs - lastWarningMs >= kDeviceRawRecordQueueWarningIntervalMs) &&
                lastDeviceQueueWarningMs.compare_exchange_strong(lastWarningMs, nowMs))
            {
                warn(GroundRecordingWarning::DeviceRawQueueFull,
                     result.queuedBytes / (1024ULL * 1024ULL));
            }
            return false;
        }
        if (result.status != VaporView::BoundedByteQueue<DeviceRawRecord>::PushStatus::Enqueued)
        {
            return false;
        }
        qint64 lastWarningMs = lastDeviceQueueWarningMs.load();
        if (result.queuedBytes >= kDeviceRawRecordQueueWarningBytes &&
            (lastWarningMs <= 0 ||
             nowMs - lastWarningMs >= kDeviceRawRecordQueueWarningIntervalMs) &&
            lastDeviceQueueWarningMs.compare_exchange_strong(lastWarningMs, nowMs))
        {
            warn(GroundRecordingWarning::DeviceRawQueueBacklog,
                 result.queuedBytes / (1024ULL * 1024ULL));
        }
        return true;
    }

    bool enqueueTcpRawRecord(TcpRawRecord record)
    {
        const quint64 payloadBytes = record.queuedBytes();
        bool enqueued = false;
        GroundRecordingWarning warning = GroundRecordingWarning::TcpQueueBacklog;
        quint64 warningValue = 0;
        bool hasWarning = false;
        {
            std::lock_guard<std::mutex> lock(tcpQueueMutex);
            if (!tcpWorkerRunning)
            {
                return false;
            }

            const quint64 nextBytes = tcpQueueBytes + payloadBytes;
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (nextBytes > kTcpRawRecordQueueMaxBytes)
            {
                ++tcpDroppedCount;
                if (lastTcpQueueWarningMs <= 0 ||
                    nowMs - lastTcpQueueWarningMs >= kTcpRawRecordQueueWarningIntervalMs)
                {
                    lastTcpQueueWarningMs = nowMs;
                    warning = GroundRecordingWarning::TcpQueueFull;
                    warningValue = tcpQueueBytes / (1024ULL * 1024ULL);
                    hasWarning = true;
                }
            }
            else
            {
                tcpQueueBytes = nextBytes;
                tcpQueue.push_back(std::move(record));
                enqueued = true;
                if (nextBytes >= kTcpRawRecordQueueWarningBytes &&
                    (lastTcpQueueWarningMs <= 0 ||
                     nowMs - lastTcpQueueWarningMs >= kTcpRawRecordQueueWarningIntervalMs))
                {
                    lastTcpQueueWarningMs = nowMs;
                    warningValue = nextBytes / (1024ULL * 1024ULL);
                    hasWarning = true;
                }
            }
        }
        if (hasWarning)
        {
            warn(warning, warningValue);
        }
        if (enqueued)
        {
            tcpQueueCv.notify_one();
        }
        return enqueued;
    }

    bool appendEvent(const QString& level, const QString& message)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        return appendEventUnlocked(level, message);
    }

    bool appendEventUnlocked(const QString& level, const QString& message)
    {
        if (fileSessionDirectory.isEmpty()) return false;
        if (!options.selection.logs) return true;
        if (!eventLogFile || !eventLogFile->isOpen()) return false;
        QTextStream out(eventLogFile.get());
        out.setEncoding(QStringConverter::Utf8);
        out << SessionSensorCsv::escape(timestampUtc()) << ','
            << GroundRecordingService::currentTimestampUs() << ','
            << SessionSensorCsv::escape(level) << ','
            << SessionSensorCsv::escape(message) << '\n';
        out.flush();
        const bool ok = out.status() == QTextStream::Ok && eventLogFile->flush();
        if (ok)
        {
            eventRows.fetch_add(1);
        }
        return ok;
    }

    bool recordNavigationStatus(const VaporView::Session::NavigationStatusRecord& record)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        if (!workerRunning.load() || paused.load() || writeFailed.load()) return false;
        if (!options.selection.navigationStatus) return true;
        if (!navigationStatusFile ||
            !navigationStatusFile->isOpen() || record.timestampUs < sessionStartTimeUs)
            return false;
        if (!navigationStatusGate.accept(record)) return true;
        const QByteArray row = VaporView::Session::navigationStatusCsvRow(record).toUtf8();
        if (storage->write(*navigationStatusFile, row.constData(), row.size()) != row.size() ||
            !storage->flush(*navigationStatusFile))
        {
            markWriteFailure();
            return false;
        }
        navigationStatusRows.fetch_add(1);
        return true;
    }

    bool appendError(const QString& message)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        return appendErrorUnlocked(message);
    }

    bool appendErrorUnlocked(const QString& message)
    {
        if (fileSessionDirectory.isEmpty() || !errorLogFile || !errorLogFile->isOpen())
        {
            return false;
        }
        QTextStream out(errorLogFile.get());
        out.setEncoding(QStringConverter::Utf8);
        out << '[' << timestampUtc() << "] " << message << '\n';
        out.flush();
        const bool ok = out.status() == QTextStream::Ok && errorLogFile->flush();
        if (ok)
        {
            errorRows.fetch_add(1);
        }
        return ok;
    }

    GroundLogAppendResult appendLogRecord(const QString& level, const QString& message,
                                          bool isError, const QString& sessionId)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        GroundLogAppendResult result;
        if (fileSessionDirectory.isEmpty() || (!sessionId.isEmpty() && sessionId != fileSessionDirectory))
        {
            result.skipped = true;
            return result;
        }
        if (!options.selection.logs && !isError) {
            result.skipped = true;
            return result;
        }
        result.eventWritten = appendEventUnlocked(level, message);
        result.errorWritten = !isError || appendErrorUnlocked(message);
        return result;
    }

    quint64 steadyToEpochUs(const std::chrono::steady_clock::time_point& timePoint) const
    {
        if (timePoint == std::chrono::steady_clock::time_point{})
        {
            return 0;
        }
        const auto delta = timePoint - steadyClockAnchor;
        const auto systemPoint = systemClockAnchor +
            std::chrono::duration_cast<std::chrono::system_clock::duration>(delta);
        return static_cast<quint64>(std::chrono::duration_cast<std::chrono::microseconds>(
            systemPoint.time_since_epoch()).count());
    }

    void notifyStatus(const QString *warningSession = nullptr) const
    {
        if (writeFailed.load() && !storageFailureReported.exchange(true))
            warn(GroundRecordingWarning::DataWriteFailed, 0, warningSession);
        if (statusCallback)
        {
            statusCallback();
        }
    }

    void warn(GroundRecordingWarning warning, quint64 value, const QString *sessionOverride = nullptr) const
    {
        if (warningCallback)
        {
            QString session;
            if (sessionOverride)
                session = *sessionOverride;
            else {
                std::lock_guard<std::mutex> lock(warningSessionMutex);
                session = warningSessionDirectory;
            }
            warningCallback(warning, value, session);
        }
    }

private:
    bool openRawFile(std::unique_ptr<QFile>& file, const QString& filename, quint16 sourceId)
    {
        file = std::make_unique<QFile>(filename);
        if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            file.reset();
            return false;
        }

        QString error;
        VaporView::RecordingOutputDevice output(*storage, *file);
        if (!SessionRawDat::writeFileHeader(output, sourceId, &error) || !storage->flush(*file))
        {
            file->close();
            file.reset();
            return false;
        }
        return true;
    }

    bool writeRawRecord(std::unique_ptr<QFile>& file,
                        std::atomic<quint64>& recordCount,
                        quint16 sourceId,
                        quint16 recordType,
                        quint32 flags,
                        quint64 timestampUs,
                        const void *data,
                        size_t size)
    {
        if ((size > 0 && !data) || size > SessionRawDat::kMaxPayloadSize)
        {
            return false;
        }

        std::lock_guard<std::mutex> lock(filesMutex);
        QFile *rawFile = file.get();
        if (!rawFile || !rawFile->isOpen())
        {
            return false;
        }

        const quint64 sequence = recordCount.load(std::memory_order_relaxed);
        SessionRawDat::RawRecordHeader header;
        header.hostTimestampUs = timestampUs;
        header.sourceId = sourceId;
        header.recordType = recordType;
        header.flags = flags;
        header.sequence = sequence;
        const QByteArrayView payload = size > 0
            ? QByteArrayView(static_cast<const char *>(data), static_cast<qsizetype>(size))
            : QByteArrayView();
        if (writeFailed.load()) return false;
        VaporView::RecordingOutputDevice output(*storage, *rawFile);
        if (!SessionRawDat::writeRecord(output, header, payload))
        {
            markWriteFailure();
            return false;
        }
        recordCount.store(sequence + 1, std::memory_order_relaxed);
        return true;
    }

    void writeTemperatureControllerRecord(const DeviceRawRecord& record)
    {
        const auto& data = *record.temperatureController;
        const auto finiteText = [](double value) {
            return std::isfinite(value) ? QString::number(value, 'f', 6) : QString();
        };
        QStringList row;
        row.reserve(34);
        row << QString::number(record.timestampUs) << (data.valid ? QStringLiteral("true") : QStringLiteral("false"))
            << finiteText(data.internal_temperature_c) << QString::number(data.error_code);
        for (const auto& channel : data.channels)
        {
            row << finiteText(channel.target_temperature_c) << finiteText(channel.measured_temperature_c)
                << finiteText(channel.output_percent) << finiteText(channel.output_current_a)
                << (channel.output_enabled ? QStringLiteral("true") : QStringLiteral("false"))
                << QString::number(channel.output_mode) << QString::number(channel.max_output_percent)
                << QString::number(channel.kp) << QString::number(channel.ki) << QString::number(channel.kd);
        }
        VaporView::Session::appendTec103Fields(row, data);

        std::lock_guard<std::mutex> lock(filesMutex);
        if (writeFailed.load() || !temperatureControllerFile || !temperatureControllerFile->isOpen()) return;
        VaporView::RecordingOutputDevice output(*storage, *temperatureControllerFile);
        QTextStream out(&output);
        out.setEncoding(QStringConverter::Utf8);
        out << row.join(',') << '\n';
        out.flush();
        if (out.status() != QTextStream::Ok) markWriteFailure();
        else temperatureControllerRows.fetch_add(1);
    }

    void startWorkers()
    {
        if (workerRunning.load())
        {
            return;
        }
        startTcpWorker();
        startDeviceRawWorker();
        QFile *file = sensorSummaryFile.get();
        {
            std::lock_guard<std::mutex> admission(admissionMutex);
            if (paused.load()) {
                if (fpgaSeen.load()) enqueueFpgaSnapshotLocked(GroundRecordingService::currentTimestampUs(), {{"event", "resume"}});
                else fpgaSegmentStartUs.store(VaporView::Session::harmonicReceptionTimeUs());
            }
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            if (!activeSegmentTimer.isValid()) activeSegmentTimer.start();
            paused.store(false);
            workerRunning.store(true);
            sessionOpenFlag.store(true);
        }
        sensorThread = std::thread([this, file]() {
            preferEfficiencyCoresForRecordingThread();
            const auto writeSample = [this, file] {
                GroundSensorSnapshot snapshot;
                if (sensorSnapshotProvider)
                {
                    snapshot = sensorSnapshotProvider();
                }
                const quint64 recordTimestampUs = GroundRecordingService::currentTimestampUs();
                const QString row = SessionSensorCsv::formatRow(
                    recordTimestampUs,
                    steadyToEpochUs(snapshot.epsilon.timestamp),
                    snapshot.epsilon,
                    snapshot.hasEpsilon,
                    snapshot.ptb,
                    snapshot.hasPtb,
                    snapshot.hc2a,
                    snapshot.hasHc2a,
                    snapshot.lidar,
                    snapshot.hasLidar);
                {
                    std::lock_guard<std::mutex> lock(filesMutex);
                    if (file && file->isOpen() && !writeFailed.load())
                    {
                        VaporView::RecordingOutputDevice output(*storage, *file);
                        QTextStream out(&output);
                        out.setEncoding(QStringConverter::Utf8);
                        out << row;
                        out.flush();
                        if (out.status() == QTextStream::Ok) sensorRows.fetch_add(1);
                        else markWriteFailure();
                    }
                }
            };
            // Keep elapsed time and storage warnings live without sampling disabled sensors.
            const auto period = std::chrono::microseconds(1'000'000 / (options.selection.sensors ? options.exportRateHz : 2));
            auto nextTick = std::chrono::steady_clock::now();
            while (workerRunning.load())
            {
                if (options.selection.sensors) writeSample();
                notifyStatus();
                nextTick += period;
                std::unique_lock<std::mutex> lock(sensorWaitMutex);
                sensorWaitCv.wait_until(lock, nextTick, [this] { return !workerRunning.load(); });
            }
        });
    }

    void stopWorkers(bool pausing = false)
    {
        // Close admission after in-flight enqueues, then let the USB thread
        // reject new records immediately while the writers finish draining.
        {
            std::lock_guard<std::mutex> admission(admissionMutex);
            if (pausing && fpgaSeen.load() && !writeFailed.load())
                enqueueFpgaSnapshotLocked(GroundRecordingService::currentTimestampUs(), {{"event", "pause"}});
            std::lock_guard<std::mutex> statusLock(statusSnapshotMutex);
            std::lock_guard<std::mutex> lock(sensorWaitMutex);
            if (workerRunning.load()) {
                recordingElapsedMs = elapsedRecordingMs();
                activeSegmentTimer.invalidate();
                paused.store(true);
            }
            workerRunning.store(false);
        }
        sensorWaitCv.notify_one();
        if (sensorThread.joinable())
        {
            sensorThread.join();
        }
        stopDeviceRawWorker();
        stopTcpWorker();
        // Drain synchronous navigation writes before publishing totals.
        std::lock_guard<std::mutex> lock(filesMutex);
    }

    void startDeviceRawWorker()
    {
        stopDeviceRawWorker();
        lastDeviceQueueWarningMs.store(0);
        deviceRawQueue.reset(true);
        deviceRawThread = std::thread([this]() {
            preferEfficiencyCoresForRecordingThread();
            DeviceRawRecord record;
            while (deviceRawQueue.waitPop(&record))
            {
                if (record.temperatureController)
                {
                    writeTemperatureControllerRecord(record);
                    continue;
                }
                if (record.sourceId == SessionRawDat::kSourceFpga)
                {
                    writeFpgaRecord(record);
                    continue;
                }
                if (record.sourceId == Ppk::kMsgRawSatellite)
                {
                    Ppk::RawSatelliteEpoch epoch;
                    if (!Ppk::decodeEpoch(record.payload, epoch) ||
                        !ppkObservations.append(layout.sessionDirectory, epoch)) markWriteFailure();
                    continue;
                }
                std::unique_ptr<QFile> *file = nullptr;
                std::atomic<quint64> *recordCount = nullptr;
                switch (record.sourceId)
                {
                case SessionRawDat::kSourceNavigation:
                    file = &navigationRawFile;
                    recordCount = &rawNavigationRecordCount;
                    break;
                case SessionRawDat::kSourcePressure:
                    file = &pressureRawFile;
                    recordCount = &rawPressureRecordCount;
                    break;
                case SessionRawDat::kSourceTemperatureHumidity:
                    file = &temperatureHumidityRawFile;
                    recordCount = &rawTemperatureHumidityRecordCount;
                    break;
                case SessionRawDat::kSourceDistance:
                    file = &distanceRawFile;
                    recordCount = &rawDistanceRecordCount;
                    break;
                case SessionRawDat::kSourceLaserTemperatureController:
                    file = &laserTemperatureControllerRawFile;
                    recordCount = &rawLaserTemperatureControllerRecordCount;
                    break;
                case SessionRawDat::kSourceSystemTemperatureController:
                    file = &systemTemperatureControllerRawFile;
                    recordCount = &rawSystemTemperatureControllerRecordCount;
                    break;
                default:
                    break;
                }

                if (file && recordCount)
                {
                    if (record.sourceId == SessionRawDat::kSourceNavigation) {
                        if (options.selection.observations && record.recordType == 0x50 &&
                            !ppkAttitudes.appendSystemState(layout.sessionDirectory, record.timestampUs, record.payload))
                            markWriteFailure();
                        if (!options.selection.rawEpsilon) continue;
                    }
                    writeRawRecord(*file,
                                   *recordCount,
                                   record.sourceId,
                                   record.recordType,
                                   record.flags,
                                   record.timestampUs,
                                   record.payload.constData(),
                                   static_cast<size_t>(record.payload.size()));
                }
            }
        });
    }

    void stopDeviceRawWorker()
    {
        deviceRawQueue.close();
        if (deviceRawThread.joinable())
        {
            deviceRawThread.join();
        }
        ppkObservations.close();
        ppkAttitudes.close();
        const quint64 dropped = deviceRawQueue.droppedRecords();
        deviceRawQueue.reset(false);
        lastDeviceQueueWarningMs.store(0);
        if (dropped > 0)
        {
            warn(GroundRecordingWarning::DeviceRawFramesDropped, dropped);
        }
    }

    void writeHarmonicResults(const TcpRawRecord& record)
    {
        // One sequence per cycle shared by both outputs, even across pause/resume.
        const quint64 sequence = record.writeWave ? rawWaveformRecordCount.load() - 1 : nextDerivedSequence++;
        const auto& feature = *record.normalizedFeature;
        if (options.selection.concentration && calibrationPolicy && concentrationFile) {
            const auto value = calibrationPolicy->concentration(record.timestampUs, sequence, record.harmonic, feature);
            const auto bytes = QJsonDocument(value).toJson(QJsonDocument::Compact) + '\n';
            if (concentrationFile->write(bytes) != bytes.size() || !concentrationFile->flush()) markWriteFailure();
            else ++concentrationRows;
        }
        if (!record.writeFeature) return;
        const auto row = VaporView::Session::harmonicFeatureCsv(record.timestampUs, sequence, record.harmonic, feature);
        std::lock_guard<std::mutex> lock(filesMutex);
        // Publish each row for live readers even at low cycle rates.
        if (row.isEmpty() || storage->write(*waveformFeaturesFile, row.constData(), row.size()) != row.size() ||
            !storage->flush(*waveformFeaturesFile)) markWriteFailure();
        else ++harmonicFrameCount;
    }

    void startTcpWorker()
    {
        stopTcpWorker();
        {
            std::lock_guard<std::mutex> lock(tcpQueueMutex);
            tcpQueue.clear();
            tcpQueueBytes = 0;
            tcpDroppedCount = 0;
            lastTcpQueueWarningMs = 0;
            tcpWorkerRunning = true;
        }
        tcpThread = std::thread([this]() {
            preferEfficiencyCoresForRecordingThread();
            while (true)
            {
                TcpRawRecord record;
                {
                    std::unique_lock<std::mutex> lock(tcpQueueMutex);
                    tcpQueueCv.wait(lock, [this]() {
                        return !tcpQueue.empty() || !tcpWorkerRunning;
                    });
                    if (tcpQueue.empty() && !tcpWorkerRunning)
                    {
                        break;
                    }
                    record = std::move(tcpQueue.front());
                    tcpQueue.pop_front();
                    tcpQueueBytes -= record.queuedBytes();
                }

                if (writeFailed.load()) continue;
                if (record.writeWave) {
                    if (!writeRawRecord(waveformRawFile, rawWaveformRecordCount, SessionRawDat::kSourceWaveform,
                                        record.recordType, record.flags, record.timestampUs,
                                        record.payload.constData(), record.payload.size())) continue;
                    ++waveformFrames;
                    waveformFileCount.store(1);
                }
                if (record.recordType == SessionRawDat::kRecordTypeHarmonicPair) {
                    if (record.writeWave) {
                        ++harmonicWaveCount;
                        waveformPointsPerFrame.store(record.harmonic.originalPoints);
                    }
                    if (record.normalizedFeature) writeHarmonicResults(record);
                } else if (record.recordType == SessionRawDat::kRecordTypeAdc) {
                    ++adcWaveCount;
                } else {
                    if (record.writeWave && record.tcpPeak.pointCount) waveformPointsPerFrame.store(record.tcpPeak.pointCount);
                    if (options.selection.tcpPeaks) {
                        appendTcpPeakIndex(record, record.writeWave
                            ? summarizeTcpWavePeakRecordPayload(record.payload, record.flags) : record.tcpPeak);
                    }
                }
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                const qint64 lastUpdate = lastTcpStatusUpdateMs.load();
                if (lastUpdate <= 0 || nowMs - lastUpdate >= kTcpRecordingStatusRefreshMs)
                {
                    lastTcpStatusUpdateMs.store(nowMs);
                    notifyStatus();
                }
            }
        });
    }

    void stopTcpWorker()
    {
        {
            std::lock_guard<std::mutex> lock(tcpQueueMutex);
            tcpWorkerRunning = false;
        }
        tcpQueueCv.notify_all();
        if (tcpThread.joinable())
        {
            tcpThread.join();
        }

        quint64 dropped = 0;
        {
            std::lock_guard<std::mutex> lock(tcpQueueMutex);
            dropped = tcpDroppedCount;
            tcpQueue.clear();
            tcpQueueBytes = 0;
            tcpDroppedCount = 0;
            lastTcpQueueWarningMs = 0;
        }
        if (dropped > 0)
        {
            warn(GroundRecordingWarning::TcpFramesDropped, dropped);
        }
    }

    void appendTcpPeakIndex(const TcpRawRecord& record, const TcpWavePeakSummary& summary)
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        if (!waveformPeaksFile || !waveformPeaksFile->isOpen())
        {
            return;
        }
        VaporView::RecordingOutputDevice output(*storage, *waveformPeaksFile);
        QTextStream out(&output);
        out.setEncoding(QStringConverter::Utf8);
        out << record.timestampUs << ','
            << peakValueCsvText(summary.value) << ','
            << summary.index << ','
            << summary.pointCount << ",0,0\n";
        out.flush();
        if (out.status() != QTextStream::Ok) markWriteFailure();
        else ++tcpPeakRows;
    }

    // The caller holds statusSnapshotMutex.
    quint64 elapsedRecordingMs() const
    {
        return recordingElapsedMs +
            (activeSegmentTimer.isValid() ? static_cast<quint64>(activeSegmentTimer.elapsed()) : 0);
    }

    bool writeSessionMetadata(const QString& endTimeUtc = QString(), QString *errorMessage = nullptr) const
    {
        if (layout.sessionMetadataFilename.isEmpty() || layout.sessionDirectory.isEmpty())
        {
            if (errorMessage) *errorMessage = QStringLiteral("session metadata path is empty");
            return false;
        }

        const quint64 endUs = endTimeUtc.isEmpty() ? 0 : GroundRecordingService::currentTimestampUs();

        VaporView::Session::SessionManifest manifest;
        manifest.recordingOrigin = VaporView::Session::RecordingOrigin::Ground;
        manifest.sessionName = layout.sessionName;
        manifest.state = writeFailed.load() ? VaporView::Session::SessionState::Incomplete : endTimeUtc.isEmpty()
            ? VaporView::Session::SessionState::Recording
            : VaporView::Session::SessionState::Complete;
        manifest.startTimeUtc = sessionStartTimeUtc;
        manifest.endTimeUtc = endTimeUtc;
        manifest.startTimeUs = sessionStartTimeUs;
        manifest.endTimeUs = endUs;
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            manifest.elapsedMs = elapsedRecordingMs();
        }
        manifest.softwareVersion = applicationSoftwareVersion();
        manifest.rawDatFormatVersion = static_cast<int>(SessionRawDat::kCurrentFormatVersion);
        manifest.sensorExportRateHz = options.exportRateHz;
        manifest.otherDevicesExportRateHz = options.exportRateHz;
        manifest.waveformExportRateHz = 0;
        manifest.waveformPointsPerFrame = static_cast<int>(std::min<quint64>(
            waveformPointsPerFrame.load(),
            static_cast<quint64>(std::numeric_limits<int>::max())));
        manifest.waveformFileCount = waveformFileCount.load();
        manifest.capture.telemetryTransport = QStringLiteral("tcp_wave");
        manifest.capture.telemetryEndpoint = options.deviceConfig.waveformHost;
        manifest.capture.telemetryPort = QString::number(options.deviceConfig.waveformPort);
        manifest.counts.sensorRows = static_cast<quint64>(std::max<qint64>(0, sensorRows.load()));
        manifest.counts.navigationStatusRows = navigationStatusRows.load();
        manifest.counts.laserTemperatureControllerRows = temperatureControllerRows.load();
        manifest.counts.systemTemperatureControllerRows = 0; // Only Sky produces AI-8 status rows.
        manifest.counts.waveformFrames = static_cast<quint64>(std::max<qint64>(0, waveformFrames.load()));
        manifest.counts.waveformFeatureRows = harmonicFrameCount.load();
        manifest.counts.eventRows = eventRows.load();
        manifest.counts.errorRows = errorRows.load();
        if (fpgaSeen.load() || !options.fpgaConfiguration.isEmpty()) {
            manifest.waveformProcessing = VaporView::Session::harmonicProcessingMetadata();
            {
                std::lock_guard<std::mutex> lock(statusSnapshotMutex);
                manifest.waveformProcessing.insert("continuity", fpgaContinuity.statistics());
            }
            manifest.waveformValueType = QStringLiteral("per_record_int32_or_float64");
            manifest.waveformPointsPerFrame = 0; // The record carries each channel's actual length.
            manifest.capture.telemetryTransport = QStringLiteral("fpga_harmonics");
            manifest.capture.telemetryEndpoint.clear(); manifest.capture.telemetryPort.clear();
        }
        if (!options.selection.all()) {
            manifest.waveformProcessing.insert("recording_selection", options.selection.toJson());
            manifest.waveformProcessing.insert("waveform_sequence_rule", "DAT sequence or 2^63 + zero-based derived-only cycle ordinal");
            manifest.waveformProcessing.insert("tcp_peak_rows", QString::number(tcpPeakRows));
            manifest.waveformProcessing.insert("concentration_rows", QString::number(concentrationRows));
        }
        manifest.rawRecords.navigation = rawNavigationRecordCount.load();
        manifest.rawRecords.pressure = rawPressureRecordCount.load();
        manifest.rawRecords.temperatureHumidity = rawTemperatureHumidityRecordCount.load();
        manifest.rawRecords.distance = rawDistanceRecordCount.load();
        manifest.rawRecords.waveform = rawWaveformRecordCount.load();
        manifest.rawRecords.laserTemperatureController = rawLaserTemperatureControllerRecordCount.load();
        manifest.rawRecords.systemTemperatureController = rawSystemTemperatureControllerRecordCount.load();
        return VaporView::Session::writeSessionManifestAtomically(layout.sessionMetadataFilename,
                                                                  manifest,
                                                                  errorMessage);
    }

    void closeFiles()
    {
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            sessionOpenFlag.store(false);
            paused.store(false);
        }
        std::lock_guard<std::mutex> lock(filesMutex);
        fileSessionDirectory.clear();
        for (QFile *file : {navigationRawFile.get(),
                            pressureRawFile.get(),
                            temperatureHumidityRawFile.get(),
                            distanceRawFile.get(),
                            waveformRawFile.get(),
                            laserTemperatureControllerRawFile.get(),
                            systemTemperatureControllerRawFile.get(),
                            waveformPeaksFile.get(),
                            sensorSummaryFile.get(),
                            navigationStatusFile.get(),
                            temperatureControllerFile.get(),
                            ai8TemperatureControllerFile.get(),
                            waveformFeaturesFile.get(),
                            eventLogFile.get(),
                            errorLogFile.get()})
        {
            if (file && file->isOpen())
            {
                if (!storage->flush(*file)) markWriteFailure();
                file->close();
            }
        }
    }

    void resetFiles()
    {
        std::lock_guard<std::mutex> lock(filesMutex);
        sensorSummaryFile.reset();
        navigationStatusFile.reset();
        temperatureControllerFile.reset();
        ai8TemperatureControllerFile.reset();
        waveformFeaturesFile.reset();
        navigationRawFile.reset();
        pressureRawFile.reset();
        temperatureHumidityRawFile.reset();
        distanceRawFile.reset();
        waveformRawFile.reset();
        laserTemperatureControllerRawFile.reset();
        systemTemperatureControllerRawFile.reset();
        waveformPeaksFile.reset();
        eventLogFile.reset();
        errorLogFile.reset();
    }

    void resetCurrentCounts()
    {
        {
            std::lock_guard<std::mutex> lock(statusSnapshotMutex);
            recordingElapsedMs = 0;
            fpgaContinuity.reset();
        }
        harmonicFrameCount.store(0);
        harmonicWaveCount.store(0);
        adcWaveCount.store(0);
        fpgaSegment.store(1);
        fpgaSegmentStartUs.store(VaporView::Session::harmonicReceptionTimeUs());
        fpgaSeen.store(false);
        sensorRows.store(0);
        navigationStatusRows.store(0);
        navigationStatusGate.reset();
        waveformFrames.store(0);
        waveformFileCount.store(0);
        waveformPointsPerFrame.store(0);
        rawNavigationRecordCount.store(0);
        rawPressureRecordCount.store(0);
        rawTemperatureHumidityRecordCount.store(0);
        rawDistanceRecordCount.store(0);
        rawWaveformRecordCount.store(0);
        rawLaserTemperatureControllerRecordCount.store(0);
        nextDerivedSequence = kDerivedSequenceBase;
        tcpPeakRows = concentrationRows = 0;
        temperatureControllerRows.store(0);
        rawSystemTemperatureControllerRecordCount.store(0);
        eventRows.store(0);
        errorRows.store(0);
        lastTcpStatusUpdateMs.store(0);
    }

public:
    SensorSnapshotProvider sensorSnapshotProvider;
    StatusCallback statusCallback;
    WarningCallback warningCallback;
    mutable std::mutex warningSessionMutex;
    QString warningSessionDirectory;
    GroundRecordingOptions options;
    // Lifecycle code changes the layout only while sessionOpenFlag is false.
    RecordingSessionLayout layout;
    Ppk::ObservationStore ppkObservations;
    Ppk::AttitudeStore ppkAttitudes;
    GroundRecordingStatus lastStatus;
    mutable std::mutex statusSnapshotMutex;
    std::atomic_bool sessionOpenFlag{false};
    std::shared_ptr<VaporView::RecordingStorage> storage;
    std::chrono::steady_clock::time_point steadyClockAnchor;
    std::chrono::system_clock::time_point systemClockAnchor;
    QString sessionStartTimeUtc;
    std::atomic_bool writeFailed{false};
    mutable std::atomic_bool storageFailureReported{false};
    void markWriteFailure()
    {
        writeFailed.store(true);
    }
    quint64 sessionStartTimeUs = 0;
    QElapsedTimer activeSegmentTimer;
    quint64 recordingElapsedMs = 0;

    std::atomic<quint64> harmonicFrameCount{0}, harmonicWaveCount{0}, adcWaveCount{0};
    VaporView::Session::FpgaRecordingContinuity fpgaContinuity;
    std::atomic<quint64> fpgaSegment{1};
    std::shared_ptr<SessionCalibrationPolicy> calibrationPolicy;
    std::unique_ptr<QFile> concentrationFile;
    std::atomic<quint64> fpgaSegmentStartUs{0};
    std::mutex admissionMutex;
    std::atomic_bool fpgaSeen{false};
    std::unique_ptr<QFile> sensorSummaryFile;
    std::unique_ptr<QFile> navigationStatusFile;
    VaporView::Session::NavigationStatusSampleGate navigationStatusGate;
    std::atomic<quint64> navigationStatusRows{0};
    std::unique_ptr<QFile> navigationRawFile;
    std::unique_ptr<QFile> pressureRawFile;
    std::unique_ptr<QFile> temperatureHumidityRawFile;
    std::unique_ptr<QFile> distanceRawFile;
    std::unique_ptr<QFile> waveformRawFile;
    std::unique_ptr<QFile> laserTemperatureControllerRawFile;
    std::unique_ptr<QFile> systemTemperatureControllerRawFile;
    std::unique_ptr<QFile> waveformPeaksFile;
    std::unique_ptr<QFile> temperatureControllerFile;
    std::unique_ptr<QFile> ai8TemperatureControllerFile;
    std::unique_ptr<QFile> waveformFeaturesFile;
    std::unique_ptr<QFile> eventLogFile;
    std::unique_ptr<QFile> errorLogFile;

    mutable std::mutex filesMutex;
    QString fileSessionDirectory;
    std::thread sensorThread;
    std::mutex sensorWaitMutex;
    std::condition_variable sensorWaitCv;
    std::atomic<bool> workerRunning{false};
    std::atomic<bool> paused{false};
    std::atomic<qint64> sensorRows{0};
    std::atomic<qint64> waveformFrames{0};
    std::atomic<qint64> waveformFileCount{0};
    std::atomic<quint64> waveformPointsPerFrame{0};
    std::atomic<quint64> rawNavigationRecordCount{0};
    std::atomic<quint64> rawPressureRecordCount{0};
    std::atomic<quint64> rawTemperatureHumidityRecordCount{0};
    std::atomic<quint64> rawDistanceRecordCount{0};
    std::atomic<quint64> rawWaveformRecordCount{0};
    std::atomic<quint64> rawLaserTemperatureControllerRecordCount{0};
    // Waveform writer only; metadata reads these after drain.
    quint64 nextDerivedSequence = kDerivedSequenceBase;
    quint64 tcpPeakRows = 0, concentrationRows = 0;
    std::atomic<quint64> temperatureControllerRows{0};
    std::atomic<quint64> rawSystemTemperatureControllerRecordCount{0};
    std::atomic<quint64> eventRows{0};
    std::atomic<quint64> errorRows{0};
    std::atomic<qint64> lastTcpStatusUpdateMs{0};

    std::thread deviceRawThread;
    VaporView::BoundedByteQueue<DeviceRawRecord> deviceRawQueue{kDeviceRawRecordQueueMaxBytes};
    std::atomic<qint64> lastDeviceQueueWarningMs{0};

    std::thread tcpThread;
    std::mutex tcpQueueMutex;
    std::condition_variable tcpQueueCv;
    std::deque<TcpRawRecord> tcpQueue;
    bool tcpWorkerRunning = false;
    quint64 tcpQueueBytes = 0;
    quint64 tcpDroppedCount = 0;
    qint64 lastTcpQueueWarningMs = 0;
};

GroundRecordingService::GroundRecordingService(std::shared_ptr<VaporView::RecordingStorage> storage)
    : impl_(std::make_unique<Impl>(std::move(storage)))
{
}

GroundRecordingService::~GroundRecordingService() = default;

void GroundRecordingService::setSensorSnapshotProvider(SensorSnapshotProvider provider)
{
    impl_->sensorSnapshotProvider = std::move(provider);
}

void GroundRecordingService::setStatusCallback(StatusCallback callback)
{
    impl_->statusCallback = std::move(callback);
}

void GroundRecordingService::setWarningCallback(WarningCallback callback)
{
    impl_->warningCallback = std::move(callback);
}
void GroundRecordingService::setCalibrationPolicy(std::shared_ptr<SessionCalibrationPolicy> policy)
{
    if (!isSessionOpen()) impl_->calibrationPolicy=std::move(policy);
}

bool GroundRecordingService::start(const GroundRecordingOptions& options,
                                   GroundRecordingStartError *startError,
                                   QString *errorMessage)
{
    if (VaporView::settingsWritesSuspended())
    {
        if (startError) *startError = GroundRecordingStartError::CreateSessionLayout;
        if (errorMessage) *errorMessage = QStringLiteral("UI test mode blocks recording service file creation.");
        return false;
    }
    QString localError;
    return impl_->start(options, startError, errorMessage?errorMessage:&localError);
}

bool GroundRecordingService::pause()
{
    return impl_->pause();
}

GroundRecordingStopSummary GroundRecordingService::stop()
{
    return impl_->stop();
}

GroundRecordingStatus GroundRecordingService::status() const
{
    return impl_->status();
}

QString GroundRecordingService::activeSessionDirectory() const
{
    std::lock_guard<std::mutex> lock(impl_->warningSessionMutex);
    return impl_->warningSessionDirectory;
}

bool GroundRecordingService::isSessionOpen() const
{
    return impl_->isSessionOpen();
}

bool GroundRecordingService::isActive() const
{
    return impl_->workerRunning.load() && !impl_->writeFailed.load();
}

bool GroundRecordingService::isPaused() const
{
    return impl_->paused.load();
}

bool GroundRecordingService::recordEpsilonObservationEpoch(const Ppk::RawSatelliteEpoch& epoch)
{
    std::lock_guard<std::mutex> admission(impl_->admissionMutex);
    if (!impl_->workerRunning.load() || impl_->writeFailed.load() || impl_->paused.load()) return false;
    if (!impl_->options.selection.observations) return true;
    DeviceRawRecord record;
    record.timestampUs = epoch.hostTimestampUs;
    record.sourceId = Ppk::kMsgRawSatellite;
    record.payload = Ppk::encodeEpoch(epoch);
    const auto size = static_cast<quint64>(record.payload.size());
    const auto result = impl_->deviceRawQueue.push(std::move(record), size);
    if (result.status != VaporView::BoundedByteQueue<DeviceRawRecord>::PushStatus::Enqueued)
    { impl_->markWriteFailure(); return false; }
    return true;
}

bool GroundRecordingService::recordRawEpsilonFrame(quint64 hostTimestampUs,
                                                   quint8 packetId,
                                                   quint8 serialNumber,
                                                   const void *data,
                                                   size_t size)
{
    const auto filtered = Ppk::filteredStatusFrame(data, size);
    if (!filtered.empty())
        data = filtered.data();
    return impl_->recordRaw(&RecordingSelection::rawEpsilon,
                            SessionRawDat::kSourceNavigation,
                            packetId,
                            serialNumber,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordRawPtbResponse(quint64 hostTimestampUs,
                                                  const void *data,
                                                  size_t size)
{
    return impl_->recordRaw(&RecordingSelection::rawPtb,
                            SessionRawDat::kSourcePressure,
                            SessionRawDat::kRecordTypePressureResponse,
                            0,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordRawHc2aResponse(quint64 hostTimestampUs,
                                                  const void *data,
                                                  size_t size)
{
    return impl_->recordRaw(&RecordingSelection::rawHc2a,
                            SessionRawDat::kSourceTemperatureHumidity,
                            SessionRawDat::kRecordTypeTemperatureHumidityRoAsciiResponse,
                            0,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordRawLidarFrame(quint64 hostTimestampUs,
                                                 quint16 protocol,
                                                 const void *data,
                                                 size_t size)
{
    return impl_->recordRaw(&RecordingSelection::rawLidar,
                            SessionRawDat::kSourceDistance,
                            protocol,
                            0,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordRawLaserTemperatureControllerResponse(quint64 hostTimestampUs,
                                                                         quint16 recordType,
                                                                         const void *data,
                                                                         size_t size)
{
    return impl_->recordRaw(&RecordingSelection::rawLaser,
                            SessionRawDat::kSourceLaserTemperatureController,
                            recordType,
                            0,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordTemperatureControllerStatus(quint64 hostTimestampUs,
                                                               const TemperatureControllerData& data)
{
    return impl_->recordTemperatureControllerStatus(hostTimestampUs, data);
}

bool GroundRecordingService::recordRawSystemTemperatureControllerResponse(quint64 hostTimestampUs,
                                                                          quint16 recordType,
                                                                          const void *data,
                                                                          size_t size)
{
    return impl_->recordRaw(&RecordingSelection::rawAi8,
                            SessionRawDat::kSourceSystemTemperatureController,
                            recordType,
                            0,
                            hostTimestampUs,
                            data,
                            size);
}

bool GroundRecordingService::recordTcpWaveFrame(quint64 hostTimestampUs,
                                                const QByteArray& rawSignalPayload,
                                                const QByteArray& harmonicPayload,
                                                TcpFloatEncoding floatEncoding)
{
    std::lock_guard<std::mutex> admission(impl_->admissionMutex);
    if (!impl_->workerRunning.load() || impl_->writeFailed.load()) return false;
    const auto& selection = impl_->options.selection;
    if (!selection.tcpWave && !selection.tcpPeaks) return true;
    TcpRawRecord record;
    record.timestampUs = hostTimestampUs;
    record.flags = SessionRawDat::kWaveformCombinedPayloadFlag | tcpFloatEncodingToRawDatFlags(floatEncoding);
    record.writeWave = selection.tcpWave;
    if (record.writeWave) {
        if (!SessionRawDat::encodeWaveformPayload(rawSignalPayload, harmonicPayload, &record.payload)) return false;
        if (harmonicPayload.size() % sizeof(float) == 0) record.tcpPeak.pointCount = quint32(harmonicPayload.size() / sizeof(float));
    } else {
        record.tcpPeak = summarizeTcpWavePeakSamples(harmonicPayload.constData(), harmonicPayload.size(), floatEncoding);
    }
    return impl_->enqueueTcpRawRecord(std::move(record));
}

bool GroundRecordingService::recordFpgaAdc(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::mutex> admission(impl_->admissionMutex);
    if (!impl_->workerRunning.load() || impl_->paused.load() || impl_->writeFailed.load()) return false;
    const auto& selection = impl_->options.selection;
    if ((stream.source == 0x20 && !selection.adc0) || (stream.source == 0x21 && !selection.adc1)) return true;
    if (impl_->fpgaContinuity.crossesBoundary(stream, impl_->fpgaSegmentStartUs.load())) return false;
    TcpRawRecord record;
    record.timestampUs = timestamp;
    record.recordType = SessionRawDat::kRecordTypeAdc;
    record.payload = VaporView::Session::encodeAdc(stream, impl_->fpgaSegment.load());
    if (record.payload.isEmpty() || !impl_->enqueueTcpRawRecord(std::move(record))) { impl_->markWriteFailure(); return false; }
    impl_->fpgaSeen.store(true);
    impl_->fpgaContinuity.admitted(stream, impl_->fpgaSegment.load());
    return true;
}
bool GroundRecordingService::recordFpgaHarmonics(quint64 timestamp, const FpgaWave::CompletedStream& stream)
{
    std::lock_guard<std::mutex> admission(impl_->admissionMutex);
    if (!impl_->workerRunning.load() || impl_->paused.load() || impl_->writeFailed.load()) return false;
    if (stream.source != 0x30 && stream.source != 0x31) return false;
    const auto& selection = impl_->options.selection;
    TcpRawRecord record;
    record.writeWave = stream.source == 0x30 ? selection.harmonics0 : selection.harmonics1;
    record.writeFeature = stream.source == 0x30 ? selection.features0 : selection.features1;
    const bool derive = record.writeFeature || (selection.concentration && impl_->calibrationPolicy);
    if (!record.writeWave && !derive) return true;
    if (impl_->fpgaContinuity.crossesBoundary(stream, impl_->fpgaSegmentStartUs.load())) return false;
    record.timestampUs = timestamp;
    record.recordType = SessionRawDat::kRecordTypeHarmonicPair;
    const auto segment = impl_->fpgaSegment.load();
    if (record.writeWave) {
        record.payload = VaporView::Session::encodeHarmonics(stream, segment);
        if (record.payload.isEmpty() || !VaporView::Session::parseHarmonicLayout(
                record.payload, quint32(record.payload.size()), record.harmonic)) return false;
    } else {
        // Derived outputs need cycle identity, not an encoded copy of the H1/H2 samples.
        if (stream.preview || stream.format > 2 || !stream.totalPoints) return false;
        record.harmonic.channel = stream.source;
        record.harmonic.cycle = stream.cycleId;
        record.harmonic.originalPoints = stream.totalPoints;
        record.harmonic.fpgaTick = stream.timestamp;
        record.harmonic.segment = segment;
    }
    if (derive) {
        record.normalizedFeature = stream.normalizedFeature ? *stream.normalizedFeature
                                                            : FpgaWave::normalizedCycleFeature(stream);
    }
    impl_->fpgaSeen.store(true);
    if (!impl_->enqueueTcpRawRecord(std::move(record))) { impl_->markWriteFailure(); return false; }
    impl_->fpgaContinuity.admitted(stream, impl_->fpgaSegment.load());
    return true;
}
bool GroundRecordingService::recordFpgaSnapshot(quint64 timestamp, const QJsonObject& snapshot)
{ return impl_->enqueueFpgaSnapshot(timestamp, snapshot); }

bool GroundRecordingService::appendEvent(const QString& level, const QString& message)
{
    return impl_->appendEvent(level, message);
}

bool GroundRecordingService::recordNavigationStatus(const VaporView::Session::NavigationStatusRecord& record)
{
    return impl_->recordNavigationStatus(record);
}

bool GroundRecordingService::appendError(const QString& message)
{
    return impl_->appendError(message);
}

GroundLogAppendResult GroundRecordingService::appendLogRecord(const QString& level, const QString& message,
                                                              bool isError, const QString& sessionId)
{
    return impl_->appendLogRecord(level, message, isError, sessionId);
}

quint64 GroundRecordingService::steadyToEpochUs(
    const std::chrono::steady_clock::time_point& timePoint) const
{
    return impl_->steadyToEpochUs(timePoint);
}

quint64 GroundRecordingService::currentTimestampUs()
{
    return static_cast<quint64>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000ULL;
}

QString GroundRecordingService::defaultRecordingDirectory()
{
    QDir directory(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 6; ++depth)
    {
        if (QFileInfo::exists(directory.filePath(QStringLiteral("CMakeLists.txt"))) &&
            QFileInfo::exists(directory.filePath(QStringLiteral("README.md"))))
        {
            return directory.filePath(QStringLiteral("data"));
        }
        if (!directory.cdUp())
        {
            break;
        }
    }
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("data"));
}

}  // namespace VaporView::Ground::Session
