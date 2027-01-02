#pragma once

#include "FpgaControlConfig.h"
#include "LogRecord.h"
#include "FpgaSensorDecoder.h"
#include "FpgaSensorAdapter.h"
#include "FpgaWaveformAssembler.h"
#include "SensorTransportPath.h"
#include "data_types.h"
#include <QMap>
#include <QElapsedTimer>
#include <QSet>
#include <QWidget>
#include <QTimer>
#include <QJsonObject>
#include <functional>
#include <atomic>
#include <memory>

namespace VaporView::Ground::Devices { class FpgaDeviceController; class FpgaUsbSimulator; }

class QAbstractButton;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QTabWidget;
class QThread;
class QVBoxLayout;

class FpgaControlPage final : public QWidget
{
    Q_OBJECT
public:
    explicit FpgaControlPage(QWidget *parent = nullptr, QVBoxLayout *motionLayout = nullptr,
                             QVBoxLayout *homeMotionLayout = nullptr);
    ~FpgaControlPage() override;
    VaporView::Ground::Devices::FpgaDeviceController* uiTestController() const;
    void bindLocalTec103Polling(VaporView::Ground::Devices::FpgaDeviceController *controller);
    bool linkDacsOnStart() const;
    bool isReady() const { return ready_; }
    bool uiTestReady() const { return isReady(); }
    bool uiTestBusy() const { return busy_; }
    bool uiTestConnected() const { return connected_; }
    quint32 extensions() const {return extensions_;}
    void setExtensions(quint32 bits);
    const QMap<quint32,quint32>& uiTestHardwareValues() const { return hardwareValues_; }
    FpgaControlConfig configuration() const;
    void setConfiguration(const FpgaControlConfig &config);
    void setConnectionState(bool ready, bool busy, const QString &detail = {});
    void setTransportConnected(bool connected);
    void setVirtualTcpMode();
    void setUsbDiscoveryHost(bool remote, bool available = true);
    void setUsbDiscoveryResult(const QJsonObject &result);
    quint64 usbDiscoveryGeneration() const { return usbDiscoveryGeneration_; }
    void setUtcPairingProgress(int matches, qint64 residualUs, const QJsonObject& clock = {});
    void setHardwareValues(const QMap<quint32, quint32> &values);
    void setTemperatureConnectionState(bool connected, const QString& detail = {}, bool identifying = false);
    void setManagementState(const QJsonObject& state);
    void finishRawMailbox(const QJsonObject& result);
    void finishDeviceDefaults(const QJsonObject& result);
    void finishMotorOperation(const QJsonObject& request, bool success);
    void updateSensor(const VaporView::FpgaSensor::Reading &reading);
    void updateWaveform(const VaporView::FpgaWave::CompletedStream &stream, bool replay = false);
    void setLanguage(bool english);
    void selectSamplingTab();
    void setTheme(bool dark, int fontScalePercent = 100);
    void setSensorTransportPath(VaporView::SensorTransportPath path);
    void simulateOperation(const QJsonObject &request);
    void cancelPendingUiTestOperations();
    void setUiTestState(bool enabled, bool dataStalled = false,
                        bool partialFailure = false, qint64 elapsedMs = 0,
                        VaporView::SensorTransportPath path = VaporView::SensorTransportPath::DirectDevices);
signals:
    void readyChanged();
    void simulationLogRecord(const VaporView::LogRecord &record);
    void openDeviceConfigurationRequested();
    void simulationStateChanged(bool ready, bool busy, const QMap<quint32, quint32> &registers, quint16 pressureSource);
    void simulationSensorConfigurationApplied(quint16 source, const QMap<quint32, quint32> &registers);
    void waveformDisplayUpdated(quint16 source, const QVector<QVector<double>> &samples,
                                const QStringList &components, const QString &detail, quint32 totalPoints, bool preview, quint64 sampleStride = 1);
    // Maximum H2 divided by cycle mean H1, before display decimation.
    void simulationCycleTrendReady(quint16 source, quint32 cycle, quint64 tick, quint64 hostUs, double peak, double rawPeak, quint64 windowKey);
    void secondHarmonicPeakReady(quint16 source, quint32 cycleId, quint64 timestamp, double peak, bool preview, double rawPeak);
    void discoverDevicesRequested();
    void connectRequested(const QString &locator, const QString &backend);
    void disconnectRequested();
    void applyRequested(const FpgaControlConfig &config, const QString &section);
    void applyWmsRequested(const FpgaControlConfig &config);
    void applyDliaRequested(const FpgaControlConfig &config);
    void configurationChanged(const FpgaControlConfig &config);
    void refreshRequested();
    void operationRequested(const QJsonObject& request);
    void motorHeartbeatRequested();
    void acquisitionRequested(bool enable, bool enableDacs = false);
    void waveformRequested(int channel, bool enable);
    void dacRequested(int channel, bool enable);
    void sensorEnableRequested(quint16 source, bool enable);
    void rawRequested(bool enable);
    void setTemperatureRequested(double celsius);
    void simulationMeasurementsUpdated(const VaporView::FpgaSensor::AdaptedMeasurements &measurements);
    void simulationTemperatureDataUpdated(const VaporView::TemperatureControllerData& data);
    void simulationOperationFailed(bool transportReady);
    void simulationWaveformUpdated(const VaporView::FpgaWave::CompletedStream &stream);
private:
    void showEvent(QShowEvent *event) override;
    void requestUsbDiscovery();
    void rebuildUsbDevices();
    struct Field {
        QDoubleSpinBox *input = nullptr;
        std::function<double(const FpgaControlConfig&)> read;
        std::function<void(FpgaControlConfig&, double)> write;
    };
    QString text(const char *zh, const char *en) const;
    void updateActions();
    void addRawMailbox(QWidget* panel);
    QComboBox* rawPort_ = nullptr;
    QLineEdit* rawReply_ = nullptr;
    QAbstractButton* rawSend_ = nullptr;
    bool rawPending_ = false;
    void updateCaptureStatus();
    QString ppsFaults(quint32 errors) const;
    void updatePpsStatus();
    QJsonObject utcClock_;
    QTimer utcExpiry_;
    int pairingMatches_ = 0;
    qint64 pairingResidualUs_ = 0;
    void lockOperation();
    void refreshMeasurements();
    void clearWaveformDisplay(quint16 source, const QString &zh, const QString &en);
    void clearMeasurements();
    void stopUiTestController();
    bool motorBusy() const;
    bool motorLocked() const;
    bool prepareMotorOperation(const QJsonObject& request);
    void updateMotorReadback();
    void updateMotorProgress();
    void endMotorEstimate(const char *zh, const char *en);
    void label(QWidget *widget, const QString &zh, const QString &en);
    struct Simulation {
        std::unique_ptr<QThread> worker;
        std::unique_ptr<QObject> receiver;
        VaporView::Ground::Devices::FpgaDeviceController *controller = nullptr;
        FpgaControlConfig desired;
        bool stalled=false, partialFailure=false;
        VaporView::Ground::Devices::FpgaUsbSimulator *transport = nullptr;
        FpgaControlConfig saved;
        QJsonObject savedUsb;
        bool savedUsbRemote=false, savedUsbAvailable=true;
        quint64 motorGeneration=0;
        std::shared_ptr<std::atomic<quint64>> dispatchGeneration=std::make_shared<std::atomic<quint64>>(0);
    } simulation_;
    FpgaControlConfig config_;
    QVector<Field> fields_;
    struct MotorView {
        QFrame *card;
        QLabel *status;
        QLabel *progress;
        QDoubleSpinBox *frequency;
        QDoubleSpinBox *steps;
    };
    QList<MotorView> motorViews_;
    QLabel *homeMotorState_ = nullptr;
    QAbstractButton *homeMotorStop_ = nullptr;
    QVector<QWidget*> onlineControls_;
    QMap<quint32, QLabel*> hardwareLabels_;
    QComboBox *navigationDevice_ = nullptr;
    QMap<quint32,QDoubleSpinBox*> sensorParameterInputs_;
    QMap<quint32,quint32> hardwareValues_;
    std::function<void()> pendingDefaultSave_;
    bool defaultRequestPending_=false;
    QMap<quint16, QLabel*> sensorLabels_;
    QMap<quint16, QWidget*> plots_, secondPlots_;
    QMap<quint16, QLabel*> firstPlotTitles_, secondPlotTitles_;
    QMap<quint16, QLabel*> waveLabels_;
    QMap<quint16, QWidget*> iqPanels_;
    QMap<quint16, QVector<QWidget*>> iqPlots_;
    QMap<quint16, VaporView::FpgaWave::CompletedStream> latestWaves_;
    QMap<quint16, bool> rawEnabled_;
    QMap<quint16, VaporView::FpgaSensor::Reading> latestReadings_;
    QSet<quint16> historicalReadings_;
    QElapsedTimer measurementClock_;
    QMap<quint16, qint64> readingTimes_, waveTimes_;
    bool rerendering_ = false;
    QComboBox *locator_ = nullptr;
    QAbstractButton *discover_ = nullptr;
    QLabel *discoveryStatus_ = nullptr;
    QJsonObject usbDiscovery_;
    quint64 usbDiscoveryGeneration_ = 0;
    bool usbRemote_ = false, usbHostAvailable_ = true, usbDiscovering_ = false;
    QAbstractButton *connect_ = nullptr, *disconnect_ = nullptr;
    QAbstractButton *restoreWms_ = nullptr;
    QAbstractButton *refresh_ = nullptr;
    QLabel *status_ = nullptr, *captureStatus_ = nullptr, *managementStatus_ = nullptr;
    QDoubleSpinBox *tec103PollHz_ = nullptr;
    QLabel *calibrationStatus_ = nullptr, *lcStatus_ = nullptr;
    QTimer motorHeartbeatTimer_;
    bool motorLeaseRequested_ = false;
    enum class MotorPhase { Idle, Pending, Running, Unconfirmed };
    MotorPhase motorPhase_ = MotorPhase::Idle;
    QElapsedTimer motorMoveClock_;
    qint64 motorEstimatedMs_ = 0;
    QJsonObject motorPendingOperation_;
    quint32 motorBaselineId_ = 0;
    quint64 motorLastEventTick_ = 0, motorStartEventTick_ = 0;
    bool motorHasBaselineId_ = false, motorSawBusy_ = false, motorCompletionKnown_ = false, motorCompletionFault_ = false;
    QString motorResultZh_, motorResultEn_;
    QComboBox *backend_ = nullptr;
    std::array<QComboBox*,2> cutoff_{{nullptr,nullptr}};
    QCheckBox *linkDacs_ = nullptr;
    QCheckBox *waveformTrigger_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QString connectionDetail_;
    VaporView::SensorTransportPath sensorTransportPath_ = VaporView::SensorTransportPath::DirectDevices;
    bool connected_ = false, ready_ = false, busy_ = false, english_ = false;
    quint32 extensions_=0;
};
