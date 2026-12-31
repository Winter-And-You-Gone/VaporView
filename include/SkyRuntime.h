#ifndef VaporView_SKY_RUNTIME_H_
#define VaporView_SKY_RUNTIME_H_
#include "shared/session/CalibrationWaves.h"

#include "LogRecord.h"
#include "LogContext.h"
#include "LogService.h"
#include "SerialTelemetryLink.h"
#include "SkyDashboardTypes.h"
#include "SkyDeviceManager.h"
#include "SkySessionRecorder.h"
#include "TelemetryCodec.h"
#include "RtcmLinkTracker.h"
#include "TelemetryLink.h"
#include "FpgaSerialBudget.h"

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QHash>
#include <atomic>
#include <memory>
#include <thread>
#include <mutex>
#include <array>
#include <deque>

namespace VaporView
{

namespace SkySerialPorts {
bool isUsbEnumerator(const QString& enumerator);
QStringList sortedUnique(QStringList ports);
}

struct SkyRuntimeOptions
{
    TelemetryTransportType telemetry_transport = TelemetryTransportType::Tcp;
    QString telemetry_host = QStringLiteral("0.0.0.0");
    int telemetry_tcp_port = 39100;
    QString telemetry_port;
    int telemetry_baud = 921600;
    QString config_path;
    bool simulate_data = false;
    bool simulate_fpga = false;
    QString wave_host = QStringLiteral("127.0.0.1");
    int wave_port = 8888;
    SimulatorDataMode simulate_mode = SimulatorDataMode::Realistic;
    QString recording_directory;
};

struct SkyCommandResult
{
    CommandAck ack;
    bool is_progress = false;
    bool send_status = false;
    bool send_sky_config = false;
    QByteArray sky_config_context;
    bool send_config_apply_result = false;
    QJsonObject config_apply_result;
    QByteArray config_apply_result_context;
    bool send_one_waveform = false;
    bool send_device_operation_response = false;
    DeviceOperationResponse device_operation_response;
    QByteArray device_operation_response_context;
};

class SkyRuntime : public QObject
{
    Q_OBJECT

public:
    explicit SkyRuntime(const SkyRuntimeOptions& options, QObject *parent = nullptr);
    ~SkyRuntime() override;
    static QString defaultRecordingDirectory();
    QString recordingDirectory() const;

    bool start();
    void stop();
    bool isRunning() const;

    bool connectDevice(SkyDeviceId id, CommandErrorCode *error = nullptr,
                       const QString& correlationId = {}, const QString& sessionId = {});
    bool disconnectDevice(SkyDeviceId id, CommandErrorCode *error = nullptr);
    bool reconnectDevice(SkyDeviceId id, CommandErrorCode *error = nullptr,
                         const QString& correlationId = {}, const QString& sessionId = {});

    void connectAllDevices(const QString& correlationId = {}, const QString& sessionId = {});
    void disconnectAllDevices();
    void reconnectAllDevices(const QString& correlationId = {}, const QString& sessionId = {});

    bool startRecording(QString *error = nullptr, const Session::RecordingSelection& selection = {});
    bool pauseRecording(QString *error = nullptr);
    bool stopRecording(QString *error = nullptr);

    TelemetryStatus currentStatus() const;
    QString activeSessionId() const;
    SkyConfig currentConfig() const;
    QJsonObject currentFpgaStatus() const;
    void setFpgaTransportForTesting(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport);
    bool setEpsilonMaintenanceExchangeForTesting(EpsilonMaintenanceExchange exchange);
    SkyDashboardSnapshot dashboardSnapshot() const;
    QVector<DownsampledWaveform> currentDownsampledWaveforms() const;

    SkyCommandResult executeCommand(const CommandMessage& command);
    void cancelClientDeviceOperation(const QByteArray& clientScope);
    void submitCommand(const CommandMessage& command,
                       std::function<void(const SkyCommandResult&)> completion,
                       const QByteArray& clientScope = QByteArray());

    void setWaveformStreamingEnabled(bool enabled);
    bool waveformStreamingEnabled() const;
    void sendOneWaveformNow();

signals:
    void logRecord(const VaporView::LogRecord& record);
    void runningChanged(bool running);
    void telemetryFrameReady(MsgType type, QByteArray payload);

private slots:
    void onBytesReceived(const QByteArray& bytes);
    void sendBasicTelemetry();
    void sendWaveformFeature();
    void sendDownsampledWaveform();
    void sendHeartbeat();
    void sendTelemetryStatus();
    void recordNavigationStatus();
    void sendTemperatureControllerStatus();
    void sendAi8TemperatureControllerStatus();

private:
    friend class SkyRuntimeEpsilonContextTestAccess;
    friend class SkyRuntimeStorageFailureTestAccess;
    friend class SkyRuntimeSerialDetectionTestAccess;
    LogContext storageFailureContext(const QString& sessionId);
    void dispatchFrame(const TelemetryFrame& frame);
    void handleCommand(const CommandMessage& command);
    void sendCommandResultFrames(const SkyCommandResult& result);
    void sendFrame(MsgType type, const QByteArray& payload, const FpgaSensor::Reading* sensor = nullptr);
    void sendLinkFrame(MsgType type, const QByteArray& payload, const FpgaSensor::Reading* sensor = nullptr);
    void sendAck(const CommandAck& ack);
    QJsonObject skyConfigWireJson() const;
    void sendSkyConfig();
    void sendSkyConfigApplyResult(const QJsonObject& result);
    bool startSerialPortDetection();
    bool cancelSerialPortDetection();
    void sendSerialPortDetectionResult(const QJsonObject& result);
    void sendDownsampledWaveformFrame(bool honorStreamingEnabled);
    void publishRuntimeLog(LogLevel level,
                           const QString& category,
                           const QString& event,
                           const QString& message,
                           QVariantMap fields = QVariantMap(),
                           const char *file = VAPORVIEW_LOG_FILE,
                           const char *function = VAPORVIEW_LOG_FUNCTION,
                           int line = VAPORVIEW_LOG_LINE);
    bool saveSkyConfig();
    void updateTimerIntervals();
    quint64 currentTimestampUs() const;
    QVector<float> waveformPreview(const QVector<float>& samples, int maxPoints) const;
    bool deviceStale(SkyDeviceId id, quint64 nowUs, quint64 timeoutUs) const;

