#pragma once

#include "FpgaControlConfig.h"
#include "FpgaDeviceSession.h"
#include "FpgaUtcClock.h"
#include "FpgaSensorAdapter.h"
#include "LogService.h"
#include "EpsilonRawSatellite.h"
#include "data_types.h"

#include <QElapsedTimer>
#include <QMap>
#include <QJsonObject>
#include <QSet>
#include <QThread>
#include <deque>
#include <functional>
#include <optional>

namespace VaporView::Ground::Devices
{
class FpgaUartExchange;

// Lives in the USB worker thread. The page edits desired configuration; this
// controller owns hardware readback and serialized, verified operations.
class FpgaDeviceController final : public QObject
{
    Q_OBJECT
public:
    // Accessed only on the controller's owning worker thread.
    void setOperationLogContext(quint64 identity, const QString& correlationId, const QString& sessionId)
    { operationLogIdentity_ = identity; operationCorrelationId_ = correlationId; operationSessionId_ = sessionId; }
    void clearOperationLogContext(quint64 identity)
    { if (operationLogIdentity_ == identity) { operationLogIdentity_ = 0; operationCorrelationId_.clear(); operationSessionId_.clear(); } }
    enum class ConnectMode { RecoverEnabledModules, PreserveRunningModules };
    explicit FpgaDeviceController(std::unique_ptr<FpgaUsbTransport> transport = {}, QObject *parent = nullptr,
                                  quint16 virtualTcpPort = 0);
    ~FpgaDeviceController() override;
    bool connected() const { return session_ && session_->isOpen(); }
    bool ready() const { return ready_; }
    bool busy() const { return busy_ && !backgroundRefresh_; }
    int tec103PollIntervalMs() const { return tec103Timer_.interval(); }
    void setTec103PollHz(double hz)
    {
        if (hz >= 0.1 && hz <= 10.0) tec103Timer_.setInterval(qRound(1000.0 / hz));
    }
    bool temperatureConnected() const { return tec103Connected_; }
    const QMap<quint32, quint32>& hardwareValues() const { return registers_; }
    quint32 extensions() const { return session_?session_->capabilities().extensions:0; }
    QJsonObject extensionResult() const { return extensionResult_; }
    QJsonObject discoverDevices(const QString& backend = {}) const;

public slots:
    void connectDevice(const QString& locator, const QString& backend,
                       ConnectMode mode = ConnectMode::RecoverEnabledModules, std::optional<int> tec103StartupPorts = std::nullopt);
    QString disconnectDevice();
    QString disconnectForShutdown(const QString& logSource, bool localExit = false);
    void setLocalHandoffPath(const QString& path) { handoffPath_ = path; }
    void applyConfiguration(const FpgaControlConfig& config, const QString& section = QStringLiteral("all"));
    void setConfiguration(const FpgaControlConfig& config);
    void refresh();
    void executeOperation(const QJsonObject& request);
    void setAcquisition(bool enable, bool enableDacs = false, std::optional<FpgaControlConfig> config = std::nullopt);
    void setWaveform(int channel, bool enable);
    void setDac(int channel, bool enable);
    void setSensorEnabled(quint16 source, bool enable);
    void connectSensor(const QJsonObject& request);
    void configureSensor(const QJsonObject& request);
    void requestRecordingRaw(bool required);
    void setRawEnabled(bool enable);
    void setTemperature(double celsius);
    void replaySession(const QString& directory);
    void exportSession(const QString& directory, const QString& output);
    void snapshotConfiguration();

signals:
    void capabilitiesUpdated(quint32 extensions);
    void extensionCompleted(const QJsonObject& result);
    void transportConnectionChanged(bool connected);
    void operationFailed(bool transportReady);
    void connectionChanged(bool ready, bool busy, const QString& detail, bool forwardingRtcm = false);
    void hardwareValuesChanged(const QMap<quint32, quint32>& values);
    void sensorConfigurationApplied(quint16 source, const QMap<quint32, quint32>& values, const QJsonObject& parameters);
    void epsilonConfigurationPaused(bool paused);
    void utcPairingProgress(int matches, qint64 residualUs, const QJsonObject& clock);
    void managementUpdated(const QJsonObject& state);
    void observationEpochReceived(const QByteArray& encodedEpoch);
    void measurementUpdated(const VaporView::FpgaSensor::AdaptedMeasurements& measurements);
    void temperatureDataUpdated(const VaporView::TemperatureControllerData& data);
    void temperaturePortsChanged(const QJsonObject& ports);
    void tec103PortRequested(int port, bool enabled);
    void temperatureConnectionChanged(bool connected, const QString& detail, bool identifying = false);
    void waveformUpdated(const VaporView::FpgaWave::CompletedStream& stream);
    void harmonicCycleReady(quint64 hostTimestampUs, const VaporView::FpgaWave::CompletedStream& stream);
    void adcCycleReady(quint64 hostTimestampUs, const VaporView::FpgaWave::CompletedStream& stream);
    void logRecordGenerated(const VaporView::LogRecord& record);
    void rawFrame(quint64 hostTimestampUs, const QByteArray& wireBytes);
    void rawCommand(quint64 hostTimestampUs, const QByteArray& wireBytes);
    void rawUsbBytes(quint64 hostTimestampUs, const QByteArray& bytes);
    void snapshot(quint64 hostTimestampUs, const QJsonObject& document);
    void replayFinished(bool success, const QString& detail);

private:
    quint64 operationLogIdentity_ = 0;
    QString operationCorrelationId_;
    QString operationSessionId_;
    struct PendingConnectionLogContext { QString correlationId; QString sessionId; };
    QHash<quint16, PendingConnectionLogContext> pendingConnectionLogContexts_;
    enum class Kind { Management, Read, Write, Commit, Ping, Capabilities, Sensor, Wait, Delay, PrepareSensorConfig, FinishSensorConfig, CheckVersions, FinishRawStop, CheckTemperature, ConfirmConnection, FinishWatchdog, Callback, UartExchange };
    struct Step {
        Kind kind = Kind::Read;
        quint32 address = 0;
        QVector<quint32> values;
        quint16 count = 1, source = 1;
        quint32 mask = 0, expected = 0;
        QString label;
        std::function<void()> callback;
    };
    void installSession(std::unique_ptr<FpgaUsbTransport> transport);
    enum class BusyNotification { Normal, Silent, RtcmForwarding };
    bool begin(const QString& label, bool background = false, BusyNotification notify = BusyNotification::Normal);
    void advance();
    void completed(quint32 sequence, bool success, quint32 status, bool statusOnlyResponse);
    void fail(const QString& detail, bool operationScoped = true, bool preserveMotorOwner = false);
    void report(const QString& detail, LogLevel level = LogLevel::Warning, const char *file = VAPORVIEW_LOG_FILE, const char *function = VAPORVIEW_LOG_FUNCTION, int line = VAPORVIEW_LOG_LINE, bool operationScoped = true);
    void reportRawResult(bool enabled, bool succeeded, const QString& detail, const char *file = VAPORVIEW_LOG_FILE, const char *function = VAPORVIEW_LOG_FUNCTION, int line = VAPORVIEW_LOG_LINE);
    void trackConnection(quint16 source);
    void confirmConnection(quint16 source);
    void checkConnectionResults();
    void reportConnection(quint16 source, const QString& result, const QString& reasonCode, const QString& detail, const char *file = VAPORVIEW_LOG_FILE, const char *function = VAPORVIEW_LOG_FUNCTION, int line = VAPORVIEW_LOG_LINE);
    void checkImplicitAi8Target();
    void read(quint32 address, quint16 count = 1);
    void probe(quint32 address, quint32 api);
    void write(quint32 address, quint32 value);
    void verify(quint32 address, quint32 value);
    void waitFor(quint32 address, quint32 mask, quint32 expected);
    void commit(quint16 source, quint32 base);
    void readAll();
    bool validateWms(const FpgaControlConfig& config);
    void queueWmsConfiguration(FpgaControlConfig config);
    void queueAcquisitionStart(bool enableDacs, const FpgaControlConfig& config);
    void readExtensions();
    void persistParameters(quint32 command);
    void callback(std::function<void()> action);
    void executeExtension(const QJsonObject& request, bool polling = false);
    void queueEpsilonMailbox(const QJsonObject& request, bool retry);
    void logEpsilonAttempt(const QString& outcome);
    QElapsedTimer epsilonAttemptTimer_;
    void resetEpsilonTiming();
    void trackEpsilonConfiguration();
    void finishEpsilonPause(bool recovered);
    QElapsedTimer epsilonPause_, epsilonStreamWatch_, lastEpsilonFrame_;
    bool awaitingEpsilonFrames_ = false;
    QJsonObject deferredEpsilonTimeout_;
    struct UtcSample {
        quint64 tick = 0, us = 0;
        int fix = 0;
        QElapsedTimer received;
    };
    struct UtcPairing {
        quint64 tick = 0, sampleTick = 0;
        quint32 sequence = 0, seconds = 0, rejected = 0;
        qint64 residualUs = 0;
        int matches = 0;
        double hz = 0;
    };
    FpgaUtc::Reference utcReference_;
    quint64 clockTick_ = 0, satelliteTick_ = 0;
    int satelliteCount_ = 0;
    QElapsedTimer tickProgress_;
    QJsonObject utcClock_;
    UtcSample utcSample_, rawUtcSample_;
    bool autoAnchor_ = false;
    UtcPairing utcPairing_;
    void readPpsSnapshot();
    void resetUtcClock();
    void publishUtcClock(const QString& reason, qint64 residual = 0);
    void updateUtcAnchor();
    void revokeUtcAnchor();
    void deferExtensionOperation(const QJsonObject& request,quint64 generation,qint64 deadline);
    void configureTec103(bool enable, quint16 source);
    void queueTec103Configuration(bool enable, quint16 source);
    void closeUnidentifiedPort(int port, quint64 generation, quint64 revision);
    void appendLidarCommand(bool start);
    QString handoffPath_;
    bool localHardware_ = false;
    quint32 rawBeforeRecording_ = 0;
    bool transferAcquisition(bool restore, quint64 cookie = 0);
    void finishDropBaseline();
    std::optional<quint64> lastHeartbeatTick_;
    std::optional<quint32> firstProducerTotal_;
    QString shutdownSerialDevices(const QString& logSource);
    void publishTec103Ports();
    void pollTec103();
    void tryRefreshBackgroundStatus();
    void startStatusRefresh(bool background);
    void submitTec103Exchange(QJsonObject request, std::function<void(const QJsonObject&)> reply,
                              quint64 generation, quint64 revision, qint64 deadline);
    void stopTec103();
    void startSensorConfiguration(const QJsonObject& request, bool connectAfter);
    void prepareSensorConfiguration(quint16 source, quint32 baud, quint32 pollMs, bool connectAfter);
    bool appendSensorEnable(quint16 source, bool enable);
    bool enableUpload();
    void stopAndDrain();
    void finishWaveDrain();
    void inspectWaveCycle(const FpgaWave::CompletedStream& stream);
    void resetAcquisition();
    void recoverConnection(std::optional<int> tec103StartupPorts);
    void flushDropSummary();
    void noteDrop();
    void logDliaReadback(int channel, const QVector<quint32>& values);
    void publishManagementEvent(const QJsonObject& event);
    void logManagementEvent(const QJsonObject& event, bool afterStartup = false,
                            const char *file = VAPORVIEW_LOG_FILE,
                            const char *function = VAPORVIEW_LOG_FUNCTION,
                            int line = VAPORVIEW_LOG_LINE);
    void checkStartupWarnings();
    void acceptReading(const VaporView::FpgaSensor::Reading& reading);
    void flushPresentation();
    qint64 ai8WindowMs() const;
    void startAi8BusPause();
    void finishAi8BusPause();
    void deferAi8Expiry(qint64 now);
    bool versionsMatch(QString *detail) const;
    static quint64 nowUs();

