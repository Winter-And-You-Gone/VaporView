#include "SkyRuntime.h"
#include "FpgaSensorAdapter.h"
#include "ppk/ObservationStore.h"
#include "shared/StorageCatalog.h"
#include "shared/session/CalibrationWaves.h"
#include "shared/session/CalibrationRuntime.h"
#include "FpgaTelemetry.h"
#include "FpgaExtensions.h"
#include "LogService.h"
#include "LogContext.h"
#include "SerialBaudRate.h"
#include "ground/devices/SerialPortDetectionService.h"
#include "geo/CoordinateTransform.h"
#include "geo/GeoTypes.h"

#include "SerialTelemetryLink.h"
#include "TcpTelemetryLink.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QSet>
#include <QUuid>
#include <QFileInfo>
#include <QJsonArray>
#include <QSerialPortInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QtGlobal>
#include <QtEndian>
#include <algorithm>
#include <utility>
#include <cmath>
#include <limits>
#include <memory>
#include <system_error>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <devguid.h>
#include <setupapi.h>
#endif

namespace VaporView
{
bool SkySerialPorts::isUsbEnumerator(const QString& enumerator)
{
    return enumerator.compare(QStringLiteral("USB"), Qt::CaseInsensitive) == 0 ||
           enumerator.compare(QStringLiteral("FTDIBUS"), Qt::CaseInsensitive) == 0;
}

QStringList SkySerialPorts::sortedUnique(QStringList ports)
{
    ports.removeAll(QString());
    ports.removeDuplicates();
    static const QRegularExpression comPort(QStringLiteral("^COM0*([0-9]+)\\z"),
                                            QRegularExpression::CaseInsensitiveOption);
    std::sort(ports.begin(), ports.end(), [](const QString& a, const QString& b) {
        const auto left = comPort.match(a).captured(1);
        const auto right = comPort.match(b).captured(1);
        if (left.isEmpty() != right.isEmpty()) return !left.isEmpty();
        if (left.size() != right.size()) return left.size() < right.size();
        if (left != right) return left < right;
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return ports;
}

namespace
{
#ifdef Q_OS_WIN
QSet<QString> presentUsbPortNames()
{
    QSet<QString> names;
    const auto devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return names;
    const auto cleanup = qScopeGuard([devices] { SetupDiDestroyDeviceInfoList(devices); });
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &device); ++i) {
        // Qt also reports vendor/product IDs for PCI devices such as Intel AMT SOL.
        wchar_t enumerator[256]{};
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &device, SPDRP_ENUMERATOR_NAME, nullptr,
                reinterpret_cast<PBYTE>(enumerator), sizeof(enumerator), nullptr) ||
            !SkySerialPorts::isUsbEnumerator(QString::fromWCharArray(enumerator))) continue;
        const auto key = SetupDiOpenDevRegKey(devices, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) continue;
        const auto closeKey = qScopeGuard([key] { RegCloseKey(key); });
        wchar_t port[256]{};
        DWORD bytes = sizeof(port);
        if (RegGetValueW(key, nullptr, L"PortName", RRF_RT_REG_SZ, nullptr, port, &bytes) == ERROR_SUCCESS)
            names.insert(QString::fromWCharArray(port).toUpper());
    }
    return names;
}
#endif

bool usesFpgaRelay(const SkyConfig& config)
{
    return config.sensor_transport_path == SensorTransportPath::FpgaRelay && config.fpga.enabled;
}

quint64 ai8FreshnessUs(const SkyConfig& config)
{
    if (!usesFpgaRelay(config)) return 3'000'000ULL;
    const auto& ai8 = config.fpga.configuration.ai8;
    return FpgaSensor::ai8ScanWindowMs(ai8.pollIntervalMs, ai8.timeoutMs, ai8.retryLimit) * 1000ULL;
}

void logCommandContext(const CommandMessage& command, const QString& event, LogLevel level,
                       const QVariantMap& extra = {}, const char *file = VAPORVIEW_LOG_FILE,
                       const char *function = VAPORVIEW_LOG_FUNCTION, int line = VAPORVIEW_LOG_LINE)
{
    if (command.correlation_id.isEmpty()) return;
    LogRecord record;
    record.level = level;
    record.source = QStringLiteral("SkyCore");
    record.category = QStringLiteral("sky.command");
    if (event == QStringLiteral("sky_command_received")) record.message = QStringLiteral("天空端已收到命令。");
    else if (event == QStringLiteral("sky_command_progress")) record.message = QStringLiteral("天空端命令正在执行。");
    else if (event == QStringLiteral("sky_device_operation_started")) record.message = QStringLiteral("天空端开始执行设备操作。");
    else if (event == QStringLiteral("sky_device_operation_finished")) record.message = QStringLiteral("天空端设备操作已结束。");
    else if (event == QStringLiteral("sky_device_worker_started")) record.message = QStringLiteral("设备工作线程开始执行操作。");
    else if (event == QStringLiteral("sky_device_worker_finished")) record.message = QStringLiteral("设备工作线程已完成操作。");
    else if (event == QStringLiteral("sky_device_result_discarded")) record.message = QStringLiteral("运行时停止，尚未交付的设备操作结果已丢弃；设备实际状态需要确认。");
    else record.message = QStringLiteral("天空端命令处理已结束。");
    record.correlation_id = command.correlation_id;
    record.session_id = command.session_id;
    record.fields = extra;
    LogService::addCallLocation(record, file, function, line);
    record.fields.insert(QStringLiteral("event"), event);
    record.fields.insert(QStringLiteral("command_seq"), command.command_seq);
    record.fields.insert(QStringLiteral("command_id"), static_cast<quint16>(command.command_id));
    if (!LogService::withCurrentInstance([&](LogService& service) { service.publish(record); }))
        LogService::writeLogFallback(record);
}

int intervalMs(double hz)
{
    return std::max(1, static_cast<int>(1000.0 / std::max(0.001, hz)));
}

constexpr int coarseTimerInterval(int interval)
{
#ifdef Q_OS_WIN
    // Qt's Win32 dispatcher uses a multimedia timer even for a 20 ms CoarseTimer.
    if (interval == 20) return 21;
#endif
    return interval;
}

bool connectedAndFresh(const DeviceStatusItem& status, quint64 nowUs, quint64 timeoutUs)
{
    return status.state == DeviceState::Connected &&
           status.last_data_time_us > 0 &&
           nowUs >= status.last_data_time_us &&
           nowUs - status.last_data_time_us <= timeoutUs;
}

bool hasUsableEpsilonLlh(const EpsilonData& data)
{
    return std::isfinite(data.latitude_deg) &&
           std::isfinite(data.longitude_deg) &&
           std::isfinite(data.height_m) &&
           data.latitude_deg >= -90.0 &&
           data.latitude_deg <= 90.0 &&
           data.longitude_deg >= -180.0 &&
           data.longitude_deg <= 180.0 &&
           (std::abs(data.latitude_deg) > 1.0e-9 ||
            std::abs(data.longitude_deg) > 1.0e-9 ||
            std::abs(data.height_m) > 1.0e-9);
}

bool resolveEpsilonEcefFromLlh(EpsilonData& data)
{
    if (Geo::isPlausibleEcef(data.ecef_x_m, data.ecef_y_m, data.ecef_z_m))
    {
        return true;
    }
    if (!hasUsableEpsilonLlh(data))
    {
        return false;
    }

    Geo::EcefPoint derived;
    if (!Geo::deriveEcefFromLlh(data.latitude_deg, data.longitude_deg, data.height_m, derived))
    {
        return false;
    }
    data.ecef_x_m = derived.xM;
    data.ecef_y_m = derived.yM;
    data.ecef_z_m = derived.zM;
    return true;
}

CommandAck makeAck(const CommandMessage& command, CommandErrorCode errorCode = CommandErrorCode::Ok)
{
    CommandAck ack;
    ack.command_id = command.command_id;
    ack.command_seq = command.command_seq;
    ack.result = errorCode == CommandErrorCode::Ok ? 0 : 1;
    ack.error_code = errorCode;
    return ack;
}

SkyCommandResult stoppedCommandResult(const CommandMessage& command)
{
    SkyCommandResult result;
    result.ack = makeAck(command, CommandErrorCode::DeviceOperationBusy);
    DeviceOperationRequest request;
    if (command.command_id == CommandId::DeviceOperation &&
        TelemetryCodec::parseDeviceOperationRequest(command.payload, request)) {
        result.send_device_operation_response = true;
        result.device_operation_response.request_id = request.request_id;
        result.device_operation_response.device_id = request.device_id;
        result.device_operation_response.operation = request.operation;
        result.device_operation_response.error_code = CommandErrorCode::DeviceOperationBusy;
        result.device_operation_response.error_message = QStringLiteral("Sky runtime is stopping.");
    }
    return result;
}

QString defaultConfigPath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("sky_config.json"));
}

QString locateRepositoryRoot()
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 6; ++i)
    {
        if (QFileInfo::exists(dir.filePath(QStringLiteral("CMakeLists.txt"))) &&
            QFileInfo::exists(dir.filePath(QStringLiteral("README.md"))))
        {
            return dir.path();
        }
        if (!dir.cdUp())
        {
            break;
        }
    }
    return QString();
}

quint64 availableDiskBytesForPath(const QString& targetPath)
{
    QDir dir(QFileInfo(targetPath).absoluteFilePath());
    while (!dir.exists()) {
        const QString previous = dir.absolutePath();
        if (!dir.cdUp()) {
            // cdUp also fails when the immediate parent does not exist yet.
            dir.setPath(QFileInfo(previous).absolutePath());
        }
        if (dir.absolutePath() == previous) break;
    }
    QStorageInfo storage(dir.exists() ? dir.absolutePath() : QDir::currentPath());
    if (!storage.isValid()) storage = QStorageInfo::root();
    const qint64 available = storage.bytesAvailable();
    return available > 0 ? static_cast<quint64>(available) : 0ULL;
}

DownsampledWaveform makeDownsampledWaveform(const QVector<float>& samples,
                                            quint64 hostTimeUs,
                                            quint64 epsilonTimeUs,
                                            quint16 channelId,
                                            int ratio)
{
    DownsampledWaveform waveform;
    waveform.host_time_us = hostTimeUs;
    waveform.epsilon_time_us = epsilonTimeUs;
    waveform.original_point_count = static_cast<quint32>(samples.size());
    waveform.channel_id = channelId;
    waveform.sample_format = 1;
    waveform.x_start = 0.0f;
    waveform.x_step = static_cast<float>(ratio);
    waveform.samples.reserve((samples.size() + ratio - 1) / ratio);
    for (int i = 0; i < samples.size(); i += ratio)
    {
        waveform.samples.push_back(samples.at(i));
    }
    waveform.downsampled_point_count = static_cast<quint32>(waveform.samples.size());
    return waveform;
}

TemperatureControllerData temperatureSnapshot(const SkyDeviceManager& manager, quint64 nowUs)
{
    auto data = manager.latestTemperatureController();
    if (data.direct) {
        for (int i = 0; i < 2; ++i) {
            const auto status = manager.status(i ? SkyDeviceId::Tec103Remote : SkyDeviceId::Tec103InSitu);
            if (!connectedAndFresh(status, nowUs, 3'000'000ULL) || !data.endpoints[i].valid)
                data.updateTec103(i, {});
            else
                data.channels[i].sample_time_us = status.last_data_time_us;
        }
    }
    return data;
}

}  // namespace

QString SkyRuntime::defaultRecordingDirectory()
{
    const QString repositoryRoot = locateRepositoryRoot();
    if (!repositoryRoot.isEmpty())
    {
        return QDir(repositoryRoot).filePath(QStringLiteral("data"));
    }
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("data"));
}

QString SkyRuntime::recordingDirectory() const
{
    if (!options_.recording_directory.trimmed().isEmpty())
        return options_.recording_directory;
    if (options_.simulate_fpga && !options_.config_path.trimmed().isEmpty())
        return QDir(QFileInfo(options_.config_path).absolutePath()).filePath(QStringLiteral("simulated_sessions"));
    return defaultRecordingDirectory();
}

SkyRuntime::SkyRuntime(const SkyRuntimeOptions& options, QObject *parent)
    : QObject(parent)
    , options_(options)
    , codec_(1024u * 1024u)
    , device_manager_(this, options.telemetry_transport)
{
    session_recorder_.recoverInterruptedSession(recordingDirectory());
    fpga_link_status_timer_.setSingleShot(true);
    connect(&fpga_link_status_timer_, &QTimer::timeout, this, [this] {
        if (!fpga_link_status_pending_.isEmpty()) {
            const auto latest=std::move(fpga_link_status_pending_);
            fpga_link_status_pending_.clear();
            sendLinkFrame(MsgType::FpgaStatus,latest);
        }
    });
    connect(&device_manager_, &SkyDeviceManager::logRecord, this, [this](LogRecord record) {
        const auto event = record.fields.value(QStringLiteral("event")).toString();
        if (event == QStringLiteral("fpga_device_connection_result") ||
            event == QStringLiteral("fpga_raw_acquisition_result") ||
            event == QStringLiteral("fpga_firmware_event") ||
            (event == QStringLiteral("fpga_operation_finished") &&
             record.fields.value(QStringLiteral("fpga_op")) == QStringLiteral("connect")) ||
            event == QStringLiteral("internal_serial_error") ||
            event.startsWith(QStringLiteral("wave_tcp_connect_")) ||
            event == QStringLiteral("sky_serial_connection_failed"))
            sendLinkFrame(MsgType::LogEvent,TelemetryCodec::serializeLogRecord(record));
        const bool published = LogService::withCurrentInstance([&](LogService& logService) {
            logService.publish(record);
        });
        if (!published)
        {
            LogService::writeLogFallback(record);
        }
        emit logRecord(record);
    });
    command_clock_.start();
    session_recorder_.setStorageFailureCallback([this]() {
        const auto context = storageFailureContext(session_recorder_.sessionDirectory());
        QMetaObject::invokeMethod(this, [this, context]() {
            ScopedLogContext scope(context);
            publishRuntimeLog(LogLevel::Error, QStringLiteral("session.write"),
                              QStringLiteral("recording_data_write_failed"),
                              QStringLiteral("天空端录制写入失败，会话已标记为不完整。"),
                              {{QStringLiteral("error_code"), QStringLiteral("RECORDING_DATA_WRITE_FAILED")},
                               {QStringLiteral("session_sink_failure"), true}});
            if ((session_recorder_.isRecording() || session_recorder_.isPaused()) &&
                session_recorder_.sessionDirectory() == context.sessionId && session_recorder_.storageFailed())
                sendTelemetryStatus();
        }, Qt::QueuedConnection);
    });
    LogService::withCurrentInstance([this](LogService& logService) {
        connect(&logService, &LogService::recordPublished, this,
                [this](const LogRecord& record) {
                    if ((!session_recorder_.isRecording() && !session_recorder_.isPaused()) ||
                        record.fields.value(QStringLiteral("session_sink_failure")).toBool())
                    {
                        return;
                    }
                    const bool eventOk = session_recorder_.appendEvent(record);
                    const bool errorOk = static_cast<int>(record.level) >= static_cast<int>(LogLevel::Warning);
                    const bool errorFileOk = !errorOk || session_recorder_.appendError(record);
                    if (!eventOk || !errorFileOk)
                    {
                        LogService::withCurrentInstance([&](LogService& logService) {
                            logService.publish(LogLevel::Error,
                                               QStringLiteral("SkyCore"),
                                               QStringLiteral("session.write"),
                                               QStringLiteral("无法写入天空端会话日志记录。"),
                                               {{QStringLiteral("session_sink_failure"), true},
                                                {QStringLiteral("event"), QStringLiteral("sky_session_log_append_failed")},
                                                {QStringLiteral("error_code"), QStringLiteral("SKY_SESSION_LOG_APPEND_FAILED")},
                                                {QStringLiteral("event_ok"), eventOk},
                                                {QStringLiteral("error_ok"), errorFileOk},
                                                {QStringLiteral("source"), record.source},
                                                {QStringLiteral("category"), record.category}},
                                               record.correlation_id, record.session_id);
                        });
                    }
                });
    });
    connect(&device_manager_, &SkyDeviceManager::epsilonRawFrameReceived, this,
            [this](quint64 timestampUs, quint8 packetId, quint8 serialNumber, const QByteArray& frame) {
                session_recorder_.recordRawEpsilonFrame(timestampUs, packetId, serialNumber, frame);
            });
    connect(&device_manager_, &SkyDeviceManager::epsilonObservationEpochReceived, this,
            [this](const QByteArray& bytes) {
                session_recorder_.recordEpsilonObservationEpoch(bytes);
                // Keep every epoch in the recording. Limit only the live preview, per receiver.
                Ppk::RawSatelliteEpoch epoch;
                if (!Ppk::decodeEpoch(bytes, epoch)) return;
                const auto now = command_clock_.elapsed();
                if (now - observation_preview_ms_.value(epoch.receiver, -1000) < 1000) return;
                observation_preview_ms_.insert(epoch.receiver, now);
                sendFrame(MsgType::EpsilonObservationEpoch, bytes);
            });
    connect(&device_manager_, &SkyDeviceManager::ptbRawResponseReceived, this,
            [this](quint64 timestampUs, const QByteArray& response) {
                session_recorder_.recordRawPtbResponse(timestampUs, response);
            });
    connect(&device_manager_, &SkyDeviceManager::hc2aRawResponseReceived, this,
            [this](quint64 timestampUs, const QByteArray& response) {
                session_recorder_.recordRawHc2aResponse(timestampUs, response);
            });
    connect(&device_manager_, &SkyDeviceManager::lidarRawFrameReceived, this,
            [this](quint64 timestampUs, quint16 protocol, const QByteArray& frame) {
                session_recorder_.recordRawLidarFrame(timestampUs, protocol, frame);
            });
    connect(&device_manager_, &SkyDeviceManager::laserTemperatureControllerRawResponseReceived, this,
            [this](quint64 timestampUs, quint16 recordType, const QByteArray& response) {
                session_recorder_.recordRawLaserTemperatureControllerResponse(timestampUs,
                                                                              recordType,
                                                                              response);
            });
    connect(&device_manager_, &SkyDeviceManager::systemTemperatureControllerRawResponseReceived, this,
            [this](quint64 timestampUs, quint16 recordType, const QByteArray& response) {
                session_recorder_.recordRawSystemTemperatureControllerResponse(timestampUs,
                                                                               recordType,
                                                                               response);
            });
    connect(&device_manager_, &SkyDeviceManager::tcpRawWaveFrameReceived, this,
            [this](quint64 timestampUs,
                   const QByteArray& rawPayload,
                   const QByteArray& harmonicPayload,
                   TcpFloatEncoding floatEncoding) {
                session_recorder_.recordRawTcpWaveFrame(timestampUs, rawPayload, harmonicPayload, floatEncoding);
            });
    connect(&device_manager_, &SkyDeviceManager::temperatureControllerDataUpdated, this,
            [this](const TemperatureControllerData&) {
                sendTemperatureControllerStatus();
            });
    connect(&device_manager_, &SkyDeviceManager::ai8TemperatureControllerDataUpdated, this,
            [this](const Ai8TemperatureControllerProtocol::LiveData&) {
                sendAi8TemperatureControllerStatus();
            });
    connect(&basic_timer_, &QTimer::timeout, this, &SkyRuntime::sendBasicTelemetry);
    connect(&feature_timer_, &QTimer::timeout, this, &SkyRuntime::sendWaveformFeature);
    connect(&waveform_timer_, &QTimer::timeout, this, &SkyRuntime::sendDownsampledWaveform);
    connect(&heartbeat_timer_, &QTimer::timeout, this, &SkyRuntime::sendHeartbeat);
    connect(&status_timer_, &QTimer::timeout, this, &SkyRuntime::sendTelemetryStatus);
    navigation_status_timer_.setInterval(1000);
    connect(&navigation_status_timer_, &QTimer::timeout, this, &SkyRuntime::recordNavigationStatus);
    connect(&device_manager_, &SkyDeviceManager::fpgaHarmonicCycleReady, this,
        [this](quint64 t, const auto& stream) {
            if (fpga_relay_active_) session_recorder_.recordFpgaHarmonics(t, stream);
        }, Qt::DirectConnection);
    fpga_feature_stream_=QUuid::createUuid().toString(QUuid::WithoutBraces);
    connect(&device_manager_, &SkyDeviceManager::fpgaAdcCycleReady, this, [this](quint64 t, const auto& stream) {
        if (fpga_relay_active_) session_recorder_.recordFpgaAdc(t, stream);
        std::lock_guard lock(fpga_feature_mutex_);
        if (calibration_run_.isEmpty()) return;
        if (calibration_lease_.hasExpired(20000)) {
            setCalibrationRun({});
            calibration_waves_.close();
            emit device_manager_.recordingRawRequested(false);
            return;
        }
        if (stream.source + 0x10 != calibration_channel_) return;
        QString error;
        if (!calibration_waves_.appendAdc(t, stream, error)) {
            setCalibrationRun({}); calibration_waves_.close(); emit device_manager_.recordingRawRequested(false);
        }
    }, Qt::DirectConnection);
    fpga_feature_timer_.setInterval(coarseTimerInterval(20));
    connect(&fpga_feature_timer_, &QTimer::timeout, this, [this] {
        std::deque<QByteArray> batch;
        {
            std::lock_guard lock(fpga_feature_mutex_);
            batch.swap(fpga_features_);
        }
        for (const auto& payload : batch) sendFrame(MsgType::FpgaCycleFeature, payload);
        std::lock_guard lock(fpga_feature_mutex_);
        if (fpga_features_.empty()) {
            fpga_feature_timer_.stop();
            fpga_feature_timer_scheduled_.store(false, std::memory_order_relaxed);
        }
    });
    connect(&device_manager_, &SkyDeviceManager::fpgaHarmonicCycleReady, this,
        [this](quint64 t,const auto& stream){
            auto j=FpgaRemote::encodeCycleFeatureObject(t,stream);
            if(j.isEmpty())return;
            std::lock_guard lock(fpga_feature_mutex_);
            if (!calibration_run_.isEmpty() && calibration_lease_.hasExpired(20000)) {
                setCalibrationRun({}); calibration_waves_.close(); emit device_manager_.recordingRawRequested(false);
            }
            if (!calibration_run_.isEmpty() && stream.source==calibration_channel_) {
                QString error;
                const auto reference=calibration_waves_.append(t,stream,error);
                if(reference.isEmpty()){setCalibrationRun({});calibration_waves_.close(); emit device_manager_.recordingRawRequested(false);}
                else j["raw_wave"]=reference;
            }

            if (!preview_calibration_.isEmpty()) {
                Session::HarmonicLayout layout;
                layout.channel = stream.source;
                layout.originalPoints = stream.totalPoints;
                const auto row = Session::calculateRuntimeConcentration(preview_calibration_, fpga_feature_stream_,
                    t, stream.cycleId, layout, *stream.normalizedFeature);
                j["water_integral"] = row["initial_concentration"];
                j["water_status"] = row["status"];
                j["water_file_sha"] = row["vcal_sha256"];
            }
            if (calibration_run_.isEmpty())
                latest_fpga_features_[stream.source - 0x30] = std::move(j);
            else
                queueFpgaFeatureLocked(std::move(j));
        },Qt::DirectConnection);
    connect(&device_manager_, &SkyDeviceManager::fpgaSnapshotReceived, this,
        [this](quint64 t, const QJsonObject& snapshot) {
            if (fpga_relay_active_) session_recorder_.recordFpgaSnapshot(t, snapshot);
        }, Qt::DirectConnection);
    connect(&device_manager_, &SkyDeviceManager::fpgaConfigurationApplied, this, &SkyRuntime::saveSkyConfig);
    connect(&device_manager_, &SkyDeviceManager::fpgaStatusChanged, this, [this](const QJsonObject&) {
        // A connection transaction produces many intermediate register/status snapshots.
        // Commands still receive their final readback response immediately; coalesce display status.
        if (fpga_status_update_pending_) return;
        fpga_status_update_pending_ = true;
        QTimer::singleShot(50, this, [this] {
            fpga_status_update_pending_ = false;
            fpga_status_last_sent_ms_ = command_clock_.elapsed();
            sendFrame(MsgType::FpgaStatus, FpgaRemote::encodeStatus(currentFpgaStatus()));
        });
    });
    connect(&status_timer_, &QTimer::timeout, this, [this] {
        const qint64 now=command_clock_.elapsed();
        const auto& config = device_manager_.config();
        if (config.sensor_transport_path == SensorTransportPath::FpgaRelay &&
            now-fpga_status_last_sent_ms_>=1000) {
            fpga_status_last_sent_ms_=now;
            sendFrame(MsgType::FpgaStatus, FpgaRemote::encodeStatus(currentFpgaStatus()));
        }
    });
    connect(&device_manager_, &SkyDeviceManager::fpgaSensorUpdated, this, [this](const FpgaSensor::Reading& r) {
        sendFrame(MsgType::FpgaSensor, FpgaRemote::encodeSensor(r,r.hostSampleUs ? r.hostSampleUs : currentTimestampUs()), &r);
    });
    connect(&device_manager_,&SkyDeviceManager::internalEnvironmentUpdated,this,[this](const FpgaSensor::Reading& r) {
        sendFrame(MsgType::InternalEnvironment,FpgaRemote::encodeSensor(r,currentTimestampUs()));
    });
    connect(&device_manager_, &SkyDeviceManager::fpgaWaveformUpdated, this, [this](const FpgaWave::CompletedStream& stream) {
        sendFrame(MsgType::FpgaWaveformPreview, FpgaRemote::encodeWaveformPreview(stream));
    });
}

