#ifndef VaporView_GROUND_TELEMETRY_SERVICE_H_
#define VaporView_GROUND_TELEMETRY_SERVICE_H_

#include "TelemetryCodec.h"
#include "TelemetryLink.h"
#include "LogService.h"
#include "SensorTransportPath.h"

#include "FpgaTelemetry.h"
#include <QHash>
#include <QSet>
#include <QObject>
#include <QTimer>
#include <QVector>
#include <memory>

namespace VaporView
{

class GroundTelemetryService : public QObject
{
    Q_OBJECT

public:
    struct ByteSample
    {
        qint64 time_ms = 0;
        qint64 bytes = 0;
    };

    explicit GroundTelemetryService(QObject *parent = nullptr);

    bool open(const QString& portName, int baudRate);
    bool openTcp(const QString& host, quint16 port);
    bool openTcpAsync(const QString& host, quint16 port);
    bool isConnecting() const;
    QString lastLinkError() const { return last_link_error_; }
    void close();
    bool isOpen() const;
    TelemetryTransportType transportType() const;
    QString endpointDescription() const;
    quint64 linkGeneration() const;
    double receiveBitsPerSecond() const;
    double transmitBitsPerSecond() const;
    quint64 totalReceivedBytes() const;
    quint64 totalTransmittedBytes() const;

    quint16 sendCommand(CommandId commandId, const QByteArray& payload = QByteArray(), QString *correlationId = nullptr,
                        qint64 expiresAtMs = 0);
    quint16 sendDeviceOperation(const DeviceOperationRequest& request);
    bool sendRtcmCorrectionData(const QByteArray& data);
    quint16 sendDeviceCommand(CommandId commandId, SkyDeviceId deviceId);
    quint16 sendRateCommand(CommandId commandId, quint16 hz);
    quint16 sendPeakSearchRangeCommand(quint32 startIndex, quint32 endIndex);
    void setRemoteSensorTransportPath(SensorTransportPath path);
    bool remoteFpgaRelay() const { return remote_fpga_relay_; }
    quint16 setSkyConfig(const QJsonObject& config, QString* correlationId = nullptr);
    quint16 saveSkyConfig();

signals:
    // CRC/version-checked frames from the existing decoder, without another link.
    void frameReceived(const VaporView::TelemetryFrame& frame);
    void linkOpenChanged(bool open);
    void basicTelemetryUpdated(const TelemetryBasic& data);
    void waveformUpdated(const DownsampledWaveform& waveform);
    void waveformFeatureUpdated(const WaveformFeature& feature);
    void statusUpdated(const TelemetryStatus& status);
    void temperatureControllerStatusUpdated(const TemperatureControllerData& data);
    void ai8TemperatureControllerStatusUpdated(const Ai8TemperatureControllerProtocol::LiveData& data);
    void fpgaStatusUpdated(const QJsonObject& status);
    void fpgaSensorUpdated(const VaporView::FpgaSensor::Reading& reading, quint64 sourceHostUs = 0);
    void epsilonObservationEpochReceived(const QByteArray& bytes);
    void internalEnvironmentUpdated(const VaporView::FpgaSensor::Reading& reading);
    void fpgaWaveformUpdated(const VaporView::FpgaWave::CompletedStream& stream);
    void fpgaCycleFeatureUpdated(quint64 hostTimeUs, const VaporView::FpgaWave::CompletedStream& stream);
    void deviceOperationResponseReceived(const DeviceOperationResponse& response);
    void commandAckReceived(const CommandAck& ack);
    void commandTimedOut(CommandId commandId, quint16 commandSeq);
    void commandRetried(CommandId commandId, quint16 commandSeq, quint64 linkGeneration);
    void skyConfigReceived(const QJsonObject& config);
    void skyConfigContextReceived(const QJsonObject& config, quint16 commandSequence, const QString& correlationId);
    void skyConfigApplyResultReceived(const QJsonObject& result);
    void skyConfigApplyResultContextReceived(const QJsonObject& result, quint16 commandSequence, const QString& correlationId);
    void serialPortDetectionResultReceived(const QJsonObject& result);

private slots:
    void onBytesReceived(const QByteArray& bytes);
    void onRetryTimer();

private:
    friend class GroundTelemetryServiceTestAccess;
    struct PendingCommand
    {
        CommandMessage command;
        QByteArray encodedPayload;
        int retry_count = 0;
        int retry_interval_ms = 800;
        qint64 next_retry_ms = 0;
        bool ack_received = false;
        bool context_session_observed = false;
        qint64 expires_at_ms = 0;
    };
    struct AwaitedConfigResult
    {
        CommandMessage command;
        bool sessionKnown = false;
    };

    void dispatchFrame(const TelemetryFrame& frame);
    bool sendCommandPayload(const PendingCommand& pending);
    bool openLink(std::unique_ptr<TelemetryLink> link);
    void attachLinkSignals();
    void clearPendingForDisconnect();
    void noteReceivedBytes(qint64 bytes);
    void noteTransmittedBytes(qint64 bytes);
    void publishTelemetryLog(LogLevel level,
                             const QString& category,
                             const QString& event,
                             const QString& message,
                             QVariantMap fields = QVariantMap(),
                             const QString& correlationId = {},
                             const QString& sessionId = {},
                             const char *file = VAPORVIEW_LOG_FILE,
                             const char *function = VAPORVIEW_LOG_FUNCTION,
                             int line = VAPORVIEW_LOG_LINE);
    void reportProtocolDiagnostic(LogLevel level,
                                  const QString& category,
                                  const QString& event,
                                  const QString& message,
                                  const QVariantMap& fields = QVariantMap());

    std::unique_ptr<TelemetryLink> link_;
    QString last_link_error_;
    TelemetryTransportType transport_type_ = TelemetryTransportType::Tcp;
    TelemetryCodec codec_;
    QTimer retry_timer_;
    bool remote_fpga_relay_ = false;
    quint64 link_generation_ = 0;
    quint16 next_frame_seq_ = 1;
    quint16 next_command_seq_ = 1;
    RtcmFrameSequence rtcm_sequence_;
    bool rtcm_observability_supported_ = false;
    QHash<quint16, PendingCommand> pending_commands_;
    // Completed contextual results may arrive before their ACK. These entries
    // reserve only command sequences, never device request IDs.
    QHash<quint16, CommandMessage> completed_awaiting_ack_;
    QHash<quint16, CommandMessage> config_completed_awaiting_ack_;
    QHash<quint16, AwaitedConfigResult> config_results_awaited_;
    QSet<quint16> command_sequences_being_sent_;
    QSet<quint32> device_requests_being_sent_;
    QHash<TelemetryLink *, int> open_changed_depth_;
    // Briefly retain ACK context for peers that also send a typed result.
    QHash<quint32, CommandMessage> recently_rejected_operations_;

    QVector<ByteSample> rx_byte_samples_;
    QVector<ByteSample> tx_byte_samples_;
    quint64 total_rx_bytes_ = 0;
    quint64 total_tx_bytes_ = 0;
    quint64 last_logged_crc_errors_ = 0;
    quint64 last_logged_dropped_frames_ = 0;
    qint64 last_decoder_diagnostic_ms_ = 0;
};

}  // namespace VaporView

#endif