    SkyRuntimeOptions options_;
    std::unique_ptr<TelemetryLink> link_;
    TelemetryCodec codec_;
    SkyDeviceManager device_manager_;
    QTimer basic_timer_;
    QTimer feature_timer_;
    QTimer waveform_timer_;
    QTimer heartbeat_timer_;
    QTimer status_timer_;
    QTimer navigation_status_timer_;
    QTimer fpga_link_status_timer_;
    QByteArray fpga_link_status_pending_;
    qint64 fpga_link_status_sent_ms_ = -3000;
    QJsonObject fpga_link_control_state_;
    QHash<quint8, qint64> observation_preview_ms_;
    void resetLinkThrottleState();
    struct TcpSensorState { qint64 sentMs = 0; int validity = 0; };
    QHash<quint16, TcpSensorState> tcp_sensor_states_;
    QHash<quint16, qint64> tcp_preview_congested_ms_;
    qint64 tcp_backpressure_log_ms_ = -5000;
    qint64 tcp_backpressure_dropped_frames_ = 0;
    qint64 tcp_backpressure_dropped_bytes_ = 0;
    std::atomic_bool calibration_active_{false};
    FpgaSerialBudget fpga_serial_budget_;
    RtcmStatusModel navigation_rtcm_status_;
    Session::NavigationStatusChangeTracker navigation_status_changes_;
    quint16 next_frame_seq_ = 1;
    quint32 rx_total_frames_ = 0;
    quint64 last_frame_time_us_ = 0;
    std::mutex storage_failure_context_mutex_;
    LogContext storage_failure_context_;
    SkySessionRecorder session_recorder_;
    bool running_ = false;
    bool stopping_ = false;
    std::atomic_bool fpga_relay_active_{false}; // Read by the FPGA producer thread.
    bool fpga_storage_failure_handled_ = false;
    qint64 fpga_status_last_sent_ms_ = -1000;
    bool fpga_status_update_pending_ = false;
    QTimer fpga_feature_timer_;
    std::atomic_bool fpga_feature_timer_scheduled_{false};
    std::mutex fpga_feature_mutex_;
    QThreadPool storage_pool_;
    bool storage_busy_ = false;
    bool storage_deleting_ = false;
    Session::CalibrationWaves calibration_waves_;
    QElapsedTimer calibration_lease_;
    void setCalibrationRun(const QString& run);
    QString calibration_run_;
    int calibration_channel_ = 0;
    QJsonObject preview_calibration_; // Protected by fpga_feature_mutex_.
    void queueFpgaFeatureLocked(QJsonObject feature, bool scheduleFlush = true);
    std::array<QJsonObject, 2> latest_fpga_features_;
    int next_feature_channel_ = 0;
    std::deque<QByteArray> fpga_features_;
    QString fpga_feature_stream_;
    quint64 fpga_feature_sequence_ = 0;
    bool waveform_streaming_enabled_ = false;
    quint64 started_time_us_ = 0;
    quint64 last_sent_feature_time_us_ = 0;
    QVector<float> peak_trend_;
    std::atomic_bool serial_port_detection_in_progress_{false};
    std::atomic_bool serial_port_detection_cancel_requested_{false};
    std::thread serial_port_detection_thread_;
    quint64 serial_port_detection_generation_ = 0;
    LogContext serial_port_detection_context_;
    std::function<QStringList()> serial_port_detection_ports_for_testing_;
    QElapsedTimer command_clock_;
    QHash<QByteArray, QPair<qint64, SkyCommandResult>> command_results_;
    QHash<QByteArray, QByteArray> command_request_payloads_;
    struct TemperatureOperation {
        QByteArray key;
        QVector<CommandMessage> contexts;
        QVector<std::function<void(const SkyCommandResult&)>> callbacks;
        std::thread worker;
    };
    std::array<TemperatureOperation, 2> temperature_operations_;
    bool temperatureBusy(SkyDeviceId device = SkyDeviceId::All) const;
    QByteArray active_command_key_;
    QVector<CommandMessage> active_command_log_contexts_;
    bool epsilon_settings_operation_pending_ = false;
    std::shared_ptr<std::atomic_bool> maintenance_cancel_;
    EpsilonMaintenanceExchange maintenance_exchange_for_testing_;
    quint32 maintenance_request_id_ = 0;
    QByteArray maintenance_client_scope_;
    DeviceOperation maintenance_operation_ = DeviceOperation::CalibrateEpsilonLevel;
    QVector<std::function<void(const SkyCommandResult&)>> active_command_callbacks_;
    std::thread device_command_thread_;
    quint64 device_command_generation_ = 0;
    quint64 telemetry_stream_generation_ = 0;
    RtcmLinkTracker rtcm_link_tracker_;
    quint64 rtcm_boot_id_ = 0;
};

}  // namespace VaporView

#endif