void SkyRuntime::setCalibrationRun(const QString& run)
{
    // Called with fpga_feature_mutex_ held. The link thread only needs the active flag.
    calibration_run_ = run;
    calibration_active_.store(!run.isEmpty());
}

QJsonObject SkyRuntime::currentFpgaStatus() const
{
    auto document = device_manager_.fpgaStatus();
    document["recording_state"] = int(session_recorder_.recordingState());
    document["session_directory"] = session_recorder_.sessionDirectory();
    document["archived_records"] = QString::number(session_recorder_.rawFpgaRecordCount());
    document["recording_statistics"] = session_recorder_.fpgaRecordingStatistics();
    document["storage_failed"] = session_recorder_.storageFailed();
    document["recording_incomplete"] = session_recorder_.storageFailed();
    return document;
}
void SkyRuntime::setFpgaTransportForTesting(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport)
{ device_manager_.setFpgaTransportForTesting(std::move(transport)); }

bool SkyRuntime::setEpsilonMaintenanceExchangeForTesting(EpsilonMaintenanceExchange exchange)
{
    if (running_ || !options_.simulate_data) return false;
    maintenance_exchange_for_testing_ = std::move(exchange);
    return true;
}

SkyRuntime::~SkyRuntime()
{
    storage_pool_.waitForDone();
    stop();
}

void SkyRuntime::publishRuntimeLog(LogLevel level,
                                   const QString& category,
                                   const QString& event,
                                   const QString& message,
                                   QVariantMap fields, const char *file, const char *function, int line)
{
    fields.insert(QStringLiteral("event"), event);
    if (level >= LogLevel::Error &&
        !fields.contains(QStringLiteral("error_code")) &&
        !fields.contains(QStringLiteral("reason_code")))
    {
        Q_ASSERT_X(false,
                   "SkyRuntime::publishRuntimeLog",
                   "Error/Critical runtime logs must provide error_code or reason_code.");
        fields.insert(QStringLiteral("error_code"), QStringLiteral("SKY_RUNTIME_ERROR"));
    }

    LogRecord record;
    record.level = level;
    record.source = QStringLiteral("SkyCore");
    record.category = category;
    record.message = message;
    record.fields = fields;
    if (const auto *context = currentLogContext())
    {
        record.correlation_id = context->correlationId;
        record.session_id = context->sessionId;
        if (record.session_id.isEmpty() && event == QStringLiteral("sky_recording_started") &&
            (session_recorder_.isRecording() || session_recorder_.isPaused()))
            record.session_id = session_recorder_.sessionDirectory();
    }
    LogService::addCallLocation(record, file, function, line);
    const bool published = LogService::withCurrentInstance([&](LogService& logService) {
        logService.publish(record);
    });
    if (!published)
    {
        LogService::writeLogFallback(record);
    }
    emit logRecord(record);
}

bool SkyRuntime::start()
{
    if (stopping_) return false;
    if (running_)
    {
        return true;
    }

    SkyConfig config;
    QString configError;
    const QString configPath = options_.config_path.isEmpty() ? defaultConfigPath() : options_.config_path;
    if (!options_.simulate_data && !options_.simulate_fpga && !QFileInfo::exists(configPath))
    {
        config = SkyConfig::defaults();
        config.sensor_transport_path = SensorTransportPath::FpgaRelay;
        config.fpga.enabled = true;
    }
    else if (!SkyConfig::loadFromFile(configPath, config, &configError))
    {
        publishRuntimeLog(LogLevel::Warning,
                          QStringLiteral("config.load"),
                          QStringLiteral("sky_config_load_failed"),
                          QStringLiteral("天空端配置加载失败，已使用默认配置。"),
                          {{QStringLiteral("config_path"), configPath},
                           {QStringLiteral("system_error"), configError},
                           {QStringLiteral("reason_code"), QStringLiteral("SKY_CONFIG_LOAD_FAILED")}});
        config = SkyConfig::defaults();
    }
    if (options_.simulate_data && !QFileInfo::exists(configPath))
        config.ai8_temperature_controller.enabled = true;
    if (!options_.wave_host.isEmpty())
    {
        config.wave_tcp.host = options_.wave_host;
        config.wave_tcp.port = options_.wave_port;
    }

    if (options_.simulate_fpga)
    {
        config.sensor_transport_path = SensorTransportPath::FpgaRelay;
        config.fpga.enabled = true;
        config.fpga.locator = QStringLiteral("simulation://fpga");
        config.epsilon_rtcm.enabled = false;
        config.hc2a.source = QStringLiteral("hc2a");
        config.ai8_temperature_controller.enabled = true;
        device_manager_.setFpgaSimulationEnabled(true);
    }
    if (!QFileInfo::exists(configPath) && config.sensor_transport_path == SensorTransportPath::FpgaRelay &&
        options_.telemetry_transport == TelemetryTransportType::Tcp) {
        config.telemetry.waveform_rate_hz = 10.0;
    }
    config.normalizeEnvironmentalDevices();
    device_manager_.loadConfig(config);
    fpga_relay_active_ = usesFpgaRelay(config);
    device_manager_.setSimulateData(options_.simulate_data || options_.simulate_fpga, options_.simulate_mode);

    auto attachLinkSignals = [this](TelemetryLink *link) {
        connect(link, &TelemetryLink::streamReset, this, [this]() {
            if (maintenance_client_scope_ == QByteArrayLiteral("telemetry") && maintenance_cancel_) maintenance_cancel_->store(true);
            ++telemetry_stream_generation_;
            codec_.reset();
            resetLinkThrottleState();
            rtcm_link_tracker_.reset();
        });
        connect(link, &TelemetryLink::openChanged, this, [this,link](bool open) {
            resetLinkThrottleState();
            if (const auto serial=qobject_cast<SerialTelemetryLink*>(link))
                fpga_serial_budget_.reset(serial->baudRate(),command_clock_.elapsed());
            if (!open && maintenance_client_scope_ == QByteArrayLiteral("telemetry") && maintenance_cancel_) maintenance_cancel_->store(true);
            ++telemetry_stream_generation_;
            codec_.reset();
            rtcm_link_tracker_.reset();
        });
        connect(link, &TelemetryLink::bytesReceived, this, [this](const QByteArray& bytes) {
            onBytesReceived(bytes);
        });
        connect(link, &TelemetryLink::errorOccurred, this, [this](const QString& systemError) {
            publishRuntimeLog(LogLevel::Warning,
                              QStringLiteral("telemetry.link"),
                              QStringLiteral("telemetry_link_error"),
                              QStringLiteral("天空端遥测链路异常。"),
                              {{QStringLiteral("reason_code"), QStringLiteral("TELEMETRY_LINK_ERROR")},
                               {QStringLiteral("system_error"), systemError}});
        });
        connect(link, &TelemetryLink::logRecordGenerated, this, [this](LogRecord record) {
            if (record.source.isEmpty())
            {
                record.source = QStringLiteral("TelemetryLink");
            }
            if (record.category.isEmpty())
            {
                record.category = QStringLiteral("telemetry.link");
            }
            if (!record.fields.contains(QStringLiteral("ui_visibility")))
            {
                record.fields.insert(QStringLiteral("ui_visibility"),
                                     record.level >= LogLevel::Warning ? QStringLiteral("attention")
                                                                       : QStringLiteral("details"));
            }
            if (!LogService::withCurrentInstance([&](LogService& logService) {
                    logService.publish(record);
                }))
            {
                LogService::writeLogFallback(record);
            }
            emit logRecord(record);
        });
    };

    if (options_.telemetry_transport == TelemetryTransportType::Serial)
    {
        if (options_.telemetry_port.trimmed().isEmpty())
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("telemetry.serial"),
                              QStringLiteral("telemetry_serial_port_missing"),
                              QStringLiteral("无法启动串口遥测：串口名称为空。"),
                              {{QStringLiteral("error_code"), QStringLiteral("TELEMETRY_SERIAL_PORT_MISSING")}});
            return false;
        }
        if (!isValidSerialBaudRate(options_.telemetry_baud))
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("telemetry.serial"),
                              QStringLiteral("telemetry_serial_baud_invalid"),
                              QStringLiteral("无法启动串口遥测：波特率必须为正整数。"),
                              {{QStringLiteral("error_code"), QStringLiteral("INVALID_BAUD_RATE")},
                               {QStringLiteral("port"), options_.telemetry_port},
                               {QStringLiteral("configured_baud"), options_.telemetry_baud}});
            return false;
        }
        auto link = std::make_unique<SerialTelemetryLink>();
        attachLinkSignals(link.get());
        if (!link->open(options_.telemetry_port, options_.telemetry_baud))
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("telemetry.serial"),
                              QStringLiteral("telemetry_serial_open_failed"),
                              QStringLiteral("无法打开天空端遥测串口。"),
                              {{QStringLiteral("error_code"), QStringLiteral("TELEMETRY_SERIAL_OPEN_FAILED")},
                               {QStringLiteral("port"), options_.telemetry_port},
                               {QStringLiteral("baud"), options_.telemetry_baud}});
            return false;
        }
        link_ = std::move(link);
    }
    else
    {
        auto link = std::make_unique<TcpTelemetryLink>();
        attachLinkSignals(link.get());
        if (!link->listen(options_.telemetry_host, static_cast<quint16>(options_.telemetry_tcp_port)))
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("telemetry.tcp"),
                              QStringLiteral("telemetry_tcp_listen_failed"),
                              QStringLiteral("无法监听天空端 TCP 遥测端点。"),
                              {{QStringLiteral("error_code"), QStringLiteral("TELEMETRY_TCP_LISTEN_FAILED")},
                               {QStringLiteral("host"), options_.telemetry_host},
                               {QStringLiteral("port"), options_.telemetry_tcp_port}});
            return false;
        }
        link_ = std::move(link);
    }

    updateTimerIntervals();
    {
        std::lock_guard lock(fpga_feature_mutex_);
        setCalibrationRun({});
        calibration_waves_.close();
        latest_fpga_features_ = {};
        fpga_features_.clear();
    }
    basic_timer_.start();
    feature_timer_.start();
    waveform_timer_.start();
    heartbeat_timer_.start();
    status_timer_.start();
    running_ = true;
    started_time_us_ = currentTimestampUs();
    rtcm_boot_id_ = QRandomGenerator::global()->generate64() | 1ULL;
    rtcm_link_tracker_.reset();
    navigation_rtcm_status_.reset();
    navigation_status_changes_.reset();
    navigation_status_timer_.start();
    emit runningChanged(true);
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("runtime.lifecycle"),
                      QStringLiteral("sky_runtime_started"),
                      QStringLiteral("SkyRuntime 已开始运行。"),
                      {{QStringLiteral("endpoint"), link_ ? link_->endpointDescription() : QString()},
                       {QStringLiteral("transport"), telemetryTransportName(options_.telemetry_transport)}});
    return true;
}

