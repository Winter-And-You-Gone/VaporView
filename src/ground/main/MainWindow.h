#ifndef VaporView_MAIN_WINDOW_H_
#define VaporView_MAIN_WINDOW_H_

#include "shared/session/RecordingSelection.h"
#include "LogService.h"
#include "EpsilonSettings.h"
#include "Ai8TemperatureControllerProtocol.h"
#include "SkyConfig.h"
#include "data_collector.h"
#include "data_types.h"
#include "TelemetryTypes.h"
#include "TcpWaveEncoding.h"
#include <QByteArray>
#include <QJsonObject>
#include <QMainWindow>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QWidget>
#include <QMenuBar>
#include <QToolBar>
#include <QTextEdit>
#include <QGroupBox>
#include <QFrame>
#include <QComboBox>
#include <QDateTime>
#include <QPushButton>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QAction>
#include <QActionGroup>
#include <QScrollArea>
#include <QLineEdit>
#include <QList>
#include <QVector>
#include <QHash>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class RtkConfigDialog;
class QFile;
class QEvent;
class QCloseEvent;
class QResizeEvent;
class QSplitter;
class QToolButton;
class QButtonGroup;
class QRadioButton;
class QStackedWidget;
class QCheckBox;
class QListView;
class QProgressBar;
class QPlainTextEdit;
class TcpWavePanel;
class SessionViewerWindow;
class GnssPanel;
class ImuPanel;
class PtbPanel;
class Hc2aPanel;
class LidarPanel;
class TemperatureControllerPanel;
class TemperatureTrendPlotWidget;
namespace VaporView::FpgaSensor { struct Reading; struct AdaptedMeasurements; }
namespace VaporView::FpgaWave { struct CompletedStream; }
namespace VaporView { class SingleLevelPopupMenu; }
namespace VaporView::Ground::Widgets { class EpsilonPanel; }
namespace VaporView::Ground::Widgets { class Ai8TemperatureControllerPanel; }
namespace VaporView::Ground::Widgets { class Ai8TemperatureOverviewPanel; }
namespace VaporView::Ground::Widgets { class DevicePanelCoordinator; }
namespace VaporView::Ground::Widgets { class SourceModeOverviewSwitchButton; }
namespace VaporView::Ground::Widgets { class TemperatureControllerOverviewPanel; }
namespace VaporView::Ground::Navigation { class CombinationNavigationPage; }
namespace VaporView::Ground::Navigation { class EpsilonConfigPanel; }
#ifdef VAPORVIEW_HAS_OSGEARTH
namespace VaporView::Ground { class Map3DController; struct Map3DLivePipelineTest; }
namespace VaporView::Map3D { struct Map3DLiveTelemetrySnapshot; }
#endif
namespace VaporView::Ground::Devices { struct CollectorSet; }
namespace VaporView::Ground::Devices { class LocalDeviceConnectionController; }
namespace VaporView::Ground::Devices { class LocalConnectionCoordinator; }
namespace VaporView::Ground::Devices { class RemoteSkyController; }
namespace VaporView::Ground::Devices { class FpgaDeviceController; }
namespace VaporView::Ground::Devices { struct SerialPortDetectionResult; }
namespace VaporView::Ground::Devices { class Ai8DeviceSession; }
namespace VaporView::Ground::Devices { enum class Ai8Operation; struct Ai8SessionResult; }
namespace VaporView::Ground::Devices { class EpsilonDeviceSession; }
namespace VaporView::Ground::Devices { enum class EpsilonOperation; struct EpsilonSessionResult; }
namespace VaporView::Ground::Devices { class Rd105DeviceSession; }
namespace VaporView::Ground::Devices { struct Rd105SessionResult; }
namespace VaporView::Ground { struct EpsilonDeviceOperation; }
namespace VaporView::Ground::Devices { class UiTestDataModel; enum class UiTestScenario; }
namespace VaporView::Ground::Session { class GroundRecordingService; }
namespace VaporView::Ground::Calibration { class CalibrationService; }
namespace VaporView::Ground::Session { class RecordingScheduleController; }
namespace VaporView::Ground::Main
{
enum class AppSidebarMode;
enum class LogUiViewMode;
struct MainWindowState;
struct RemoteTelemetrySummarySections;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr, std::shared_ptr<VaporView::Ground::Calibration::CalibrationService> calibration = {},
                        quint16 virtualFpgaPort = 0);
    ~MainWindow() override;

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    void testRenderTelemetryRates(const QString& down, const QString& up, const QString& features);
    int testHoverSyncExecutionCount() const;
    void testResetHoverSyncExecutionCount();
    VaporView::Ground::Devices::RemoteSkyController *testRemoteSkyController();
    VaporView::Ground::Devices::FpgaDeviceController *testFpgaController();
    void testEmitRealtimePeakTrend(quint16 source, quint32 cycle, quint64 tick,
                                   quint64 hostUs, double peak, double raw);
    void testSetLocalTemperatureCommandObserver(std::function<void(VaporView::CommandId)> observer);
    void testInjectRemoteSkyConfig(const QJsonObject& object);
    void testInjectRemoteSkyApplyResult(const QJsonObject& result);
    QJsonObject testRemoteSkyConfigFromDeviceConfigUi(QString *errorMessage = nullptr) const;
    QString testRemoteSkyConfigStatusText() const;
    QJsonObject testLocalDeviceConfigSnapshot() const;
    QJsonObject testRemoteSkyLinkConfigSnapshot() const;
    void testInjectRemoteSerialPortDetectionResult(const QJsonObject& result);
    void testApplyLocalPortDetection(const QString& deviceKey,
                                     const QString& port,
                                     const QString& baud);
