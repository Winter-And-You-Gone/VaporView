#ifndef VaporView_SKY_DEVICE_MANAGER_H_
#define VaporView_SKY_DEVICE_MANAGER_H_

#include "Ai8TemperatureControllerCollector.h"
#include "LogService.h"
#include "SkyConfig.h"
#include "SimulatorSounding.h"
#include "TelemetryTypes.h"
#include "TcpWaveEncoding.h"
#include "data_collector.h"
#include "SkyFpgaBackend.h"
#include "InternalEnvironmentSerialController.h"

#include <QObject>
#include <QTcpSocket>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <functional>
#include <optional>

#include "shared/concurrency/BoundedByteQueue.h"

namespace VaporView
{

struct ApplyConfigResult
{
    bool success = true;
    CommandErrorCode error_code = CommandErrorCode::Ok;
    QJsonObject json;
};

struct RtcmCorrectionStats
{
    quint64 bytes_received = 0;
    quint64 chunks_received = 0;
    quint64 dropped_bytes = 0;
    quint64 dropped_chunks = 0;
    quint64 last_receive_time_us = 0;
};

class SkyDeviceManager : public QObject
{
    Q_OBJECT

public:
    explicit SkyDeviceManager(QObject *parent = nullptr, TelemetryTransportType telemetryTransport = TelemetryTransportType::Serial);
    ~SkyDeviceManager() override;

    void setSimulateData(bool simulate, SimulatorDataMode mode = SimulatorDataMode::Realistic);
    void setFpgaSimulationEnabled(bool enabled);
    void loadConfig(const SkyConfig& config);
    const SkyConfig& config() const;
    void submitFpgaControl(QJsonObject operation, SkyFpgaBackend::Completion completion, const QString& correlationId = {}, const QString& sessionId = {});
    QJsonObject fpgaStatus() const;
    void setFpgaTransportForTesting(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport);

    bool connectDevice(SkyDeviceId id, CommandErrorCode *errorCode = nullptr,
                       const QString& correlationId = {}, const QString& sessionId = {});
    bool disconnectDevice(SkyDeviceId id, CommandErrorCode *errorCode = nullptr);
    bool reconnectDevice(SkyDeviceId id, CommandErrorCode *errorCode = nullptr,
                         const QString& correlationId = {}, const QString& sessionId = {});
    void connectAll(const QString& correlationId = {}, const QString& sessionId = {});
    void disconnectAll(bool publishLogs = true);
    void reconnectAll(const QString& correlationId = {}, const QString& sessionId = {});
    void shutdown(bool publishLogs = false);