void SkyRuntime::stop()
{
    if (stopping_) return;
    stopping_ = true;
    const auto stopGuard = qScopeGuard([this] { stopping_ = false; });
    fpga_feature_timer_.stop();
    const auto clearFeatures = qScopeGuard([this] {
        std::lock_guard lock(fpga_feature_mutex_);
        setCalibrationRun({});
        calibration_waves_.close();
        latest_fpga_features_ = {};
        fpga_features_.clear();
        fpga_feature_timer_scheduled_.store(false, std::memory_order_relaxed);
    });
    ++device_command_generation_;
    if (maintenance_cancel_) maintenance_cancel_->store(true);
    if (device_command_thread_.joinable()) device_command_thread_.join();
    auto interruptedCommands = std::move(active_command_log_contexts_);
    for (auto& operation : temperature_operations_) {
        if (operation.worker.joinable()) operation.worker.join();
        interruptedCommands += operation.contexts;
        operation = {};
    }
    active_command_log_contexts_.clear();
    active_command_key_.clear();
    maintenance_cancel_.reset();
    maintenance_request_id_ = 0;
    epsilon_settings_operation_pending_ = false;
    active_command_callbacks_.clear();
    command_results_.clear();
    command_request_payloads_.clear();
    QSet<QString> interruptedIds;
    for (const auto& interruptedCommand : interruptedCommands) {
        if (interruptedCommand.correlation_id.isEmpty() || interruptedIds.contains(interruptedCommand.correlation_id)) continue;
        interruptedIds.insert(interruptedCommand.correlation_id);
        logCommandContext(interruptedCommand, QStringLiteral("sky_device_result_discarded"), LogLevel::Warning,
                          {{QStringLiteral("reason_code"), QStringLiteral("RUNTIME_STOPPED")}});
    }
    ++serial_port_detection_generation_;
    const bool interruptedDetection = serial_port_detection_in_progress_.exchange(false);
    const LogContext interruptedContext = std::move(serial_port_detection_context_);
    serial_port_detection_context_ = {};
    serial_port_detection_cancel_requested_.store(true);
    if (serial_port_detection_thread_.joinable())
    {
        serial_port_detection_thread_.join();
    }
    if (interruptedDetection) {
        ScopedLogContext scope(interruptedContext);
        publishRuntimeLog(LogLevel::Warning, QStringLiteral("device.connection"),
                          QStringLiteral("serial_port_detection_interrupted"),
                          QStringLiteral("运行时停止，天空端串口自动识别已中断。"),
                          {{QStringLiteral("reason_code"), QStringLiteral("RUNTIME_STOPPED")}});
    }

    if (!running_)
    {
        // Startup may have failed, or an IPC request may have created a backend
        // after stop(). Join raw-data producers before the recorder is destroyed.
        device_manager_.shutdown(false);
        return;
    }

    basic_timer_.stop();
    feature_timer_.stop();
    waveform_timer_.stop();
    heartbeat_timer_.stop();
    status_timer_.stop();
    navigation_status_timer_.stop();
    resetLinkThrottleState();

    if (session_recorder_.isRecording() || session_recorder_.isPaused())
    {
        const auto *current = currentLogContext();
        const LogContext shutdownContext{
            current && !current->correlationId.isEmpty()
                ? current->correlationId : QUuid::createUuid().toString(QUuid::WithoutBraces),
            session_recorder_.sessionDirectory()};
        const ScopedLogContext scope(shutdownContext);
        publishRuntimeLog(LogLevel::Info,
                          QStringLiteral("session.recording"),
                          QStringLiteral("sky_recording_stop_requested"),
                          QStringLiteral("运行时停止前已请求结束天空端会话记录。"),
                          {{QStringLiteral("telemetry_rows"),
                            static_cast<qulonglong>(session_recorder_.telemetryRecordCount())},
                           {QStringLiteral("waveform_frames"),
                             static_cast<qulonglong>(session_recorder_.waveformSnapshotRecordCount())},
                           {QStringLiteral("reason_code"), QStringLiteral("APPLICATION_SHUTDOWN")}});
        QString error;
        if (!session_recorder_.stop(&error))
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("session.write"),
                              QStringLiteral("sky_recording_metadata_save_failed"),
                              QStringLiteral("无法在停止运行时保存天空端会话记录元数据。"),
                              {{QStringLiteral("error_code"), QStringLiteral("SKY_RECORDING_METADATA_SAVE_FAILED")},
                               {QStringLiteral("reason_code"), QStringLiteral("APPLICATION_SHUTDOWN")},
                               {QStringLiteral("system_error"), error}});
        }
    }

    device_manager_.shutdown(false);
    std::deque<QByteArray> pendingFeatures;
    {
        std::lock_guard lock(fpga_feature_mutex_);
        if (usesFpgaRelay(device_manager_.config())) {
            const int firstChannel = next_feature_channel_;
            for (int offset = 0; offset < 2; ++offset) {
                const int channel = (firstChannel + offset) % 2;
                auto& latest = latest_fpga_features_[channel];
                if (latest.isEmpty()) continue;
                queueFpgaFeatureLocked(std::exchange(latest, QJsonObject{}), false);
                next_feature_channel_ = 1 - channel;
            }
        }
        pendingFeatures.swap(fpga_features_);
        fpga_feature_timer_scheduled_.store(false, std::memory_order_relaxed);
    }
    for (const auto& payload : pendingFeatures) sendFrame(MsgType::FpgaCycleFeature, payload);
    if (link_)
    {
        link_->close();
        link_.reset();
    }
    running_ = false;
    started_time_us_ = 0;
    last_sent_feature_time_us_ = 0;
    emit runningChanged(false);
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("runtime.lifecycle"),
                      QStringLiteral("sky_runtime_stopped"),
                      QStringLiteral("SkyRuntime 已停止。"));
}

bool SkyRuntime::isRunning() const
{
    return running_;
}

bool SkyRuntime::temperatureBusy(SkyDeviceId device) const
{
    if (device == SkyDeviceId::Tec103Remote) return !temperature_operations_[1].key.isEmpty();
    if (device == SkyDeviceId::Tec103InSitu || device == SkyDeviceId::TemperatureController)
        return !temperature_operations_[0].key.isEmpty();
    return device == SkyDeviceId::All &&
        (!temperature_operations_[0].key.isEmpty() || !temperature_operations_[1].key.isEmpty());
}

bool SkyRuntime::connectDevice(SkyDeviceId id, CommandErrorCode *error, const QString& correlationId, const QString& sessionId)
{
    if (!active_command_key_.isEmpty() || temperatureBusy(id)) { if (error) *error = CommandErrorCode::DeviceOperationBusy; return false; }
    return device_manager_.connectDevice(id, error, correlationId, sessionId);
}

bool SkyRuntime::disconnectDevice(SkyDeviceId id, CommandErrorCode *error)
{
    if (!active_command_key_.isEmpty() || temperatureBusy(id)) { if (error) *error = CommandErrorCode::DeviceOperationBusy; return false; }
    return device_manager_.disconnectDevice(id, error);
}

bool SkyRuntime::reconnectDevice(SkyDeviceId id, CommandErrorCode *error, const QString& correlationId, const QString& sessionId)
{
    if (!active_command_key_.isEmpty() || temperatureBusy(id)) { if (error) *error = CommandErrorCode::DeviceOperationBusy; return false; }
    return device_manager_.reconnectDevice(id, error, correlationId, sessionId);
}

void SkyRuntime::connectAllDevices(const QString& correlationId, const QString& sessionId)
{
    if (!active_command_key_.isEmpty() || temperatureBusy()) return;
    device_manager_.connectAll(correlationId, sessionId);
}

void SkyRuntime::disconnectAllDevices()
{
    if (!active_command_key_.isEmpty() || temperatureBusy()) return;
    device_manager_.disconnectAll();
}

void SkyRuntime::reconnectAllDevices(const QString& correlationId, const QString& sessionId)
{
    if (!active_command_key_.isEmpty() || temperatureBusy()) return;
    device_manager_.reconnectAll(correlationId, sessionId);
}

bool SkyRuntime::startRecording(QString *error, const Session::RecordingSelection& selection)
{
    if (storage_deleting_) {
        if (error) *error = QStringLiteral("正在清理存储，请稍后开始录制");
        return false;
    }
    const auto& config = device_manager_.config();
    const bool fpgaRelay = usesFpgaRelay(config);
    if (fpgaRelay && !currentFpgaStatus().value("ready").toBool()) {
        if (error) *error = QStringLiteral("FPGA 尚未连接并完成握手，不能开始正式 Session");
        return false;
    }
    if(!session_recorder_.hasCalibrationSnapshot()) {
        if(error)*error=QStringLiteral("正式 Session 必须先在 VaporView 选择有效 .vcal，并由开始录制命令传入完整运行参数快照。");
        return false;
    }
    if (epsilon_settings_operation_pending_)
    {
        if (error) *error = QStringLiteral("EPSILON 参数操作尚未完成，请等待操作结束再开始记录。");
        return false;
    }
    if (session_recorder_.isRecording())
    {
        if (error) *error = QStringLiteral("会话记录已经开始。");
        return false;
    }
    const QString transport = telemetryTransportName(options_.telemetry_transport);
    const QString endpoint = link_ ? link_->endpointDescription() : QString();
    const QString legacyPort = options_.telemetry_transport == TelemetryTransportType::Tcp
        ? endpoint
        : options_.telemetry_port;
    const int legacyBaud = options_.telemetry_transport == TelemetryTransportType::Tcp
        ? 0
        : options_.telemetry_baud;
    session_recorder_.setMainAntennaLeverArm(config.epsilon.imu_to_main_antenna_body_m);
    session_recorder_.setFpgaConfiguration(config.fpga.configuration, fpgaRelay);
    if (!session_recorder_.start(recordingDirectory(), legacyPort, legacyBaud, error, transport, endpoint, selection))
    {
        return false;
    }
    fpga_storage_failure_handled_=false;
    if (fpgaRelay) emit device_manager_.recordingRawRequested(true);
    recordNavigationStatus();
    if (fpgaRelay)
        session_recorder_.recordFpgaSnapshot(currentTimestampUs(), {{"event","recording_started"},{"status",currentFpgaStatus()}});
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("session.recording"),
                      QStringLiteral("sky_recording_started"),
                      QStringLiteral("天空端会话记录已开始。"),
                      {{QStringLiteral("session_directory"), session_recorder_.sessionDirectory()},
                       {QStringLiteral("transport"), transport},
                       {QStringLiteral("endpoint"), endpoint}});
    return true;
}

bool SkyRuntime::pauseRecording(QString *error)
{
    if (!session_recorder_.isRecording() && !session_recorder_.isPaused())
    {
        if (error) *error = QStringLiteral("会话记录尚未开始。");
        return false;
    }
    session_recorder_.pause();
    if (usesFpgaRelay(device_manager_.config())) emit device_manager_.recordingRawRequested(false);
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("session.recording"),
                      QStringLiteral("sky_recording_paused"),
                      QStringLiteral("天空端会话记录已暂停。"),
                      {{QStringLiteral("session_directory"), session_recorder_.sessionDirectory()}});
    return true;
}

bool SkyRuntime::stopRecording(QString *error)
{
    if (!session_recorder_.isRecording() && !session_recorder_.isPaused())
    {
        if (error) *error = QStringLiteral("会话记录尚未开始。");
        return false;
    }
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("session.recording"),
                      QStringLiteral("sky_recording_stop_requested"),
                      QStringLiteral("天空端会话记录已请求停止。"),
                      {{QStringLiteral("telemetry_rows"),
                        static_cast<qulonglong>(session_recorder_.telemetryRecordCount())},
                       {QStringLiteral("waveform_frames"),
                        static_cast<qulonglong>(session_recorder_.waveformSnapshotRecordCount())}});
    if (usesFpgaRelay(device_manager_.config())) emit device_manager_.recordingRawRequested(false);
    if (!session_recorder_.stop(error))
    {
        publishRuntimeLog(LogLevel::Error,
                          QStringLiteral("session.write"),
                          QStringLiteral("sky_recording_metadata_save_failed"),
                          QStringLiteral("无法保存天空端会话记录元数据。"),
                          {{QStringLiteral("error_code"), QStringLiteral("SKY_RECORDING_METADATA_SAVE_FAILED")},
                           {QStringLiteral("system_error"), error ? *error : QString()}});
        return false;
    }
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("session.recording"),
                      QStringLiteral("sky_recording_stopped"),
                      QStringLiteral("天空端会话记录已停止。"),
                      {{QStringLiteral("session_directory"), session_recorder_.sessionDirectory()}});
    return true;
}

QString SkyRuntime::activeSessionId() const
{
    return session_recorder_.isRecording() || session_recorder_.isPaused()
        ? session_recorder_.sessionDirectory() : QString();
}

TelemetryStatus SkyRuntime::currentStatus() const
{
    TelemetryStatus status;
    status.recording_state = session_recorder_.recordingState();
    status.session_name = session_recorder_.sessionName();
    const QString recordingDir = recordingDirectory();
    quint64 freeBytes = availableDiskBytesForPath(recordingDir);
    if (options_.simulate_fpga) {
        freeBytes = freeBytes ? std::min<quint64>(freeBytes, 10ULL << 40) : (128ULL << 30);
    }
    status.disk_free_bytes = freeBytes;
    status.telemetry_basic_rate_hz = static_cast<float>(device_manager_.config().telemetry.basic_rate_hz);
    status.waveform_rate_hz = static_cast<float>(device_manager_.config().telemetry.waveform_rate_hz);
    status.feature_rate_hz = static_cast<float>(device_manager_.config().telemetry.feature_rate_hz);
    status.heartbeat_rate_hz = static_cast<float>(device_manager_.config().telemetry.heartbeat_rate_hz);
    status.status_rate_hz = static_cast<float>(device_manager_.config().telemetry.status_rate_hz);
    status.rx_total_frames = rx_total_frames_;
    status.crc_error_count = static_cast<quint32>(codec_.crcErrorCount());
    status.current_seq = next_frame_seq_;
    status.last_frame_time_us = last_frame_time_us_;
    status.devices = device_manager_.allStatuses();
    status.wave_tcp_actual_rate_hz = static_cast<float>(device_manager_.waveTcpActualRateHz());
    status.recording_start_time_us = session_recorder_.recordingStartTimeUs();
    status.recording_elapsed_ms = session_recorder_.recordingElapsedMs();
    status.telemetry_record_count = session_recorder_.telemetryRecordCount();
    status.waveform_feature_record_count = session_recorder_.waveformFeatureRecordCount();
    status.waveform_snapshot_record_count = session_recorder_.waveformSnapshotRecordCount();
    status.raw_navigation_record_count = session_recorder_.rawNavigationRecordCount();
    status.raw_pressure_record_count = session_recorder_.rawPressureRecordCount();
    status.raw_temperature_humidity_record_count = session_recorder_.rawTemperatureHumidityRecordCount();
    status.raw_distance_record_count = session_recorder_.rawDistanceRecordCount();
    status.raw_waveform_record_count = session_recorder_.rawWaveformRecordCount();
    status.raw_laser_temperature_controller_record_count =
        session_recorder_.rawLaserTemperatureControllerRecordCount();
    status.raw_system_temperature_controller_record_count =
        session_recorder_.rawSystemTemperatureControllerRecordCount();
    const RtcmCorrectionStats rtcmStats = device_manager_.rtcmCorrectionStats();
    status.rtcm_correction_bytes_received = rtcmStats.bytes_received;
    status.rtcm_correction_chunks_received = rtcmStats.chunks_received;
    status.rtcm_correction_dropped_bytes = rtcmStats.dropped_bytes;
    status.rtcm_correction_dropped_chunks = rtcmStats.dropped_chunks;
    status.rtcm_correction_last_receive_time_us = rtcmStats.last_receive_time_us;
    status.rtcm_observability_version = 1;
    status.rtcm_report_time_us = currentTimestampUs();
    status.rtcm_boot_id = rtcm_boot_id_;
    const auto& rtcm = device_manager_.config().epsilon_rtcm;
    status.rtcm_forward_enabled = rtcm.enabled && !rtcm.forward_port.trimmed().isEmpty() && rtcm.baud_rate > 0;
    status.rtcm_link_stream_id = rtcm_link_tracker_.streamId();
    status.rtcm_link_frames_received = rtcm_link_tracker_.received();
    status.rtcm_link_frames_lost = rtcm_link_tracker_.lost();
    return status;
}

SkyConfig SkyRuntime::currentConfig() const
{
    return device_manager_.config();
}

SkyDashboardSnapshot SkyRuntime::dashboardSnapshot() const
{
    SkyDashboardSnapshot snapshot;
    const quint64 nowUs = currentTimestampUs();
    const SkyConfig config = device_manager_.config();
    snapshot.host_time_us = nowUs;
    snapshot.uptime_ms = started_time_us_ > 0 && nowUs >= started_time_us_ ? (nowUs - started_time_us_) / 1000ULL : 0;
    snapshot.epsilon = device_manager_.latestEpsilon();
    snapshot.ptb = device_manager_.latestPtb();
    snapshot.hc2a = device_manager_.latestHc2a();
    snapshot.lidar = device_manager_.latestLidar();
    snapshot.temperature_controller = temperatureSnapshot(device_manager_, nowUs);
    snapshot.ai8_temperature_controller = device_manager_.latestAi8TemperatureController();
    snapshot.waveform_feature = device_manager_.latestWaveformFeature();
    const QVector<float> rawWaveform = device_manager_.latestRawWaveform();
    const QVector<float> harmonicWaveform = device_manager_.latestWaveform();
    snapshot.latest_raw_waveform_preview = waveformPreview(rawWaveform, 2048);
    snapshot.latest_harmonic_waveform_preview = waveformPreview(harmonicWaveform, 2048);
    snapshot.peak_trend = peak_trend_;
    snapshot.telemetry_status = currentStatus();
    snapshot.epsilon_acquisition_rate_hz = snapshot.epsilon.imu_packet_rate_hz > 0.0
                                               ? snapshot.epsilon.imu_packet_rate_hz
                                               : kDefaultEpsilonCallbackRateHz;
    snapshot.ptb_acquisition_rate_hz = config.ptb.frequency_hz;
    snapshot.hc2a_acquisition_rate_hz = config.hc2a.frequency_hz;
    snapshot.lidar_acquisition_rate_hz = config.lidar.frequency_hz;
    snapshot.wave_tcp_acquisition_rate_hz = device_manager_.waveTcpActualRateHz();
    snapshot.devices_csv_recording_rate_hz = config.telemetry.basic_rate_hz;
    snapshot.raw_wave_recording_rate_hz = snapshot.wave_tcp_acquisition_rate_hz;
    snapshot.telemetry_basic_rate_hz = config.telemetry.basic_rate_hz;
    snapshot.waveform_feature_rate_hz = config.telemetry.feature_rate_hz;
    snapshot.waveform_downsampled_rate_hz = config.telemetry.waveform_rate_hz;
    snapshot.epsilon_stale = deviceStale(SkyDeviceId::Epsilon, nowUs, 2'000'000ULL);
    snapshot.ptb_stale = deviceStale(SkyDeviceId::Ptb, nowUs, 3'000'000ULL);
    snapshot.hc2a_stale = deviceStale(SkyDeviceId::Hc2a, nowUs, 3'000'000ULL);
    snapshot.lidar_stale = deviceStale(SkyDeviceId::Lidar, nowUs, 2'000'000ULL);
    snapshot.temperature_controller_stale = deviceStale(SkyDeviceId::TemperatureController, nowUs, 3'000'000ULL) &&
        deviceStale(SkyDeviceId::Tec103Remote, nowUs, 3'000'000ULL);
    snapshot.ai8_temperature_controller_stale = deviceStale(SkyDeviceId::Ai8TemperatureController, nowUs, ai8FreshnessUs(config));
    snapshot.waveform_stale = deviceStale(SkyDeviceId::WaveTcp, nowUs, 3'000'000ULL);
    return snapshot;
}

QVector<DownsampledWaveform> SkyRuntime::currentDownsampledWaveforms() const
{
    QVector<DownsampledWaveform> waveforms;
    const quint64 hostTimeUs = currentTimestampUs();
    if (!connectedAndFresh(device_manager_.status(SkyDeviceId::WaveTcp), hostTimeUs, 3'000'000ULL))
    {
        return waveforms;
    }

    const QVector<float> rawSamples = device_manager_.latestRawWaveform();
    const QVector<float> harmonicSamples = device_manager_.latestWaveform();
    if (rawSamples.isEmpty() && harmonicSamples.isEmpty())
    {
        return waveforms;
    }

    const quint64 epsilonTimeUs = device_manager_.latestEpsilon().device_timestamp_us;
    const int ratio = std::max(1, device_manager_.config().wave_tcp.downsample_ratio);
    if (!rawSamples.isEmpty())
    {
        waveforms.push_back(makeDownsampledWaveform(rawSamples, hostTimeUs, epsilonTimeUs, 1, ratio));
    }
    if (!harmonicSamples.isEmpty())
    {
        waveforms.push_back(makeDownsampledWaveform(harmonicSamples, hostTimeUs, epsilonTimeUs, 4, ratio));
    }
    return waveforms;
}

void SkyRuntime::setWaveformStreamingEnabled(bool enabled)
{
    waveform_streaming_enabled_ = enabled;
}

bool SkyRuntime::waveformStreamingEnabled() const
{
    return waveform_streaming_enabled_;
}

void SkyRuntime::sendOneWaveformNow()
{
    sendDownsampledWaveformFrame(false);
}

void SkyRuntime::onBytesReceived(const QByteArray& bytes)
{
    const QVector<TelemetryFrame> frames = codec_.feedBytes(bytes);
    for (const TelemetryFrame& frame : frames)
    {
        dispatchFrame(frame);
    }
}