#endif

#if defined(VAPORVIEW_HAS_OSGEARTH) && defined(VAPORVIEW_MAIN_WINDOW_TESTING)
    int testPendingMap3DSampleCount() const;
    qint64 testLatestPendingMap3DRecordTimestampUs() const;
    bool testMap3DFlushTimerActive() const;
    QString testLastMap3DDropReason() const;
    void testMaybeForwardMap3DSampleForMap3D(const VaporView::EpsilonData& epsilonData,
                                             quint64 recordTimestampUs);
    void testOnRemoteBasicTelemetryUpdatedForMap3D(const VaporView::TelemetryBasic& telemetry);
#endif

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray& eventType, void *message, qintptr *result) override;
#endif
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private slots:
    void onTelemetryLinkClicked();
    void onConnectClicked();
    void onDisconnectClicked();
    void onEpsilonDataReady();
    void onGnssDataReady();
    void onImuDataReady();
    void onPtbDataReady();
    void onHc2aDataReady();
    void onLidarDataReady();
    void onTemperatureControllerDataReady();
    void onAi8TemperatureControllerDataReady();
    void onAi8ReadPageRequested();
    void onAi8WritePageRequested(const VaporView::Ai8TemperatureControllerProtocol::PageData& changes);
    void onRefreshTimer();
    void onClearLogClicked();
    void onRefreshPortsClicked();
    void onAutoDetectPortsClicked();
    void onRestoreDeviceConfigDefaultsClicked();
    bool anySensorDeviceConnectedOrBusy() const;
    void onChooseRecordingDirectoryClicked();
    void onSwitchLanguage();
    void onReconfigureEpsilonClicked();
    void onConfigureEpsilonRtcmPortClicked();
    void onConfigureEpsilonPacketRatesClicked();
    void onGlobalRateChanged(const QString& text);
    void onGnssRateChanged(const QString& text);
    void onImuRateChanged(const QString& text);
    void onPtbRateChanged(const QString& text);
    void onHc2aRateChanged(const QString& text);
    void onLidarRateChanged(const QString& text);
    void onTemperatureRateChanged(const QString& text);
    void onRtkConfigClicked();
    void onOpenSessionViewerClicked();
    void onOpenMap3DWindowClicked();
    void onOpenMap3DDiagnosticsClicked();
    void onCheckUpdatesClicked();
    void onFontScaleTriggered(QAction *action);
    void onCancelConnectClicked();
    void onToggleTheme();
    void onTcpRawWaveFrameReady(quint64 timestampUs, QByteArray rawSignalPayload, QByteArray harmonicPayload, VaporView::TcpFloatEncoding floatEncoding);
    void onScheduledRecordingClicked();
    void onScheduledRecordingTick();
    void onStartRecordingClicked();
    void onPauseRecordingClicked();
    void onStopRecordingClicked();
    void onDataSourceModeChanged(int index);
    void onRemoteBasicTelemetryUpdated(const VaporView::TelemetryBasic& telemetry);
    void onRemoteWaveformUpdated(const VaporView::DownsampledWaveform& waveform);
    void onRemoteWaveformFeatureUpdated(const VaporView::WaveformFeature& feature);
    void onRemoteTelemetryStatusUpdated(const VaporView::TelemetryStatus& status);
    void onRemoteTemperatureControllerStatusUpdated(const VaporView::TemperatureControllerData& controllerData);
    void onRemoteAi8TemperatureControllerStatusUpdated(
        const VaporView::Ai8TemperatureControllerProtocol::LiveData& data);
    void onAi8SessionAvailabilityChanged(bool available, const QString& reason);
    void onAi8SessionOperationStarted(
        quint64 requestId, VaporView::Ground::Devices::Ai8Operation operation);
    void onAi8SessionOperationFinished(
        const VaporView::Ground::Devices::Ai8SessionResult& result);
    void onAi8SessionPageDataAvailable(
        const VaporView::Ai8TemperatureControllerProtocol::PageData& data);
    void onEpsilonSessionAvailabilityChanged(bool available, const QString& reason);
    void onEpsilonSessionOperationStarted(
        quint64 requestId, VaporView::Ground::Devices::EpsilonOperation operation);
    void onEpsilonSessionOperationFinished(
        const VaporView::Ground::Devices::EpsilonSessionResult& result);
    void onEpsilonSettingsReadRequested(VaporView::EpsilonSettingsGroup group);
    void onEpsilonSettingsApplyRequested(const VaporView::EpsilonSettingsOperation& operation);
    void onEpsilonMaintenanceRequested(VaporView::EpsilonMaintenanceAction action);
    void onEpsilonDgnssReadRequested();
    void onEpsilonDgnssApplyRequested(const VaporView::EpsilonDgnssOperation& operation);
    void onEpsilonMaintenanceCancelRequested();
    void onEpsilonDeviceRestartRequested();
    bool prepareEpsilonSettingsOperation(VaporView::Ground::EpsilonDeviceOperation& operation);
    void onRd105SessionAvailabilityChanged(bool available, const QString& reason);
    void onRd105SessionOperationStarted(
        quint64 requestId,
        VaporView::CommandId command,
        VaporView::TemperatureControllerCommand payload);
    void onRd105SessionOperationFinished(
        const VaporView::Ground::Devices::Rd105SessionResult& result);
    void onRemoteCommandAckReceived(const VaporView::CommandAck& ack);
    void onRemoteSerialPortDetectionResult(const QJsonObject& result);
    void onRemoteLinkOpenChanged(bool open);
    void onRemoteSkyConfigReadClicked();
    void onRemoteSkyConfigApplyClicked();
    void onRemoteSkyConfigSaveClicked();
    void onUiTestModeTriggered(bool enabled);
    void onUiTestScenarioTriggered(QAction *action);

