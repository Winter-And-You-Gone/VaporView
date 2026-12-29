#include "SkyFpgaBackend.h"
#include "FpgaTelemetry.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include <QPointer>
#include <QDateTime>
#include <QSet>
#include <cmath>
#include <atomic>
#include <array>

namespace VaporView {
namespace {
LogRecord fpgaOperationRecord(const QJsonObject& operation, const QString& correlationId, const QString& sessionId)
{
    LogRecord record;
    record.source = QStringLiteral("SkyCore");
    record.category = QStringLiteral("device.fpga");
    record.correlation_id = correlationId;
    record.session_id = sessionId;
    const auto op = operation.value("op").toString();
    record.fields.insert(QStringLiteral("fpga_op"), op);
    // Record selectors without logging the raw request or UART bytes.
    for (const auto *key : {"channel", "action", "enabled", "section", "address", "count", "celsius", "value"}) {
        if (operation.contains(key)) record.fields.insert(QString::fromLatin1(key), operation.value(key).toVariant());
    }
    QStringList target;
    if (operation.contains("source")) {
        const int source = operation.value("source").toInt();
        record.fields.insert(QStringLiteral("fpga_source"), source);
        if (source == 0x48) target.append(QStringLiteral("原位 TEC103 / LC0"));
        else target.append(QStringLiteral("设备 0x%1").arg(source, 2, 16, QLatin1Char('0')));
    }
    if (operation.contains("channel")) {
        const int channel = operation.value("channel").toInt();
        target.append(op == "uart_exchange" ? QStringLiteral("TEC103 / LC%1").arg(channel - 1)
                                           : QStringLiteral("通道 %1").arg(channel));
    }
    if (operation.contains("action")) target.append(QStringLiteral("动作 %1").arg(operation.value("action").toInt()));
    if (operation.contains("address")) target.append(QStringLiteral("地址 0x%1").arg(operation.value("address").toInt(), 0, 16));
    if (operation.contains("enabled")) target.append(operation.value("enabled").toBool() ? QStringLiteral("启用") : QStringLiteral("停用"));
    if (operation.contains("section")) target.append(operation.value("section").toString());
    if (operation.contains("celsius")) target.append(QStringLiteral("%1 °C").arg(operation.value("celsius").toDouble()));
    if (operation.contains("value")) target.append(QStringLiteral("值 %1").arg(operation.value("value").toVariant().toString()));
    const auto label = op == "refresh" ? QStringLiteral("读回 FPGA 状态")
                     : op == "uart_exchange" ? QStringLiteral("串口事务")
                     : op == "sensor" ? QStringLiteral("设置设备通道")
                     : op == "temperature" || op == "device_temperature" ? QStringLiteral("设置温度")
                     : op;
    record.message = target.isEmpty() ? label : QStringLiteral("%1（%2）").arg(label, target.join(QStringLiteral("，")));
    return record;
}

void dispatchWhenIdle(QPointer<Ground::Devices::FpgaDeviceController> controller,
    const std::shared_ptr<std::atomic_bool>& cancelled,qint64 deadline,bool bypassBusy,
    std::function<void()> action,std::function<void()> expired)
{
    if(!controller || cancelled->load(std::memory_order_acquire))return;
    if(!bypassBusy && controller->busy()) {
        if(QDateTime::currentMSecsSinceEpoch()>=deadline) {expired();return;}
        QTimer::singleShot(10,controller,[controller,cancelled,deadline,bypassBusy,
            action=std::move(action),expired=std::move(expired)]() mutable {
            dispatchWhenIdle(controller,cancelled,deadline,bypassBusy,std::move(action),std::move(expired));
        });return;
    }
    action();
}
}
bool SkyFpgaBackend::validateOperation(const QJsonObject& o, QString *error)
{
    if (o["op"] == "motor" || o["op"] == "motor_heartbeat") {
        if (error) *error = QStringLiteral("Unsupported device");
        return false;
    }
    return FpgaRemote::validateControl(o, error);
}

SkyFpgaBackend::SkyFpgaBackend(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport,
                               TelemetryTransportType telemetryTransport, QObject *parent)
    : QObject(parent), controller_(new Ground::Devices::FpgaDeviceController(std::move(transport)))
{
    qRegisterMetaType<FpgaWave::CompletedStream>();
    connect(controller_,&Ground::Devices::FpgaDeviceController::tec103PortRequested,this,&SkyFpgaBackend::tec103PortRequested);
    connect(controller_,&Ground::Devices::FpgaDeviceController::capabilitiesUpdated,this,[this](quint32 bits){status_["extensions"]=double(bits);});
    controller_->moveToThread(&worker_);
    connect(&worker_, &QThread::finished, controller_, &QObject::deleteLater);
    connect(controller_, &Ground::Devices::FpgaDeviceController::transportConnectionChanged, this, [this](bool connected) {
        status_.remove("acquisition_cycles");
        if (!connected) {
            status_["sensor_rates_hz"] = QJsonObject{};
            status_.remove("epsilon_config_paused");status_.remove("pps_matches");status_.remove("pps_residual_us");
        }
        status_["connected"] = connected; emit statusChanged(status_);
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::connectionChanged, this, [this](bool ready, bool busy, const QString& detail) {
        status_["ready"] = ready; status_["busy"] = busy; status_["detail"] = detail; emit statusChanged(status_);
    });
    connect(controller_,&Ground::Devices::FpgaDeviceController::epsilonConfigurationPaused,this,[this](bool paused) {
        status_["epsilon_config_paused"]=paused;
        emit statusChanged(status_);
    });
    connect(controller_,&Ground::Devices::FpgaDeviceController::utcPairingProgress,this,[this](int matches,qint64 residual) {
        // Delivered with the next register snapshot, not as a second radio update.
        status_["pps_matches"]=matches;status_["pps_residual_us"]=residual;
    });
    connect(controller_,&Ground::Devices::FpgaDeviceController::managementUpdated,this,[this](const QJsonObject& state) {
        status_["management"]=state;emit statusChanged(status_);
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::hardwareValuesChanged, this, [this](const QMap<quint32, quint32>& values) {
        QJsonObject registers; for (auto i = values.begin(); i != values.end(); ++i) registers[QString::number(i.key())] = double(i.value());
        status_["registers"] = registers; emit statusChanged(status_);
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::sensorConfigurationApplied, this, [this](quint16 source,const QMap<quint32,quint32>& values,const QJsonObject& parameters) {
        auto configuration=FpgaControlConfig::fromJson(status_.value("configuration").toObject());
        if ((source < 0x40 || source > 0x44) && source != 0x4a) return;
        for(auto it=parameters.begin();it!=parameters.end();++it)configuration.sensorParameters[source][it.key()]=it.value();status_["configuration"]=configuration.toJson();
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::measurementUpdated, this, [this](const FpgaSensor::AdaptedMeasurements& m) {
        if ((m.reading.source < 0x40 || m.reading.source > 0x44) && m.reading.source != 0x4a) return;
        auto rates = status_.value("sensor_rates_hz").toObject();
        rates[QString::number(m.reading.source)] = m.sampleRateHz;
        status_["sensor_rates_hz"] = rates;
        emit measurementUpdated(m);
    });
    auto temperatureClock=std::make_shared<QElapsedTimer>();
    connect(controller_, &Ground::Devices::FpgaDeviceController::temperatureDataUpdated, this,
        [this,temperatureClock](const TemperatureControllerData& data) {
            double hz=0;
            if(status_.value("tec103_connected").toBool() && data.timestamp!=std::chrono::steady_clock::time_point{}) {
                if(temperatureClock->isValid() && temperatureClock->elapsed()>0)hz=1000.0/temperatureClock->elapsed();
                temperatureClock->restart();
            } else temperatureClock->invalidate();
            auto rates=status_.value("sensor_rates_hz").toObject();rates[QString::number(0x4a)]=hz;
            status_["sensor_rates_hz"]=rates;
            emit temperatureDataUpdated(data);
        });
    connect(controller_, &Ground::Devices::FpgaDeviceController::temperaturePortsChanged,this,[this](const QJsonObject& ports) {
        if (status_.contains("tec103_ports") && status_.value("tec103_ports").toObject() == ports) return;
        status_["tec103_ports"]=ports;emit statusChanged(status_);
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::temperatureConnectionChanged, this,
        [this,temperatureClock](bool connected,const QString& detail,bool identifying) {
            status_["tec103_identifying"]=identifying;
            status_["tec103_connected"]=connected;status_["tec103_detail"]=detail;
            if(!connected) {
                temperatureClock->invalidate();auto rates=status_.value("sensor_rates_hz").toObject();
                rates[QString::number(0x4a)]=0;status_["sensor_rates_hz"]=rates;
            }
            emit statusChanged(status_);emit temperatureConnectionChanged(connected,detail);
        });
    // Count complete DLIA cycles on the USB worker before preview thinning and UI coalescing.
    auto cycleCount = std::make_shared<std::atomic<quint64>>(0);
    auto lastCycles = std::make_shared<std::array<std::pair<quint32, quint64>, 2>>();
    auto seenCycles = std::make_shared<std::array<bool, 2>>();
    connect(controller_, &Ground::Devices::FpgaDeviceController::transportConnectionChanged, controller_,
        [lastCycles, seenCycles](bool) { lastCycles->fill({}); seenCycles->fill(false); });
    connect(controller_, &Ground::Devices::FpgaDeviceController::harmonicCycleReady, controller_,
        [cycleCount, lastCycles, seenCycles]
        (quint64, const FpgaWave::CompletedStream& stream) mutable {
            if ((stream.source != 0x30) || !stream.complete || stream.partial
                || stream.overflow || stream.continuityError) return;
            const auto index = stream.source - 0x30;
            const auto identity = std::make_pair(stream.cycleId, stream.timestamp);
            if ((*seenCycles)[index] && (*lastCycles)[index] == identity) return;
            (*seenCycles)[index] = true; (*lastCycles)[index] = identity;
            cycleCount->fetch_add(1, std::memory_order_relaxed);
        });
    auto cycleClock = std::make_shared<QElapsedTimer>(); cycleClock->start();
    auto *cycleTimer = new QTimer(this); cycleTimer->setInterval(1000);
    connect(controller_, &Ground::Devices::FpgaDeviceController::transportConnectionChanged, this,
        [this, cycleCount, cycleClock](bool) {
            cycleCount->exchange(0, std::memory_order_relaxed); cycleClock->restart();
            status_.remove("acquisition_cycles");
        });
    connect(cycleTimer, &QTimer::timeout, this, [this, cycleCount, cycleClock] {
        const quint64 count = cycleCount->exchange(0, std::memory_order_relaxed);
        const qint64 window = cycleClock->restart();
        if (!status_.value("ready").toBool() || window <= 0) return;
        status_["acquisition_cycles"] = QJsonObject{{"count", QString::number(count)},
            {"window_ms", double(window)}, {"rate_hz", count * 1000.0 / window},
            {"scope", "dlia0"}};
        emit statusChanged(status_);
    });
    cycleTimer->start();
    auto previewClock = std::make_shared<QElapsedTimer>(); previewClock->start();
    auto lastPreview = std::make_shared<QHash<quint16,qint64>>();
    connect(controller_, &Ground::Devices::FpgaDeviceController::transportConnectionChanged, controller_,
        [lastPreview](bool) { lastPreview->clear(); });
    connect(controller_, &Ground::Devices::FpgaDeviceController::waveformUpdated, controller_,
        [this, telemetryTransport, previewClock, lastPreview](const FpgaWave::CompletedStream& source) {
            if (source.source != 0x20 && source.source != 0x30) return;
            const auto& settings = source.source < 0x30 ? adcPreview_ : dliaPreview_;
            const int interval = qMax(telemetryTransport == TelemetryTransportType::Serial ? 500 : 50,
                                      int(std::ceil(1000.0 / settings.rate_hz)));
            const qint64 now = previewClock->elapsed();
            auto last = lastPreview->find(source.source);
            if (last == lastPreview->end()) {
                lastPreview->insert(source.source, now);
            } else {
                const qint64 elapsed = now - last.value();
                if (elapsed < interval) return;
                // Keep the TCP schedule on its period when USB presentation arrives late.
                // Reset after an idle gap. Serial keeps its minimum time between frames.
                last.value() = telemetryTransport == TelemetryTransportType::Serial || elapsed >= 2 * interval
                    ? now : last.value() + interval;
            }
            auto preview = FpgaRemote::makeWaveformPreview(source, settings.downsample_ratio);
            preview.previewIntervalMs = interval;
            QMetaObject::invokeMethod(this,[this,preview=std::move(preview)] { emit waveformUpdated(preview); },Qt::QueuedConnection);
        });
    // Recording admission stays on the USB worker, before UI coalescing and preview thinning.
    connect(controller_, &Ground::Devices::FpgaDeviceController::harmonicCycleReady, this,
        [this](quint64 t, const FpgaWave::CompletedStream& stream) {
            if (stream.source == 0x30) emit harmonicCycleReady(t, stream);
        }, Qt::DirectConnection);
    connect(this, &SkyFpgaBackend::recordingRawRequested, controller_, &Ground::Devices::FpgaDeviceController::requestRecordingRaw, Qt::QueuedConnection);
    connect(controller_, &Ground::Devices::FpgaDeviceController::adcCycleReady, this,
        [this](quint64 t, const FpgaWave::CompletedStream& stream) {
            if (stream.source == 0x20) emit adcCycleReady(t, stream);
        }, Qt::DirectConnection);
    connect(controller_, &Ground::Devices::FpgaDeviceController::observationEpochReceived, this, &SkyFpgaBackend::observationEpochReceived);
    connect(controller_, &Ground::Devices::FpgaDeviceController::rawFrame, this, &SkyFpgaBackend::rawFrame, Qt::DirectConnection);
    connect(controller_, &Ground::Devices::FpgaDeviceController::rawCommand, this, &SkyFpgaBackend::rawCommand, Qt::DirectConnection);
    connect(controller_, &Ground::Devices::FpgaDeviceController::rawUsbBytes, this, &SkyFpgaBackend::rawUsbBytes, Qt::DirectConnection);
    connect(controller_, &Ground::Devices::FpgaDeviceController::snapshot, this, &SkyFpgaBackend::snapshot, Qt::DirectConnection);
    connect(controller_,&Ground::Devices::FpgaDeviceController::snapshot,this,[this](quint64,const QJsonObject& document) {
        if(document.value("event")=="connected") {
            for(const auto *key:{"backend","locator","usb"})status_[QLatin1String(key)]=document[QLatin1String(key)];
            emit statusChanged(status_);
        }
        if(document.value("event")=="operation_completed" && document.value("configuration").isObject())status_["configuration"]=document.value("configuration");
    });
    connect(controller_, &Ground::Devices::FpgaDeviceController::logRecordGenerated, this, [this](LogRecord record) {
        record.source=QStringLiteral("SkyCore");emit logRecord(record);
    });
    connect(&worker_, &QThread::started, controller_, preferPerformanceCoresForCurrentThread,
            Qt::DirectConnection);
    worker_.setObjectName(QStringLiteral("skyFpgaUsbWorker")); worker_.start();
}
SkyFpgaBackend::~SkyFpgaBackend() { shutdown(); }
void SkyFpgaBackend::setPreviewConfiguration(const SkyConfig& config)
{
    const auto resolve = [&](FpgaPreviewSettings settings) {
        if (!settings.downsample_ratio) settings.downsample_ratio = config.wave_tcp.downsample_ratio;
        if (!settings.rate_hz) settings.rate_hz = config.telemetry.waveform_rate_hz;
        settings.rate_hz = qBound(0.1, settings.rate_hz, 20.0);
        return settings;
    };
    QMetaObject::invokeMethod(controller_, [this, adc = resolve(config.telemetry.adc_preview),
                                           dlia = resolve(config.telemetry.dlia_preview)] {
        adcPreview_ = adc;
        dliaPreview_ = dlia;
    }, Qt::QueuedConnection);
}
void SkyFpgaBackend::setConfiguration(const FpgaControlConfig& configuration)
{
    status_["configuration"] = configuration.toJson();
    if (worker_.isRunning()) QMetaObject::invokeMethod(controller_, [controller = controller_, configuration] {
        controller->setConfiguration(configuration);
    }, Qt::QueuedConnection);
}
void SkyFpgaBackend::shutdown()
{
    if (!worker_.isRunning()) return;
    if(operationCancelled_)operationCancelled_->store(true,std::memory_order_release);
    QMetaObject::invokeMethod(controller_, [this] {controller_->disconnectForShutdown(QStringLiteral("SkyCore"));}, Qt::BlockingQueuedConnection);
    worker_.quit(); worker_.wait(); controller_ = nullptr;
    if (completion_) { auto callback = std::move(completion_); activeRequest_ = 0;
        callback(CommandErrorCode::DeviceDisconnectFailed, QStringLiteral("SkyCore stopped; execution state must be read back."), status_); }
}
void SkyFpgaBackend::submit(const QJsonObject& operation, Completion completion, const QString& correlationId, const QString& sessionId, int tec103StartupPorts)
{
    QString error;
    if (!validateOperation(operation, &error)) { completion(CommandErrorCode::InvalidPayload, error, status_); return; }
    const auto op = operation.value("op").toString();
    Completion interruptedCompletion;
    QJsonObject interruptedStatus;
    const bool motorStop = op == "motor" && (operation.value("action").toInt() == 2
        || (operation.value("action").toInt() == 4 && operation.value("value").toInt() == 0));
    if (op == "motor_heartbeat") {
        if (!worker_.isRunning() || !status_.value("ready").toBool()) {
            completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA is not ready."), {}); return;
        }
        QMetaObject::invokeMethod(controller_, [controller = controller_, operation] {
            controller->executeOperation(operation);
        }, Qt::QueuedConnection);
        // This acknowledges heartbeat dispatch only; the controller tracks its USB ACK.
        completion(CommandErrorCode::Ok, {}, {});
        return;
    }
    LogRecord operationRecord;
    if (!correlationId.isEmpty()) {
        operationRecord = fpgaOperationRecord(operation, correlationId, sessionId);
        completion = [this, record = operationRecord, callback = std::move(completion)](
                         CommandErrorCode code, QString detail, QJsonObject document) {
            auto result = record;
            const bool ok = code == CommandErrorCode::Ok;
            result.level = ok ? LogLevel::Info : LogLevel::Warning;
            result.fields.insert(QStringLiteral("event"), QStringLiteral("fpga_operation_finished"));
            result.fields.insert(QStringLiteral("ack_error_code"), static_cast<quint32>(code));
            if (!detail.isEmpty()) result.fields.insert(QStringLiteral("detail"), detail);
            result.message = ok ? QStringLiteral("FPGA 请求已完成：%1").arg(record.message)
                                : QStringLiteral("FPGA 请求失败：%1。%2").arg(
                                      record.message, detail.isEmpty() ? commandErrorCodeText(code) : detail);
            LogService::addCallLocation(result, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
            emit logRecord(result);
            callback(code, std::move(detail), std::move(document));
        };
    }
    if (activeRequest_ && motorStop) {
        if(operationCancelled_)operationCancelled_->store(true,std::memory_order_release);
        const auto observer = operationObserver_;
        QMetaObject::invokeMethod(controller_, [observer] { if (observer) QObject::disconnect(*observer); }, Qt::QueuedConnection);
        interruptedCompletion = std::move(completion_); activeRequest_ = 0;
        interruptedStatus = status_;
    }
    if (activeRequest_) { completion(CommandErrorCode::DeviceOperationBusy, QStringLiteral("FPGA operation is in progress."), status_); return; }
    if (!worker_.isRunning()) { completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA worker stopped."), status_); return; }
    const quint64 identity = nextRequest_++;
    activeRequest_ = identity; completion_ = std::move(completion);
    // The handle is created here but read and written only on the controller thread.
    // Timeout and normal completion both disconnect this operation's observer.
    const auto observer = std::make_shared<QMetaObject::Connection>();
    const auto cancelled=std::make_shared<std::atomic_bool>(false);operationCancelled_=cancelled;
    operationObserver_ = observer;
    QTimer::singleShot(operationTimeoutMs_,this,[this,identity,operation,observer,cancelled] {
        if (activeRequest_!=identity) return;
        cancelled->store(true,std::memory_order_release);
        // Cancel the receive/command loop; a timeout never resubmits a physical write.
        QMetaObject::invokeMethod(controller_, [controller = controller_, identity, operation, observer] {
            QObject::disconnect(*observer);
            if (operation.value("op").toString() != "discover") controller->disconnectDevice();
            controller->clearOperationLogContext(identity);
        }, Qt::QueuedConnection);
        auto callback=std::move(completion_);activeRequest_=0;
        if(callback) callback(CommandErrorCode::ConfigApplyFailed,operation.value("op").toString() == "discover"
            ? QStringLiteral("USB discovery timed out; USB connection was left unchanged.")
            : QStringLiteral("FPGA operation timed out; physical outcome is unknown. Reconnect and read back before retrying."),status_);
    });
    QPointer<SkyFpgaBackend> self(this);
    const auto deadline=QDateTime::currentMSecsSinceEpoch()+10000;
    auto dispatch=[self, controller = controller_, identity, operation, correlationId, sessionId, operationRecord, observer,cancelled,tec103StartupPorts] {
        if(!self || cancelled->load(std::memory_order_acquire))return;
        controller->setOperationLogContext(identity, correlationId, sessionId);
        if (!correlationId.isEmpty() && self) {
            auto record = operationRecord;
            record.level = LogLevel::Info;
            record.message = QStringLiteral("FPGA 工作线程开始执行 %1。").arg(operationRecord.message);
            record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
            record.fields.insert(QStringLiteral("event"), QStringLiteral("fpga_worker_started"));
            LogService::addCallLocation(record, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
            emit self->logRecord(record);
        }
        if (operation.value("op").toString() == "discover") {
            const auto discovery = controller->discoverDevices();
            controller->clearOperationLogContext(identity);
            if (self) QMetaObject::invokeMethod(self, [self, identity, discovery] {
                if (!self || self->activeRequest_ != identity) return;
                auto document = self->status_;
                document["usb_discovery"] = discovery;
                auto callback = std::move(self->completion_); self->activeRequest_ = 0;
                const auto error = discovery.value("error").toString();
                if (callback) callback(error.isEmpty() ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed, error, document);
            }, Qt::QueuedConnection);
            return;
        }
        auto finish = [self, identity, controller,cancelled](CommandErrorCode code, const QString& detail, QJsonObject configuration = {}) {
            if(cancelled->exchange(true,std::memory_order_acq_rel))return;
            controller->clearOperationLogContext(identity);
            if (!self) return;
            QJsonObject registers;
            const auto& values=controller->hardwareValues();
            for(auto i=values.begin();i!=values.end();++i) registers[QString::number(i.key())]=double(i.value());
            const auto result=controller->extensionResult();
            QMetaObject::invokeMethod(self, [self, identity, code, detail, configuration, registers, result] {
                if (!self || self->activeRequest_ != identity) return;
                self->status_["registers"]=registers;
                self->status_["operation_result"]=result;
                if(code!=CommandErrorCode::Ok) self->status_["detail"]=detail;
                if (code == CommandErrorCode::Ok && !configuration.isEmpty())
                    self->status_["configuration"] = configuration;
                const QJsonObject status = self->status_;
                emit self->statusChanged(status);
                // A direct status listener may shut down or destroy the backend.
                if (!self || self->activeRequest_ != identity) return;
                auto callback = std::move(self->completion_); self->activeRequest_ = 0;
                if (callback) callback(code, detail, self->status_);
            }, Qt::QueuedConnection);
        };
        const QString op = operation.value("op").toString();
        const bool motorStop = op == "motor" && (operation.value("action").toInt() == 2
            || (operation.value("action").toInt() == 4 && operation.value("value").toInt() == 0));
        if (controller->busy() && !motorStop) { finish(CommandErrorCode::DeviceOperationBusy, QStringLiteral("FPGA is busy.")); return; }
        // Match local read-only diagnostics while preserving the ready gate for every write.
        const bool available = (op == "refresh" || motorStop) ? controller->connected() : controller->ready();
        if (op != "connect" && op != "disconnect" && !available) {
            finish(CommandErrorCode::DeviceNotConnected, op == "refresh" ? QStringLiteral("FPGA USB is not connected.")
                : QStringLiteral("FPGA handshake/readback not ready.")); return;
        }
        // This observer exists only for this worker invocation; periodic refreshes cannot complete another request.
        *observer = QObject::connect(controller, &Ground::Devices::FpgaDeviceController::snapshot, controller,
            [finish, observer](quint64, const QJsonObject& document) {
                const QString event = document.value("event").toString();
                if (event != "operation_completed" && event != "operation_failed") return;
                if (document.value("interrupted_by_motor_stop").toBool()) return;
                QObject::disconnect(*observer);
                finish(event == "operation_completed" ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed,
                       document.value("detail").toString(), document.value("configuration").toObject());
            });
        if (op == "connect") controller->connectDevice(operation.value("locator").toString(), operation.value("backend").toString("auto"),
            operation.value("recover").toBool(true) ? Ground::Devices::FpgaDeviceController::ConnectMode::RecoverEnabledModules
                                                    : Ground::Devices::FpgaDeviceController::ConnectMode::PreserveRunningModules,tec103StartupPorts & 1);
        else if (op == "disconnect") {
            const auto error=controller->disconnectDevice();
            QObject::disconnect(*observer);
            finish(error.isEmpty()?CommandErrorCode::Ok:CommandErrorCode::DeviceDisconnectFailed,error);
        }
        else if (op == "refresh") controller->refresh();
        else if (op == "configure") {
            const auto config = FpgaControlConfig::fromJson(operation.value("configuration").toObject());
            controller->applyConfiguration(config,operation.value("section").toString("all"));
        }
        else if (op == "acquisition") controller->setAcquisition(operation.value("enabled").toBool(), operation.value("enableDacs").toBool(),
            operation.contains("configuration") ? std::optional{FpgaControlConfig::fromJson(operation.value("configuration").toObject())} : std::nullopt);
        else if (op == "wms") controller->setWaveform(operation.value("channel").toInt(), operation.value("enabled").toBool());
        else if (op == "dac") controller->setDac(operation.value("channel").toInt(), operation.value("enabled").toBool());
        else if (op == "sensor") {
            if(operation.value("enabled").toBool())controller->connectSensor(operation);
            else controller->setSensorEnabled(quint16(operation.value("source").toInt()),false);
        }
        else if (op == "sensor_config") controller->configureSensor(operation);
        else if (op == "raw") controller->setRawEnabled(operation.value("enabled").toBool());
        else if (op == "temperature") controller->setTemperature(operation.value("celsius").toDouble());
        else controller->executeOperation(operation);
        if (!controller->busy()) { QObject::disconnect(*observer); finish(CommandErrorCode::ConfigApplyFailed, QStringLiteral("Operation was not started; verify FPGA state.")); }
    };
    auto expired=[self,identity,cancelled] {
        if(cancelled->exchange(true,std::memory_order_acq_rel))return;
        if(self)QMetaObject::invokeMethod(self,[self,identity] {
            if(!self || self->activeRequest_!=identity)return;
            auto callback=std::move(self->completion_);self->activeRequest_=0;
            if(callback)callback(CommandErrorCode::DeviceOperationBusy,
                QStringLiteral("Waiting for the FPGA to become idle timed out; the operation was not sent."),self->status_);
        },Qt::QueuedConnection);
    };
    QMetaObject::invokeMethod(controller_,[controller=QPointer(controller_),cancelled,deadline,motorStop,
        action=std::move(dispatch),expired=std::move(expired)]() mutable {
        dispatchWhenIdle(controller,cancelled,deadline,motorStop,std::move(action),std::move(expired));
    },Qt::QueuedConnection);
    if (interruptedCompletion) QTimer::singleShot(0, this,
        [callback = std::move(interruptedCompletion), status = std::move(interruptedStatus)] {
            // STOP already owns the operation slot and has been sent to the worker.
            // The previous callback can now safely reenter or destroy the backend.
            callback(CommandErrorCode::ConfigApplyFailed,
                QStringLiteral("Operation interrupted by an explicit motor stop; read back device state."), status);
        });
}
}