void SkyRuntime::sendBasicTelemetry()
{
    const quint64 nowUs = currentTimestampUs();
    EpsilonData epsilon = device_manager_.latestEpsilon();
    const PtbData ptb = device_manager_.latestPtb();
    const Hc2aData hc2a = device_manager_.latestHc2a();
    const LidarData lidar = device_manager_.latestLidar();

    TelemetryBasic data;
    data.host_time_us = nowUs;
    data.latitude_deg = std::numeric_limits<double>::quiet_NaN();
    data.longitude_deg = std::numeric_limits<double>::quiet_NaN();
    data.height_m = std::numeric_limits<double>::quiet_NaN();
    data.ecef_x_m = std::numeric_limits<double>::quiet_NaN();
    data.ecef_y_m = std::numeric_limits<double>::quiet_NaN();
    data.ecef_z_m = std::numeric_limits<double>::quiet_NaN();
    data.lidar_distance_m = std::numeric_limits<float>::quiet_NaN();
    data.temperature_c = std::numeric_limits<float>::quiet_NaN();
    data.humidity_percent = std::numeric_limits<float>::quiet_NaN();
    data.pressure_hpa = std::numeric_limits<float>::quiet_NaN();

    const DeviceStatusItem epsilonStatus = device_manager_.status(SkyDeviceId::Epsilon);
    const DeviceStatusItem lidarStatus = device_manager_.status(SkyDeviceId::Lidar);
    const DeviceStatusItem hc2aStatus = device_manager_.status(SkyDeviceId::Hc2a);
    const DeviceStatusItem ptbStatus = device_manager_.status(SkyDeviceId::Ptb);
    data.position_sample_us = device_manager_.positionSampleTimeUs();
    if (!data.position_sample_us) data.position_sample_us=epsilonStatus.last_data_time_us;
    data.environment_sample_us=hc2aStatus.last_data_time_us;
    data.pressure_sample_us=ptbStatus.last_data_time_us;
    data.lidar_sample_us=lidarStatus.last_data_time_us;
    const bool hasEpsilon = epsilon.valid && connectedAndFresh(epsilonStatus, nowUs, 2'000'000ULL);
    const bool hasLidar = lidar.valid && connectedAndFresh(lidarStatus, nowUs, 2'000'000ULL);
    const bool hasHc2a = hc2a.valid && connectedAndFresh(hc2aStatus, nowUs, 3'000'000ULL);
    const bool hasPtb = ptb.valid && connectedAndFresh(ptbStatus, nowUs, 3'000'000ULL);

    if (hasEpsilon)
    {
        data.device_info_valid = epsilon.device_info_valid;
        data.hardware_name = QString::fromStdString(epsilon.hardware_name);
        data.firmware_name = QString::fromStdString(epsilon.firmware_name);
        data.hardware_version = epsilon.hardware_version;
        data.firmware_version = epsilon.firmware_version;
        data.serial_number = epsilon.serial_number;
        data.validity_flags |= BasicHasEpsilonTime | BasicHasPosition;
        data.epsilon_time_us = epsilon.device_timestamp_us;
        if (usesFpgaRelay(device_manager_.config())) {
            const auto display = device_manager_.latestFpgaDisplayPosition();
            if (display && display->rawGnss) {
                const auto age = std::chrono::steady_clock::now() - display->received;
                const bool hasLlh = std::isfinite(epsilon.latitude_deg) && std::isfinite(epsilon.longitude_deg) &&
                                    std::isfinite(epsilon.height_m);
                if (age >= std::chrono::seconds(0) && age <= std::chrono::seconds(2) &&
                    (hasLlh || (std::isfinite(display->latitude) && std::isfinite(display->longitude)))) {
                    data.validity_flags |= BasicHasRawGnssPosition;
                    if (!hasLlh) {
                        epsilon.latitude_deg = display->latitude;
                        epsilon.longitude_deg = display->longitude;
                        epsilon.height_m = display->height;
                    }
                }
            }
        }
        data.latitude_deg = epsilon.latitude_deg;
        data.longitude_deg = epsilon.longitude_deg;
        data.height_m = epsilon.height_m;
        if (resolveEpsilonEcefFromLlh(epsilon))
        {
            data.validity_flags |= BasicHasEcef;
            data.ecef_x_m = epsilon.ecef_x_m;
            data.ecef_y_m = epsilon.ecef_y_m;
            data.ecef_z_m = epsilon.ecef_z_m;
        }
        data.status_bits = epsilon.system_status_bits;
        data.filter_status_bits = epsilon.filter_status_bits;
        data.update_status_bits = epsilon.update_status_bits;
        data.gnss_fix_code = static_cast<quint8>(std::clamp(epsilon.gnss_fix_code, 0, 255));
        data.validity_flags |= BasicHasGnssQuality | BasicHasNedVelocity | BasicHasImu |
                               BasicHasAttitude | BasicHasEpsilonDiagnostics;
        data.gnss_satellites = static_cast<quint16>(std::clamp(epsilon.gnss_satellites, 0, 65535));
        data.hdop = static_cast<float>(epsilon.hdop);
        data.vdop = static_cast<float>(epsilon.vdop);
        data.hacc_m = static_cast<float>(epsilon.hacc_m);
        data.vacc_m = static_cast<float>(epsilon.vacc_m);
        data.heading_valid = epsilon.heading_valid;
        data.vel_n_mps = static_cast<float>(epsilon.vel_n_mps);
        data.vel_e_mps = static_cast<float>(epsilon.vel_e_mps);
        data.vel_d_mps = static_cast<float>(epsilon.vel_d_mps);
        data.imu_acc_x_mps2 = static_cast<float>(epsilon.imu_acc_x_mps2);
        data.imu_acc_y_mps2 = static_cast<float>(epsilon.imu_acc_y_mps2);
        data.imu_acc_z_mps2 = static_cast<float>(epsilon.imu_acc_z_mps2);
        data.imu_gyr_x_radps = static_cast<float>(epsilon.imu_gyr_x_radps);
        data.imu_gyr_y_radps = static_cast<float>(epsilon.imu_gyr_y_radps);
        data.imu_gyr_z_radps = static_cast<float>(epsilon.imu_gyr_z_radps);
        data.roll_deg = static_cast<float>(epsilon.roll_deg);
        data.pitch_deg = static_cast<float>(epsilon.pitch_deg);
        data.yaw_deg = static_cast<float>(epsilon.yaw_deg);
        data.raw_frame_count = epsilon.raw_frame_count;
        data.dropped_frame_count = epsilon.dropped_frame_count;
        data.imu_packet_rate_hz = static_cast<float>(epsilon.imu_packet_rate_hz);
        data.ahrs_packet_rate_hz = static_cast<float>(epsilon.ahrs_packet_rate_hz);
        data.insgps_packet_rate_hz = static_cast<float>(epsilon.insgps_packet_rate_hz);
        data.sys_state_packet_rate_hz = static_cast<float>(epsilon.sys_state_packet_rate_hz);
        data.status_packet_rate_hz = static_cast<float>(epsilon.status_packet_rate_hz);
        data.raw_gnss_packet_rate_hz = static_cast<float>(epsilon.raw_gnss_packet_rate_hz);
        data.diff_age_s = static_cast<float>(epsilon.diff_age_s);
        data.raw_satellite_epoch_rate_hz = static_cast<float>(epsilon.raw_satellite_epoch_rate_hz);
        data.satellite_packet_rate_hz = static_cast<float>(epsilon.satellite_packet_rate_hz);
        data.geodetic_packet_rate_hz = static_cast<float>(epsilon.geodetic_packet_rate_hz);
        data.ecef_packet_rate_hz = static_cast<float>(epsilon.ecef_packet_rate_hz);
        data.euler_orien_packet_rate_hz = static_cast<float>(epsilon.euler_orien_packet_rate_hz);
        data.quat_orien_packet_rate_hz = static_cast<float>(epsilon.quat_orien_packet_rate_hz);
        if (usesFpgaRelay(device_manager_.config())) {
            if (!std::isfinite(epsilon.latitude_deg) || !std::isfinite(epsilon.longitude_deg) || !std::isfinite(epsilon.height_m))
                data.validity_flags &= ~(BasicHasPosition|BasicHasEcef);
            if (!std::isfinite(epsilon.vel_n_mps) || !std::isfinite(epsilon.vel_e_mps) || !std::isfinite(epsilon.vel_d_mps))
                data.validity_flags &= ~BasicHasNedVelocity;
        }
    }

    if (hasLidar)
    {
        data.validity_flags |= BasicHasLidar;
        data.lidar_distance_m = static_cast<float>(lidar.distance_m);
    }

    if (hasHc2a)
    {
        data.validity_flags |= BasicHasTemperature | BasicHasHumidity;
        data.temperature_c = static_cast<float>(hc2a.temperature);
        data.humidity_percent = static_cast<float>(hc2a.humidity);
    }

    if (hasPtb)
    {
        data.validity_flags |= BasicHasPressure;
        data.pressure_hpa = static_cast<float>(ptb.pressure_hpa);
    }

    session_recorder_.recordDeviceSnapshot(nowUs,
                                           epsilonStatus.last_data_time_us != 0 ? epsilonStatus.last_data_time_us : nowUs,
                                           epsilon,
                                           hasEpsilon,
                                           ptb,
                                           hasPtb,
                                           hc2a,
                                           hasHc2a,
                                           lidar,
                                           hasLidar);
    sendFrame(MsgType::TelemetryBasic, TelemetryCodec::serializeBasicTelemetry(data));
}

void SkyRuntime::queueFpgaFeatureLocked(QJsonObject feature, bool scheduleFlush)
{
    feature["stream_id"] = fpga_feature_stream_;
    feature["event_sequence"] = QString::number(++fpga_feature_sequence_);
    if (scheduleFlush && fpga_features_.size() >= 4096) fpga_features_.pop_front();
    fpga_features_.push_back(QJsonDocument(feature).toJson(QJsonDocument::Compact));
    if (!scheduleFlush) return;
    if (!fpga_feature_timer_scheduled_.exchange(true, std::memory_order_relaxed)) {
        QMetaObject::invokeMethod(this, [this] {
            std::lock_guard lock(fpga_feature_mutex_);
            if (running_ && !stopping_ && !fpga_features_.empty()) {
                if (!fpga_feature_timer_.isActive()) fpga_feature_timer_.start();
            } else {
                fpga_feature_timer_scheduled_.store(false, std::memory_order_relaxed);
            }
        }, Qt::QueuedConnection);
    }
}

void SkyRuntime::sendWaveformFeature()
{
    if (usesFpgaRelay(device_manager_.config())) {
        std::lock_guard lock(fpga_feature_mutex_);
        for (int offset = 0; offset < 2; ++offset) {
            const int channel = (next_feature_channel_ + offset) % 2;
            auto &latest = latest_fpga_features_[channel];
            if (latest.isEmpty()) continue;
            queueFpgaFeatureLocked(std::exchange(latest, QJsonObject{}));
            next_feature_channel_ = 1 - channel;
            break;
        }
        return;
    }
    const quint64 nowUs = currentTimestampUs();
    if (!connectedAndFresh(device_manager_.status(SkyDeviceId::WaveTcp), nowUs, 3'000'000ULL))
    {
        return;
    }
    const WaveformFeature feature = device_manager_.latestWaveformFeature();
    if (feature.host_time_us == 0 || feature.host_time_us == last_sent_feature_time_us_)
    {
        return;
    }
    last_sent_feature_time_us_ = feature.host_time_us;
    if (feature.quality_flags != 0 || !std::isfinite(feature.peak))
    {
        sendFrame(MsgType::WaveformFeature, TelemetryCodec::serializeWaveformFeature(feature));
        return;
    }
    peak_trend_.push_back(feature.peak);
    while (peak_trend_.size() > 256)
    {
        peak_trend_.removeFirst();
    }
    session_recorder_.recordWaveformFeature(feature);
    sendFrame(MsgType::WaveformFeature, TelemetryCodec::serializeWaveformFeature(feature));
}

void SkyRuntime::sendDownsampledWaveform()
{
    sendDownsampledWaveformFrame(true);
}

void SkyRuntime::sendDownsampledWaveformFrame(bool honorStreamingEnabled)
{
    const quint64 hostTimeUs = currentTimestampUs();
    if (!connectedAndFresh(device_manager_.status(SkyDeviceId::WaveTcp), hostTimeUs, 3'000'000ULL))
    {
        return;
    }
    const QVector<float> rawSamples = device_manager_.latestRawWaveform();
    const QVector<float> harmonicSamples = device_manager_.latestWaveform();
    if (rawSamples.isEmpty() && harmonicSamples.isEmpty())
    {
        return;
    }
    const quint64 epsilonTimeUs = device_manager_.latestEpsilon().device_timestamp_us;
    if (!harmonicSamples.isEmpty())
    {
        session_recorder_.recordWaveformSnapshot(hostTimeUs, epsilonTimeUs, rawSamples, harmonicSamples);
    }
    if (honorStreamingEnabled && !waveform_streaming_enabled_)
    {
        return;
    }
    const int ratio = std::max(1, device_manager_.config().wave_tcp.downsample_ratio);
    if (!rawSamples.isEmpty())
    {
        const DownsampledWaveform rawWaveform =
            makeDownsampledWaveform(rawSamples, hostTimeUs, epsilonTimeUs, 1, ratio);
        sendFrame(MsgType::WaveformDownsampled, TelemetryCodec::serializeDownsampledWaveform(rawWaveform));
    }
    if (!harmonicSamples.isEmpty())
    {
        const DownsampledWaveform harmonicWaveform =
            makeDownsampledWaveform(harmonicSamples, hostTimeUs, epsilonTimeUs, 4, ratio);
        sendFrame(MsgType::WaveformDownsampled, TelemetryCodec::serializeDownsampledWaveform(harmonicWaveform));
    }
}

void SkyRuntime::sendHeartbeat()
{
    QByteArray payload;
    payload.append(TelemetryCodec::serializeRatePayload(1));
    sendFrame(MsgType::Heartbeat, payload);
}

LogContext SkyRuntime::storageFailureContext(const QString& sessionId)
{
    std::lock_guard<std::mutex> lock(storage_failure_context_mutex_);
    if (storage_failure_context_.sessionId != sessionId || storage_failure_context_.correlationId.isEmpty())
        storage_failure_context_ = {QUuid::createUuid().toString(QUuid::WithoutBraces), sessionId};
    return storage_failure_context_;
}

void SkyRuntime::sendTelemetryStatus()
{
    if (usesFpgaRelay(device_manager_.config()) && session_recorder_.storageFailed() && !fpga_storage_failure_handled_) {
        const auto context = storageFailureContext(session_recorder_.sessionDirectory());
        ScopedLogContext scope(context);
        fpga_storage_failure_handled_=true;
        const bool sessionOpen = session_recorder_.isRecording() || session_recorder_.isPaused();
        session_recorder_.pause();
        publishRuntimeLog(LogLevel::Error,QStringLiteral("session.write"),QStringLiteral("fpga_recording_storage_failed"),
            sessionOpen ? QStringLiteral("FPGA 存储写入失败，会话已暂停并标记为不完整，正在停止采集。")
                        : QStringLiteral("FPGA 存储写入失败，会话已结束并标记为不完整，正在停止采集。"),
            {{QStringLiteral("error_code"),QStringLiteral("FPGA_RECORDING_STORAGE_FAILED")},{QStringLiteral("session_sink_failure"),true}});
        device_manager_.submitFpgaControl({{"op","acquisition"},{"enabled",false}},[this, context](CommandErrorCode code,QString detail,QJsonObject) {
            ScopedLogContext scope(context);
            if (code == CommandErrorCode::Ok)
                publishRuntimeLog(LogLevel::Info, QStringLiteral("device.fpga"), QStringLiteral("fpga_storage_recovery_finished"),
                    QStringLiteral("存储故障后采集已停止。"),
                    {{QStringLiteral("reason_code"), QStringLiteral("STOPPED")}, {QStringLiteral("session_sink_failure"), true}});
            else
                publishRuntimeLog(LogLevel::Error, QStringLiteral("device.fpga"), QStringLiteral("fpga_storage_recovery_finished"),
                    QStringLiteral("存储故障后停止采集失败。"),
                    {{QStringLiteral("error_code"), QStringLiteral("FPGA_STORAGE_RECOVERY_FAILED")},
                     {QStringLiteral("reason_code"), QStringLiteral("STOP_FAILED")}, {QStringLiteral("detail"), detail},
                     {QStringLiteral("session_sink_failure"), true}});
            if(code!=CommandErrorCode::Ok) {
                // No retry of an uncertain write. Closing USB cancels current work and stops host ingestion.
                device_manager_.disconnectDevice(SkyDeviceId::Fpga);
                publishRuntimeLog(LogLevel::Error,QStringLiteral("device.fpga"),QStringLiteral("fpga_storage_failure_usb_closed"),
                    QStringLiteral("采集停止未确认，USB 接收已关闭；请核对下位机物理状态。"),
                    {{QStringLiteral("error_code"),QStringLiteral("FPGA_STOP_UNCONFIRMED")},{QStringLiteral("detail"),detail}});
            }
            sendFrame(MsgType::FpgaStatus,FpgaRemote::encodeStatus(currentFpgaStatus()));
        }, context.correlationId, context.sessionId);
    }
    const TelemetryStatus status = currentStatus();
    sendFrame(MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus(status));
}

void SkyRuntime::recordNavigationStatus()
{
    const TelemetryStatus status = currentStatus();
    const qint64 nowMs = command_clock_.elapsed();
    navigation_rtcm_status_.setContext(true, true);
    navigation_rtcm_status_.receiveStatus(status, nowMs);
    Session::NavigationStatusRecord record;
    record.timestampUs = status.rtcm_report_time_us;
    record.skyReportTimeUs = status.rtcm_report_time_us;
    record.skyBootId = status.rtcm_boot_id;
    record.rtcmStreamId = status.rtcm_link_stream_id;
    record.sourceMode = QStringLiteral("sky");
    // Sky samples arrival directly, even if the Ground connection is absent.
    record.rtcm = navigation_rtcm_status_.snapshot(true, nowMs);
    const auto epsilon = device_manager_.latestEpsilon();
    const auto epsilonStatus = device_manager_.status(SkyDeviceId::Epsilon);
    record.navigationAvailable = epsilon.valid &&
        connectedAndFresh(epsilonStatus, record.timestampUs, 2'000'000ULL);
    record.positionAvailable = record.navigationAvailable && epsilon.gnss_fix_code >= 2 && epsilon.gnss_fix_code <= 9;
    record.filterStatusAvailable = record.navigationAvailable;
    record.epsilonTimeUs = record.navigationAvailable ? epsilon.device_timestamp_us : 0;
    record.gnssFixCode = epsilon.gnss_fix_code;
    record.satellites = epsilon.gnss_satellites;
    record.filterStatusBits = epsilon.filter_status_bits;
    record.updateStatusBits = epsilon.update_status_bits;
    record.horizontalAccuracyM = epsilon.hacc_m;
    record.verticalAccuracyM = epsilon.vacc_m;
    record.latitudeDeg = epsilon.latitude_deg;
    record.longitudeDeg = epsilon.longitude_deg;
    record.heightM = epsilon.height_m;
    session_recorder_.recordNavigationStatus(record);
    const QVariantMap fields = navigation_status_changes_.observe(record);
    if (!fields.isEmpty())
    {
        const bool degraded = fields.value(QStringLiteral("rtk_fix_transition")) == QStringLiteral("degraded");
        publishRuntimeLog(degraded || record.rtcm.health == RtcmHealth::Interrupted ? LogLevel::Warning : LogLevel::Info,
            QStringLiteral("navigation.corrections"), QStringLiteral("navigation_correction_status_changed"),
            QStringLiteral("导航与差分状态变化：RTCM %1，GNSS 解 %2。")
                .arg(Session::rtcmHealthCode(record.rtcm.health)).arg(record.navigationAvailable ? record.gnssFixCode : -1),
            fields);
    }
}

