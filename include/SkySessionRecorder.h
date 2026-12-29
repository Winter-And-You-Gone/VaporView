#ifndef VaporView_SKY_SESSION_RECORDER_H_
#define VaporView_SKY_SESSION_RECORDER_H_

#include "Ai8TemperatureControllerProtocol.h"
#include "TelemetryTypes.h"
#include "LogRecord.h"
#include "data_types.h"
#include "TcpWaveEncoding.h"
#include "FpgaControlConfig.h"
#include "FpgaWaveformAssembler.h"
#include "ppk/ObservationStore.h"
#include "ppk/AttitudeStore.h"
#include "shared/session/NavigationStatusCsv.h"
#include "shared/session/RecordingSelection.h"
#include "shared/session/HarmonicWaveform.h"

#include <QByteArray>
#include <QFile>
#include <QElapsedTimer>
#include <QString>
#include <QVector>
#include <mutex>
#include <memory>
#include "shared/session/SessionRecovery.h"
#include <functional>

namespace VaporView
{
class RecordingStorage;

class SkySessionRecorder
{
    friend class SkyRuntimeStorageFailureTestAccess;
public:
    void setMainAntennaLeverArm(const std::array<double,3>& arm) {
        std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
        imu_to_main_antenna_body_m_ = arm;
    }
    explicit SkySessionRecorder(std::shared_ptr<RecordingStorage> storage = {});
    ~SkySessionRecorder();
    void setStorageFailureCallback(std::function<void()> callback) {
        std::lock_guard<std::recursive_mutex> lock(recording_mutex_);
        storage_failure_callback_ = std::move(callback);
    }
    bool storageFailed() const;
    bool setCalibrationSnapshot(const QJsonObject&, QString *error);
    bool hasCalibrationSnapshot() const;
    void discardPendingCalibration();
    void recoverInterruptedSession(const QString& baseDirectory);
    void setFpgaConfiguration(const FpgaControlConfig& configuration, bool enabled = true);
    bool recordFpgaHarmonics(quint64 hostTimeUs, const FpgaWave::CompletedStream& stream);
    bool recordFpgaAdc(quint64 hostTimeUs, const FpgaWave::CompletedStream& stream);
    bool recordFpgaSnapshot(quint64 hostTimeUs, const QJsonObject& snapshot);
    quint64 rawFpgaRecordCount() const;
    QJsonObject fpgaRecordingStatistics() const;
    bool start(const QString& baseDirectory,
               const QString& telemetryPort,
               int telemetryBaud,
               QString *errorMessage = nullptr);
    bool start(const QString& baseDirectory,
               const QString& telemetryPort,
               int telemetryBaud,
               QString *errorMessage,
               const QString& telemetryTransport,
               const QString& telemetryEndpoint = QString(),
               const Session::RecordingSelection& selection = {});
    void pause();
    bool stop(QString *errorMessage = nullptr);

    bool isRecording() const;
    bool isPaused() const;
    quint8 recordingState() const;
    QString sessionName() const;
    QString sessionDirectory() const;
    quint64 recordingStartTimeUs() const;
    quint64 recordingElapsedMs() const;
    quint64 telemetryRecordCount() const;
    quint64 waveformFeatureRecordCount() const;
    quint64 waveformSnapshotRecordCount() const;
    quint64 temperatureControllerRecordCount() const;
    quint64 ai8TemperatureControllerRecordCount() const;
    quint64 rawNavigationRecordCount() const;
    quint64 rawPressureRecordCount() const;
    quint64 rawTemperatureHumidityRecordCount() const;
    quint64 rawDistanceRecordCount() const;
    quint64 rawWaveformRecordCount() const;
    quint64 rawLaserTemperatureControllerRecordCount() const;
    quint64 rawSystemTemperatureControllerRecordCount() const;

    static bool isTimestampInsideRecordingWindow(quint64 timestampUs,
                                                 quint64 startTimeUs,
                                                 quint64 endTimeUs);

    bool appendEvent(const LogRecord& record);
    bool appendError(const LogRecord& record);