    DeviceStatusItem status(SkyDeviceId id) const;
    QVector<DeviceStatusItem> allStatuses() const;
    ApplyConfigResult applyConfig(const SkyConfig& newConfig, const QString& correlationId = {}, const QString& sessionId = {});
    bool setPeakSearchRange(quint32 startIndex, quint32 endIndex, CommandErrorCode *errorCode = nullptr);
    bool configureEpsilonPacketRates(const EpsilonPacketRatesOperation& operation,
                                     CommandErrorCode *errorCode = nullptr,
                                     QString *errorMessage = nullptr,
                                     bool forceApply = true);
    std::function<CommandErrorCode()> prepareEpsilonOperation(const DeviceOperationRequest& request,
        std::shared_ptr<EpsilonSettingsSnapshot> snapshot = {}, std::shared_ptr<QString> message = {},
        std::shared_ptr<EpsilonMaintenanceResult> maintenance = {}, std::shared_ptr<EpsilonDgnssSnapshot> dgnss = {},
        std::shared_ptr<std::atomic_bool> cancel = {}, EpsilonMaintenanceProgress progress = {});
    void completeEpsilonOperation(const DeviceOperationRequest& request, CommandErrorCode result,
        const EpsilonSettingsSnapshot& snapshot = {});
    bool configureEpsilonMainAntennaLeverArm(
        const EpsilonMainAntennaLeverArmOperation& operation,
        CommandErrorCode *errorCode = nullptr,
        QString *errorMessage = nullptr);
    bool configureEpsilonRtcmInput(const EpsilonRtcmInputOperation& operation,
                                   CommandErrorCode *errorCode = nullptr,
                                   QString *errorMessage = nullptr);
    bool receiveRtcmCorrectionData(const QByteArray& data,
                                   CommandErrorCode *errorCode = nullptr);
    RtcmCorrectionStats rtcmCorrectionStats() const;
    bool setTemperatureTarget(quint8 channel, double celsius, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureOutputEnabled(quint8 channel, bool enabled, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureOutputMode(quint8 channel, quint16 mode, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureMaxOutputPercent(quint8 channel, quint16 percent, CommandErrorCode *errorCode = nullptr);
    bool setTemperaturePid(quint8 channel, quint32 kp, quint32 ki, quint32 kd, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureAutoPid(quint8 channel, quint16 mode, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureOvertempUpper(quint8 channel, double celsius, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureOvertempLower(quint8 channel, double celsius, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureSlope(quint8 channel, double celsiusPerSecond, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureStartupDelay(quint8 channel, quint16 seconds, CommandErrorCode *errorCode = nullptr);
    bool setTemperatureControllerMode(quint16 mode, CommandErrorCode *errorCode = nullptr, quint8 channel = 1);
    bool setTemperatureDeviceAddress(quint16 address, CommandErrorCode *errorCode = nullptr, quint8 channel = 1);
    bool setTemperatureRs485Baud(quint16 baudIndex, CommandErrorCode *errorCode = nullptr, quint8 channel = 1);
    bool setTemperatureOvertempOutputMode(quint16 mode, CommandErrorCode *errorCode = nullptr, quint8 channel = 1);
    bool setTemperatureSensorConfig(const TemperatureControllerCommand& command, CommandErrorCode *errorCode = nullptr);
    bool restoreTemperatureFactoryDefaults(CommandErrorCode *errorCode = nullptr, quint8 channel = 1);
    std::function<CommandErrorCode()> prepareTemperatureOperation(const CommandMessage& command);
    void completeTemperatureOperation(const CommandMessage& command, CommandErrorCode result);
    using Ai8PageCompletion = std::function<void(CommandErrorCode, QString, Ai8TemperatureControllerProtocol::PageData)>;
    using EpsilonCompletion = std::function<void(CommandErrorCode, QString, QByteArray)>;
    void submitFpgaEpsilonOperation(const DeviceOperationRequest& request, EpsilonCompletion completion,
                                    const QString& correlationId, const QString& sessionId);
    void submitFpgaAi8Page(const Ai8TemperatureControllerProtocol::PageData& page, bool write, Ai8PageCompletion completion);
    bool readAi8Page(Ai8TemperatureControllerProtocol::Page page,
                     const Ai8TemperatureControllerProtocol::Selection& selection,
                     Ai8TemperatureControllerProtocol::PageData& data,
                     CommandErrorCode *errorCode = nullptr,
                     QString *errorMessage = nullptr);
    bool writeAi8Page(const Ai8TemperatureControllerProtocol::PageData& requested,
                      Ai8TemperatureControllerProtocol::PageData& confirmed,
                      CommandErrorCode *errorCode = nullptr,
                      QString *errorMessage = nullptr);
    bool restoreAi8FactoryDefaults(Ai8TemperatureControllerProtocol::Page page,
                                   const Ai8TemperatureControllerProtocol::Selection& selection,
                                   Ai8TemperatureControllerProtocol::PageData& data,
                                   CommandErrorCode *errorCode = nullptr,
                                   QString *errorMessage = nullptr);

    EpsilonData latestEpsilon() const;
    std::optional<FpgaSensor::EpsilonDisplayPosition> latestFpgaDisplayPosition() const { return fpga_display_position_; }
    quint64 positionSampleTimeUs() const { return fpga_position_time_us_; }
    PtbData latestPtb() const;
    Hc2aData latestHc2a() const;
    LidarData latestLidar() const;
    TemperatureControllerData latestTemperatureController() const;
    Ai8TemperatureControllerProtocol::LiveData latestAi8TemperatureController() const;
    QVector<float> latestRawWaveform() const;
    QVector<float> latestWaveform() const;
    WaveformFeature latestWaveformFeature() const;
    double waveTcpActualRateHz() const;

signals:
    void recordingRawRequested(bool required);
    void internalEnvironmentUpdated(const VaporView::FpgaSensor::Reading& reading);
    void fpgaConfigurationApplied();
    void fpgaStatusChanged(QJsonObject document);
    void fpgaSensorUpdated(const VaporView::FpgaSensor::Reading& reading);
    void fpgaWaveformUpdated(const VaporView::FpgaWave::CompletedStream& stream);
    void fpgaHarmonicCycleReady(quint64 time, const VaporView::FpgaWave::CompletedStream& stream);
    void fpgaAdcCycleReady(quint64 time, const VaporView::FpgaWave::CompletedStream& stream);
    void fpgaRawFrameReceived(quint64 time, QByteArray bytes);
    void fpgaRawCommandReceived(quint64 time, QByteArray bytes);
    void fpgaRawUsbBytesReceived(quint64 time, QByteArray bytes);
    void fpgaSnapshotReceived(quint64 time, QJsonObject document);
    void deviceStatusChanged(SkyDeviceId id, DeviceStatusItem status);
    void epsilonDataUpdated(const EpsilonData& data);
    void ptbDataUpdated(const PtbData& data);
    void hc2aDataUpdated(const Hc2aData& data);
    void lidarDataUpdated(const LidarData& data);
    void temperatureControllerDataUpdated(const TemperatureControllerData& data);
    void ai8TemperatureControllerDataUpdated(const Ai8TemperatureControllerProtocol::LiveData& data);
    void waveformUpdated(quint64 timestampUs, QVector<float> samples);
    void waveformFeatureUpdated(const WaveformFeature& feature);
    void epsilonRawFrameReceived(quint64 timestampUs, quint8 packetId, quint8 serialNumber, QByteArray frame);
    void epsilonObservationEpochReceived(QByteArray encodedEpoch);
    void ptbRawResponseReceived(quint64 timestampUs, QByteArray response);
    void hc2aRawResponseReceived(quint64 timestampUs, QByteArray response);
    void lidarRawFrameReceived(quint64 timestampUs, quint16 protocol, QByteArray frame);
    void laserTemperatureControllerRawResponseReceived(quint64 timestampUs,
                                                       quint16 recordType,
                                                       QByteArray response);
    void systemTemperatureControllerRawResponseReceived(quint64 timestampUs,
                                                        quint16 recordType,
                                                        QByteArray response);
    void tcpRawWaveFrameReceived(quint64 timestampUs,
                                 QByteArray rawPayload,
                                 QByteArray harmonicPayload,
                                 TcpFloatEncoding floatEncoding);
    void logRecord(const VaporView::LogRecord& record);

private slots:
    void generateSimulatedData();
    void onWaveTcpConnected();
    void onWaveTcpDisconnected();
    void onWaveTcpReadyRead();
    void onWaveTcpError(QAbstractSocket::SocketError error);
    void finishWaveTcpConnect(const QString& event, bool failed, QVariantMap details = {});

private:
    friend class SkyRuntimeEpsilonContextTestAccess;
    friend class SkyRtcmWriterTestAccess;
    void ensureFpgaBackend();
    void acceptFpgaMeasurement(const FpgaSensor::AdaptedMeasurements& measurement);
    void invalidateFpgaMeasurements();
    const TelemetryTransportType telemetry_transport_;
    std::unique_ptr<SkyFpgaBackend> fpga_backend_;
    std::unique_ptr<QThread> ai8_page_worker_;
    std::unique_ptr<QThread> epsilon_worker_;
    std::unique_ptr<Ground::Devices::FpgaUsbTransport> fpga_test_transport_;
    bool simulate_fpga_ = false;
    DeviceStatusItem fpga_status_;
    DeviceStatusItem bmp390_status_,sht45_status_;
    std::unique_ptr<InternalEnvironmentSerialController> internal_serial_;
    std::optional<FpgaSensor::EpsilonDisplayPosition> fpga_display_position_;
    bool fpga_position_valid_ = false, fpga_velocity_valid_ = false;
    quint64 fpga_position_time_us_ = 0, fpga_velocity_time_us_ = 0;
    void initializeStatuses();
    bool disconnectDeviceInternal(SkyDeviceId id, CommandErrorCode *errorCode, bool publishLog);
    void setState(SkyDeviceId id, DeviceState state, quint16 errorCode = 0);
    DeviceStatusItem& mutableStatus(SkyDeviceId id);
    SerialDeviceConfig serialConfigFor(SkyDeviceId id) const;
    bool connectSerialCollector(SkyDeviceId id, const SerialDeviceConfig& config, CommandErrorCode *errorCode);
    bool connectWaveTcp(CommandErrorCode *errorCode);
    void disconnectWaveTcp();
    void processWaveTcpBuffer();
    void publishDeviceLog(LogLevel level,
                          const QString& category,
                          const QString& event,
                          const QString& message,
                          QVariantMap fields = QVariantMap(),
                          const char *file = VAPORVIEW_LOG_FILE,
                          const char *function = VAPORVIEW_LOG_FUNCTION,
                          int line = VAPORVIEW_LOG_LINE);
    void publishWaveform(const QVector<float>& harmonic);
    void handleEpsilonData(const EpsilonData& data);
    void handlePtbData(const PtbData& data);
    void handleHc2aData(const Hc2aData& data);
    void handleLidarData(const LidarData& data);
    void handleTemperatureControllerData(const TemperatureControllerData& data);
    void handleAi8TemperatureControllerData(const Ai8TemperatureControllerProtocol::LiveData& data);
    struct PendingRawEvent
    {
        bool observationEpoch = false;
        SkyDeviceId deviceId = SkyDeviceId::All;
        const void *collectorIdentity = nullptr;
        quint64 timestampUs = 0;
        quint16 metadata = 0;
        quint8 serialNumber = 0;
        QByteArray payload;
    };
    void enqueueRawEvent(PendingRawEvent event);
    void drainRawEvents();
    void scheduleRawEventDrain();
    void recordWaveTcpFrameTime(quint64 timestampUs);
    void invalidateDeviceData(SkyDeviceId id);
    void startRtcmWriter();
    void stopRtcmWriter();
    void rtcmWriterLoop(QString port, int baudRate, quint64 generation);
    void drainRtcmDiagnostics(quint64 generation);

    SkyConfig config_ = SkyConfig::defaults();
    bool simulate_data_ = false;
    SimulatorDataMode simulate_mode_ = SimulatorDataMode::Realistic;
    QElapsedTimer sounding_clock_;
    QTimer simulate_timer_;
    qreal simulate_phase_ = 0.0;

    DeviceStatusItem epsilon_status_;
    DeviceStatusItem ptb_status_;
    DeviceStatusItem hc2a_status_;
    DeviceStatusItem lidar_status_;
    DeviceStatusItem wave_tcp_status_;
    DeviceStatusItem temperature_controller_status_;
    DeviceStatusItem tec103_remote_status_;
    DeviceStatusItem ai8_temperature_controller_status_;

    std::shared_ptr<EpsilonCollector> epsilon_;
    std::shared_ptr<PtbCollector> ptb_;
    std::shared_ptr<Hc2aCollector> hc2a_;
    std::shared_ptr<LidarCollector> lidar_;
    std::shared_ptr<TemperatureControllerCollector> temperature_controller_;
    std::shared_ptr<TemperatureControllerCollector> tec103_remote_;
    std::shared_ptr<Ai8TemperatureControllerCollector> ai8_temperature_controller_;
    std::array<Ai8TemperatureControllerProtocol::ChannelParameters,
               Ai8TemperatureControllerProtocol::kChannelCount> simulated_ai8_channels_{};
    std::array<Ai8TemperatureControllerProtocol::InputParameters,
               Ai8TemperatureControllerProtocol::kParameterGroupCount> simulated_ai8_inputs_{};
    std::array<Ai8TemperatureControllerProtocol::OutputParameters,
               Ai8TemperatureControllerProtocol::kParameterGroupCount> simulated_ai8_outputs_{};
    Ai8TemperatureControllerProtocol::GlobalParameters simulated_ai8_global_{};
    bool simulated_ai8_pages_initialized_ = false;

    QTcpSocket *wave_socket_ = nullptr;
    QString wave_connect_correlation_id_;
    QString wave_connect_session_id_;
    quint64 wave_connection_generation_ = 0;
    QByteArray wave_buffer_;
    TcpFloatEncoding wave_float_encoding_ = TcpFloatEncoding::Unknown;
    quint64 wave_frame_count_ = 0;
    quint64 feature_frame_count_ = 0;
    quint64 last_feature_compute_time_us_ = 0;
    QVector<quint64> wave_frame_time_samples_us_;

    EpsilonData latest_epsilon_;
    PtbData latest_ptb_;
    Hc2aData latest_hc2a_;
    LidarData latest_lidar_;
    TemperatureControllerData latest_temperature_controller_;
    std::array<TemperatureControllerData, 2> tec_samples_{};
    Ai8TemperatureControllerProtocol::LiveData latest_ai8_temperature_controller_;
    mutable QVector<float> latest_raw_waveform_;
    mutable QByteArray latest_raw_waveform_payload_;
    TcpFloatEncoding latest_raw_waveform_encoding_ = TcpFloatEncoding::Unknown;
    mutable bool latest_raw_waveform_dirty_ = false;
    QVector<float> latest_waveform_;
    WaveformFeature latest_feature_;

    BoundedByteQueue<PendingRawEvent> pending_raw_events_{4ULL * 1024ULL * 1024ULL, 2048};
    std::atomic<bool> raw_event_drain_scheduled_{false};
    quint64 raw_event_drops_reported_ = 0;

    BoundedByteQueue<QByteArray> pending_rtcm_corrections_{512ULL * 1024ULL, 256};
    struct RtcmDiagnostic {
        bool recovered = false;
        QString port;
        int baudRate = 0;
        QString reason;
        QString detail;
        qint64 requestedBytes = 0;
        qint64 writtenBytes = 0;
        quint64 threadId = 0;
        quint64 timestampUs = 0;
        const char *file = nullptr;
        const char *function = nullptr;
        int line = 0;
    };
    std::mutex rtcm_diagnostic_mutex_;
    std::optional<RtcmDiagnostic> rtcm_first_failure_;
    std::optional<RtcmDiagnostic> rtcm_latest_diagnostic_;
    bool rtcm_diagnostics_active_ = false;
    bool rtcm_diagnostic_scheduled_ = false;
    bool rtcm_first_failure_delivered_ = false;
    bool rtcm_reported_failure_ = false;
    quint64 rtcm_diagnostic_generation_ = 0;
    QElapsedTimer rtcm_diagnostic_clock_;
    quint64 rtcm_writer_generation_ = 0;
    struct RtcmTestIo {
        std::function<bool()> open;
        std::function<qint64(const QByteArray&)> write;
        std::function<QString()> error;
        std::function<void()> close;
    };
    std::shared_ptr<RtcmTestIo> rtcm_test_io_;
    std::thread rtcm_writer_thread_;
    std::atomic<quint64> rtcm_correction_bytes_received_{0};
    std::atomic<quint64> rtcm_correction_chunks_received_{0};
    std::atomic<quint64> rtcm_correction_dropped_bytes_{0};
    std::atomic<quint64> rtcm_correction_dropped_chunks_{0};
    std::atomic<quint64> rtcm_correction_last_receive_time_us_{0};
    std::map<uint8_t, int> simulated_epsilon_packet_rates_;
    quint64 simulated_observation_time_us_ = 0;
    quint8 simulated_navigation_serial_ = 0;
    EpsilonMainAntennaLeverArmOperation simulated_epsilon_lever_arm_;
    EpsilonRtcmInputOperation simulated_epsilon_rtcm_input_;
};

}  // namespace VaporView

#endif