void SkyRuntime::sendTemperatureControllerStatus()
{
    const quint64 nowUs = currentTimestampUs();
    const auto data = temperatureSnapshot(device_manager_, nowUs);
    // The final invalid direct sample clears both endpoints even while the serial links stay open.
    if (!data.direct &&
        !connectedAndFresh(device_manager_.status(SkyDeviceId::TemperatureController), nowUs, 3'000'000ULL))
        return;
    session_recorder_.recordTemperatureControllerStatus(nowUs, data);
    sendFrame(MsgType::TemperatureControllerStatus, TelemetryCodec::serializeTemperatureControllerStatus(data));
}

void SkyRuntime::sendAi8TemperatureControllerStatus()
{
    const DeviceStatusItem status = device_manager_.status(SkyDeviceId::Ai8TemperatureController);
    const quint64 nowUs = currentTimestampUs();
    const auto& config = device_manager_.config();
    const quint64 maxAgeUs = ai8FreshnessUs(config);
    // This message also carries confirmed alarms when no PV is usable. Failed
    // polls retain their false validity flags so they can clear older metadata.
    if ((status.state != DeviceState::Connected && status.state != DeviceState::Error) ||
        status.last_data_time_us == 0 || nowUs < status.last_data_time_us ||
        nowUs - status.last_data_time_us > maxAgeUs)
    {
        return;
    }
    const Ai8TemperatureControllerProtocol::LiveData data = device_manager_.latestAi8TemperatureController();
    session_recorder_.recordAi8TemperatureControllerStatus(nowUs, data);
    sendFrame(MsgType::Ai8TemperatureControllerStatus,
              TelemetryCodec::serializeAi8TemperatureControllerStatus(data));
}

void SkyRuntime::dispatchFrame(const TelemetryFrame& frame)
{
    ++rx_total_frames_;
    last_frame_time_us_ = currentTimestampUs();
    if (frame.type == MsgType::Command)
    {
        CommandMessage command;
        if (TelemetryCodec::parseCommand(frame.payload, command))
        {
            handleCommand(command);
        }
    }
    else if (frame.type == MsgType::RtcmCorrectionData)
    {
        QByteArray data;
        RtcmFrameSequence sequence;
        CommandErrorCode ignored = CommandErrorCode::Ok;
        if (TelemetryCodec::parseRtcmCorrectionData(frame.payload, data, &sequence))
        {
            rtcm_link_tracker_.receive(sequence);
            device_manager_.receiveRtcmCorrectionData(data, &ignored);
        }
    }
}

void SkyRuntime::handleCommand(const CommandMessage& command)
{
    const quint64 streamGeneration = telemetry_stream_generation_;
    submitCommand(command, [this, streamGeneration](const SkyCommandResult& result) {
        if (streamGeneration != telemetry_stream_generation_) return;
        sendAck(result.ack);
        sendCommandResultFrames(result);
    }, QByteArrayLiteral("telemetry"));
}

void SkyRuntime::cancelClientDeviceOperation(const QByteArray& clientScope)
{
    if (maintenance_cancel_ && maintenance_client_scope_ == clientScope)
        maintenance_cancel_->store(true);
}