    void recordBasicTelemetry(const TelemetryBasic& data);
    bool recordNavigationStatus(const Session::NavigationStatusRecord& record);
    void recordDeviceSnapshot(quint64 hostTimeUs,
                              quint64 epsilonHostTimeUs,
                              const EpsilonData& epsilon,
                              bool hasEpsilon,
                              const PtbData& ptb,
                              bool hasPtb,
                              const Hc2aData& hc2a,
                              bool hasHc2a,
                              const LidarData& lidar,
                              bool hasLidar);
    void recordWaveformFeature(const WaveformFeature& feature);
    void recordWaveformSnapshot(quint64 hostTimeUs,
                                quint64 epsilonTimeUs,
                                const QVector<float>& rawSamples,
                                const QVector<float>& harmonicSamples);
    void recordTemperatureControllerStatus(quint64 hostTimeUs, const TemperatureControllerData& data);
    void recordAi8TemperatureControllerStatus(quint64 hostTimeUs,
                                              const Ai8TemperatureControllerProtocol::LiveData& data);
    void recordRawEpsilonFrame(quint64 hostTimeUs,
                               quint8 packetId,
                               quint8 serialNumber,
                               const QByteArray& frame);
    void recordEpsilonObservationEpoch(const QByteArray& encodedEpoch);
    void recordRawPtbResponse(quint64 hostTimeUs, const QByteArray& response);
    void recordRawHc2aResponse(quint64 hostTimeUs, const QByteArray& response);
    void recordRawLidarFrame(quint64 hostTimeUs, quint16 protocol, const QByteArray& frame);
    void recordRawLaserTemperatureControllerResponse(quint64 hostTimeUs,
                                                     quint16 recordType,
                                                     const QByteArray& response);
    void recordRawSystemTemperatureControllerResponse(quint64 hostTimeUs,
                                                      quint16 recordType,
                                                      const QByteArray& response);
    void recordRawTcpWaveFrame(quint64 hostTimeUs,
                               const QByteArray& rawPayload,
                               const QByteArray& harmonicPayload,
                               TcpFloatEncoding floatEncoding);

private:
    // Direct USB callbacks and main-thread lifecycle share one admission gate.
    // Recursive entry permits synchronous LogService/storage callbacks on the same thread.
    mutable std::recursive_mutex recording_mutex_;
    struct HarmonicWriter;
    std::unique_ptr<HarmonicWriter> harmonic_writer_;
    bool fpga_recording_enabled_ = false;
    quint64 fpga_segment_ = 1;
    quint64 fpga_segment_start_us_ = 0;
    FpgaControlConfig fpga_configuration_;
    QJsonObject fpga_snapshot_;
    bool enqueueFpga(quint64 hostTimeUs, quint16 kind, const QByteArray& bytes,
                     std::optional<FpgaWave::NormalizedFeature> feature = {},
                     const Session::HarmonicLayout& layout = {});
    QJsonObject calibration_snapshot_;
    Session::RecordingSelection selection_;
    QFile concentration_file_;
    VaporView::Session::SessionRecovery recovery_;
    void recordFpgaBoundary(const QString& event);
    std::array<double,3> imu_to_main_antenna_body_m_{};
    bool openRawDatFile(QFile& file, const QString& filename, quint16 sourceId, QString *errorMessage);
    bool writeRawRecord(QFile& file,
                        quint64& recordCount,
                        quint16 sourceId,
                        quint16 recordType,
                        quint32 flags,
                        quint64 hostTimeUs,
                        const void *payload,
                        qsizetype payloadSize);
    bool writeRawTcpWavePayload(quint64 hostTimeUs,
                                const QByteArray& rawPayload,
                                const QByteArray& harmonicPayload,
                                TcpFloatEncoding floatEncoding);
    void appendTcpWavePeakIndexLine(quint64 hostTimeUs,
                                    const QByteArray& harmonicPayload,
                                    TcpFloatEncoding floatEncoding);
    bool writeSessionMetadata(const QString& endTimeUtc = QString(), QString *errorMessage = nullptr);
    void closeFiles();

    quint8 recording_state_ = 0;
    Ppk::ObservationStore ppk_observations_;
    Ppk::AttitudeStore ppk_attitudes_;
    QString session_name_;
    QString session_directory_;
    QString session_metadata_filename_;
    QString sensor_summary_filename_;
    QString feature_filename_;
    QString temperature_controller_filename_;
    QString ai8_temperature_controller_filename_;
    QString navigation_raw_filename_;
    QString pressure_raw_filename_;
    QString temperature_humidity_raw_filename_;
    QString distance_raw_filename_;
    QString waveform_raw_filename_;
    QString laser_temperature_controller_raw_filename_;
    QString system_temperature_controller_raw_filename_;
    QString waveform_peaks_filename_;
    QString event_log_filename_;
    QString error_log_filename_;
    QFile basic_record_file_;
    QFile navigation_status_file_;
    Session::NavigationStatusSampleGate navigation_status_gate_;
    quint64 navigation_status_rows_ = 0;
    QFile feature_record_file_;
    QFile temperature_controller_record_file_;
    QFile ai8_temperature_controller_record_file_;
    QFile navigation_raw_file_;
    QFile pressure_raw_file_;
    QFile temperature_humidity_raw_file_;
    QFile distance_raw_file_;
    QFile waveform_raw_file_;
    QFile laser_temperature_controller_raw_file_;
    QFile system_temperature_controller_raw_file_;
    QFile waveform_peaks_file_;
    QFile event_log_file_;
    QFile error_log_file_;
    mutable std::mutex files_mutex_;
    QString session_start_time_utc_;
    QString telemetry_port_;
    int telemetry_baud_ = 0;
    QString telemetry_transport_ = QStringLiteral("serial");
    QString telemetry_endpoint_;
    quint64 recording_start_time_us_ = 0;
    std::shared_ptr<RecordingStorage> storage_;
    bool storage_failed_ = false;
    std::function<void()> storage_failure_callback_;
    void markStorageFailure();
    QElapsedTimer active_segment_timer_;
    quint64 recording_end_time_us_ = 0;
    quint64 recording_elapsed_ms_ = 0;
    quint64 telemetry_row_count_ = 0;
    quint64 waveform_feature_count_ = 0;
    quint64 temperature_controller_count_ = 0;
    quint64 ai8_temperature_controller_count_ = 0;
    quint64 waveform_file_count_ = 0;
    quint64 waveform_points_per_frame_ = 0;
    quint64 raw_navigation_record_count_ = 0;
    quint64 raw_pressure_record_count_ = 0;
    quint64 raw_temperature_humidity_record_count_ = 0;
    quint64 raw_distance_record_count_ = 0;
    quint64 raw_waveform_record_count_ = 0;
    quint64 raw_laser_temperature_controller_record_count_ = 0;
    quint64 raw_system_temperature_controller_record_count_ = 0;
    bool native_tcp_frame_seen_ = false;
    quint64 event_row_count_ = 0;
    quint64 error_row_count_ = 0;
};

}  // namespace VaporView

#endif