    FpgaDeviceSession *session_ = nullptr;
    struct UartFault {
        bool lateReplyPossible = false;
        QString lastError;
        QElapsedTimer lastReport;
        int suppressed = 0;
    };
    std::array<UartFault, 2> uartFaults_{};
    FpgaUartExchange *uartExchange_ = nullptr;
    std::array<QThread,2> tec103WorkerThreads_;
    std::array<QObject*,2> tec103Workers_{};
    std::array<bool,2> tec103PollPending_{};
    void pollTec103Port(int i);
    QTimer tec103Timer_;
    std::array<std::chrono::steady_clock::time_point, 2> tec103NextStatus_{};
    bool tec103PollDeferred_ = false;
    TemperatureControllerData tec103Data_;
    std::array<TemperatureControllerData,2> tec103PortData_;
    static constexpr int kTec103MaxUnidentifiedFailures = 6;
    std::array<bool,2> tec103PortEnabled_{}, tec103PortConnected_{}, tec103PortIdentifying_{};
    std::array<bool,2> tec103BridgeOwned_{};
    std::array<bool,2> tec103Identified_{};
    std::array<bool,2> tec103Online_{};
    std::array<bool,2> tec103Valid_{};
    std::array<int,2> tec103IdentifyFailures_{};
    std::array<quint64,2> tec103Revision_{};
    quint64 tec103Generation_ = 0, tec103Ticket_ = 0;
    bool tec103Enabled_ = false, tec103Connected_ = false;
    QString tec103Detail_;
    bool tec103PollExchange_ = false;
    FpgaControlConfig configuration_;
    FpgaSensor::FpgaSensorAdapter adapter_;
    Ppk::RawSatelliteAssembler observations_;
    QJsonObject management_, pendingSensorParameters_;
    QTimer dropTimer_;
    QVariantMap dropReceiveTiming_;
    struct DliaDiagnostic {
        QString pendingTick;
        quint32 cycle = 0, flags = 0;
        quint64 tick = 0;
        bool complete = false, partial = false;
    };
    std::array<DliaDiagnostic, 2> dliaDiagnostics_{};
    quint64 eventDropDelta_ = 0, producerDropDelta_ = 0;
    qint64 dropWarningLastLogMs_ = 0;
    quint64 suppressedEventDropDelta_ = 0, suppressedProducerDropDelta_ = 0;
    quint64 suppressedDropIntervals_ = 0;
    QMap<quint32,quint64> sourceDropDeltas_, suppressedSourceDropDeltas_;
    QJsonObject extensionRequest_, extensionResult_;
    QVector<QJsonObject> pendingManagement_;
    std::optional<quint64> connectionStartTick_;
    QElapsedTimer connectionClock_;
    QMap<quint16,qint64> startupWarningDeadlines_;
    QMap<quint16,QJsonObject> startupWarnings_;
    QHash<quint16, PendingConnectionLogContext> startupWarningLogContexts_;
    std::deque<Step> steps_;
    std::optional<Step> current_;
    QMap<quint32, quint32> registers_;
    QMap<quint16, FpgaSensor::AdaptedMeasurements> latestReadings_;
    QMap<quint16, FpgaWave::CompletedStream> latestWaves_;
    QMap<quint16, qint64> lastReadingMs_;
    struct {
        qint64 anchor = 0;
        qint64 deadline = 0;
        qint64 gapEnd = 0; // zero while a transaction owns the bus
    } ai8Pause_;
    qint64 lastAi8ReplyMs_ = 0;
    quint16 lastAi8HostStatus_ = 0;
    QSet<quint16> dirtyReadings_, expiredReadings_;
    QMap<quint16, qint64> pendingConnections_;
    QSet<quint16> operationConnections_;
    QTimer presentationTimer_, statusTimer_, watchdogTimer_;
    bool backgroundStatusDue_ = false;
    QElapsedTimer waitTimer_;
    quint32 pendingSequence_ = 0;
    quint64 operationGeneration_ = 0;
    quint32 temperatureBaseline_ = 0;
    bool motorOwnerEnabled_ = false;
    bool interruptingForMotorStop_ = false;
    QSet<quint32> motorSafetySequences_;
    qint16 temperatureTarget_ = 0;
    const quint16 virtualTcpPort_;
    bool injected_ = false, ready_ = false, busy_ = false, replaying_ = false;
    bool wmsApplied_ = false;
    QSet<quint16> drainingSources_;
    QMap<quint16, quint32> reportedTails_, lastWaveCycle_;
    quint64 drainReplyTick_ = 0;
    struct AdcStopBoundary {
        quint64 tick = 0;
        std::optional<quint32> tailCycle;
    };
    std::array<AdcStopBoundary, 2> adcStop_{};
    bool backgroundRefresh_ = false, recoveringConnection_ = false, connectionRecoveryFailed_ = false;
    bool statusRefresh_ = false;
    QString operation_, detail_, installedBackend_;
    bool recordingRawRequired_ = false, recordingOwnsRaw_ = false, recordingRawRetry_ = false;
    std::optional<bool> rawOperation_;
};
}

Q_DECLARE_METATYPE(VaporView::FpgaSensor::AdaptedMeasurements)