void SkyRuntime::submitCommand(const CommandMessage& command,
                              std::function<void(const SkyCommandResult&)> completion,
                              const QByteArray& clientScope)
{
    const quint64 commandGeneration = device_command_generation_;
    CommandMessage logContext = command;
    logContext.session_id.clear();
    if (session_recorder_.isRecording() || session_recorder_.isPaused())
        logContext.session_id = session_recorder_.sessionDirectory();
    logCommandContext(logContext, QStringLiteral("sky_command_received"), LogLevel::Info);
    const bool deviceOperation = command.command_id == CommandId::DeviceOperation ||
        command.command_id == CommandId::ConnectDevice || command.command_id == CommandId::DisconnectDevice ||
        command.command_id == CommandId::ReconnectDevice || command.command_id == CommandId::ConnectAllDevices ||
        command.command_id == CommandId::DisconnectAllDevices || command.command_id == CommandId::ReconnectAllDevices;
    if (deviceOperation)
        logCommandContext(logContext, QStringLiteral("sky_device_operation_started"), LogLevel::Info);
    auto originalCompletion = std::move(completion);
    const QPointer<SkyRuntime> self(this);
    completion = [logContext, deviceOperation, self, callback = std::move(originalCompletion)](const SkyCommandResult& original) {
        auto context = logContext;
        auto result = original;
        if (context.session_id.isEmpty() && self && context.command_id == CommandId::StartRecording &&
            result.ack.error_code == CommandErrorCode::Ok &&
            (self->session_recorder_.isRecording() || self->session_recorder_.isPaused()))
            context.session_id = self->session_recorder_.sessionDirectory();
        result.ack.correlation_id = context.correlation_id;
        result.ack.session_id = context.session_id;
        result.ack.extended_ack_context_allowed = context.extended_ack_context_requested;
        result.ack.allow_session_id_omission =
            (context.command_id == CommandId::SetSkyConfig || context.command_id == CommandId::GetSkyConfig) &&
            context.config_result_context_requested && context.config_ack_session_omission_supported;
        if (self && result.send_sky_config && context.config_result_context_requested && !context.correlation_id.isEmpty()) {
            result.sky_config_context = TelemetryCodec::serializeSkyConfigContext(
                self->skyConfigWireJson(), context.correlation_id, context.command_seq);
            result.ack.config_result_context_expected = !result.sky_config_context.isEmpty();
        }
        result.device_operation_response.correlation_id = context.correlation_id;
        result.device_operation_response.session_id = context.session_id;
        if (result.send_config_apply_result && context.command_id == CommandId::SetSkyConfig &&
            context.config_result_context_requested && !context.correlation_id.isEmpty())
            result.config_apply_result_context = TelemetryCodec::serializeSkyConfigApplyResultContext(
                result.config_apply_result, context.correlation_id, context.session_id, context.command_seq,
                context.extended_result_context_requested);
        if (context.command_id == CommandId::SetSkyConfig && context.config_result_context_requested &&
            !context.correlation_id.isEmpty())
            result.ack.config_result_context_expected = !result.config_apply_result_context.isEmpty();
        result.device_operation_response_context.clear();
        if (result.send_device_operation_response && context.command_id == CommandId::DeviceOperation &&
            context.typed_response_context_requested && !context.correlation_id.isEmpty())
            result.device_operation_response_context = TelemetryCodec::serializeDeviceOperationResponseContext(
                result.device_operation_response, context.extended_result_context_requested);
        result.ack.typed_response_context_supported = !result.device_operation_response_context.isEmpty();
        if (result.ack.typed_response_context_supported) {
            CommandAck transmittedAck;
            if (!TelemetryCodec::parseCommandAck(TelemetryCodec::serializeCommandAck(result.ack), transmittedAck) ||
                !transmittedAck.typed_response_context_supported ||
                transmittedAck.correlation_id != result.ack.correlation_id ||
                transmittedAck.session_id != result.ack.session_id)
                result.ack.typed_response_context_supported = false;
        }
        const auto level = result.ack.error_code == CommandErrorCode::Ok ? LogLevel::Info : LogLevel::Warning;
        const QVariantMap fields{{QStringLiteral("ack_error_code"), static_cast<quint32>(result.ack.error_code)}};
        logCommandContext(context, result.is_progress ? QStringLiteral("sky_command_progress")
                                                      : QStringLiteral("sky_command_completed"), level, fields);
        if (deviceOperation && !result.is_progress)
            logCommandContext(context, QStringLiteral("sky_device_operation_finished"), level, fields);
        callback(result);
    };
    if (stopping_ || commandGeneration != device_command_generation_) {
        completion(stoppedCommandResult(command));
        return;
    }
    DeviceOperationRequest safetyRequest;
    if (command.command_id == CommandId::DeviceOperation &&
        TelemetryCodec::parseDeviceOperationRequest(command.payload, safetyRequest) &&
        safetyRequest.device_id == SkyDeviceId::All &&
        (safetyRequest.operation == DeviceOperation::ListStorage || safetyRequest.operation == DeviceOperation::DeleteStorage || safetyRequest.operation == DeviceOperation::InspectStorage)) {
        const bool deleting = safetyRequest.operation == DeviceOperation::DeleteStorage;
        const auto items = QJsonDocument::fromJson(safetyRequest.payload).object();
        auto finish = [this, command, safetyRequest, deleting, completion](CommandErrorCode code, const QByteArray& payload) {
            SkyCommandResult result;
            result.ack = makeAck(command, code);
            result.send_status = deleting;
            result.send_device_operation_response = true;
            result.device_operation_response = {safetyRequest.request_id, SkyDeviceId::All, safetyRequest.operation,
                code, code == CommandErrorCode::Ok ? QString() : commandErrorCodeText(code), payload};
            completion(result);
        };
        if (storage_busy_ || (deleting && !items.value("items").isArray())) {
            finish(storage_busy_ ? CommandErrorCode::DeviceOperationBusy : CommandErrorCode::InvalidPayload, {});
            return;
        }
        storage_busy_ = true;
        storage_deleting_ = deleting;
        const auto root = QDir(recordingDirectory()).absolutePath();
        const auto session = (session_recorder_.isRecording() || session_recorder_.isPaused())
            ? QFileInfo(session_recorder_.sessionDirectory()).fileName() : QString();
        QString run;
        { std::lock_guard lock(fpga_feature_mutex_); run = calibration_run_; }
        StorageCatalog::Catalog catalog{root, {{"sessions", root}, {"calibration_evidence", QDir(root).filePath("calibration_evidence")}},
            [session, run](const QString& category, const QString& name) {
                if (category == "sessions" && name.compare(session, Qt::CaseInsensitive) == 0) return QStringLiteral("正在录制中，禁止删除");
                if (category == "calibration_evidence" && !run.isEmpty() && name.contains(run, Qt::CaseInsensitive)) return QStringLiteral("定标采集中，禁止删除");
                return QString();
            }};
        storage_pool_.start([this, catalog, deleting, inspecting = safetyRequest.operation == DeviceOperation::InspectStorage, items, finish, commandGeneration] {
            auto result = inspecting ? StorageCatalog::inspectStorageEntry(catalog, items["category"].toString(), items["name"].toString())
                : deleting ? StorageCatalog::deleteStorageEntries(catalog, items) : StorageCatalog::scanStorage(catalog);
            if (inspecting && result["viewer_safe"].toBool() && !result["is_dir"].toBool() &&
                result["category"] == "calibration_evidence") {
                const auto name = result["name"].toString();
                if (name.endsWith(".adc.dat") || name.endsWith(".waves")) {
                    result["waveform_available"] = true;
                    if (items.contains("wave_frame") || items.contains("wave_cycle"))
                        result = Session::CalibrationWaves::samplePage(result["path"].toString(),
                            items["wave_frame"].toInt(0), items["first"].toInt(0), items["component"].toString(),
                            items["wave_cycle"].toInteger(-1), items["stride"].toInt(1));
                }
            }
            auto bytes = QJsonDocument(result).toJson(QJsonDocument::Compact);
            QMetaObject::invokeMethod(this, [this, bytes, finish, commandGeneration] {
                storage_busy_ = storage_deleting_ = false;
                if (commandGeneration == device_command_generation_) finish(CommandErrorCode::Ok, bytes);
            }, Qt::QueuedConnection);
        });
        return;
    }
    QJsonObject safetyOperation;
    if (command.command_id == CommandId::DeviceOperation
        && TelemetryCodec::parseDeviceOperationRequest(command.payload, safetyRequest)
        && safetyRequest.device_id == SkyDeviceId::Fpga && safetyRequest.operation == DeviceOperation::FpgaControl
        && FpgaRemote::parseControl(safetyRequest.payload, safetyOperation)) {
        const auto op = safetyOperation.value("op").toString();
        const bool heartbeat = op == "motor_heartbeat";
        const bool stop = op == "motor" && (safetyOperation.value("action").toInt() == 2
            || (safetyOperation.value("action").toInt() == 4 && safetyOperation.value("value").toInt() == 0));
        if (heartbeat || stop) {
            // Neither safety action waits behind another operation or fills the command replay cache.
            device_manager_.submitFpgaControl(safetyOperation,
                [this, command, safetyRequest, heartbeat, completion = std::move(completion)]
                (CommandErrorCode code, QString error, QJsonObject document) {
                    SkyCommandResult result;
                    result.ack = makeAck(command, code);
                    result.send_status = !heartbeat;
                    result.send_device_operation_response = true;
                    result.device_operation_response = {safetyRequest.request_id, safetyRequest.device_id,
                        safetyRequest.operation, code, error, heartbeat ? QByteArray{} : FpgaRemote::encodeStatus(document)};
                    completion(result);
                }, logContext.correlation_id, logContext.session_id);
            return;
        }
    }
    DeviceOperationRequest fpgaIdentity;
    const bool hasFpgaIdentity=command.command_id==CommandId::DeviceOperation &&
        TelemetryCodec::parseDeviceOperationRequest(command.payload,fpgaIdentity) && fpgaIdentity.device_id==SkyDeviceId::Fpga;
    const bool temperatureCommand = (quint16(command.command_id) >= quint16(CommandId::SetTemperatureTarget) &&
        quint16(command.command_id) <= quint16(CommandId::SetTemperatureStartupDelay)) ||
        (command.command_id == CommandId::QueryDeviceStatus && !command.payload.isEmpty());
    const bool cacheable = command.command_id != CommandId::RequestStatus &&
        (command.command_id != CommandId::QueryDeviceStatus || temperatureCommand) && command.command_id != CommandId::GetSkyConfig &&
        command.command_id != CommandId::RequestOneWaveform;
    QByteArray key = clientScope + '\0' + QByteArray::number(device_command_generation_) + ':';
    if (clientScope == QByteArrayLiteral("telemetry"))
        key += QByteArray::number(telemetry_stream_generation_) + ':';
    key += QByteArray::number(command.command_seq);
    if(hasFpgaIdentity) {
        key=clientScope+'\1'+QByteArrayLiteral("fpga:")+QByteArray::number(device_command_generation_)+':';
        if(clientScope==QByteArrayLiteral("telemetry")) key+=QByteArray::number(telemetry_stream_generation_)+':';
        key+=QByteArray::number(fpgaIdentity.request_id);
        auto callback=std::move(completion);
        completion=[callback=std::move(callback),sequence=command.command_seq](const SkyCommandResult& original) {
            auto result=original;result.ack.command_seq=sequence;callback(result);
        };
    }
    const qint64 now = command_clock_.elapsed();
    for (auto it = command_results_.begin(); it != command_results_.end();)
        if (now - it.value().first >= 120000) {
            command_request_payloads_.remove(it.key());it = command_results_.erase(it);
        } else ++it;
    auto identityCommand = command;
    identityCommand.correlation_id.clear();
    identityCommand.session_id.clear();
    identityCommand.typed_response_context_requested = false;
    identityCommand.config_result_context_requested = false;
    identityCommand.config_ack_session_omission_supported = false;
    identityCommand.extended_ack_context_requested = false;
    identityCommand.extended_result_context_requested = false;
    const auto identityPayload = TelemetryCodec::serializeCommand(identityCommand);
    const auto requestPayload = hasFpgaIdentity ? command.payload : identityPayload;
    if(cacheable && command_request_payloads_.contains(key) && command_request_payloads_.value(key)!=requestPayload) {
        SkyCommandResult result;result.ack=makeAck(command,CommandErrorCode::InvalidPayload);
        result.send_device_operation_response=hasFpgaIdentity;
        result.device_operation_response={fpgaIdentity.request_id,fpgaIdentity.device_id,fpgaIdentity.operation,
            CommandErrorCode::InvalidPayload,QStringLiteral("Request ID already belongs to a different FPGA operation payload."),{}};
        completion(result);return;
    }
    const auto cached = command_results_.constFind(key);
    if (cacheable && cached != command_results_.cend()) { completion(cached.value().second); return; }
    if (cacheable && key == active_command_key_ && active_command_callbacks_.size() < 16)
    {
        auto waitingContext = logContext;
        waitingContext.payload.clear();
        active_command_log_contexts_.push_back(std::move(waitingContext));
        active_command_callbacks_.push_back(std::move(completion));
        return;
    }
    auto busy = [&]() {
        SkyCommandResult result;
        result.ack = makeAck(command, CommandErrorCode::DeviceOperationBusy);
        completion(result);
    };
    DeviceOperationRequest cancellation;
    if (command.command_id == CommandId::DeviceOperation &&
        TelemetryCodec::parseDeviceOperationRequest(command.payload, cancellation) &&
        cancellation.device_id == SkyDeviceId::Epsilon && cancellation.operation == DeviceOperation::CancelEpsilonMagneticCalibration)
    {
        CommandErrorCode error = CommandErrorCode::InvalidPayload;
        if (cancellation.payload.size() == 4)
        {
            const quint32 target = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(cancellation.payload.constData()));
            if (maintenance_cancel_ && target == maintenance_request_id_ && clientScope == maintenance_client_scope_)
            { maintenance_cancel_->store(true); error = CommandErrorCode::Ok; }
            else error = CommandErrorCode::UnknownCommand;
        }
        SkyCommandResult result;
        result.ack = makeAck(command, error);
        result.send_device_operation_response = true;
        result.device_operation_response = {cancellation.request_id, cancellation.device_id, cancellation.operation, error, {}, {}};
        completion(result);
        return;
    }
    const bool mutatesDevice = command.command_id != CommandId::RequestStatus &&
        command.command_id != CommandId::QueryDeviceStatus && command.command_id != CommandId::GetSkyConfig &&
        command.command_id != CommandId::StartRecording && command.command_id != CommandId::PauseRecording &&
        command.command_id != CommandId::StopRecording && command.command_id != CommandId::RequestOneWaveform;
    for (auto& operation : temperature_operations_) {
        if (cacheable && key == operation.key && operation.callbacks.size() < 16) {
            operation.contexts.push_back(logContext);
            operation.contexts.back().payload.clear();
            operation.callbacks.push_back(std::move(completion));
            return;
        }
    }
    const bool singleConnection = command.command_id == CommandId::ConnectDevice ||
        command.command_id == CommandId::DisconnectDevice || command.command_id == CommandId::ReconnectDevice;
    if ((!active_command_key_.isEmpty() && (mutatesDevice || temperatureCommand)) ||
        (temperatureBusy() && mutatesDevice && !temperatureCommand && !singleConnection) ||
        (cacheable && command_results_.size() + (active_command_key_.isEmpty() ? 0 : 1) >= 128))
    {
        busy();
        return;
    }
    DeviceOperationRequest request;
    QJsonObject connectionOperation;
    const auto& config = device_manager_.config();
    const bool fpgaRelay = config.sensor_transport_path == SensorTransportPath::FpgaRelay;
    const auto id = command.command_id;
    if (id == CommandId::ConnectDevice || id == CommandId::DisconnectDevice || id == CommandId::ReconnectDevice) {
        SkyDeviceId device;
        if (TelemetryCodec::parseDeviceCommand(command.payload, device) &&
            (device == SkyDeviceId::Fpga || (device == SkyDeviceId::All && fpgaRelay)))
            connectionOperation["op"] = id == CommandId::DisconnectDevice ? "disconnect" : "connect";
    } else if (fpgaRelay &&
               (id == CommandId::ConnectAllDevices || id == CommandId::ReconnectAllDevices || id == CommandId::DisconnectAllDevices)) {
        connectionOperation["op"] = id == CommandId::DisconnectAllDevices ? "disconnect" : "connect";
    }
    const bool parsedOperation = command.command_id == CommandId::DeviceOperation &&
        TelemetryCodec::parseDeviceOperationRequest(command.payload, request);
    const bool fpgaEpsilon = parsedOperation && fpgaRelay && request.device_id == SkyDeviceId::Epsilon;
    if (fpgaEpsilon && (session_recorder_.isRecording() || session_recorder_.isPaused() || serial_port_detection_in_progress_.load())) {
        busy();
        return;
    }
    const bool fpgaDeviceOperation = parsedOperation &&
        request.device_id == SkyDeviceId::Fpga && request.operation == DeviceOperation::FpgaControl;
    const bool fpgaAi8Page = parsedOperation &&
        request.device_id == SkyDeviceId::Ai8TemperatureController &&
        device_manager_.config().sensor_transport_path == SensorTransportPath::FpgaRelay &&
        (request.operation == DeviceOperation::ReadParameters || request.operation == DeviceOperation::WriteParameters ||
         request.operation == DeviceOperation::WriteAi8ParameterChanges);
    const bool fpgaOperation = fpgaDeviceOperation || fpgaAi8Page || fpgaEpsilon;
    if (fpgaOperation || !connectionOperation.isEmpty())
    {
        QJsonObject operation=connectionOperation;
        QString error;
        if (fpgaDeviceOperation && !FpgaRemote::parseControl(request.payload, operation, &error)) {
            SkyCommandResult result; result.ack=makeAck(command,CommandErrorCode::InvalidPayload);
            result.send_device_operation_response=true;
            result.device_operation_response={request.request_id,request.device_id,request.operation,CommandErrorCode::InvalidPayload,error,{}};
            completion(result); return;
        }
        const bool manualMailbox = (operation.value("op")=="epsilon_mailbox" && operation.value("kind").toInt()>=FpgaExtensions::Reboot)
            || (operation.value("op")=="uart_exchange" && operation.contains("tx_only"));
        if (manualMailbox && (session_recorder_.isRecording() || session_recorder_.isPaused() || serial_port_detection_in_progress_.load())) {
            busy();
            return;
        }
        active_command_key_=key; active_command_log_contexts_.push_back(logContext); active_command_log_contexts_.back().payload.clear();
        active_command_callbacks_.push_back(std::move(completion));
        command_request_payloads_.insert(key,requestPayload);
        const quint64 generation=device_command_generation_;
        auto finish = [this, command, request, key, generation, fpgaOperation, fpgaEpsilon](CommandErrorCode code, QString error, QByteArray payload) {
            if (generation != device_command_generation_ || active_command_key_ != key) return;
            SkyCommandResult result; result.ack = makeAck(command, code); result.send_status = true;
            if (fpgaEpsilon) epsilon_settings_operation_pending_ = false;
            result.send_device_operation_response = fpgaOperation;
            result.device_operation_response = {request.request_id, request.device_id, request.operation, code, error, payload};
            command_results_.insert(key,qMakePair(command_clock_.elapsed(),result)); active_command_key_.clear();
            active_command_log_contexts_.clear();
            const auto callbacks=std::move(active_command_callbacks_); active_command_callbacks_.clear();
            for (const auto& callback:callbacks) callback(result);
        };
        if (operation["op"]=="calibration_waves") {
            const QString run=operation["run"].toString();
            QString error;
            {
                std::lock_guard lock(fpga_feature_mutex_);
                if (!operation["enabled"].toBool()) {
                    if(run==calibration_run_){setCalibrationRun({});calibration_waves_.close(); emit device_manager_.recordingRawRequested(false);}
                } else if(storage_deleting_ && run != calibration_run_) {
                    error=QStringLiteral("正在清理存储，请稍后开始采集");
                } else if(run==calibration_run_) {
                    calibration_lease_.restart();
                } else if(!calibration_run_.isEmpty() && !calibration_lease_.hasExpired(20000)) {
                    error=QStringLiteral("已有定标波形采集");
                } else {
                    const QString base=recordingDirectory();
                    setCalibrationRun({});
                    if(calibration_waves_.open(QDir(base).filePath("calibration_evidence"),run,error)) {
                        calibration_channel_=operation["wavelength"]==816 ? 0x31 : 0x30;
                        latest_fpga_features_ = {};
                        setCalibrationRun(run);calibration_lease_.start();
                        emit device_manager_.recordingRawRequested(true);
                    }
                }
            }
            finish(error.isEmpty()?CommandErrorCode::Ok:CommandErrorCode::ConfigSaveFailed,error,FpgaRemote::encodeStatus(currentFpgaStatus()));
        } else if (fpgaEpsilon) {
            epsilon_settings_operation_pending_ = true;
            device_manager_.submitFpgaEpsilonOperation(request, finish, logContext.correlation_id, logContext.session_id);
        } else if (fpgaAi8Page) {
            Ai8TemperatureControllerProtocol::PageData page;
            if (!TelemetryCodec::parseAi8PageData(request.payload, page) ||
                (request.operation == DeviceOperation::WriteAi8ParameterChanges) != (page.writeFields != 0)) {
                finish(CommandErrorCode::InvalidPayload, QStringLiteral("Invalid AI-8 parameter page payload."), {});
                return;
            }
            device_manager_.submitFpgaAi8Page(page, request.operation != DeviceOperation::ReadParameters,
                [finish](CommandErrorCode code, QString detail, const Ai8TemperatureControllerProtocol::PageData& data) {
                    finish(code, detail, code == CommandErrorCode::Ok ? TelemetryCodec::serializeAi8PageData(data) : QByteArray{});
                });
        } else {
            device_manager_.submitFpgaControl(operation, [this, finish](CommandErrorCode code, QString error, QJsonObject document) {
                const auto& config = device_manager_.config();
                if (usesFpgaRelay(config)) session_recorder_.setFpgaConfiguration(config.fpga.configuration);
                auto status = currentFpgaStatus();
                if (document.contains("usb_discovery")) status["usb_discovery"] = document.value("usb_discovery");
                finish(code, error, FpgaRemote::encodeStatus(status));
            }, logContext.correlation_id, logContext.session_id);
        }
        return;
    }
    if (temperatureCommand)
    {
        TemperatureControllerCommand target;
        if (!TelemetryCodec::parseTemperatureControllerCommand(command.payload, target)) {
            SkyCommandResult result;
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            completion(result);
            return;
        }
        const int index = target.device_id == SkyDeviceId::Tec103Remote ? 1 : 0;
        auto& operation = temperature_operations_[index];
        if (!operation.key.isEmpty()) { busy(); return; }
        auto work = device_manager_.prepareTemperatureOperation(command);
        if (operation.worker.joinable()) operation.worker.join();
        operation.key = key;
        operation.contexts.push_back(logContext);
        operation.contexts.back().payload.clear();
        command_request_payloads_.insert(key, requestPayload);
        operation.callbacks.push_back(std::move(completion));
        const auto generation = device_command_generation_;
        const bool simulated = !work;
        auto finish = [this, command, key, generation, simulated, index](CommandErrorCode error) {
            auto& operation = temperature_operations_[index];
            if (generation != device_command_generation_ || operation.key != key) return;
            SkyCommandResult result;
            if (simulated) result = executeCommand(command);
            else {
                device_manager_.completeTemperatureOperation(command, error);
                result.ack = makeAck(command, error);
                result.send_status = true;
            }
            command_results_.insert(key, qMakePair(command_clock_.elapsed(), result));
            operation.key.clear();
            operation.contexts.clear();
            const auto callbacks = std::move(operation.callbacks);
            operation.callbacks.clear();
            for (const auto& callback : callbacks) callback(result);
        };
        if (!work) QTimer::singleShot(0, this, [finish] { finish(CommandErrorCode::Ok); });
        else {
            try {
                operation.worker = std::thread([this, work = std::move(work), finish, logContext] {
                    CommandErrorCode error = CommandErrorCode::InternalError;
                    logCommandContext(logContext, QStringLiteral("sky_device_worker_started"), LogLevel::Info);
                    try {
                        ScopedLogContext scope({logContext.correlation_id, logContext.session_id});
                        error = work();
                    } catch (...) { }
                    logCommandContext(logContext, QStringLiteral("sky_device_worker_finished"),
                                      error == CommandErrorCode::Ok ? LogLevel::Info : LogLevel::Warning,
                                      {{QStringLiteral("error_code_value"), static_cast<quint32>(error)}});
                    QMetaObject::invokeMethod(this, [finish, error] { finish(error); }, Qt::QueuedConnection);
                });
            } catch (const std::system_error&) { finish(CommandErrorCode::InternalError); }
        }
        return;
    }
    if (command.command_id != CommandId::DeviceOperation ||
        !TelemetryCodec::parseDeviceOperationRequest(command.payload, request) ||
        request.device_id != SkyDeviceId::Epsilon)
    {
        const auto result = executeCommand(command);
        if (cacheable && result.ack.error_code != CommandErrorCode::DeviceOperationBusy) {
            command_request_payloads_.insert(key,requestPayload);
            command_results_.insert(key, qMakePair(command_clock_.elapsed(), result));
        }
        completion(result);
        return;
    }
    const bool settingsOperation = request.operation == DeviceOperation::ReadEpsilonSettings ||
        request.operation == DeviceOperation::ApplyEpsilonSettings || request.operation == DeviceOperation::RestartEpsilonDevice ||
        request.operation == DeviceOperation::CalibrateEpsilonLevel || request.operation == DeviceOperation::CalibrateEpsilonAccelerometer ||
        request.operation == DeviceOperation::CalibrateEpsilonGyroscope ||
        request.operation == DeviceOperation::ReadEpsilonDgnss || request.operation == DeviceOperation::ApplyEpsilonDgnss ||
        request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D || request.operation == DeviceOperation::CalibrateEpsilonMagnetic3D;
    if (settingsOperation && (session_recorder_.isRecording() || session_recorder_.isPaused()))
    {
        busy();
        return;
    }
    if (serial_port_detection_in_progress_.load()) { busy(); return; }
    auto snapshot = std::make_shared<EpsilonSettingsSnapshot>();
    auto message = std::make_shared<QString>();
    auto maintenance = std::make_shared<EpsilonMaintenanceResult>();
    auto dgnss = std::make_shared<EpsilonDgnssSnapshot>();
    const bool magnetic = request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D || request.operation == DeviceOperation::CalibrateEpsilonMagnetic3D;
    maintenance_cancel_ = magnetic ? std::make_shared<std::atomic_bool>(false) : nullptr;
    maintenance_request_id_ = magnetic ? request.request_id : 0;
    maintenance_client_scope_ = clientScope;
    maintenance_operation_ = request.operation;
    const quint64 progressGeneration = device_command_generation_;
    EpsilonMaintenanceProgress progress = magnetic ? EpsilonMaintenanceProgress([this, request, command, progressGeneration](const EpsilonMaintenanceResult& value) {
        QMetaObject::invokeMethod(this, [this, request, command, progressGeneration, value]() {
            if (progressGeneration != device_command_generation_ || maintenance_request_id_ != request.request_id ||
                active_command_key_.isEmpty() || value.status != EpsilonMaintenanceStatus::Running) return;
            SkyCommandResult result;
            result.is_progress = true;
            result.ack = makeAck(command, CommandErrorCode::Ok);
            result.send_device_operation_response = true;
            result.device_operation_response.request_id = request.request_id;
            result.device_operation_response.device_id = request.device_id;
            result.device_operation_response.operation = request.operation;
            result.device_operation_response.payload = TelemetryCodec::serializeEpsilonMaintenanceResult(value);
            const auto callbacks = active_command_callbacks_;
            for (const auto& callback : callbacks) callback(result);
        }, Qt::QueuedConnection);
    }) : EpsilonMaintenanceProgress();
    auto work = device_manager_.prepareEpsilonOperation(request, snapshot, message, maintenance, dgnss, maintenance_cancel_, progress);
    if (magnetic && options_.simulate_data && maintenance_exchange_for_testing_) {
        EpsilonMaintenanceAction action;
        if (TelemetryCodec::parseEpsilonMaintenanceAction(request.payload, action) &&
            action == (request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D
                ? EpsilonMaintenanceAction::Magnetic2D : EpsilonMaintenanceAction::Magnetic3D)) {
            const auto exchange = maintenance_exchange_for_testing_;
            const auto cancel = maintenance_cancel_;
            work = [exchange, action, maintenance, message, cancel, progress]() {
                std::string error;
                const bool ok = runEpsilonMaintenance(action, exchange, *maintenance, error, progress,
                    [cancel] { return cancel && cancel->load(); });
                *message = QString::fromStdString(error);
                return ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
            };
        }
    }
    if (device_command_thread_.joinable()) device_command_thread_.join();
    active_command_key_ = key;
    active_command_log_contexts_.push_back(logContext);
    active_command_log_contexts_.back().payload.clear();
    command_request_payloads_.insert(key,requestPayload);
    epsilon_settings_operation_pending_ = settingsOperation;
    active_command_callbacks_.push_back(std::move(completion));
    const quint64 generation = device_command_generation_;
    try
    {
    device_command_thread_ = std::thread([this, work = std::move(work), request, command, key, generation, snapshot, message, maintenance, dgnss, logContext]() {
        CommandErrorCode error = CommandErrorCode::InternalError;
        logCommandContext(logContext, QStringLiteral("sky_device_worker_started"), LogLevel::Info);
        try {
            ScopedLogContext scope({logContext.correlation_id, logContext.session_id});
            error = work();
        } catch (...) { }
        logCommandContext(logContext, QStringLiteral("sky_device_worker_finished"),
                          error == CommandErrorCode::Ok ? LogLevel::Info : LogLevel::Warning,
                          {{QStringLiteral("error_code_value"), static_cast<quint32>(error)}});
        QMetaObject::invokeMethod(this, [this, request, command, key, generation, error, snapshot, message, maintenance, dgnss, logContext]() {
            if (generation != device_command_generation_) return;
            {
                ScopedLogContext scope({logContext.correlation_id, logContext.session_id});
                device_manager_.completeEpsilonOperation(request, error, *snapshot);
            }
            SkyCommandResult result;
            result.ack = makeAck(command, error);
            result.send_status = true;
            result.send_device_operation_response = true;
            result.device_operation_response.request_id = request.request_id;
            result.device_operation_response.device_id = request.device_id;
            result.device_operation_response.operation = request.operation;
            result.device_operation_response.error_code = error;
            if (request.operation == DeviceOperation::ReadEpsilonSettings || request.operation == DeviceOperation::ApplyEpsilonSettings)
                result.device_operation_response.payload = TelemetryCodec::serializeEpsilonSettingsSnapshot(*snapshot);
            else if (request.operation == DeviceOperation::ReadEpsilonDgnss || request.operation == DeviceOperation::ApplyEpsilonDgnss)
                result.device_operation_response.payload = TelemetryCodec::serializeEpsilonDgnssSnapshot(*dgnss);
            else if (request.operation == DeviceOperation::CalibrateEpsilonLevel || request.operation == DeviceOperation::CalibrateEpsilonAccelerometer || request.operation == DeviceOperation::CalibrateEpsilonGyroscope ||
                     request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D || request.operation == DeviceOperation::CalibrateEpsilonMagnetic3D)
                result.device_operation_response.payload = TelemetryCodec::serializeEpsilonMaintenanceResult(*maintenance);
            result.device_operation_response.error_message = *message;
            if (error != CommandErrorCode::Ok && message->isEmpty())
                result.device_operation_response.error_message = QStringLiteral("EPSILON device operation failed; verify physical state before retrying.");
            command_results_.insert(key, qMakePair(command_clock_.elapsed(), result));
            active_command_key_.clear();
            active_command_log_contexts_.clear();
            maintenance_cancel_.reset();
            maintenance_request_id_ = 0;
            epsilon_settings_operation_pending_ = false;
            const auto callbacks = std::move(active_command_callbacks_);
            active_command_callbacks_.clear();
            for (const auto& callback : callbacks) callback(result);
        }, Qt::QueuedConnection);
    });
    }
    catch (const std::system_error&)
    {
        if (maintenance_cancel_) maintenance_cancel_->store(true);
        maintenance_cancel_.reset();
        maintenance_request_id_ = 0;
        active_command_key_.clear();
        active_command_log_contexts_.clear();
        command_request_payloads_.remove(key);
        epsilon_settings_operation_pending_ = false;
        const auto callbacks = std::move(active_command_callbacks_);
        active_command_callbacks_.clear();
        SkyCommandResult result;
        result.ack = makeAck(command, CommandErrorCode::InternalError);
        for (const auto& callback : callbacks) callback(result);
    }
}