private:
    SessionViewerWindow *ensureSessionViewerWindow();
    friend struct MainWindowRecordingTestAccess;
    friend struct MainWindowRtcmTestAccess;
    void applyLocalPortDetections(
        const QVector<VaporView::Ground::Devices::SerialPortDetectionResult>& detections);
    using AppSidebarMode = VaporView::Ground::Main::AppSidebarMode;
    using RemoteTelemetrySummarySections = VaporView::Ground::Main::RemoteTelemetrySummarySections;

    void setupMenuBar();
    void setupToolBar();
    void initializeGateway();
    void configureGatewayRuntime();
    QString prepareGatewayListenerCommand(VaporView::CommandId command, QByteArray& payload, QString& detail);
    void updateGatewayTray();
    void showGatewaySettings();
    void exitApplication();
    void setupCustomTitleBar();
    void setupCentralWidget();
    void setupConfigPanel();
    void setupDeviceConfigPage();
    void setupFpgaControlPage();
    void shutdownFpgaWorker();
    void invalidateFpgaMeasurements();
    void clearExternalSensorReadings();
    void syncExternalSensorRoute();
    void clearFlightMeasurements();
    void noteFlightAltitude(quint64 time, double height);
    void noteFlightTec(const VaporView::TemperatureControllerData& data);
    void applyExternalFpgaReading(const VaporView::FpgaSensor::Reading& reading);
    void receiveFpgaMeasurements(const VaporView::FpgaSensor::AdaptedMeasurements &measurements);
    void receiveFpgaWaveform(const VaporView::FpgaWave::CompletedStream &stream);
    void updateInternalEnvironment(const VaporView::FpgaSensor::Reading &reading);
    void refreshInternalEnvironment();
    void refreshFpgaTemperaturePanels();
    void updateFpgaPageBackend();
    void syncFpgaDeviceConfigUi();
    void scheduleFpgaDeviceConfigUi();
    bool homeFpgaDeviceSelected(VaporView::SkyDeviceId device) const;
    void setHomeFpgaDeviceSelected(VaporView::SkyDeviceId device, bool selected);
    QMap<quint16, QJsonObject>& fpgaSensorDrafts();
    QJsonObject fpgaSensorConnectRequest(quint16 source);
    void confirmFpgaSensorDraft(quint16 source, const QMap<quint32, quint32>& registers);
    void sendRemoteFpgaControl(const QJsonObject& request);
    void receiveRemoteFpgaStatus(const QJsonObject& status);
    void setupDataPanels();
    void setupLogPanel();
    void configureComboPopup(QComboBox *combo) const;
    void configureComboPopupsIn(QWidget *scope) const;
    void installLocalSerialPortComboBehavior(QComboBox *combo);
    void refreshLocalSerialPortComboOptions(QComboBox *combo, const QStringList& ports, const QString& preferredText = QString());
    void setLocalSerialPortComboText(QComboBox *combo, const QString& text);
    QString localSerialPortComboValue(const QComboBox *combo) const;
    QString localSerialPortItemValue(const QComboBox *combo, int index) const;
    QString normalizedLocalSerialPortText(const QString& text) const;
    void installRemoteSkySerialPortComboBehavior(QComboBox *combo);
    void refreshRemoteSkySerialPortComboOptions(QComboBox *combo, const QString& preferredText = QString());
    void setRemoteSkySerialPortComboText(QComboBox *combo, const QString& text);
    QString remoteSkySerialPortComboValue(const QComboBox *combo) const;
    QString remoteSkySerialPortItemValue(const QComboBox *combo, int index) const;
    void beginManualLocalSerialPortEntry(QComboBox *combo);
    void finishManualLocalSerialPortEntry(QComboBox *combo, bool accept);
    bool handleLocalSerialPortManualEntryEvent(QObject *watched, QEvent *event);
    void beginManualRemoteSkySerialPortEntry(QComboBox *combo);
    void finishManualRemoteSkySerialPortEntry(QComboBox *combo, bool accept);
    bool handleRemoteSkySerialPortManualEntryEvent(QObject *watched, QEvent *event);
    bool isLocalSerialPortManualOption(const QComboBox *combo, int index) const;
    bool isLocalSerialPortManualOptionText(const QString& text) const;
    bool isRemoteSkySerialPortManualOption(const QComboBox *combo, int index) const;
    QString manualLocalSerialPortOptionText() const;
    QString remoteSkySerialPortManualOptionText() const;
    void refreshLocalSerialPortManualOptionTexts();
    void refreshRemoteSkySerialPortManualOptionTexts();
    void loadModernStyleSheet();
    void logFpgaDiagnostic(const QString &message, VaporView::LogLevel level = VaporView::LogLevel::Warning);
    void publishGroundLog(VaporView::LogLevel level,
                          const QString& category,
                          const QString& event,
                          const QString& message,
                          QVariantMap fields = {},
                          const char *file = VAPORVIEW_LOG_FILE,
                          const char *function = VAPORVIEW_LOG_FUNCTION,
                          int line = VAPORVIEW_LOG_LINE);
    void publishTemperatureCommandLog(VaporView::LogLevel level,
                                      const QString& event,
                                      const QString& message,
                                      QVariantMap fields = {},
                                      const char *file = VAPORVIEW_LOG_FILE,
                                      const char *function = VAPORVIEW_LOG_FUNCTION,
                                      int line = VAPORVIEW_LOG_LINE);
    void updateRecordingStatusLabel();
    qint64 uiTestRecordingElapsedMs() const;
    void startOrResumeUiTestRecording();
    void pauseUiTestRecording();
    void resetUiTestRecording();
    bool isUiTestMode() const;
    bool canEnterUiTestMode(QString *reason = nullptr) const;
    void setRemoteSimulationEnabled(QAction *action, bool enabled);
    void setUiTestModeEnabled(bool enabled);
    void setUiTestScenario(VaporView::Ground::Devices::UiTestScenario scenario);
    void applyUiTestSnapshot();
    void openUiTestSourceWindow();
    void resetReplayDisplays(bool replay);
    bool runUiTestEpsilonOperation(const QString& operation, std::function<QString()> completion, int delayMs = 300);
    void updateUiTestModeUi();
    void publishUiTestEvent(const QString& event,
                            const QString& message,
                            QVariantMap fields = {});
    void captureUiTestWidgetState();
    void restoreUiTestWidgetState();
    void enqueueUiLogRecord(const VaporView::LogRecord& record);
    void flushPendingUiLogRecords();
    void startEpsilonReconfigureProgress(int total_steps = 100);
    void setEpsilonReconfigureProgress(int current_step,
                                       int total_steps,
                                       const QString& stage = QString());
    void updateEpsilonReconfigureProgress();
    void stopEpsilonReconfigureProgress();
    void setLogViewMode(VaporView::Ground::Main::LogUiViewMode mode);
    void setDefaultLogViewMode(VaporView::Ground::Main::LogUiViewMode mode);
    void settleLogViewAtBottom();
    void scheduleLogViewBottomFollow();
    void scrollLogViewToBottom();
    bool isLogViewNearBottom() const;
    void updateLogFollowState();
    void updateLogUnreadUi();
    void clearLogUnreadState();
    void updateLogFilterAction();
    void renderLogView();
    bool shouldShowLogRecord(const VaporView::LogRecord& record) const;
    void rebuildRecordingRateMenu();
    void setRecordingExportRateHz(int rate, bool should_log = true);
    void applyEpsilonMainAntennaLeverArm(
        double x_m,
        double y_m,
        double z_m,
        std::function<void(bool, const QString&)> completion);
    void setImuRecordingRateHz(int rate, bool should_log = true);
    void setWaveformRecordingRateHz(int rate, bool should_log = true);
    QString defaultRecordingDirectory() const;
    QString configuredRecordingDirectory() const;
    void openStorageManager();
    QString scheduledRecordingStartBlockReason() const;
    bool scheduledRecordingSessionOpen() const;
    bool tryStartScheduledRecording(QString *failureReason = nullptr);
    bool tryStopScheduledRecording();
    void updateScheduledRecordingAction();
    bool startRecordingSession(const VaporView::Session::RecordingSelection& selection = {}, bool scheduled = false);
    void pauseRecordingSession(bool announce = true);
    void stopRecording(bool announce = true);
    void updateConnectionStatus(bool connected);
    bool homeDeviceConnected(VaporView::SkyDeviceId device) const;
    bool localDeviceEnabled(VaporView::SkyDeviceId device) const;
    void loadLocalDeviceEnabledState();
    void saveLocalDeviceEnabledState() const;
    bool homeDevicePortSelected(VaporView::SkyDeviceId device) const;
    bool localDeviceActionEnabled(VaporView::SkyDeviceId device, bool connected) const;
    VaporView::DeviceState homeDeviceActionState(VaporView::SkyDeviceId device) const;
    quint16 homeFpgaSensorSource(VaporView::SkyDeviceId device) const;
    QJsonObject homeTec103Port(VaporView::SkyDeviceId device) const;
    VaporView::DeviceState homeFpgaDeviceState(VaporView::SkyDeviceId device) const;
    double homeFpgaSensorRate(VaporView::SkyDeviceId device) const;
    VaporView::DeviceState homeFpgaDeviceActionState(VaporView::SkyDeviceId device) const;
    QString homeFpgaUnavailableReason(VaporView::SkyDeviceId device) const;
    void setHomeFpgaDeviceEnabled(VaporView::SkyDeviceId device, bool enabled);
    void executeHomeFpgaDeviceAction(VaporView::SkyDeviceId device, bool enabled);
    void queueFpgaAction(std::function<void()> action, std::function<void(const QString&)> cancel,
        std::function<bool()> canRun = {});
    void processFpgaActions();
    void cancelFpgaActions();
    bool homeFpgaNeedsConnect(VaporView::SkyDeviceId device);
    void connectNextHomeFpgaDevice();
    void handleHomeFpgaFailure(bool transportReady);
    QMap<quint32, quint32> homeFpgaRegisters() const;
    quint32 homeFpgaExtensions() const;
    void submitFpgaInstrument(const QJsonObject& request,std::function<void(const QJsonObject&)> reply);
    void executeFpgaInstrument(const QJsonObject& request,std::function<void(const QJsonObject&)> reply);
    bool enqueueFpgaRtcm(const QByteArray& bytes);
    void drainFpgaRtcm();
    std::function<void(const QJsonObject&)> fpgaRtcmCompletion(const QString& correlationId);
    void updateHomeFpgaWaveActions();
    void requestHomeFpgaWaveAction(bool raw, bool enabled);
    void finishHomeFpgaRawStart();
    VaporView::DeviceState homeOverviewState(VaporView::SkyDeviceId device, VaporView::DeviceState state) const;
    void triggerHomeDeviceAction(VaporView::SkyDeviceId device, bool overview = false);
    void startHomeDeviceActionSpinner(VaporView::SkyDeviceId device);
    bool homeDeviceActionSpinnerActive(VaporView::SkyDeviceId device, qint64 nowMs) const;
    int homeDeviceActionSpinnerDegrees(VaporView::SkyDeviceId device, qint64 nowMs) const;
    void updateHomeDeviceStatusCapsules();
    QString homeDeviceMeasurementWarning(VaporView::SkyDeviceId device, qint64 nowMs);
    bool localDeviceDataFresh(VaporView::SkyDeviceId device, qint64 timeoutMs) const;
    void updateHomeDeviceActionSpinnerIcons();
    void triggerHomeMotionDeviceAction();
    void startHomeMotionDeviceActionSpinner(bool disconnecting);
    bool updateHomeMotionDeviceControls(qint64 nowMs, bool animationOnly = false);
    bool anyCollectorRunning() const;
    bool anyLocalDeviceConnected() const;
    void configureLocalConnectionCoordinator();
    QStringList getAvailablePorts();
    void setEnglish(bool english);
    void setFontScale(int percent);
    void showAboutDialog();
    void applyStyleConfiguration();
    void syncDeviceConfigNumericColumnFonts();
    QString themedStyleSheet() const;
    QString scaledStyleSheet(const QString& styleSheet) const;
    void applyScaledUiMetrics();
    void updateResponsiveHomeLayout();
    void queueResponsiveHomeLayoutRefresh();
    bool shouldUseCompactHomeLayout() const;
    void updateThemeAction();
    void updateThemedIcons();
    void updateRtkConfigIcon();
    void updateFontScaleMenuCheckIcons();
    QString currentMainPageTitleText() const;
    void updateCustomTitleBarTitleWidth();
    void updateCustomTitleBarTexts();
    void updateCustomTitleBarStyle();
    void updateWindowControlButtons();
    void updateSidebarNavIcons();
    void updateAppSidebarButtonTexts();
    void syncRtkConfigPageState();
    void updateAppSidebarForWidth(int width, bool snapToNearest);
    void finishAppSidebarResize();
    AppSidebarMode appSidebarModeForWidth(int width) const;
    int snappedAppSidebarWidth(int width) const;
    void setAppSidebarWidth(int width);
    int currentAppSidebarWidth() const;
    void saveAppSidebarWidth() const;
    int appSidebarIconOnlyWidth() const;
    int appSidebarDefaultWidth() const;
    void toggleWindowMaximized();
    bool isWindowMaximizedForUi() const;
    void rememberNormalWindowGeometry();
    QRect fallbackNormalWindowGeometry() const;
    QRect currentScreenAvailableGeometry() const;
    void setupWindowBorderFrames();
    void updateWindowBorderFrames();
    void setupWindowResizeHandles();
    void updateWindowResizeHandles();
    QToolButton *createTitleBarActionButton(QAction *action, QWidget *parent);
    QToolButton *createTitleBarIconButton(const QString& objectName, QWidget *parent);
    QFrame *addTitleBarSeparator(QHBoxLayout *layout);
    void onDeveloperOptionsToggled(bool enabled);
    void updateDeveloperSwitchVisibility();
    void discardTitleApplicationMenuPanel();
    void createTitleApplicationMenuPanel();
    void showTitleApplicationMenu();
    bool shouldStartWindowMove(QObject *watched) const;
    bool belongsToMainWindow(QWidget *widget) const;
    void scheduleMainHoverSync();
    void ensureHoverParticipantCache();
    void clearMainHoverState();
    bool isPointInWindowResizeBorder(const QPoint& globalPos) const;
    bool isHoverParticipantHitAt(const QWidget *widget, const QPoint& globalPos) const;
    void syncMainHoverStateFromCursor();
    int scalePixels(int pixels) const;
    int minimumLogSidePanelWidth() const;
    void setLogSidePanelToMinimumWidth();
    void toggleLogSidePanel();
    void setLogSidePanelCollapsed(bool collapsed);
    void updateLogSidePanelToggleButton();
    bool isAppSidebarCollapsed() const;
    void toggleAppSidebarFromLogo();
    void setCustomLogoHovered(bool hovered);
    void updateCustomLogoPixmap();
    void updateCustomLogoTooltip();
    void applyAllSampleRates();
    void loadRememberedInputState();
    void saveRememberedInputState() const;
    void bindRememberedInputState();
    bool applyImuDeviceProfile(const QString& requestedFormat = QString(), int requestedBaud = -1, int requestedRate = -1);
    void setImuFormatSelection(const QString& format);
    void setImuBaudSelection(int baud);
    void setImuRateSelection(int rate);
    void invalidateTemperatureControllerDataUi();
    void stopAllCollectors();
    VaporView::Ground::Devices::CollectorSet snapshotCollectors() const;
    void finishConnectionAttempt(bool connected);
    void updateRecordingActionStates();
    bool isRemoteSkyMode() const;
    bool isRemoteSkyTcpMode() const;
    void requestSourceModeSelection(bool remoteSelected);
    void updateSourceModeUi();
    void syncDeviceConfigPageForCurrentTarget();
    void updateLocalDeviceConfigFromUi() const;
    void refreshDeviceConfigUiFromLocalModel();
    void updateRemoteSkyLinkConfigFromUi() const;
    void refreshDeviceConfigUiFromRemoteSkyLinkModel();
    void enterLocalDeviceConfigMode();
    void enterRemoteSkyDeviceConfigMode();
    void setRemoteSkyConfigUi(const VaporView::SkyConfig& config);
    VaporView::SkyConfig remoteSkyConfigFromDeviceConfigUi(QString *errorMessage = nullptr) const;
    void refreshRemoteSkyConfigRawFromVisual();
    bool applyRemoteSkyConfigRawToVisual(QString *errorMessage = nullptr);
    void setRemoteSkyConfigJsonValidation(bool valid, const QString& errorMessage = QString());
    void markRemoteSkyConfigDirty(bool syncRawJsonFromVisual = true);
    void setRemoteSkyConfigStatus(const QString& text, bool error = false);
    void updateRemoteSkyConfigControlsState();
    void requestRemoteSkyConfigIfAvailable(bool force = false);
    void startRemoteSerialPortDetection();
    void onRemoteSkyConfigReceived(const QJsonObject& object, quint16 commandSequence, const QString& correlationId);
    bool beginRemoteSkyConfigApply(const VaporView::SkyConfig& config, bool connectWave = false);
    void onRemoteSkyConfigApplyResultReceived(const QJsonObject& result, quint16 commandSequence, const QString& correlationId);
    void readBackRemoteSkyConfigAfterApply();
    void handleRemoteSkyConfigReceived(const QJsonObject& object, bool bypassGenerationGuard);
    void handleRemoteSkyConfigApplyResultReceived(const QJsonObject& result, bool bypassGenerationGuard);
    void handleRemoteSkyConfigApplyTimeout(quint16 sequence);
    void finishRemoteSkyConfigRead();
    void failRemoteSkyConfigRead(quint16 sequence, const QString& error = {});
    void invalidateRemoteSkyConfigRead(const QString& error);
    int scaledConfiguredHeight(QWidget *widget, int baseHeight) const;
    int homeDeviceOverviewContentMinimumWidth() const;
    void updateHomeDeviceOverviewMinimumWidth();
    void updateConfigCardHeightForSourceMode();
    void reflowDeviceTelemetryData();
    void reflowDeviceTelemetrySection(QVBoxLayout *sectionLayout, int leftWidth, bool rates);
    void syncDeviceConfigTcpWaveEndpointFromPanel();
    void applyDeviceConfigTcpWaveEndpoint();
    void updateDeviceConfigTexts();
    void updateDeviceConfigState();
    VaporView::SensorTransportPath currentSensorTransportPath() const;
    bool isFpgaRelayPath() const;
    void onSensorTransportPathChanged(int index);
    void clearRemoteSkyDataUi();
    void markRemoteSkyLinkClosed();
    void refreshRemoteSkyDataUi();
    bool remoteDeviceDataValid(VaporView::SkyDeviceId device, qint64 timeout_ms) const;
    void maybeConnectRemoteDevices();
    void openRemoteSkyLink();
    void updateTelemetryLinkAction();
    QString remoteDeviceInvalidText(VaporView::SkyDeviceId device, qint64 timeout_ms) const;
    double remotePacketRate(VaporView::MsgType type) const;
    double remoteWaveformPacketRate(quint16 channelId) const;

    RemoteTelemetrySummarySections remoteTelemetrySummarySections() const;
    void updateRemoteTelemetrySummaryLabel();
    void renderRemoteTelemetrySummary(const RemoteTelemetrySummarySections& sections);
    void updateEnvironmentStatusIcons(bool lidarValid, bool ptbValid, bool hc2aValid);
    void syncDeviceConfigEpsilonPanelFromSettings();
    std::map<uint8_t, int> legacyRemoteEpsilonPacketRates() const;
    void setDeviceConfigEpsilonPacketRates(const std::map<uint8_t, int>& packetRates);
    bool confirmEpsilonPpkOutput(const std::map<uint8_t, int>& packetRates);
    bool validateEpsilonPacketBandwidth(const std::map<uint8_t, int>& packetRates,
                                        const QString& baudText,
                                        bool showWarning);
    std::map<uint8_t, int> deviceConfigEpsilonPacketRates() const;
    void saveDeviceConfigEpsilonPacketRates(bool applyAfterSave);
    void sendRemoteDeviceCommand(VaporView::CommandId command, VaporView::SkyDeviceId device);
    void requestRemoteWaveTcpConnection(bool connectRequested, const QString& host = QString(), int port = 0);
    void clearPendingRemoteWaveTcpConnection();
    void sendRemotePeakSearchRange(quint32 startIndex, quint32 endIndex);
    void setRemoteDeviceButtonsEnabled(bool enabled);
    void updateRemoteDeviceButtonText(VaporView::SkyDeviceId device, VaporView::DeviceState state);
    void updateDeviceConfigRemoteActionButton(VaporView::SkyDeviceId device);
    void updateTemperatureControllerTitleText();
    void refreshAi8TemperatureTitlePortOptions(const QStringList& ports, const QString& preferredText = QString());
    void updateAi8TemperatureTitlePortAppearance();
    void updateAi8TemperatureTitleStatus();
    VaporView::SkyDeviceId selectedTemperatureDevice() const;
    void updateTemperatureTitleButtonsState();
    void handleTemperatureTitleButton(VaporView::CommandId command);
    void connectLocalTemperatureController(VaporView::SkyDeviceId device);
    void disconnectLocalTemperatureController(VaporView::SkyDeviceId device);
    void reconnectLocalTemperatureController();
