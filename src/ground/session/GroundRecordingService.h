#pragma once

#include "shared/session/RecordingSelection.h"
#include "TcpWaveEncoding.h"
#include "data_types.h"
#include "EpsilonRawSatellite.h"
#include "shared/session/NavigationStatusCsv.h"
#include "FpgaWaveformAssembler.h"

#include <QByteArray>
#include <QString>
#include <QJsonObject>

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <array>

namespace VaporView { class RecordingStorage; }

namespace VaporView::Ground::Session
{
class SessionCalibrationPolicy;

struct GroundSensorSnapshot
{
    EpsilonData epsilon;
    PtbData ptb;
    Hc2aData hc2a;
    LidarData lidar;
    bool hasEpsilon = false;
    bool hasPtb = false;
    bool hasHc2a = false;
    bool hasLidar = false;
};

struct GroundRecordingSerialConfig
{
    QString port;
    QString baud;
    QString rateHz;
    QString slaveAddress;
};

struct GroundRecordingDeviceConfig
{
    QString waveformHost = QStringLiteral("127.0.0.1");
    int waveformPort = 8888;
    GroundRecordingSerialConfig epsilon;
    GroundRecordingSerialConfig ptb;
    GroundRecordingSerialConfig hc2a;
    GroundRecordingSerialConfig lidar;
    GroundRecordingSerialConfig laserTemperatureController;
    GroundRecordingSerialConfig systemTemperatureController;
};

struct GroundRecordingOptions
{
    QString baseDirectory;
    int exportRateHz = 20;
    GroundRecordingDeviceConfig deviceConfig;
    QJsonObject fpgaConfiguration;
    std::array<double,3> imuToMainAntennaBodyM{};
    VaporView::Session::RecordingSelection selection;
};

struct GroundRecordingStatus
{
    bool writeFailed = false;
    bool sessionOpen = false;
    bool active = false;
    bool paused = false;
    QString sessionName;
    QString sessionDirectory;
    quint64 recordingElapsedMs = 0;
    qint64 sensorRows = 0;
    qint64 waveformFrames = 0;
    quint64 rawNavigationRecords = 0;
    quint64 rawPressureRecords = 0;
    quint64 rawTemperatureHumidityRecords = 0;
    quint64 rawDistanceRecords = 0;
    quint64 rawWaveformRecords = 0;
    quint64 rawLaserTemperatureControllerRecords = 0;
    quint64 rawSystemTemperatureControllerRecords = 0;
    quint64 rawFpgaRecords = 0;
    QJsonObject fpgaStatistics;
};

struct GroundRecordingStopSummary
{
    bool writeFailed = false;
    bool hadOpenSession = false;
    QString sessionDirectory;
    qint64 sensorRows = 0;
    qint64 waveformFrames = 0;
};

struct GroundLogAppendResult
{
    bool skipped = false;
    bool eventWritten = false;
    bool errorWritten = false;
};

// A stopped session's directory is retained by status for display. Only the
// stop event may explicitly refer to that historical session.
inline QString recordingSessionIdForLog(const GroundRecordingStatus& status,
                                        const QString& event,
                                        const QString& stoppedSession = {})
{
    if (status.sessionOpen) return status.sessionDirectory;
    if (event == QStringLiteral("session_recording_stopped")) return stoppedSession;
    return {};
}

enum class GroundRecordingStartError
{
    None,
    CreateSessionLayout,
    OpenSessionFiles,
    WriteSessionMetadata
};

enum class GroundRecordingWarning
{
    RawFormatDocumentCopyFailed,
    DeviceConfigSnapshotFailed,
    MetadataUpdateFailed,
    TcpQueueBacklog,
    TcpQueueFull,
    TcpFramesDropped,
    DeviceRawQueueBacklog,
    DeviceRawQueueFull,
    DeviceRawFramesDropped,
    DataWriteFailed
};

class GroundRecordingService final
{
public:
    using SensorSnapshotProvider = std::function<GroundSensorSnapshot()>;
    using StatusCallback = std::function<void()>;
    using WarningCallback = std::function<void(GroundRecordingWarning, quint64, const QString&)>;

    explicit GroundRecordingService(std::shared_ptr<VaporView::RecordingStorage> storage = {});
    ~GroundRecordingService();

    GroundRecordingService(const GroundRecordingService&) = delete;
    GroundRecordingService& operator=(const GroundRecordingService&) = delete;

    void setSensorSnapshotProvider(SensorSnapshotProvider provider);
    void setStatusCallback(StatusCallback callback);
    void setWarningCallback(WarningCallback callback);
    void setCalibrationPolicy(std::shared_ptr<SessionCalibrationPolicy> policy);

    bool start(const GroundRecordingOptions& options,
               GroundRecordingStartError *startError = nullptr,
               QString *errorMessage = nullptr);
    bool pause();
    GroundRecordingStopSummary stop();

    GroundRecordingStatus status() const;
    QString activeSessionDirectory() const;
    bool isSessionOpen() const;
    bool isActive() const;
    bool isPaused() const;

    bool recordRawEpsilonFrame(quint64 hostTimestampUs,
                               quint8 packetId,
                               quint8 serialNumber,
                               const void *data,
                               size_t size);
    bool recordRawPtbResponse(quint64 hostTimestampUs, const void *data, size_t size);
    bool recordEpsilonObservationEpoch(const Ppk::RawSatelliteEpoch& epoch);
    bool recordRawHc2aResponse(quint64 hostTimestampUs, const void *data, size_t size);
    bool recordRawLidarFrame(quint64 hostTimestampUs,
                             quint16 protocol,
                             const void *data,
                             size_t size);
    bool recordRawLaserTemperatureControllerResponse(quint64 hostTimestampUs,
                                                     quint16 recordType,
                                                     const void *data,
                                                     size_t size);
    bool recordTemperatureControllerStatus(quint64 hostTimestampUs,
                                            const TemperatureControllerData& data);
    bool recordRawSystemTemperatureControllerResponse(quint64 hostTimestampUs,
                                                      quint16 recordType,
                                                      const void *data,
                                                      size_t size);
    bool recordTcpWaveFrame(quint64 hostTimestampUs,
                            const QByteArray& rawSignalPayload,
                            const QByteArray& harmonicPayload,
                            TcpFloatEncoding floatEncoding);

    bool recordFpgaHarmonics(quint64 hostTimestampUs, const FpgaWave::CompletedStream& stream);
    bool recordFpgaAdc(quint64 hostTimestampUs, const FpgaWave::CompletedStream& stream);
    bool recordFpgaSnapshot(quint64 hostTimestampUs, const QJsonObject& snapshot);

    bool appendEvent(const QString& level, const QString& message);
    bool recordNavigationStatus(const VaporView::Session::NavigationStatusRecord& record);
    bool appendError(const QString& message);
    GroundLogAppendResult appendLogRecord(const QString& level, const QString& message,
                                         bool isError, const QString& sessionId = {});

    quint64 steadyToEpochUs(const std::chrono::steady_clock::time_point& timePoint) const;
    static quint64 currentTimestampUs();
    static QString defaultRecordingDirectory();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace VaporView::Ground::Session