SkyCommandResult SkyRuntime::executeCommand(const CommandMessage& command)
{
    ScopedLogContext commandScope({command.correlation_id,
        session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()});
    SkyCommandResult result;
    result.ack = makeAck(command);

    if (stopping_)
        return stoppedCommandResult(command);

    auto deviceCommand = [&](auto method) {
        SkyDeviceId id = SkyDeviceId::All;
        if (!TelemetryCodec::parseDeviceCommand(command.payload, id))
        {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            return result;
        }
        CommandErrorCode error = CommandErrorCode::Ok;
        const bool ok = method(id, &error);
        result.ack = makeAck(command, ok ? CommandErrorCode::Ok : error);
        result.send_status = true;
        return result;
    };

    auto temperatureCommand = [&](auto method, bool requireChannel = true) {
        TemperatureControllerCommand request;
        if (!TelemetryCodec::parseTemperatureControllerCommand(command.payload, request) ||
            (requireChannel && (request.channel < 1 || request.channel > 2)))
        {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            return result;
        }
        if (request.device_id != SkyDeviceId::TemperatureController &&
            request.channel != (request.device_id == SkyDeviceId::Tec103Remote ? 2 : 1)) {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            return result;
        }
        if (device_manager_.status(request.device_id).state != DeviceState::Connected)
        {
            result.ack = makeAck(command, CommandErrorCode::DeviceNotConnected);
            return result;
        }
        const bool ok = method(request);
        result.ack = makeAck(command, ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed);
        result.send_status = true;
        return result;
    };

    switch (command.command_id)
    {
    case CommandId::AutoDetectSerialPorts:
        result.ack = makeAck(command,
                             startSerialPortDetection()
                                 ? CommandErrorCode::Ok
                                 : (serial_port_detection_in_progress_.load()
                                        ? CommandErrorCode::SerialPortDetectionInProgress
                                        : CommandErrorCode::InternalError));
        break;
    case CommandId::CancelSerialPortDetection:
        result.ack = makeAck(command,
                             cancelSerialPortDetection()
                                 ? CommandErrorCode::Ok
                                 : CommandErrorCode::SerialPortDetectionNotRunning);
        break;
    case CommandId::SetWaterCalibration: {
        const auto runtime = QJsonDocument::fromJson(command.payload).object();
        if (!Session::validateRuntimeCalibration(runtime, true).isEmpty()) {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            break;
        }
        std::lock_guard lock(fpga_feature_mutex_);
        if (session_recorder_.recordingState() && runtime != preview_calibration_) {
            result.ack = makeAck(command, CommandErrorCode::DeviceOperationBusy);
            break;
        }
        preview_calibration_ = runtime;
        result.ack = makeAck(command, CommandErrorCode::Ok);
        break;
    }
    case CommandId::StartRecording: {
        if (epsilon_settings_operation_pending_)
        {
            result.ack = makeAck(command, CommandErrorCode::DeviceOperationBusy);
            break;
        }
        if (session_recorder_.isRecording())
        {
            result.ack = makeAck(command, CommandErrorCode::RecordingAlreadyStarted);
            break;
        }
        QString error;
        Session::RecordingSelection selection;
        QJsonObject snapshot;
        if (!command.payload.isEmpty()) {
            snapshot = QJsonDocument::fromJson(command.payload).object();
            if (snapshot.contains("recording_selection")) {
                const auto options = snapshot.value("recording_selection").toObject();
                selection = Session::RecordingSelection::fromJson(options);
                if (!selection.any() || options != selection.toJson()) {
                    result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
                    break;
                }
                snapshot = snapshot.value("calibration").toObject();
            }
            if (!session_recorder_.setCalibrationSnapshot(snapshot, &error)) {
                publishRuntimeLog(LogLevel::Warning,QStringLiteral("session.recording"),QStringLiteral("calibration_snapshot_rejected"),error);
                result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
                break;
            }
        }
        if (!startRecording(&error, selection))
        {
            if (!snapshot.isEmpty()) session_recorder_.discardPendingCalibration();
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("session.recording"),
                              QStringLiteral("sky_recording_start_failed"),
                              QStringLiteral("无法启动天空端会话记录。"),
                              {{QStringLiteral("error_code"), QStringLiteral("SKY_RECORDING_START_FAILED")},
                               {QStringLiteral("system_error"), error}});
            result.ack = makeAck(command, CommandErrorCode::InternalError);
            break;
        }
        if (!snapshot.isEmpty()) {
            std::lock_guard lock(fpga_feature_mutex_);
            preview_calibration_ = snapshot.value("runtime").toObject();
        }
        result.send_status = true;
        break;
    }
    case CommandId::PauseRecording:
        if (!session_recorder_.isRecording() && !session_recorder_.isPaused())
        {
            result.ack = makeAck(command, CommandErrorCode::RecordingNotStarted);
            break;
        }
        pauseRecording();
        result.send_status = true;
        break;
    case CommandId::StopRecording:
    {
        if (!session_recorder_.isRecording() && !session_recorder_.isPaused())
        {
            result.ack = makeAck(command, CommandErrorCode::RecordingNotStarted);
            break;
        }
        QString stopError;
        if (!stopRecording(&stopError))
        {
            publishRuntimeLog(LogLevel::Error,
                              QStringLiteral("session.recording"),
                              QStringLiteral("sky_recording_stop_failed"),
                              QStringLiteral("无法停止天空端会话记录。"),
                              {{QStringLiteral("error_code"), QStringLiteral("SKY_RECORDING_STOP_FAILED")},
                               {QStringLiteral("system_error"), stopError}});
            result.ack = makeAck(command, CommandErrorCode::InternalError);
            result.send_status = true;
            break;
        }
        result.send_status = true;
        break;
    }
    case CommandId::SetTelemetryRate:
    case CommandId::SetWaveformRate:
    case CommandId::SetFeatureRate:
    {
        quint16 hz = 0;
        if (!TelemetryCodec::parseRatePayload(command.payload, hz) || hz == 0)
        {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            break;
        }
        SkyConfig config = device_manager_.config();
        if (command.command_id == CommandId::SetTelemetryRate) config.telemetry.basic_rate_hz = hz;
        if (command.command_id == CommandId::SetWaveformRate) config.telemetry.waveform_rate_hz = hz;
        if (command.command_id == CommandId::SetFeatureRate) config.telemetry.feature_rate_hz = hz;
        device_manager_.applyConfig(config);
        updateTimerIntervals();
        break;
    }
    case CommandId::SetPeakSearchRange:
    {
        PeakSearchRange range;
        if (!TelemetryCodec::parsePeakSearchRange(command.payload, range))
        {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            break;
        }
        CommandErrorCode error = CommandErrorCode::Ok;
        if (!device_manager_.setPeakSearchRange(range.start_index, range.end_index, &error))
        {
            result.ack = makeAck(command, error);
            break;
        }
        last_sent_feature_time_us_ = 0;
        peak_trend_.clear();
        result.send_status = true;
        break;
    }
    case CommandId::DeviceOperation:
    {
        ScopedLogContext scope({command.correlation_id,
            session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()});
        DeviceOperationRequest request;
        DeviceOperationResponse response;
        if (!TelemetryCodec::parseDeviceOperationRequest(command.payload, request))
        {
            result.ack = makeAck(command, CommandErrorCode::InvalidPayload);
            break;
        }
        response.request_id = request.request_id;
        response.device_id = request.device_id;
        response.operation = request.operation;
        result.send_device_operation_response = true;
        if (request.device_id == SkyDeviceId::Epsilon &&
            (request.operation == DeviceOperation::ReadEpsilonSettings || request.operation == DeviceOperation::ApplyEpsilonSettings ||
             request.operation == DeviceOperation::RestartEpsilonDevice || request.operation == DeviceOperation::CalibrateEpsilonLevel ||
             request.operation == DeviceOperation::CalibrateEpsilonAccelerometer || request.operation == DeviceOperation::CalibrateEpsilonGyroscope ||
             request.operation == DeviceOperation::ReadEpsilonDgnss || request.operation == DeviceOperation::ApplyEpsilonDgnss ||
             request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D || request.operation == DeviceOperation::CalibrateEpsilonMagnetic3D) &&
            (session_recorder_.isRecording() || session_recorder_.isPaused()))
        {
            response.error_code = CommandErrorCode::DeviceOperationBusy;
            response.error_message = QStringLiteral("Stop the open recording session before changing EPSILON settings.");
            result.ack = makeAck(command, response.error_code);
            result.device_operation_response = response;
            break;
        }
        if (request.device_id == SkyDeviceId::Epsilon)
        {
            CommandErrorCode error = CommandErrorCode::Ok;
            QString errorMessage;
            bool ok = false;
            switch (request.operation)
            {
            case DeviceOperation::ConfigureEpsilonPacketRates:
            {
                EpsilonPacketRatesOperation operation;
                if (!TelemetryCodec::parseEpsilonPacketRatesOperation(request.payload, operation))
                {
                    error = CommandErrorCode::InvalidPayload;
                    errorMessage = QStringLiteral("EPSILON packet-rate payload is invalid.");
                    break;
                }
                ok = device_manager_.configureEpsilonPacketRates(
                    operation, &error, &errorMessage);
                break;
            }
            case DeviceOperation::ConfigureEpsilonMainAntennaLeverArm:
            {
                EpsilonMainAntennaLeverArmOperation operation;
                if (!TelemetryCodec::parseEpsilonMainAntennaLeverArmOperation(request.payload, operation))
                {
                    error = CommandErrorCode::InvalidPayload;
                    errorMessage = QStringLiteral("EPSILON lever-arm payload is invalid.");
                    break;
                }
                ok = device_manager_.configureEpsilonMainAntennaLeverArm(
                    operation, &error, &errorMessage);
                break;
            }
            case DeviceOperation::ConfigureEpsilonRtcmInput:
            {
                EpsilonRtcmInputOperation operation;
                if (!TelemetryCodec::parseEpsilonRtcmInputOperation(request.payload, operation))
                {
                    error = CommandErrorCode::InvalidPayload;
                    errorMessage = QStringLiteral("EPSILON RTCM payload is invalid.");
                    break;
                }
                ok = device_manager_.configureEpsilonRtcmInput(
                    operation, &error, &errorMessage);
                break;
            }
            case DeviceOperation::ReadEpsilonSettings:
            case DeviceOperation::ApplyEpsilonSettings:
            case DeviceOperation::RestartEpsilonDevice:
            case DeviceOperation::ReadEpsilonDgnss:
            case DeviceOperation::ApplyEpsilonDgnss:
            {
                auto snapshot = std::make_shared<EpsilonSettingsSnapshot>();
                auto message = std::make_shared<QString>();
                auto maintenance = std::make_shared<EpsilonMaintenanceResult>();
                auto dgnss = std::make_shared<EpsilonDgnssSnapshot>();
                error = device_manager_.prepareEpsilonOperation(request, snapshot, message, maintenance, dgnss)();
                device_manager_.completeEpsilonOperation(request, error, *snapshot);
                ok = error == CommandErrorCode::Ok;
                errorMessage = *message;
                if (request.operation == DeviceOperation::ReadEpsilonDgnss || request.operation == DeviceOperation::ApplyEpsilonDgnss)
                    response.payload = TelemetryCodec::serializeEpsilonDgnssSnapshot(*dgnss);
                else if (request.operation != DeviceOperation::RestartEpsilonDevice)
                    response.payload = TelemetryCodec::serializeEpsilonSettingsSnapshot(*snapshot);
                break;
            }
            case DeviceOperation::CalibrateEpsilonLevel:
            case DeviceOperation::CalibrateEpsilonAccelerometer:
            case DeviceOperation::CalibrateEpsilonGyroscope:
            {
                auto snapshot = std::make_shared<EpsilonSettingsSnapshot>();
                auto message = std::make_shared<QString>();
                auto maintenance = std::make_shared<EpsilonMaintenanceResult>();
                error = device_manager_.prepareEpsilonOperation(request, snapshot, message, maintenance)();
                ok = error == CommandErrorCode::Ok;
                errorMessage = *message;
                response.payload = TelemetryCodec::serializeEpsilonMaintenanceResult(*maintenance);
                break;
            }
            case DeviceOperation::CalibrateEpsilonMagnetic2D:
            case DeviceOperation::CalibrateEpsilonMagnetic3D:
            {
                EpsilonMaintenanceResult maintenance;
                maintenance.action = request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D ? EpsilonMaintenanceAction::Magnetic2D : EpsilonMaintenanceAction::Magnetic3D;
                EpsilonMaintenanceAction action;
                error = !TelemetryCodec::parseEpsilonMaintenanceAction(request.payload, action) || action != maintenance.action
                    ? CommandErrorCode::InvalidPayload : options_.simulate_data ? CommandErrorCode::UnknownCommand : CommandErrorCode::DeviceOperationBusy;
                response.payload = TelemetryCodec::serializeEpsilonMaintenanceResult(maintenance);
                errorMessage = QStringLiteral("Magnetic calibration requires asynchronous submitCommand and physical device support.");
                break;
            }
            case DeviceOperation::ReadParameters:
            case DeviceOperation::CancelEpsilonMagneticCalibration:
            case DeviceOperation::WriteParameters:
            case DeviceOperation::FactoryReset:
                error = CommandErrorCode::InvalidPayload;
                errorMessage = QStringLiteral("EPSILON does not support this DeviceOperation.");
                break;
            }
            response.error_code = ok ? CommandErrorCode::Ok : error;
            response.error_message = errorMessage;
            result.ack = makeAck(command, response.error_code);
            result.device_operation_response = response;
            break;
        }
        if (request.device_id != SkyDeviceId::Ai8TemperatureController)
        {
            response.error_code = CommandErrorCode::InvalidDeviceId;
            response.error_message = QStringLiteral("DeviceOperation only supports AI-8 and EPSILON.");
            result.ack = makeAck(command, response.error_code);
            result.device_operation_response = response;
            break;
        }
        Ai8TemperatureControllerProtocol::PageData requestData;
        if (!TelemetryCodec::parseAi8PageData(request.payload, requestData) ||
            (request.operation == DeviceOperation::WriteAi8ParameterChanges) != (requestData.writeFields != 0))
        {
            response.error_code = CommandErrorCode::InvalidPayload;
            response.error_message = QStringLiteral("AI-8 page payload is invalid.");
            result.ack = makeAck(command, response.error_code);
            result.device_operation_response = response;
            break;
        }
        CommandErrorCode error = CommandErrorCode::Ok;
        QString errorMessage;
        Ai8TemperatureControllerProtocol::PageData responseData;
        bool ok = false;
        switch (request.operation)
        {
        case DeviceOperation::ReadParameters:
            ok = device_manager_.readAi8Page(requestData.page,
                                              requestData.selection,
                                              responseData,
                                              &error,
                                              &errorMessage);
            break;
        case DeviceOperation::WriteParameters:
        case DeviceOperation::WriteAi8ParameterChanges:
            ok = device_manager_.writeAi8Page(requestData,
                                               responseData,
                                               &error,
                                               &errorMessage);
            break;
        case DeviceOperation::FactoryReset:
            ok = device_manager_.restoreAi8FactoryDefaults(requestData.page,
                                                            requestData.selection,
                                                            responseData,
                                                            &error,
                                                            &errorMessage);
            break;
        case DeviceOperation::ReadEpsilonSettings:
        case DeviceOperation::ApplyEpsilonSettings:
        case DeviceOperation::RestartEpsilonDevice:
        case DeviceOperation::CalibrateEpsilonLevel:
        case DeviceOperation::CalibrateEpsilonAccelerometer:
        case DeviceOperation::CalibrateEpsilonGyroscope:
        case DeviceOperation::ReadEpsilonDgnss:
        case DeviceOperation::ApplyEpsilonDgnss:
        case DeviceOperation::CalibrateEpsilonMagnetic2D:
        case DeviceOperation::CalibrateEpsilonMagnetic3D:
        case DeviceOperation::CancelEpsilonMagneticCalibration:
        case DeviceOperation::ConfigureEpsilonPacketRates:
        case DeviceOperation::ConfigureEpsilonMainAntennaLeverArm:
        case DeviceOperation::ConfigureEpsilonRtcmInput:
            error = CommandErrorCode::InvalidPayload;
            errorMessage = QStringLiteral("AI-8 does not support EPSILON DeviceOperation values.");
            break;
        }
        response.error_code = ok ? CommandErrorCode::Ok : error;
        response.error_message = errorMessage;
        if (ok)
        {
            response.payload = TelemetryCodec::serializeAi8PageData(responseData);
        }
        result.ack = makeAck(command, response.error_code);
        result.device_operation_response = response;
        break;
    }
    case CommandId::SetTemperatureTarget:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureTarget(request.channel, request.target_temperature_c, &error);
        });
    case CommandId::SetTemperatureOutputEnabled:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureOutputEnabled(request.channel, request.output_enabled, &error);
        });
    case CommandId::SetTemperatureOutputMode:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureOutputMode(request.channel, request.output_mode, &error);
        });
    case CommandId::SetTemperatureMaxOutputPercent:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureMaxOutputPercent(request.channel, request.max_output_percent, &error);
        });
    case CommandId::SetTemperaturePid:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperaturePid(request.channel, request.kp, request.ki, request.kd, &error);
        });
    case CommandId::SetTemperatureAutoPid:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureAutoPid(request.channel, request.auto_pid_mode, &error);
        });
    case CommandId::SetTemperatureOvertempUpper:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureOvertempUpper(request.channel, request.overtemp_upper_c, &error);
        });
    case CommandId::SetTemperatureOvertempLower:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureOvertempLower(request.channel, request.overtemp_lower_c, &error);
        });
    case CommandId::SetTemperatureSlope:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureSlope(request.channel, request.temperature_slope_c_per_s, &error);
        });
    case CommandId::SetTemperatureStartupDelay:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureStartupDelay(request.channel, request.startup_delay_s, &error);
        });
    case CommandId::SetTemperatureControllerMode:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureControllerMode(request.controller_mode, &error, request.channel);
        }, false);
    case CommandId::SetTemperatureDeviceAddress:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureDeviceAddress(request.device_address, &error, request.channel);
        }, false);
    case CommandId::SetTemperatureRs485Baud:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureRs485Baud(request.rs485_baud_index, &error, request.channel);
        }, false);
    case CommandId::SetTemperatureOvertempOutputMode:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureOvertempOutputMode(request.overtemp_output_mode, &error, request.channel);
        }, false);
    case CommandId::SetTemperatureSensorConfig:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.setTemperatureSensorConfig(request, &error);
        });
    case CommandId::RestoreTemperatureFactoryDefaults:
        return temperatureCommand([this](const TemperatureControllerCommand& request) {
            CommandErrorCode error = CommandErrorCode::Ok;
            return device_manager_.restoreTemperatureFactoryDefaults(&error, request.channel);
        }, false);
    case CommandId::EnableWaveformStreaming:
        setWaveformStreamingEnabled(true);
        break;
    case CommandId::DisableWaveformStreaming:
        setWaveformStreamingEnabled(false);
        break;
    case CommandId::RequestOneWaveform:
        if (!connectedAndFresh(device_manager_.status(SkyDeviceId::WaveTcp), currentTimestampUs(), 3'000'000ULL))
        {
            result.ack = makeAck(command, CommandErrorCode::DeviceNotConnected);
            break;
        }
        result.send_one_waveform = true;
        break;
    case CommandId::RequestStatus:
    case CommandId::QueryDeviceStatus:
        result.send_status = true;
        break;
    case CommandId::ConnectDevice:
        return deviceCommand([this, &command](SkyDeviceId id, CommandErrorCode *error) {
            return connectDevice(id, error, command.correlation_id,
                session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()); });
    case CommandId::DisconnectDevice:
    {
        ScopedLogContext scope({command.correlation_id,
            session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()});
        return deviceCommand([this](SkyDeviceId id, CommandErrorCode *error) { return disconnectDevice(id, error); });
    }
    case CommandId::ReconnectDevice:
        return deviceCommand([this, &command](SkyDeviceId id, CommandErrorCode *error) {
            return reconnectDevice(id, error, command.correlation_id,
                session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()); });
    case CommandId::ConnectAllDevices:
        connectAllDevices(command.correlation_id,
            session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString());
        result.send_status = true;
        break;
    case CommandId::DisconnectAllDevices:
    {
        ScopedLogContext scope({command.correlation_id,
            session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString()});
        disconnectAllDevices();
        result.send_status = true;
        break;
    }
    case CommandId::ReconnectAllDevices:
        reconnectAllDevices(command.correlation_id,
            session_recorder_.isRecording() || session_recorder_.isPaused() ? session_recorder_.sessionDirectory() : QString());
        result.send_status = true;
        break;
    case CommandId::GetSkyConfig:
        result.send_sky_config = true;
        break;
    case CommandId::SetSkyConfig:
    {
        const QString sessionId = session_recorder_.isRecording() || session_recorder_.isPaused()
            ? session_recorder_.sessionDirectory() : QString();
        ScopedLogContext scope({command.correlation_id, sessionId});
        const QJsonDocument document = QJsonDocument::fromJson(command.payload);
        SkyConfig config;
        QString error;
        if (!document.isObject() || !SkyConfig::fromJson(document.object(), config, &error))
        {
            publishRuntimeLog(LogLevel::Warning,
                              QStringLiteral("config.apply"),
                              QStringLiteral("sky_config_apply_rejected"),
                              QStringLiteral("天空端配置无效，未应用。"),
                              {{QStringLiteral("reason_code"), QStringLiteral("SKY_CONFIG_INVALID")},
                               {QStringLiteral("system_error"), error}});
            result.ack = makeAck(command, CommandErrorCode::ConfigInvalid);
            break;
        }
        const ApplyConfigResult applyResult = device_manager_.applyConfig(config, command.correlation_id, sessionId);
        fpga_relay_active_ = usesFpgaRelay(device_manager_.config());
        if (applyResult.success) saveSkyConfig();
        updateTimerIntervals();
        const CommandErrorCode errorCode = applyResult.error_code == CommandErrorCode::Ok
            ? CommandErrorCode::ConfigApplyFailed
            : applyResult.error_code;
        result.ack = makeAck(command, applyResult.success ? CommandErrorCode::Ok : errorCode);
        result.send_config_apply_result = true;
        result.config_apply_result = applyResult.json;
        break;
    }
    case CommandId::SaveSkyConfig:
    {
        if (!saveSkyConfig()) result.ack = makeAck(command, CommandErrorCode::ConfigSaveFailed);
        break;
    }
    case CommandId::RebootDevice:
        QTimer::singleShot(200, this, []() {
            const QString program = QCoreApplication::applicationFilePath();
            QStringList args = QCoreApplication::arguments();
            if (!args.isEmpty()) args.removeFirst();
            QProcess::startDetached(program, args);
            QCoreApplication::quit();
        });
        break;
    case CommandId::ReloadSkyConfig:
    default:
        result.ack = makeAck(command, CommandErrorCode::UnknownCommand);
        break;
    }
    return result;
}