#ifdef VAPORVIEW_HAS_OSGEARTH
    friend struct VaporView::Ground::Map3DLivePipelineTest;
    enum class MapSampleSource { Live, SessionReplay };
    VaporView::Map3D::Map3DLiveTelemetrySnapshot map3DLiveTelemetrySnapshot();
    void readMap3DWater(VaporView::Map3D::Map3DLiveTelemetrySnapshot& snapshot);
    void readMap3DEnvironment(VaporView::Map3D::Map3DLiveTelemetrySnapshot& snapshot) const;
    void flushFlightPositions(quint64 hostTimeUs);
    void maybeForwardMap3DSample(const VaporView::EpsilonData& epsilonData, quint64 recordTimestampUs,
                                 MapSampleSource source = MapSampleSource::Live);
    void noteMap3DSampleDrop(const QString& source, const QString& reason, quint64 recordTimestampUs = 0);
#endif
    void sendTemperatureCommand(VaporView::CommandId command, const VaporView::TemperatureControllerCommand& payload);
    void restoreTemperatureCommandUi(VaporView::CommandId command, quint8 channel);
    bool isTemperatureCommand(VaporView::CommandId command) const;
    QString temperatureCommandStatusText(VaporView::CommandId command, quint8 channel, bool pending, const QString& detail = QString()) const;

    std::atomic<quint32> local_data_update_pending_mask_{0};
    std::unique_ptr<VaporView::Ground::Main::MainWindowState> state_;
};

#endif