bool SkyRuntime::startSerialPortDetection()
{
    if (!running_ || stopping_)
    {
        return false;
    }

    bool expected = false;
    if (!serial_port_detection_in_progress_.compare_exchange_strong(expected, true))
    {
        return false;
    }
    if (serial_port_detection_thread_.joinable())
    {
        serial_port_detection_thread_.join();
    }

    VaporView::Ground::Devices::SerialPortDetectionRequest request;
    const SkyConfig config = device_manager_.config();
    request.epsilon = {config.epsilon.port, QString::number(config.epsilon.baud_rate)};
    request.ptb = {config.ptb.port, QString::number(config.ptb.baud_rate)};
    request.hc2a = {config.hc2a.port, QString::number(config.hc2a.baud_rate)};
    request.lidar = {config.lidar.port, QString::number(config.lidar.baud_rate)};
    request.temperatureController = {
        config.temperature_controller.port, QString::number(config.temperature_controller.baud_rate)};
    request.ai8TemperatureController = {
        config.ai8_temperature_controller.port, QString::number(config.ai8_temperature_controller.baud_rate)};
    request.pressureProtocol = config.ptb.source.trimmed() == QStringLiteral("bmp390")
        ? VaporView::PressureSensorProtocol::Bmp390Serial
        : VaporView::PressureSensorProtocol::Ptb210;
    request.humidityProtocol = config.hc2a.source.trimmed() == QStringLiteral("sht45")
        ? VaporView::HumiditySensorProtocol::Sht45Serial
        : VaporView::HumiditySensorProtocol::Hc2aRoAscii;
    request.temperatureSlaveAddress = config.temperature_controller.slave_address;
    request.tecRemote = {config.tec103_remote.port, QString::number(config.tec103_remote.baud_rate)};
    request.tecRemoteSlaveAddress = config.tec103_remote.slave_address;
    request.ai8SlaveAddress = config.ai8_temperature_controller.slave_address;
    serial_port_detection_cancel_requested_.store(false);
    const LogContext operationContext = currentLogContext() ? *currentLogContext() : LogContext{};
    serial_port_detection_context_ = operationContext;
    const quint64 detectionGeneration = ++serial_port_detection_generation_;
    const auto portsForTesting = serial_port_detection_ports_for_testing_;

    serial_port_detection_thread_ = std::thread([this, request = std::move(request), operationContext, detectionGeneration, portsForTesting]() mutable {
        request.availablePorts =
            portsForTesting ? portsForTesting() : VaporView::Ground::Devices::SerialPortDetectionService::availablePorts();
        const auto outcome =
            VaporView::Ground::Devices::SerialPortDetectionService::detect(
                request,
                [this]() { return serial_port_detection_cancel_requested_.load(); },
                [this, operationContext, detectionGeneration](const VaporView::Ground::Devices::SerialPortDetectionService::LogEntry& entry) {
                    QMetaObject::invokeMethod(this, [this, entry, operationContext, detectionGeneration]() {
                        if (detectionGeneration != serial_port_detection_generation_) return;
                        ScopedLogContext scope(operationContext);
                        publishRuntimeLog(entry.level,
                                          QStringLiteral("device.connection"),
                                          entry.event,
                                          entry.message,
                                          entry.fields);
                    }, Qt::QueuedConnection);
                });

        QMetaObject::invokeMethod(this, [this, outcome, operationContext, detectionGeneration]() {
            if (detectionGeneration != serial_port_detection_generation_) return;
            ScopedLogContext scope(operationContext);
            QJsonObject result;
            result.insert(QStringLiteral("success"), !outcome.canceled);
            result.insert(QStringLiteral("canceled"), outcome.canceled);
            QJsonArray detections;
            for (const auto& detection : outcome.detections)
            {
                detections.append(QJsonObject{
                    {QStringLiteral("device_key"), detection.deviceKey},
                    {QStringLiteral("port"), detection.port},
                    {QStringLiteral("baud"), detection.baud}});
            }
            result.insert(QStringLiteral("detections"), detections);
            serial_port_detection_in_progress_.store(false);
            serial_port_detection_cancel_requested_.store(false);
            serial_port_detection_context_ = {};
            sendSerialPortDetectionResult(result);
            publishRuntimeLog(LogLevel::Info,
                              QStringLiteral("device.connection"),
                              QStringLiteral("serial_port_detection_completed"),
                              outcome.canceled ? QStringLiteral("天空端串口自动识别已取消。")
                                               : QStringLiteral("天空端串口自动识别已完成。"),
                              {{QStringLiteral("detected_devices"), outcome.detections.size()},
                               {QStringLiteral("canceled"), outcome.canceled},
                               {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        }, Qt::QueuedConnection);
    });
    publishRuntimeLog(LogLevel::Info,
                      QStringLiteral("device.connection"),
                      QStringLiteral("serial_port_detection_started"),
                      QStringLiteral("已开始天空端串口自动识别。"),
                      {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    return true;
}

bool SkyRuntime::cancelSerialPortDetection()
{
    if (!serial_port_detection_in_progress_.load())
    {
        return false;
    }
    serial_port_detection_cancel_requested_.store(true);
    return true;
}

void SkyRuntime::sendSerialPortDetectionResult(const QJsonObject& result)
{
    sendFrame(MsgType::SerialPortDetectionResult,
              QJsonDocument(result).toJson(QJsonDocument::Compact));
}

void SkyRuntime::sendCommandResultFrames(const SkyCommandResult& result)
{
    if (result.send_status)
    {
        sendTelemetryStatus();
    }
    if (result.send_sky_config)
    {
        if (result.sky_config_context.isEmpty()) sendSkyConfig();
        else sendFrame(MsgType::SkyConfigContext, result.sky_config_context);
    }
    if (result.send_config_apply_result)
    {
        sendSkyConfigApplyResult(result.config_apply_result);
        if (!result.config_apply_result_context.isEmpty())
            sendFrame(MsgType::SkyConfigApplyResultContext, result.config_apply_result_context);
    }
    if (result.send_one_waveform)
    {
        sendOneWaveformNow();
    }
    if (result.send_device_operation_response)
    {
        const bool contextual = result.ack.typed_response_context_supported;
        sendFrame(contextual ? MsgType::DeviceOperationResponseContext : MsgType::DeviceOperationResponse,
                  contextual ? result.device_operation_response_context
                             : TelemetryCodec::serializeDeviceOperationResponse(result.device_operation_response));
    }
}

void SkyRuntime::sendFrame(MsgType type, const QByteArray& payload, const FpgaSensor::Reading* sensor)
{
    emit telemetryFrameReady(type, payload);
    sendLinkFrame(type,payload,sensor);
}

void SkyRuntime::resetLinkThrottleState()
{
    tcp_sensor_states_.clear();
    tcp_preview_congested_ms_.clear();
    tcp_backpressure_log_ms_ = -5000;
    tcp_backpressure_dropped_frames_ = 0;
    tcp_backpressure_dropped_bytes_ = 0;
    observation_preview_ms_.clear();
    fpga_link_status_timer_.stop();
    fpga_link_status_pending_.clear();
    fpga_link_status_sent_ms_ = -3000;
    fpga_link_control_state_ = {};
}

void SkyRuntime::sendLinkFrame(MsgType type, const QByteArray& payload, const FpgaSensor::Reading* sensor)
{
    if (!link_ || !link_->isOpen())
    {
        return;
    }
    QByteArray physicalPayload=payload;
    auto* serial = qobject_cast<SerialTelemetryLink*>(link_.get());
    const qint64 now = command_clock_.elapsed();
    auto* tcp = qobject_cast<TcpTelemetryLink*>(link_.get());
    quint16 congestedPreviewSource = 0;
    int sensorKey = -1;
    if (tcp) {
        if (type == MsgType::FpgaSensor && sensor) {
            const auto source = sensor->source;
            const int interval = source == 0x42 ? 200 : (source == 0x45 || source == 0x40) ? 100 : 0;
            if (interval) {
                const auto& v = sensor->validity;
                sensorKey = int(v.structure) | (v.crc << 1) | (v.deviceOnline << 2)
                          | (v.measurement << 3) | (v.continuityLoss << 4);
                const auto last = tcp_sensor_states_.constFind(source);
                if (last != tcp_sensor_states_.cend() && last->validity == sensorKey &&
                    now >= last->sentMs && now - last->sentMs < interval)
                    return;
            }
        }
        const qint64 pending = tcp->pendingBytes();
        const qint64 projected = pending + payload.size() + 21;
        qint64 limit = 0;
        switch (type) {
        case MsgType::FpgaWaveformPreview:
        case MsgType::WaveformDownsampled:
        case MsgType::EpsilonObservationEpoch:
            limit = 256 * 1024;
            break;
        case MsgType::FpgaSensor:
        case MsgType::InternalEnvironment:
        case MsgType::WaveformFeature:
            limit = 512 * 1024;
            break;
        case MsgType::LogEvent:
            limit = 1024 * 1024;
            break;
        case MsgType::FpgaCycleFeature:
            limit = calibration_active_.load() ? 2 * 1024 * 1024 : 1024 * 1024;
            break;
        default:
            break;
        }
        if (type == MsgType::FpgaWaveformPreview && projected > limit && pending < 512 * 1024) {
            quint16 source = 0;
            const auto thinned = FpgaRemote::thinWaveformPreviewPayload(payload, 256, 1000, &source);
            const auto last = tcp_preview_congested_ms_.constFind(source);
            if (!thinned.isEmpty() && pending + thinned.size() + 21 <= 512 * 1024 &&
                (last == tcp_preview_congested_ms_.cend() || now < *last || now - *last >= 1000)) {
                physicalPayload = thinned;
                congestedPreviewSource = source;
            }
        }
        if (limit && projected > limit && !congestedPreviewSource) {
            ++tcp_backpressure_dropped_frames_;
            tcp_backpressure_dropped_bytes_ += payload.size() + 21;
            if (now - tcp_backpressure_log_ms_ >= 5000) {
                tcp_backpressure_log_ms_ = now;
                const QVariantMap fields{{"dropped_frames", tcp_backpressure_dropped_frames_},
                                         {"dropped_bytes", tcp_backpressure_dropped_bytes_},
                                         {"pending_bytes", pending}, {"last_msg_type", int(type)}};
                tcp_backpressure_dropped_frames_ = 0;
                tcp_backpressure_dropped_bytes_ = 0;
                publishRuntimeLog(LogLevel::Warning, QStringLiteral("telemetry.link"),
                                  QStringLiteral("telemetry_tcp_backpressure_dropped"),
                                  QStringLiteral("为限制待发送数据量，已丢弃部分 TCP 遥测。"), fields);
            }
            return;
        }
    }
    if (type == MsgType::FpgaStatus && (serial || tcp)) {
        QJsonObject control;
        bool priority = false;
        if (!serial) {
            const auto status = QJsonDocument::fromJson(payload).object();
            for (const auto key : {"connected", "ready", "busy", "recording_state", "storage_failed",
                                   "tec103_connected", "tec103_identifying", "tec103_ports"}) {
                const auto value = status.value(key);
                control.insert(key, value);
                if (value != fpga_link_control_state_.value(key)) priority = true;
            }
            const auto result = status.value("operation_result");
            control.insert("operation_result", result);
            if (!result.toObject().isEmpty() && result != fpga_link_control_state_.value("operation_result"))
                priority = true;
        }
        const qint64 statusInterval = tcp && tcp->pendingBytes() > 512 * 1024 ? 3000 : 1000;
        const qint64 remaining = statusInterval - (now - fpga_link_status_sent_ms_);
        if (!priority && remaining > 0) {
            fpga_link_status_pending_ = payload;
            const int scheduled = fpga_link_status_timer_.remainingTime();
            if (!fpga_link_status_timer_.isActive() || (scheduled >= 0 && scheduled > remaining))
                fpga_link_status_timer_.start(int(remaining));
            return;
        }
        fpga_link_status_timer_.stop();
        fpga_link_status_pending_.clear();
        fpga_link_status_sent_ms_ = now;
        fpga_link_control_state_ = control;
    }
    if (serial)
    {
        if (type==MsgType::FpgaSensor || type==MsgType::FpgaWaveformPreview || type==MsgType::FpgaCycleFeature
            || type==MsgType::EpsilonObservationEpoch)
        {
            // Never add diagnostic backlog ahead of control results. USB capture
            // and the full-size IPC payload were already handled independently.
            if (serial->pendingBytes()>serial->baudRate()/50) return; // 200 ms of 8N1 payload.
            int source=-1;
            if (type==MsgType::FpgaWaveformPreview) {
                physicalPayload=fpga_serial_budget_.previewPayload(payload);
                if (physicalPayload.isEmpty()) return;
            } else if(type==MsgType::FpgaSensor) {
                if (sensor) {
                    source = sensor->source;
                } else {
                    const auto value = QJsonDocument::fromJson(payload).object().value("source");
                    if (!value.isDouble()) return;
                    source = value.toInt();
                }
            }
            if (!fpga_serial_budget_.accept(physicalPayload.size()+21,now,source)) return;
        }
    }
    const auto written = link_->writeBytes(codec_.encodeFrame(type, physicalPayload, next_frame_seq_++, currentTimestampUs()));
    if (written > 0 && congestedPreviewSource)
        tcp_preview_congested_ms_.insert(congestedPreviewSource, now);
    if (written > 0 && sensorKey >= 0)
        tcp_sensor_states_.insert(sensor->source, {now, sensorKey});
}

void SkyRuntime::sendAck(const CommandAck& ack)
{
    sendFrame(MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
}

QJsonObject SkyRuntime::skyConfigWireJson() const
{
    auto object = currentConfig().toJson();
    QStringList ports;
    if (!options_.simulate_data && !options_.simulate_fpga) {
#ifdef Q_OS_WIN
        const auto usbPorts = presentUsbPortNames();
#endif
        for (const auto& info : QSerialPortInfo::availablePorts()) {
#ifdef Q_OS_WIN
            const auto name = info.portName().toUpper();
            if (usbPorts.contains(name)) ports.append(name);
#else
            static const QRegularExpression managementPort(QStringLiteral("AMT|SOL|PCI|virtual"),
                                                           QRegularExpression::CaseInsensitiveOption);
            if (info.hasVendorIdentifier() && info.hasProductIdentifier() &&
                !info.description().contains(managementPort))
                ports.append(info.systemLocation().isEmpty() ? info.portName() : info.systemLocation());
#endif
        }
        ports = SkySerialPorts::sortedUnique(std::move(ports));
    }
    object.insert(QStringLiteral("available_serial_ports"), QJsonArray::fromStringList(ports));
    return object;
}

void SkyRuntime::sendSkyConfig()
{
    sendFrame(MsgType::SkyConfig, QJsonDocument(skyConfigWireJson()).toJson(QJsonDocument::Compact));
}

void SkyRuntime::sendSkyConfigApplyResult(const QJsonObject& result)
{
    sendFrame(MsgType::SkyConfigApplyResult, QJsonDocument(result).toJson(QJsonDocument::Compact));
}

bool SkyRuntime::saveSkyConfig()
{
    QString error;
    const QString configPath = options_.config_path.isEmpty() ? defaultConfigPath() : options_.config_path;
    if (!device_manager_.config().saveToFile(configPath, &error))
    {
        publishRuntimeLog(LogLevel::Error,
                          QStringLiteral("config.save"),
                          QStringLiteral("sky_config_save_failed"),
                          QStringLiteral("无法保存天空端配置。"),
                          {{QStringLiteral("error_code"), QStringLiteral("SKY_CONFIG_SAVE_FAILED")},
                           {QStringLiteral("config_path"), configPath},
                           {QStringLiteral("system_error"), error}});
        return false;
    }
    return true;
}

void SkyRuntime::updateTimerIntervals()
{
    const TelemetryRateConfig rates = device_manager_.config().telemetry;
    const auto setTelemetryInterval = [](QTimer& timer, double rate) {
        const int interval = intervalMs(rate);
        const auto type = interval < 20 ? Qt::PreciseTimer : Qt::CoarseTimer;
        const int timerInterval = type == Qt::CoarseTimer ? coarseTimerInterval(interval) : interval;
        if (timer.timerType() != type && timer.isActive()) {
            timer.stop();
            timer.setTimerType(type);
            timer.start(timerInterval);
        } else {
            timer.setTimerType(type);
            timer.setInterval(timerInterval);
        }
    };
    setTelemetryInterval(basic_timer_, rates.basic_rate_hz);
    setTelemetryInterval(feature_timer_, rates.feature_rate_hz);
    setTelemetryInterval(waveform_timer_, rates.waveform_rate_hz);
    heartbeat_timer_.setInterval(coarseTimerInterval(intervalMs(rates.heartbeat_rate_hz)));
    status_timer_.setInterval(coarseTimerInterval(intervalMs(rates.status_rate_hz)));
}

quint64 SkyRuntime::currentTimestampUs() const
{
    return static_cast<quint64>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000ULL;
}

QVector<float> SkyRuntime::waveformPreview(const QVector<float>& samples, int maxPoints) const
{
    QVector<float> preview;
    if (samples.isEmpty() || maxPoints <= 0)
    {
        return preview;
    }
    if (samples.size() <= maxPoints)
    {
        return samples;
    }
    preview.reserve(maxPoints);
    const double step = static_cast<double>(samples.size()) / static_cast<double>(maxPoints);
    for (int i = 0; i < maxPoints; ++i)
    {
        const int sampleCount = static_cast<int>(samples.size());
        const int begin = std::clamp(static_cast<int>(i * step), 0, sampleCount - 1);
        const int end = std::clamp(static_cast<int>((i + 1) * step), begin + 1, sampleCount);
        float minValue = std::numeric_limits<float>::infinity();
        float maxValue = -std::numeric_limits<float>::infinity();
        for (int j = begin; j < end; ++j)
        {
            const float value = samples.at(j);
            if (!std::isfinite(value))
            {
                continue;
            }
            minValue = std::min(minValue, value);
            maxValue = std::max(maxValue, value);
        }
        if (std::isfinite(minValue) && std::isfinite(maxValue))
        {
            preview.push_back(std::abs(maxValue) >= std::abs(minValue) ? maxValue : minValue);
        }
        else
        {
            preview.push_back(0.0f);
        }
    }
    return preview;
}

bool SkyRuntime::deviceStale(SkyDeviceId id, quint64 nowUs, quint64 timeoutUs) const
{
    const DeviceStatusItem status = device_manager_.status(id);
    return status.last_data_time_us == 0 || nowUs < status.last_data_time_us || nowUs - status.last_data_time_us > timeoutUs;
}

}  // namespace VaporView
