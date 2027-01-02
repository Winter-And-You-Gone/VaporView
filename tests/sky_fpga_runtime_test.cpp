#include "SkyRuntime.h"
#include <QtEndian>
#include "TcpTelemetryLink.h"
#include "LogService.h"
#include "FpgaTelemetry.h"
#include "FpgaUsbSimulator.h"
#include "FpgaExtensions.h"
#include "sky_fpga_test_transport.h"
#include "FailingRecordingStorage.h"
#include "ppk/ObservationStore.h"
#include "shared/session/CalibrationRuntime.h"
#include "shared/session/RecordingSelection.h"
#include "shared/session/UnifiedRawDat.h"
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QDateTime>
#include <QMutex>
#include <QMutexLocker>
#include <QUuid>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

namespace VaporView {
class SkyRuntimeEpsilonContextTestAccess {
public:
    static void connectStatusLink(SkyRuntime& runtime, quint16 port) {
        auto link = std::make_unique<TcpTelemetryLink>();
        require(link->connectToHost("127.0.0.1", port), "connect TCP status link");
        runtime.link_ = std::move(link);
    }
    static void deliverSensor(SkyRuntime& runtime, const FpgaSensor::Reading& reading) {
        emit runtime.device_manager_.fpgaSensorUpdated(reading);
    }
    static void checkSensorBoundary(SkyRuntime& runtime, const FpgaSensor::Reading& reading,
                                    int ageMs, bool shouldSend, QList<QByteArray>& expected) {
        const auto payload = FpgaRemote::encodeSensor(reading, runtime.currentTimestampUs());
        require(runtime.tcp_sensor_states_.contains(reading.source), "sensor has a previous send");
        // Retry only if the millisecond tick changed during the probe.
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto seq = runtime.next_frame_seq_;
            const auto now = runtime.command_clock_.elapsed();
            runtime.tcp_sensor_states_[reading.source].sentMs = now - ageMs;
            runtime.sendLinkFrame(MsgType::FpgaSensor, payload, &reading);
            const bool exact = runtime.command_clock_.elapsed() == now;
            const bool sent = runtime.next_frame_seq_ != seq;
            if (sent) expected.append(payload);
            if (!exact) continue;
            require(sent == shouldSend, "TCP sensor respects the exact interval boundary");
            return;
        }
        require(false, "sample TCP sensor boundary within a single clock tick");
    }
    static void send(SkyRuntime& runtime, MsgType type, const QByteArray& payload) {
        runtime.sendLinkFrame(type, payload);
    }
    static void agePreview(SkyRuntime& runtime, quint16 source) {
        runtime.tcp_preview_congested_ms_[source] = runtime.command_clock_.elapsed() - 1000;
    }
    static void stopPeriodicTimers(SkyRuntime& runtime) {
        runtime.basic_timer_.stop();
        runtime.feature_timer_.stop();
        runtime.waveform_timer_.stop();
        runtime.heartbeat_timer_.stop();
        runtime.status_timer_.stop();
        runtime.navigation_status_timer_.stop();
    }
    static void ageStatus(SkyRuntime& runtime, int ms) {
        runtime.fpga_link_status_sent_ms_ = runtime.command_clock_.elapsed() - ms;
    }
    static int statusDelay(SkyRuntime& runtime) {
        return runtime.fpga_link_status_timer_.remainingTime();
    }
    static TcpTelemetryLink& tcp(SkyRuntime& runtime) {
        return *static_cast<TcpTelemetryLink*>(runtime.link_.get());
    }
    static void beginCalibration(SkyRuntime& runtime) {
        std::lock_guard lock(runtime.fpga_feature_mutex_);
        runtime.setCalibrationRun(QStringLiteral("test"));
        runtime.calibration_lease_.start();
    }
    static bool calibrationCleared(SkyRuntime& runtime) {
        std::lock_guard lock(runtime.fpga_feature_mutex_);
        return runtime.calibration_run_.isEmpty() && !runtime.calibration_active_.load();
    }
    static void sendStatus(SkyRuntime& runtime, const QJsonObject& status) {
        runtime.sendLinkFrame(MsgType::FpgaStatus, FpgaRemote::encodeStatus(status));
    }
    static void rawGnssFallback(SkyRuntime& runtime) {
        auto& manager = runtime.device_manager_;
        FpgaSensor::FpgaSensorAdapter adapter;
        FpgaSensor::Reading reading;
        reading.kind = FpgaSensor::SensorKind::Epsilon;
        reading.source = 0x42;
        reading.validity.structure = reading.validity.crc = true;
        reading.validity.deviceOnline = reading.validity.measurement = true;
        auto deliver = [&](quint8 id, const QByteArray& payload) {
            reading.epsilonMessageId = id;
            reading.epsilonData = payload;
            ++reading.timestamp;
            manager.acceptFpgaMeasurement(adapter.accept(reading));
        };
        QByteArray fix(74, 0);
        qToLittleEndian<double>(0.5, fix.data() + 8);
        qToLittleEndian<double>(1.0, fix.data() + 16);
        qToLittleEndian<double>(42.5, fix.data() + 24);
        fix[72] = 3;
        deliver(0x59, fix);
        QByteArray system(102, 0);
        system[2] = 0x39; // 3D fix, navigation not initialized
        deliver(0x50, system);
        TelemetryBasic basic;
        const auto watch = QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady,
            [&](MsgType type, const QByteArray& bytes) {
                if (type == MsgType::TelemetryBasic)
                    require(TelemetryCodec::parseBasicTelemetry(bytes, basic), "decode relay basic telemetry");
            });
        runtime.sendBasicTelemetry();
        constexpr auto positionFlags = BasicHasRawGnssPosition | BasicHasPosition | BasicHasEcef;
        require((basic.validity_flags & positionFlags) == positionFlags &&
                std::abs(basic.latitude_deg - 28.64788975654) < 1e-8 &&
                std::abs(basic.longitude_deg - 57.29577951308) < 1e-8 && basic.height_m == 42.5 &&
                manager.latestEpsilon().latitude_deg == basic.latitude_deg, "raw GNSS survives invalid INS locally and on the wire");
        manager.fpga_position_time_us_ -= 3000000;
        manager.fpga_display_position_->received -= std::chrono::seconds(3);
        runtime.sendBasicTelemetry();
        QObject::disconnect(watch);
        require(!(basic.validity_flags & (BasicHasRawGnssPosition | BasicHasPosition | BasicHasEcef)) &&
                std::isnan(basic.latitude_deg) && std::isnan(basic.longitude_deg) && std::isnan(basic.height_m),
                "expired raw GNSS clears LLH despite fresh EPSILON packets");
    }
    static void setFpgaTimeout(SkyDeviceManager& manager, int timeoutMs) {
        manager.ensureFpgaBackend();
        manager.fpga_backend_->setOperationTimeoutForTesting(timeoutMs);
    }
    static void deliverFpgaObservation(SkyRuntime& runtime, const Ppk::RawSatelliteEpoch& epoch) {
        emit runtime.device_manager_.fpga_backend_->observationEpochReceived(Ppk::encodeEpoch(epoch));
    }
    static void deliverAi8(SkyRuntime& runtime, const Ai8TemperatureControllerProtocol::LiveData& data,
                           DeviceState state) {
        runtime.device_manager_.setState(SkyDeviceId::Ai8TemperatureController, state);
        runtime.device_manager_.handleAi8TemperatureControllerData(data);
    }
    static void resendRelayAi8(SkyRuntime& runtime, quint64 ageUs, quint32 pollMs = 3000, quint32 timeoutMs = 200) {
        auto& manager = runtime.device_manager_;
        manager.config_.sensor_transport_path = SensorTransportPath::FpgaRelay;
        manager.config_.fpga.enabled = true;
        auto& ai8 = manager.config_.fpga.configuration.ai8;
        ai8.pollIntervalMs = pollMs;
        ai8.timeoutMs = timeoutMs;
        ai8.retryLimit = 1;
        manager.ai8_temperature_controller_status_.last_data_time_us = runtime.currentTimestampUs() - ageUs;
        runtime.sendAi8TemperatureControllerStatus();
    }
    static void resendStaleAi8(SkyRuntime& runtime) {
        runtime.device_manager_.setState(SkyDeviceId::Ai8TemperatureController, DeviceState::Error);
        runtime.device_manager_.ai8_temperature_controller_status_.last_data_time_us = 1;
        runtime.sendAi8TemperatureControllerStatus();
    }
    static bool featureBatchActive(const SkyRuntime& runtime) {
        return runtime.fpga_feature_timer_.isActive();
    }
    static bool telemetryTimerTypes(const SkyRuntime& runtime) {
#ifdef Q_OS_WIN
        constexpr int coarseInterval = 21;
#else
        constexpr int coarseInterval = 20;
#endif
        return runtime.basic_timer_.timerType() == Qt::CoarseTimer
            && runtime.basic_timer_.interval() == coarseInterval
            && runtime.waveform_timer_.timerType() == Qt::PreciseTimer
            && runtime.waveform_timer_.interval() == 10
            && runtime.heartbeat_timer_.timerType() == Qt::CoarseTimer
            && runtime.status_timer_.timerType() == Qt::CoarseTimer
            && runtime.fpga_feature_timer_.interval() == coarseInterval;
    }
    static bool rawDecodePending(const SkyDeviceManager& manager) {
        return manager.latest_raw_waveform_dirty_;
    }
};
class SkyRuntimeStorageFailureTestAccess {
public:
    static void storage(SkyRuntime& runtime, const std::shared_ptr<RecordingStorage>& value) {
        runtime.session_recorder_.storage_ = value;
    }
    static SkySessionRecorder& recorder(SkyRuntime& runtime) { return runtime.session_recorder_; }
    static QString waveformFileName(SkyRuntime& runtime) {
        auto& recorder = runtime.session_recorder_;
        std::lock_guard<std::recursive_mutex> recordingLock(recorder.recording_mutex_);
        std::lock_guard<std::mutex> filesLock(recorder.files_mutex_);
        return recorder.waveform_raw_file_.fileName();
    }
    static void closeLog(SkyRuntime& runtime, bool event) {
        auto& recorder = runtime.session_recorder_;
        std::lock_guard<std::recursive_mutex> recordingLock(recorder.recording_mutex_);
        std::lock_guard<std::mutex> filesLock(recorder.files_mutex_);
        (event ? recorder.event_log_file_ : recorder.error_log_file_).close();
    }
    static bool reopenLog(SkyRuntime& runtime, bool event) {
        auto& recorder = runtime.session_recorder_;
        std::lock_guard<std::recursive_mutex> recordingLock(recorder.recording_mutex_);
        std::lock_guard<std::mutex> filesLock(recorder.files_mutex_);
        return (event ? recorder.event_log_file_ : recorder.error_log_file_).open(QIODevice::WriteOnly | QIODevice::Append);
    }
};
}

static void tcpSensorThrottleTest()
{
    using Access = SkyRuntimeEpsilonContextTestAccess;
    QTemporaryDir directory;
    require(directory.isValid(), "isolated TCP test directory");
    SkyRuntimeOptions options;
    options.recording_directory = directory.filePath("sessions");
    options.config_path = directory.filePath("sky_config.json");
    SkyRuntime runtime(options);
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "listen for TCP sensors");
    Access::connectStatusLink(runtime, server.serverPort());
    waitUntil([&] { return server.hasPendingConnections(); }, "accept TCP sensor peer");
    auto* peer = server.nextPendingConnection();
    QList<QByteArray> local, expected, received;
    QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady, peer, [&](MsgType type, const QByteArray& payload) {
        if (type == MsgType::FpgaSensor) local.append(payload);
    });
    FpgaSensor::Reading r;
    r.validity.structure = r.validity.measurement = true;
    auto deliver = [&](int source, bool pass) {
        r.source = source;
        ++r.timestamp;
        Access::deliverSensor(runtime, r);
        require(local.size() == r.timestamp, "IPC receives every reading");
        if (pass) expected.append(local.last());
    };
    for (int source : {0x42, 0x45, 0x40}) {
        deliver(source, true);
        deliver(source, false);
        r.validity.deviceOnline = false;
        deliver(source, true);
        deliver(source, false);
        r.validity.deviceOnline = true;
        deliver(source, true);
        r.validity.measurement = false;
        deliver(source, true);
        r.validity.measurement = true;
        deliver(source, true);
        r.validity.continuityLoss = true;
        deliver(source, true);
        deliver(source, false);
        r.validity.continuityLoss = false;
        deliver(source, true);
    }
    for (int channel : {1, 2, 3}) {
        r.ai8Channel = channel;
        deliver(0x46, true);
    }
    r.ai8Channel.reset();
    deliver(0x41, true);
    deliver(0x41, true);
    for (int source : {0x45, 0x40, 0x42}) {
        r.source = source;
        const int interval = source == 0x42 ? 200 : 100;
        ++r.timestamp;
        Access::checkSensorBoundary(runtime, r, interval - 1, false, expected);
        ++r.timestamp;
        Access::checkSensorBoundary(runtime, r, interval, true, expected);
    }
    TelemetryCodec codec;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(peer->readAll())) received.append(frame.payload);
        return !received.empty() && received.last() == expected.last();
    }, "receive final EPSILON sample");
    require(received == expected, "TCP limits repeated states per source and preserves transitions and AI-8/HC2A");
}

static void tcpBackpressureTest()
{
    using Access = SkyRuntimeEpsilonContextTestAccess;
    QTemporaryDir directory;
    require(directory.isValid(), "isolated TCP test directory");
    SkyRuntimeOptions options;
    options.recording_directory = directory.filePath("sessions");
    options.config_path = directory.filePath("sky_config.json");
    options.telemetry_host = "127.0.0.1";
    options.telemetry_tcp_port = 0;
    SkyRuntime runtime(options);
    require(runtime.start(), "start TCP backpressure runtime");
    Access::stopPeriodicTimers(runtime);
    auto connectPeer = [&](QTcpSocket& peer) {
        auto& link = Access::tcp(runtime);
        peer.connectToHost(QHostAddress::LocalHost, link.localPort());
        waitUntil([&] { return peer.state() == QAbstractSocket::ConnectedState && link.findChild<QTcpSocket*>(); },
                  "accept paused TCP peer");
    };
    QTcpSocket peer;
    connectPeer(peer);
    TelemetryCodec codec;
    // Use complete frames and no event pumping so pending output is exact on fast loopback links.
    auto fillTo = [&](qint64 target) {
        auto& link = Access::tcp(runtime);
        auto* socket = link.findChild<QTcpSocket*>();
        for (int attempt = 0; attempt < 8 && link.pendingBytes() < target; ++attempt) {
            const auto before = link.pendingBytes();
            const auto remaining = target - before;
            const auto size = remaining > 1024 * 1024 ? 512 * 1024 : remaining;
            require(size >= 21, "room for TCP filler header");
            const auto block = codec.encodeFrame(MsgType::RtcmCorrectionData, QByteArray(size - 21, 'x'), 1, 1);
            require(socket->write(block) == size, "queue TCP filler");
            require(link.pendingBytes() > before, "each filler write increases pending TCP bytes");
        }
        require(link.pendingBytes() == target, "TCP queue reaches exact target");
    };
    auto boundary = [&](MsgType type, qint64 limit, const QByteArray& payload) {
        fillTo(limit - 21 - payload.size());
        Access::send(runtime, type, payload + '!'); // One byte beyond the projected limit.
        Access::send(runtime, type, payload);
    };
    boundary(MsgType::FpgaWaveformPreview, 256 * 1024, "preview");
    FpgaWave::CompletedStream wave;
    wave.preview = wave.complete = true;
    wave.source = 0x30; wave.message = 0x1001; wave.schema = 2; wave.format = 0;
    wave.rate = 1997395; wave.totalPoints = 4096; wave.previewStride = 1; wave.bytesPerPoint = 8;
    wave.pointBytes = QByteArray(4096 * 8, 0);
    const auto first = FpgaRemote::encodeWaveformPreview(wave);
    wave.source = 0x31;
    const auto second = FpgaRemote::encodeWaveformPreview(wave);
    const auto preview = MsgType::FpgaWaveformPreview;
    // Each accepted write calls flush(), so restore congestion before the next probe.
    fillTo(300 * 1024);
    Access::send(runtime, preview, first);
    fillTo(320 * 1024);
    Access::send(runtime, preview, first);
    Access::send(runtime, preview, second);
    fillTo(340 * 1024);
    Access::agePreview(runtime, 0x30);
    Access::send(runtime, preview, first);
    const auto temp = MsgType::TemperatureControllerStatus;
    const auto ai8 = MsgType::Ai8TemperatureControllerStatus;
    TemperatureControllerData disconnected;
    disconnected.direct = true;
    const auto invalidation = TelemetryCodec::serializeTemperatureControllerStatus(disconnected);
    Ai8TemperatureControllerProtocol::LiveData alarm;
    alarm.valid = alarm.alarmStatusValid = true;
    alarm.alarmStatusRegisters[0] = 1;
    const auto confirmedAlarm = TelemetryCodec::serializeAi8TemperatureControllerStatus(alarm);
    require(!invalidation.isEmpty() && !confirmedAlarm.isEmpty(), "serialized temperature status frames");
    boundary(MsgType::FpgaSensor, 512 * 1024, "allowed");
    fillTo(512 * 1024 + 64);
    Access::agePreview(runtime, 0x30);
    Access::send(runtime, preview, first);
    const auto status = MsgType::FpgaStatus;
    const QByteArray ready = R"({"ready":true})";
    const QByteArray result = R"({"ready":true,"operation_result":{"ok":true}})";
    Access::send(runtime, status, "{}"); // First routine status must bypass the initial delay.
    fillTo(516 * 1024);
    Access::send(runtime, status, ready);
    fillTo(520 * 1024);
    Access::ageStatus(runtime, 1500);
    Access::send(runtime, status, ready);
    Access::ageStatus(runtime, 3000);
    Access::send(runtime, status, ready);
    fillTo(530 * 1024);
    Access::send(runtime, status, result);
    fillTo(540 * 1024);
    Access::send(runtime, temp, invalidation);
    fillTo(550 * 1024);
    Access::send(runtime, ai8, confirmedAlarm);
    boundary(MsgType::LogEvent, 1024 * 1024, "log");
    fillTo(1024 * 1024 + 64);
    Access::send(runtime, MsgType::LogEvent, "congested");
    Access::send(runtime, MsgType::FpgaCycleFeature, "idle");
    Access::beginCalibration(runtime);
    boundary(MsgType::FpgaCycleFeature, 2 * 1024 * 1024, "active");
    fillTo(2 * 1024 * 1024 + 64);
    Access::send(runtime, MsgType::FpgaCycleFeature, "over limit");
    const auto ack = TelemetryCodec::serializeCommandAck(CommandAck{});
    const auto basic = TelemetryCodec::serializeBasicTelemetry(TelemetryBasic{});
    Access::send(runtime, MsgType::CommandAck, ack);
    Access::send(runtime, MsgType::TelemetryBasic, basic);
    Access::send(runtime, MsgType::Heartbeat, "alive");
    QList<MsgType> types;
    QList<QByteArray> payloads;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(peer.readAll())) {
            if (frame.type == MsgType::RtcmCorrectionData) continue;
            types.append(frame.type);
            payloads.append(frame.payload);
            if (frame.type == MsgType::Heartbeat && frame.payload == "alive") break;
        }
        return payloads.contains("alive");
    }, "TCP drains after peer resumes reading");
    waitUntil([&] { return Access::tcp(runtime).pendingBytes() == 0; }, "TCP output drains");
    const auto thin0 = FpgaRemote::thinWaveformPreviewPayload(first, 256, 1000);
    const auto thin1 = FpgaRemote::thinWaveformPreviewPayload(second, 256, 1000);
    require(Access::tcp(runtime).isOpen() && types == QList<MsgType>{preview, preview, preview, preview,
            MsgType::FpgaSensor, status, status, status, status, temp, ai8, MsgType::LogEvent, MsgType::FpgaCycleFeature,
            MsgType::CommandAck, MsgType::TelemetryBasic, MsgType::Heartbeat} &&
            payloads == QList<QByteArray>{"preview", thin0, thin1, thin0, "allowed", "{}", ready, ready,
                                          result, invalidation, confirmedAlarm, "log", "active", ack, basic, "alive"},
            "TCP preserves temperature invalidation, alarms, calibration, control and basic telemetry");
    for (int i = 1; i <= 3; ++i)
        require(FpgaRemote::parseWaveformPreview(payloads[i], wave) && wave.dliaPoints.size() == 256 &&
                wave.previewIntervalMs == 1000 && wave.source == (i == 2 ? 0x31 : 0x30),
                "TCP delivers one reduced preview per source per second");

    // Keep the three-second timer independent of the large calibration queue drain.
    constexpr qint64 recoveryBytes = 520 * 1024;
    fillTo(recoveryBytes);
    Access::ageStatus(runtime, 0);
    Access::send(runtime, status, result);
    require(Access::statusDelay(runtime) > 2000, "congested routine status arms a three-second timer");
    waitUntil([&] { return Access::tcp(runtime).pendingBytes() == 0 && peer.bytesAvailable() >= recoveryBytes; },
              "recovery probe drains to the peer");
    peer.read(recoveryBytes);
    const int beforeShorten = Access::statusDelay(runtime);
    require(beforeShorten > 1000, "congested status timer remains outstanding after drain");
    Access::ageStatus(runtime, 500);
    Access::send(runtime, status, result);
    const int recoveredDelay = Access::statusDelay(runtime);
    require(recoveredDelay >= 0 && recoveredDelay <= 550 && recoveredDelay < beforeShorten,
            "drain shortens the outstanding status timer");
    Access::ageStatus(runtime, 1000);
    Access::send(runtime, status, result);
    require(Access::statusDelay(runtime) == -1, "recovered link sends immediately at one second");
    bool recovered = false;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(peer.readAll()))
            if (frame.type == status && frame.payload == result) recovered = true;
        return recovered;
    }, "recovered status reaches the peer", 500);
    runtime.stop();
    require(Access::calibrationCleared(runtime), "stop clears calibration after draining the tail");
    Access::beginCalibration(runtime); // Simulate stale state created while stopped.
    require(runtime.start() && Access::calibrationCleared(runtime), "restart clears stale calibration");
    Access::stopPeriodicTimers(runtime);
    QTcpSocket restarted;
    connectPeer(restarted);
    boundary(MsgType::FpgaCycleFeature, 1024 * 1024, "normal");
    Access::send(runtime, MsgType::Heartbeat, "done");
    QList<QByteArray> cycles;
    bool done = false;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(restarted.readAll())) {
            if (frame.type == MsgType::FpgaCycleFeature) cycles.append(frame.payload);
            if (frame.type == MsgType::Heartbeat && frame.payload == "done") done = true;
        }
        return done;
    }, "receive restart probe");
    require(cycles == QList<QByteArray>{"normal"}, "restart restores the 1 MiB cycle feature limit");
    runtime.stop();
}

static void tcpStatusThrottleTest()
{
    QTemporaryDir directory;
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky_config.json");
    options.recording_directory = directory.path();
    SkyRuntime runtime(options);
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "listen for TCP status test");
    SkyRuntimeEpsilonContextTestAccess::connectStatusLink(runtime, server.serverPort());
    waitUntil([&] { return server.hasPendingConnections(); }, "accept TCP status peer");
    auto* radio = server.nextPendingConnection();
    TelemetryCodec codec;
    QList<QJsonObject> statusFrames;
    QObject::connect(radio, &QTcpSocket::readyRead, [&] {
        for (const auto& frame : codec.feedBytes(radio->readAll()))
            if (frame.type == MsgType::FpgaStatus) statusFrames.append(QJsonDocument::fromJson(frame.payload).object());
    });
    QJsonObject status{{"version", 1}, {"ready", true}, {"busy", false}, {"recording_state", "idle"}};
    const auto sendStatus = [&] { SkyRuntimeEpsilonContextTestAccess::sendStatus(runtime, status); };
    sendStatus();
    waitUntil([&] { return statusFrames.contains(status); }, "first TCP status arrives immediately", 500);
    statusFrames.clear();
    QElapsedTimer spacing;
    spacing.start();
    for (int i = 1; i <= 20; ++i) {
        status["registers"] = QJsonObject{{"1", i}};
        sendStatus();
    }
    waitUntil([&] { return !statusFrames.isEmpty(); }, "routine TCP status has a trailing delivery", 2000);
    require(statusFrames.size() == 1 && statusFrames.first() == status && spacing.elapsed() >= 980,
            "TCP coalesces routine updates for one second and delivers the latest registers");
    for (const auto key : {"ready", "busy", "recording_state"}) {
        if (QString::fromLatin1(key) == "recording_state") status[key] = "recording";
        else status[key] = !status.value(key).toBool();
        sendStatus();
        waitUntil([&] { return statusFrames.last() == status; }, "TCP control changes bypass the timer", 500);
    }
}

static void bunchedWaveformPreviewsTest()
{
    QTemporaryDir directory;
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky_config.json");
    SkyRuntime runtime(options);
    auto* manager = runtime.findChild<SkyDeviceManager*>();
    require(manager, "find runtime FPGA preview producer");
    QList<QByteArray> forwarded;
    QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady, [&](MsgType type, const QByteArray& payload) {
        if (type == MsgType::FpgaWaveformPreview) forwarded.append(payload);
    });

    // Admitted previews can arrive together when the runtime event loop resumes.
    FpgaWave::CompletedStream preview;
    preview.source = 0x20;
    preview.preview = true;
    preview.complete = true;
    preview.totalPoints = 1;
    preview.unsigned32Samples = {42};
    QList<QByteArray> expected;
    for (quint32 cycle : {1u, 2u}) {
        preview.cycleId = cycle;
        expected.append(FpgaRemote::encodeWaveformPreview(preview));
        QMetaObject::invokeMethod(manager, [manager, preview] {
            emit manager->fpgaWaveformUpdated(preview);
        }, Qt::QueuedConnection);
    }
    QCoreApplication::sendPostedEvents(manager, QEvent::MetaCall);
    require(forwarded == expected, "forward both admitted same-source waveform previews in order");
}

static void applyStandbyConfig(SkyRuntime& runtime, const SkyConfig& config)
{
    CommandMessage command;
    command.command_id = CommandId::SetSkyConfig;
    command.correlation_id = QStringLiteral("standby-config");
    command.payload = QJsonDocument(config.toJson()).toJson(QJsonDocument::Compact);
    const auto result = runtime.executeCommand(command);
    require(result.ack.error_code == CommandErrorCode::Ok && result.config_apply_result.value("success").toBool(),
            "Sky accepts and saves the requested configuration");
}

static DeviceStatusItem reportedDevice(const SkyRuntime& runtime, SkyDeviceId id)
{
    for (const auto& device : runtime.currentStatus().devices) {
        if (device.device_id == id) return device;
    }
    require(false, "selected topology lists the expected device");
    return {};
}

static void firstStartFpgaTest()
{
    QTemporaryDir directory;
    require(directory.isValid(), "isolated unconfigured SkyCore");
    SkyRuntimeOptions options;
    options.config_path = directory.filePath(QStringLiteral("sky_config.json"));
    options.telemetry_tcp_port = 0;
    SkyRuntime runtime(options);
    auto transport = std::make_unique<ScriptedTransport>();
    const auto* wire = transport.get();
    runtime.setFpgaTransportForTesting(std::move(transport));
    require(runtime.start(), "start SkyCore without a saved config or a ground client");
    const auto config = runtime.currentConfig();
    require(config.sensor_transport_path == SensorTransportPath::FpgaRelay && config.fpga.enabled,
            "first hardware startup selects the FPGA relay");
    for (const auto& device : runtime.currentStatus().devices)
        require(device.state == DeviceState::Disconnected || device.state == DeviceState::Disabled,
                "first hardware startup leaves devices in standby");
    const auto standby = runtime.currentFpgaStatus();
    require(!standby.value("connected").toBool() && !standby.value("ready").toBool() &&
            !standby.value("busy").toBool() && wire->openCount.load() == 0,
            "first hardware startup does not open FPGA USB");
    auto updated = config;
    for (const bool enabled : {false, true}) {
        updated.fpga.enabled = enabled;
        applyStandbyConfig(runtime, updated);
        const auto device = reportedDevice(runtime, SkyDeviceId::Fpga);
        const auto fpga = runtime.currentFpgaStatus();
        require(device.state == (enabled ? DeviceState::Disconnected : DeviceState::Disabled) &&
                device.error_code == 0 && device.rx_count == 0 && device.error_count == 0 &&
                device.last_data_time_us == 0, "FPGA standby list state and diagnostics match the enable flag");
        require(fpga.value("detail").toString() == (enabled ? "FPGA disconnected" : "FPGA disabled") &&
                !fpga.value("connected").toBool() && !fpga.value("ready").toBool() && !fpga.value("busy").toBool() &&
                fpga.value("archived_records").toString() == "0" && wire->openCount.load() == 0,
                "FPGA status agrees with the device list without opening USB");
    }
    CommandMessage connect;
    connect.command_id = CommandId::ConnectAllDevices;
    connect.command_seq = 1;
    bool connected = false;
    runtime.submitCommand(connect, [&](const SkyCommandResult& result) {
        require(result.ack.error_code == CommandErrorCode::Ok, "bulk FPGA connection ACK confirms handshake");
        connected = true;
    });
    waitUntil([&] { return connected; }, "explicit bulk command completes the first FPGA handshake");
    require(runtime.currentFpgaStatus().value("ready").toBool() && wire->openCount.load() == 1,
            "explicit bulk connection opens FPGA USB once");
    runtime.stop();
}

static QJsonObject calibrationSnapshot();

static void directStandbyTest()
{
    QTemporaryDir directory;
    QTcpServer waveformSource;
    QTcpServer updatedSource;
    require(waveformSource.listen(QHostAddress::LocalHost), "listen for direct Wave TCP");
    require(updatedSource.listen(QHostAddress::LocalHost), "listen on a replacement Wave TCP endpoint");
    auto config = SkyConfig::defaults();
    config.epsilon.enabled = config.ptb.enabled = config.hc2a.enabled = config.lidar.enabled = false;
    config.bmp390.enabled = config.sht45.enabled = false;
    config.wave_tcp.enabled = true;
    config.wave_tcp.host = QStringLiteral("127.0.0.1");
    config.wave_tcp.port = waveformSource.serverPort();
    config.fpga.enabled = true; // A stored FPGA configuration is also available in direct mode.
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky.json");
    options.recording_directory = directory.filePath("sessions");
    options.telemetry_tcp_port = 0;
    options.wave_host.clear();
    require(config.saveToFile(options.config_path), "save direct standby configuration");
    SkyRuntime runtime(options);
    quint16 telemetryPort = 0;
    QObject::connect(&runtime, &SkyRuntime::logRecord, [&](const LogRecord& record) {
        if (record.fields.value("event") == "telemetry_tcp_server_listening")
            telemetryPort = quint16(record.fields.value("local_port").toUInt());
    });
    auto transport = std::make_unique<ScriptedTransport>();
    const auto* wire = transport.get();
    runtime.setFpgaTransportForTesting(std::move(transport));
    require(runtime.start(), "start hardware-mode runtime in direct topology");
    require(telemetryPort != 0, "direct runtime reports its telemetry port");
    QTcpSocket radio;
    TelemetryCodec radioCodec;
    QList<LogRecord> radioLogs;
    QObject::connect(&radio, &QTcpSocket::readyRead, [&] {
        for (const auto& frame : radioCodec.feedBytes(radio.readAll())) {
            if (frame.type != MsgType::LogEvent) continue;
            LogRecord record;
            require(TelemetryCodec::parseLogRecord(frame.payload, record) && record.source == "SkyCore",
                    "parse direct device diagnostic from SkyCore over telemetry");
            radioLogs.append(record);
        }
    });
    radio.connectToHost(QHostAddress::LocalHost, telemetryPort);
    waitUntil([&] { return radio.state() == QAbstractSocket::ConnectedState; }, "direct telemetry peer connects");
    for (const auto& device : runtime.currentStatus().devices)
        require(device.state == (device.device_id == SkyDeviceId::WaveTcp ? DeviceState::Disconnected : DeviceState::Disabled)
                && device.error_code == 0 && device.rx_count == 0, "direct standby reports the configured device states");
    require(!waveformSource.hasPendingConnections() && wire->openCount.load() == 0,
            "direct startup opens neither Wave TCP nor the stored FPGA transport");
    config.sensor_transport_path = SensorTransportPath::FpgaRelay;
    applyStandbyConfig(runtime, config);
    config.sensor_transport_path = SensorTransportPath::DirectDevices;
    config.epsilon.enabled = true;
    config.epsilon.port = QStringLiteral("VAPORVIEW_TEST_NONEXISTENT_SERIAL");
    applyStandbyConfig(runtime, config);
    require(reportedDevice(runtime, SkyDeviceId::Epsilon).state == DeviceState::Disconnected &&
            reportedDevice(runtime, SkyDeviceId::WaveTcp).state == DeviceState::Disconnected,
            "switching from standby relay leaves enabled direct devices disconnected");
    config.epsilon.baud_rate = 115200;
    config.wave_tcp.port = updatedSource.serverPort();
    applyStandbyConfig(runtime, config);
    require(reportedDevice(runtime, SkyDeviceId::Epsilon).state == DeviceState::Disconnected &&
            reportedDevice(runtime, SkyDeviceId::Epsilon).error_code == 0 &&
            reportedDevice(runtime, SkyDeviceId::WaveTcp).state == DeviceState::Disconnected,
            "saving idle serial and Wave TCP parameters causes no connection attempt");
    require(!waveformSource.waitForNewConnection(75) && !updatedSource.waitForNewConnection(75) &&
            wire->openCount.load() == 0, "standby configuration opens neither Wave endpoint nor FPGA USB");
    QCoreApplication::processEvents();
    require(radioLogs.isEmpty(), "standby configuration sends no device connection diagnostics");
    config.epsilon.enabled = false;
    applyStandbyConfig(runtime, config);
    require(reportedDevice(runtime, SkyDeviceId::Epsilon).state == DeviceState::Disabled, "disabled direct serial stays idle");
    CommandMessage connect;
    connect.command_id = CommandId::ConnectAllDevices;
    connect.command_seq = 1;
    connect.correlation_id = QStringLiteral("direct-bulk");
    bool acknowledged = false;
    runtime.submitCommand(connect, [&](const SkyCommandResult& result) {
        require(result.ack.error_code == CommandErrorCode::Ok, "bulk direct connection command accepted");
        acknowledged = true;
    });
    waitUntil([&] { return acknowledged && updatedSource.hasPendingConnections() && radioLogs.size() == 1 &&
                           reportedDevice(runtime, SkyDeviceId::WaveTcp).state == DeviceState::Connected; },
              "bulk direct connection opens the newly configured Wave TCP endpoint");
    const auto waveLog = radioLogs.first();
    require(waveLog.category == "device.wave_tcp" && waveLog.level == LogLevel::Info &&
            waveLog.correlation_id == "direct-bulk" && waveLog.fields.value("event") == "wave_tcp_connect_succeeded" &&
            waveLog.fields.value("reason_code") == "WAVE_TCP_CONNECTED" &&
            waveLog.fields.value("host") == config.wave_tcp.host && waveLog.fields.value("port").toUInt() == updatedSource.serverPort(),
            "Wave connection log reports the explicit request, endpoint and result");
    std::unique_ptr<QTcpSocket> updatedPeer(updatedSource.nextPendingConnection());
    config.wave_tcp.port = waveformSource.serverPort();
    applyStandbyConfig(runtime, config);
    waitUntil([&] { return waveformSource.hasPendingConnections() &&
                           reportedDevice(runtime, SkyDeviceId::WaveTcp).state == DeviceState::Connected &&
                           updatedPeer->state() == QAbstractSocket::UnconnectedState; },
              "online Wave TCP configuration closes the old connection and opens the replacement");
    std::unique_ptr<QTcpSocket> wavePeer(waveformSource.nextPendingConnection());
    require(wire->openCount.load() == 0 && !runtime.currentFpgaStatus().value("connected").toBool(),
            "bulk direct connection follows the selected topology");

    QList<bool> rawRequests;
    auto* manager = runtime.findChild<SkyDeviceManager*>();
    require(manager, "direct runtime has a device manager");
    QObject::connect(manager, &SkyDeviceManager::recordingRawRequested, &runtime,
                     [&](bool enabled) { rawRequests.append(enabled); });
    CommandMessage record;
    record.command_id = CommandId::StartRecording;
    const auto snapshot = calibrationSnapshot();
    record.payload = QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok &&
            runtime.currentStatus().recording_state == 1,
            "direct recording starts with a valid calibration and a stored FPGA configuration");
    const QDir session(SkyRuntimeStorageFailureTestAccess::recorder(runtime).sessionDirectory());
    QFile savedCalibration(session.filePath("calibration_snapshot.json"));
    require(savedCalibration.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(savedCalibration.readAll()).object() == snapshot,
            "direct Session preserves the calibration snapshot");
    savedCalibration.close();
    const auto waveform = QByteArray::fromHex("080000000000803f00000040080000000000404000008040");
    require(wavePeer->write(waveform) == waveform.size(), "send a native Wave TCP frame");
    waitUntil([&] { return runtime.currentStatus().raw_waveform_record_count == 1; },
              "direct Session records a native Wave TCP frame");
    record.command_id = CommandId::PauseRecording;
    record.payload.clear();
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok &&
            runtime.currentStatus().recording_state == 2, "direct Session pauses");
    record.command_id = CommandId::StopRecording;
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok &&
            runtime.currentStatus().recording_state == 0 && runtime.currentStatus().raw_waveform_record_count == 1,
            "direct Session stops with its waveform recorded");
    require(rawRequests.isEmpty() && wire->openCount.load() == 0,
            "direct recording lifecycle never requests FPGA RAW or opens USB");

    config.epsilon.enabled = true;
    applyStandbyConfig(runtime, config);
    CommandMessage serial;
    serial.command_id = CommandId::ConnectDevice;
    serial.payload = TelemetryCodec::serializeDeviceCommand(SkyDeviceId::Epsilon);
    serial.correlation_id = QStringLiteral("direct-serial");
    const auto serialAck = runtime.executeCommand(serial).ack;
    require(serialAck.error_code != CommandErrorCode::Ok,
            "explicit direct serial connection returns the unavailable-port error");
    waitUntil([&] { return radioLogs.size() == 3; }, "forward only the two Wave connections and serial failure");
    const auto serialLog = radioLogs.last();
    require(serialLog.level == LogLevel::Warning && serialLog.category == "device.connection" &&
            serialLog.correlation_id == "direct-serial" && serialLog.fields.value("event") == "sky_serial_connection_failed" &&
            serialLog.fields.value("device_id") == skyDeviceIdName(SkyDeviceId::Epsilon) &&
            serialLog.fields.value("port") == config.epsilon.port &&
            serialLog.fields.value("baud").toInt() == config.epsilon.baud_rate &&
            serialLog.fields.value("result_code").toInt() == int(serialAck.error_code) &&
            !serialLog.fields.value("system_error").toString().isEmpty(),
            "direct serial failure log reports the command, endpoint and system error");
    runtime.stop();
}

enum class Ai8Startup { Fpga, DirectSimulation, SavedRelaySimulation };

static void fpgaEpsilonTest(bool legacy)
{
    QTemporaryDir directory;
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky_config.json");
    options.recording_directory = directory.filePath("sessions");
    options.telemetry_tcp_port = 0;
    SkyRuntime runtime(options);
    auto simulator = makeFpgaUsbSimulator(nullptr, FpgaSimulatorStartup::Idle, FpgaSimulatorFirmware::SkySimulation);
    if (legacy) simulator->injectFault("legacy_extensions");
    runtime.setFpgaTransportForTesting(std::move(simulator));
    require(runtime.start() && runtime.connectDevice(SkyDeviceId::Fpga), "connect EPSILON simulator");
    waitUntil([&] { return runtime.currentFpgaStatus().value("ready").toBool(); }, "EPSILON FPGA ready");
    quint16 sequence = 0;
    const auto submit = [&](DeviceOperation operation, const QByteArray& payload,
                            CommandErrorCode expected = CommandErrorCode::Ok) {
        const bool control = operation == DeviceOperation::FpgaControl;
        DeviceOperationRequest request{++sequence, control ? SkyDeviceId::Fpga : SkyDeviceId::Epsilon, operation, payload};
        CommandMessage command;
        command.command_seq = sequence;
        command.command_id = CommandId::DeviceOperation;
        command.payload = TelemetryCodec::serializeDeviceOperationRequest(request);
        command.correlation_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        std::optional<SkyCommandResult> reply;
        runtime.submitCommand(command, [&](const SkyCommandResult& result) { reply = result; });
        if (!control && expected == CommandErrorCode::Ok) {
            require(!reply, "EPSILON hardware runs asynchronously");
            CommandMessage competing;
            competing.command_seq = sequence + 1000;
            competing.command_id = CommandId::StartRecording;
            bool busy = false;
            runtime.submitCommand(competing, [&](const auto& result) { busy = result.ack.error_code == CommandErrorCode::DeviceOperationBusy; });
            require(busy, "recording cannot start during an EPSILON transaction");
        }
        waitUntil([&] { return reply.has_value(); }, "single EPSILON operation completes", 45000);
        const auto& response = reply->device_operation_response;
        require(reply->send_device_operation_response && response.request_id == sequence && response.operation == operation &&
                response.device_id == request.device_id && response.correlation_id == command.correlation_id,
                "correlated EPSILON result");
        require(reply->ack.error_code == expected && response.error_code == expected,
                qPrintable(QString("operation %1 code %2: %3").arg(int(operation)).arg(int(response.error_code)).arg(response.error_message)));
        if (!control && expected == CommandErrorCode::Ok) {
            bool cached = false;
            runtime.submitCommand(command, [&](const auto& result) { cached = result.device_operation_response.payload == response.payload; });
            require(cached, "duplicate EPSILON request reuses the completed transaction");
        }
        return response.payload;
    };
    const auto read = TelemetryCodec::serializeEpsilonSettingsRead(EpsilonSettingsGroup::ReferencePoint);
    if (legacy) {
        submit(DeviceOperation::ReadEpsilonSettings, read, CommandErrorCode::UnknownCommand);
        return;
    }
    submit(DeviceOperation::ReadEpsilonSettings, read, CommandErrorCode::DeviceNotConnected);
    for (int selector : {1, 0}) {
        submit(DeviceOperation::FpgaControl, FpgaRemote::encodeControl({{"op", "sensor"}, {"source", 0x42}, {"enabled", true},
            {"parameters", QJsonObject{{"navigationDevice", selector}}}}));
        if (selector == 1) submit(DeviceOperation::ReadEpsilonSettings, read, CommandErrorCode::UnknownCommand);
    }
    CommandMessage record;
    record.command_id = CommandId::StartRecording;
    record.payload = QJsonDocument(calibrationSnapshot()).toJson(QJsonDocument::Compact);
    for (const auto state : {CommandId::StartRecording, CommandId::PauseRecording}) {
        record.command_id = state;
        require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok, "recording guard fixture");
        record.payload.clear();
        for (const auto operation : {DeviceOperation::ConfigureEpsilonPacketRates, DeviceOperation::ConfigureEpsilonMainAntennaLeverArm,
                 DeviceOperation::ConfigureEpsilonRtcmInput, DeviceOperation::ReadEpsilonSettings, DeviceOperation::ApplyEpsilonSettings,
                 DeviceOperation::ReadEpsilonDgnss, DeviceOperation::ApplyEpsilonDgnss, DeviceOperation::CalibrateEpsilonLevel,
                 DeviceOperation::RestartEpsilonDevice}) {
            CommandMessage attempt;
            attempt.command_id = CommandId::DeviceOperation;
            attempt.command_seq = ++sequence;
            attempt.payload = TelemetryCodec::serializeDeviceOperationRequest({sequence, SkyDeviceId::Epsilon, operation, {}});
            bool busy = false;
            runtime.submitCommand(attempt, [&](const auto& result) { busy = result.ack.error_code == CommandErrorCode::DeviceOperationBusy; });
            require(busy, "recording and paused sessions reject EPSILON before hardware access");
        }
        CommandMessage raw;
        raw.command_id = CommandId::DeviceOperation;
        raw.command_seq = ++sequence;
        raw.payload = TelemetryCodec::serializeDeviceOperationRequest({sequence, SkyDeviceId::Fpga, DeviceOperation::FpgaControl,
            FpgaRemote::encodeControl({{"op","epsilon_mailbox"},{"kind",5},{"data","eQ0K"}})});
        bool rejected = false;
        runtime.submitCommand(raw, [&](const auto& result) { rejected = result.ack.error_code == CommandErrorCode::DeviceOperationBusy; });
        require(rejected, "manual mailbox cannot bypass recording guard");
    }
    record.command_id = CommandId::StopRecording;
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok, "stop recording guard fixture");
    submit(DeviceOperation::FpgaControl, FpgaRemote::encodeControl({{"op","epsilon_mailbox"},{"kind",4},{"data","AHn/"}}));
    submit(DeviceOperation::RestartEpsilonDevice, "y", CommandErrorCode::InvalidPayload);
    submit(DeviceOperation::RestartEpsilonDevice, {}, CommandErrorCode::Ok);
    submit(DeviceOperation::CalibrateEpsilonMagnetic2D, TelemetryCodec::serializeEpsilonMaintenanceAction(EpsilonMaintenanceAction::Magnetic2D), CommandErrorCode::UnknownCommand);
    submit(DeviceOperation::CalibrateEpsilonMagnetic3D, TelemetryCodec::serializeEpsilonMaintenanceAction(EpsilonMaintenanceAction::Magnetic3D), CommandErrorCode::UnknownCommand);
    submit(DeviceOperation::ConfigureEpsilonPacketRates,
           TelemetryCodec::serializeEpsilonPacketRatesOperation({50, 50, {{0x40, 37}}, {}}), CommandErrorCode::ConfigInvalid);
    submit(DeviceOperation::ConfigureEpsilonMainAntennaLeverArm,
           TelemetryCodec::serializeEpsilonMainAntennaLeverArmOperation({101, 0, 0}), CommandErrorCode::InvalidPayload);
    submit(DeviceOperation::ConfigureEpsilonRtcmInput,
           TelemetryCodec::serializeEpsilonRtcmInputOperation({5, "", 115200}), CommandErrorCode::InvalidPayload);
    submit(DeviceOperation::ApplyEpsilonSettings, {}, CommandErrorCode::InvalidPayload);
    submit(DeviceOperation::ApplyEpsilonDgnss, {}, CommandErrorCode::InvalidPayload);
    EpsilonSettingsSnapshot snapshot;
    const EpsilonPacketRatesOperation rates{50, 50, {{0x40, 50}}, {}};
    for (bool changed : {true, false}) {
        const auto result = submit(DeviceOperation::ConfigureEpsilonPacketRates, TelemetryCodec::serializeEpsilonPacketRatesOperation(rates));
        require(TelemetryCodec::parseEpsilonSettingsSnapshot(result, snapshot) && snapshot.group == EpsilonSettingsGroup::Communication &&
                snapshot.saved == changed && snapshot.restart_required == changed && snapshot.readback_verified &&
                runtime.currentConfig().epsilon.packet_rates == rates.packet_rates, "EPSILON writes only changed rates");
    }
    require(TelemetryCodec::parseEpsilonSettingsSnapshot(submit(DeviceOperation::ReadEpsilonSettings, read), snapshot) &&
            snapshot.values.size() == 3, "EPSILON settings read");
    const EpsilonSettingsOperation settings{EpsilonSettingsGroup::ReferencePoint, {{"USER_DEFINE_L_IMU_POINT_X", 1.25}}};
    require(TelemetryCodec::parseEpsilonSettingsSnapshot(submit(DeviceOperation::ApplyEpsilonSettings,
            TelemetryCodec::serializeEpsilonSettingsOperation(settings)), snapshot) && snapshot.readback_verified &&
            snapshot.values == settings.values, "EPSILON settings write and verification");
    submit(DeviceOperation::ConfigureEpsilonMainAntennaLeverArm, TelemetryCodec::serializeEpsilonMainAntennaLeverArmOperation({1, 2, 3}));
    require(runtime.currentConfig().epsilon.imu_to_main_antenna_body_m[2] == 3, "EPSILON lever arm committed");
    submit(DeviceOperation::ConfigureEpsilonRtcmInput, TelemetryCodec::serializeEpsilonRtcmInputOperation({2, "", 115200}));
    require(runtime.currentConfig().epsilon_rtcm.device_port_index == 2 && runtime.currentConfig().epsilon_rtcm.baud_rate == 115200,
            "EPSILON RTCM port committed");
    EpsilonDgnssSnapshot dgnss;
    require(TelemetryCodec::parseEpsilonDgnssSnapshot(submit(DeviceOperation::ReadEpsilonDgnss, {}), dgnss) &&
            !dgnss.values.empty(), "EPSILON DGNSS read");
    const EpsilonDgnssOperation correction{{{"NTRIP_SVR_PORT", "2101"}}};
    require(TelemetryCodec::parseEpsilonDgnssSnapshot(submit(DeviceOperation::ApplyEpsilonDgnss,
            TelemetryCodec::serializeEpsilonDgnssOperation(correction)), dgnss) && dgnss.readback_verified &&
            dgnss.values == correction.values, "EPSILON DGNSS write and verification");
    EpsilonMaintenanceResult maintenance;
    require(TelemetryCodec::parseEpsilonMaintenanceResult(submit(DeviceOperation::CalibrateEpsilonLevel,
            TelemetryCodec::serializeEpsilonMaintenanceAction(EpsilonMaintenanceAction::Level)), maintenance) &&
            maintenance.saved && maintenance.restart_required && maintenance.status == EpsilonMaintenanceStatus::Acknowledged,
            "EPSILON level calibration acknowledged");
}

static void fpgaAi8PageTest(FpgaSimulatorFirmware firmware, Ai8Startup startup = Ai8Startup::Fpga)
{
    using namespace Ai8TemperatureControllerProtocol;
    QTemporaryDir directory;
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky_config.json");
    options.telemetry_tcp_port = 0;
    const bool directSimulation = startup == Ai8Startup::DirectSimulation;
    options.simulate_data = startup != Ai8Startup::Fpga;
    options.simulate_fpga = !options.simulate_data && firmware == FpgaSimulatorFirmware::SkySimulation;
    if (startup == Ai8Startup::SavedRelaySimulation) {
        auto config = SkyConfig::defaults();
        config.sensor_transport_path = SensorTransportPath::FpgaRelay;
        config.fpga.enabled = true;
        config.fpga.configuration.backend = QStringLiteral("auto");
        require(config.saveToFile(options.config_path), "save relay config before --simulate startup");
    }
    SkyRuntime runtime(options);
    const quint64 freeBytes = runtime.currentStatus().disk_free_bytes;
    require(freeBytes < (100ULL << 40), "available recording space does not underflow");
    if (options.simulate_fpga) {
        require(!QFileInfo::exists(directory.filePath("simulated_sessions")), "simulation starts without a recording directory");
        require(freeBytes > 0 && freeBytes <= (10ULL << 40), "simulated disk space is positive and bounded");
    }
    if (!options.simulate_fpga && !options.simulate_data)
        runtime.setFpgaTransportForTesting(makeFpgaUsbSimulator(nullptr, FpgaSimulatorStartup::RunningDemo, firmware));
    require(runtime.start(), "start FPGA AI-8 simulator");
    for (const auto& device : runtime.currentStatus().devices)
        require(device.state == DeviceState::Disconnected || device.state == DeviceState::Disabled,
                "simulated startup leaves devices in standby");
    require(!runtime.currentFpgaStatus().value("connected").toBool(), "simulated startup leaves FPGA disconnected");
    if (directSimulation)
        require(runtime.connectDevice(SkyDeviceId::Ai8TemperatureController), "connect simulated direct AI-8");
    else {
        require(runtime.connectDevice(SkyDeviceId::Fpga), "connect simulated FPGA");
        waitUntil([&] { return runtime.currentFpgaStatus().value("ready").toBool(); }, "FPGA ready for page command");
    }
    quint16 seq = 0;
    if (options.simulate_fpga || startup == Ai8Startup::SavedRelaySimulation) {
        require(runtime.currentFpgaStatus().value("extensions").toInt() & FpgaExtensions::Ai8Parameters,
                "Sky simulator advertises parameter pages");
        DeviceOperationRequest request{++seq, SkyDeviceId::Fpga, DeviceOperation::FpgaControl,
            FpgaRemote::encodeControl({{"op","sensor"},{"source",0x46},{"enabled",true},{"poll_ms",500}})};
        CommandMessage command;
        command.command_seq = seq;
        command.command_id = CommandId::DeviceOperation;
        command.payload = TelemetryCodec::serializeDeviceOperationRequest(request);
        bool enabled = false;
        runtime.submitCommand(command, [&](const SkyCommandResult& result) {
            require(result.ack.error_code == CommandErrorCode::Ok, qPrintable(result.device_operation_response.error_message));
            enabled = true;
        });
        waitUntil([&] { return enabled; }, "enable simulated AI-8");
    }
    const auto pageCommand = [&](DeviceOperation op, const PageData& page) {
        const DeviceOperationRequest request{++seq, SkyDeviceId::Ai8TemperatureController, op, TelemetryCodec::serializeAi8PageData(page)};
        CommandMessage cmd;
        cmd.command_id = CommandId::DeviceOperation;
        cmd.command_seq = seq;
        cmd.payload = TelemetryCodec::serializeDeviceOperationRequest(request);
        std::optional<SkyCommandResult> reply;
        runtime.submitCommand(cmd, [&](const SkyCommandResult& result) { reply = result; });
        if (firmware == FpgaSimulatorFirmware::HistoricalExtensions) require(!reply.has_value(), "page is asynchronous");
        waitUntil([&] { return reply.has_value(); }, "single AI-8 page command completes", 30000);
        const auto& response = reply->device_operation_response;
        require(reply->send_device_operation_response && response.request_id == seq && response.operation == op,
                "one correlated AI-8 page response");
        PageData confirmed;
        if (firmware == FpgaSimulatorFirmware::Rd105Integrated) {
            require(response.error_code == CommandErrorCode::UnknownCommand, "0x3B firmware rejects parameter pages");
        } else {
            require(response.error_code == CommandErrorCode::Ok, qPrintable(response.error_message));
            require(TelemetryCodec::parseAi8PageData(response.payload, confirmed), "confirmed page decodes");
        }
        return confirmed;
    };
    PageData page;
    page.selection.channel = 3;
    const auto original = pageCommand(DeviceOperation::ReadParameters, page);
    page.writeFields = writeFieldBit(WriteField::Setpoint);
    page.channel.setpointC = 32.1;
    const auto confirmed = pageCommand(DeviceOperation::WriteAi8ParameterChanges, page);
    if (firmware == FpgaSimulatorFirmware::HistoricalExtensions) {
        require(confirmed.selection.channel == 3 && confirmed.channel.setpointC == 32.1 &&
                confirmed.channel.proportionalBand == original.channel.proportionalBand, "partial SP write preserves PID and reads back CH3");
    }
    if (options.simulate_fpga || options.simulate_data) {
        auto read = [&] {
            auto request = page;
            request.writeFields = 0;
            return pageCommand(DeviceOperation::ReadParameters, request);
        };
        auto write = [&] { pageCommand(DeviceOperation::WriteAi8ParameterChanges, page); };
        require(read().channel.displayedSetpointC == 32.1, "displayed channel setpoint readback");
        page.page = Page::InputGroup;
        page.selection.inputGroup = 2;
        page = read();
        page.input.filter = 5;
        page.writeFields = 0;
        pageCommand(DeviceOperation::WriteParameters, page);
        require(read().input.filter == 5, "input group filter readback");
        page.page = Page::OutputGroup;
        page.selection.outputGroup = 3;
        page = read();
        page.output.outputHighPercent = 85;
        page.writeFields = writeFieldBit(WriteField::OutputHigh);
        write();
        require(read().output.outputHighPercent == 85, "output group limit readback");
        page.page = Page::Global;
        page = read();
        require(page.global.baudRate == 19200 && page.global.controlChannelCount == 8, "global simulation defaults");
        page.global.controlChannelCount = 6;
        page.global.controlCycleS = 2.5;
        page.writeFields = writeFieldBit(WriteField::ControlChannelCount) | writeFieldBit(WriteField::ControlCycle);
        write();
        const auto global = read().global;
        require(global.controlChannelCount == 6 && global.controlCycleS == 2.5, "global control settings readback");
        if (directSimulation) {
            page.writeFields = 0;
            const auto reset = pageCommand(DeviceOperation::FactoryReset, page);
            require(reset.global.controlChannelCount == 8 && reset.global.controlCycleS == 1, "direct factory reset");
        }
    }
    runtime.stop();
}

static void applySimulatedControl(SkyRuntime& runtime, int& sequence, const QJsonObject& control)
{
    DeviceOperationRequest request;
    request.request_id = ++sequence;
    request.device_id = SkyDeviceId::Fpga;
    request.operation = DeviceOperation::FpgaControl;
    request.payload = FpgaRemote::encodeControl(control);
    CommandMessage command;
    command.command_id = CommandId::DeviceOperation;
    command.command_seq = sequence;
    command.payload = TelemetryCodec::serializeDeviceOperationRequest(request);
    bool complete = false;
    runtime.submitCommand(command, [&](const SkyCommandResult& result) {
        require(result.ack.error_code == CommandErrorCode::Ok, qPrintable(result.device_operation_response.error_message));
        complete = true;
    });
    waitUntil([&] { return complete; }, "remote configuration operation completes");
}

static void skySimulationNativeAdc1To1Test()
{
    QTemporaryDir directory;
    require(directory.isValid(), "isolated native simulator directory");
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky.json");
    options.recording_directory = directory.filePath("sessions");
    options.telemetry_host = "127.0.0.1";
    options.telemetry_tcp_port = 0;
    options.simulate_fpga = true;
    SkyRuntime runtime(options);
    require(runtime.start(), "start native simulator");
    QTcpSocket peer;
    peer.connectToHost(QHostAddress::LocalHost, SkyRuntimeEpsilonContextTestAccess::tcp(runtime).localPort());
    waitUntil([&] { return peer.state() == QAbstractSocket::ConnectedState; }, "connect native telemetry peer");
    require(runtime.connectDevice(SkyDeviceId::Fpga), "connect native simulator");
    waitUntil([&] { return runtime.currentFpgaStatus().value("ready").toBool(); }, "native simulator ready");
    const auto status = runtime.currentFpgaStatus();
    const auto bits = status.value("extensions").toInt();
    const auto regs = status.value("registers").toObject();
    const auto id = [&](int address) { return regs.value(QString::number(address)).toInt(); };
    require((bits & FpgaExtensions::DliaNative) && (bits & FpgaExtensions::Ai8Parameters) &&
            id(0x4000) == 0x00200102 && id(0x4100) == 0x00210102 &&
            id(0x3000) == 0x00120106 && id(0x3100) == 0x00130106, "native simulator capabilities and IDs");
    auto config = runtime.currentConfig().fpga.configuration;
    config.adcRateHz = 2000000;
    for (int ch : {0, 1}) {
        config.dac[ch].spiClockHz = 24600000;
        config.wms[ch].updateRateHz = 1000000;
        config.dlia[ch].outputRateHz = 0;
        config.dlia[ch].fragmentPoints = 256;
    }
    int sequence = 0;
    applySimulatedControl(runtime, sequence, {{"op","configure"},{"section","all"},{"configuration",config.toJson()}});
    applySimulatedControl(runtime, sequence, {{"op","acquisition"},{"enabled",true},{"enableDacs",true}});
    applySimulatedControl(runtime, sequence, {{"op","raw"},{"enabled",true}});
    TelemetryCodec codec;
    QSet<quint16> sources;
    bool feature = false;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(peer.readAll())) {
            FpgaWave::CompletedStream stream;
            if (frame.type == MsgType::FpgaWaveformPreview) {
                require(FpgaRemote::parseWaveformPreview(frame.payload, stream), "decode native preview");
                require(stream.complete &&
                        !stream.partial && !stream.overflow && !stream.continuityError && stream.rate == 1997395 &&
                        (stream.totalPoints == 19973 || stream.totalPoints == 19974),
                        qPrintable(QString("native preview source %1 rate %2 points %3 cycle %4")
                            .arg(stream.source).arg(stream.rate).arg(stream.totalPoints).arg(stream.cycleId)));
                sources.insert(stream.source);
            } else if (frame.type == MsgType::FpgaCycleFeature) {
                quint64 host = 0;
                require(FpgaRemote::parseCycleFeature(frame.payload, host, stream) && stream.complete,
                        "clean native cycle feature");
                feature = true;
            }
        }
        return sources.size() == 4 && feature;
    }, "both native DLIA and RAW channels and cycle features reach TCP", 15000);
    runtime.stop();
}

static void fpgaAutoSaveTest()
{
    QTemporaryDir directory;
    require(directory.isValid(), "isolated FPGA autosave directory");
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky.json");
    options.telemetry_tcp_port = 0;
    options.simulate_fpga = true;
    const auto start = [](SkyRuntime& runtime) {
        bool connected = false;
        const auto observer = QObject::connect(&runtime, &SkyRuntime::logRecord, [&](const LogRecord& record) {
            if (record.fields.value("event") == "fpga_async_connection_result")
                connected = record.fields.value("result_code", -1).toInt() == int(CommandErrorCode::Ok);
        });
        require(runtime.start(), "start autosave simulator");
        require(runtime.connectDevice(SkyDeviceId::Fpga), "connect autosave simulator");
        waitUntil([&] { return connected; }, "simulator connection complete");
        QObject::disconnect(observer);
    };
    int sequence = 0;
    const auto apply = [&](SkyRuntime& runtime, const QJsonObject& control) {
        applySimulatedControl(runtime, sequence, control);
        SkyConfig disk;
        require(SkyConfig::loadFromFile(options.config_path, disk), "SkyCore automatically saves into configured path");
        require(disk.fpga.configuration.toJson() == runtime.currentFpgaStatus().value("configuration").toObject(),
            "status and reloaded disk configuration agree");
        return disk.fpga.configuration;
    };
    FpgaControlConfig started;
    {
        SkyRuntime runtime(options);
        start(runtime);
        auto desired = runtime.currentConfig().fpga.configuration;
        desired.ai8.pollIntervalMs = 456;
        desired.wms[1].scanMilliHz = 42000;
        const auto partial = apply(runtime, {{"op","configure"},{"section","ai8"},{"configuration",desired.toJson()}});
        require(partial.ai8.pollIntervalMs == 456 && partial.wms[1].scanMilliHz != 42000,
            "partial configure saves only applied section");
        desired.ai8.pollIntervalMs = 999;
        started = apply(runtime, {{"op","acquisition"},{"enabled",true},{"enableDacs",true},{"configuration",desired.toJson()}});
        require(started.wms[1].scanMilliHz == 42000 && started.ai8.pollIntervalMs == 456
            && started.dac[0].minCode == started.dac[1].minCode && started.dac[0].maxCode == started.dac[1].maxCode,
            "remote start persists actual WMS, shared DAC defaults and previous AI8 settings");
        runtime.stop();
    }
    SkyRuntime runtime(options);
    start(runtime);
    require(runtime.currentConfig().fpga.configuration.toJson() == started.toJson(), "restart restores full persisted configuration");
    apply(runtime, {{"op","acquisition"},{"enabled",true},{"enableDacs",true}});
    const auto registers = runtime.currentFpgaStatus().value("registers").toObject();
    require(registers.value(QString::number(0x2110)).toInt() == 42000 && registers.value(QString::number(0x4104)).toInt() == 1,
        "legacy acquisition uses saved waveform on new hardware session");
    const auto sensor = apply(runtime, {{"op","sensor_config"},{"source",0x46},{"poll_ms",543}});
    require(sensor.ai8.pollIntervalMs == 543, "sensor readback is saved without a separate save command");
    runtime.stop();
}

static void ai8FaultStatusTest()
{
    namespace Ai8 = VaporView::Ai8TemperatureControllerProtocol;
    QTemporaryDir directory;
    require(directory.isValid(), "isolated AI8 fault runtime fixture");
    SkyRuntimeOptions options;
    options.config_path = directory.filePath(QStringLiteral("sky.json"));
    options.simulate_fpga = true;
    SkyRuntime runtime(options);
    QVector<Ai8::LiveData> received;
    QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady, [&](MsgType type, const QByteArray& payload) {
        if (type != MsgType::Ai8TemperatureControllerStatus) return;
        Ai8::LiveData data;
        require(TelemetryCodec::parseAi8TemperatureControllerStatus(payload, data), "parse AI8 fault telemetry");
        received.append(data);
    });
    Ai8::LiveData fault;
    fault.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    fault.detailedChannel = 1;
    fault.controlRaw = 1;
    fault.alarmRaw = 1;
    fault.mainStatusValid = true;
    fault.mainStatusRaw = 0x214;
    SkyRuntimeEpsilonContextTestAccess::deliverAi8(runtime, fault, DeviceState::Error);
    require(received.size() == 1 && !received.last().valid &&
                std::isnan(received.last().measuredC[0]) && received.last().detailedChannel == 1 &&
                received.last().alarmRaw == 1 && received.last().mainStatusValid &&
                received.last().mainStatusRaw == 0x214,
            "an input fault is transmitted with confirmed metadata despite having no valid PV");
    fault.alarmRaw = 0;
    fault.mainStatusRaw = 0x100;
    SkyRuntimeEpsilonContextTestAccess::deliverAi8(runtime, fault, DeviceState::Error);
    require(received.size() == 2 && !received.last().valid && received.last().mainStatusRaw == 0x100,
            "an instrument system fault reaches remote diagnostics without a valid measurement");
    Ai8::LiveData unknown;
    unknown.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    SkyRuntimeEpsilonContextTestAccess::deliverAi8(runtime, unknown, DeviceState::Error);
    require(received.size() == 3 && !received.last().valid && !received.last().mainStatusValid &&
                !received.last().alarmStatusValid && !received.last().controlStatesValid &&
                received.last().detailedChannel == 0 &&
                received.last().controlStates[0] == Ai8::ChannelControlState::Unknown,
            "a failed unknown poll clears older telemetry without claiming confirmed alarm metadata");
    SkyRuntimeEpsilonContextTestAccess::deliverAi8(runtime, fault, DeviceState::Disconnected);
    SkyRuntimeEpsilonContextTestAccess::resendStaleAi8(runtime);
    require(received.size() == 3, "disconnected or stale AI8 snapshots are not transmitted");
    SkyRuntimeEpsilonContextTestAccess::resendRelayAi8(runtime, 8000000);
    require(received.size() == 4, "slow FPGA scan remains fresh for three poll intervals");
    SkyRuntimeEpsilonContextTestAccess::resendRelayAi8(runtime, 10000000);
    require(received.size() == 4 && runtime.dashboardSnapshot().ai8_temperature_controller_stale,
            "slow FPGA scan expires beyond its configured window");
    SkyRuntimeEpsilonContextTestAccess::resendRelayAi8(runtime, 10000000, 500, 300);
    require(received.size() == 5 && !runtime.dashboardSnapshot().ai8_temperature_controller_stale,
            "dashboard and telemetry include all eight AI8 timeouts and retries");
    SkyRuntimeEpsilonContextTestAccess::resendRelayAi8(runtime, 15000000, 500, 300);
    require(received.size() == 5 && runtime.dashboardSnapshot().ai8_temperature_controller_stale,
            "dashboard and telemetry expire after the 14.4-second scan window");
}

class FailingFpgaTransport final : public FpgaUsbTransport {
public:
    bool open(const QString&) override { return false; }
    void close() override {}
    bool isOpen() const override { return false; }
    qint64 read(QByteArray&, qint64) override { return 0; }
    qint64 write(const QByteArray&) override { return -1; }
    FpgaUsbDiagnostic diagnostic() const override { return {}; }
};

static void asyncConnectionLogTest()
{
    for (int scenario = 0; scenario < 3; ++scenario) {
        SkyDeviceManager manager;
        auto config = SkyConfig::defaults();
        config.fpga.enabled = true;
        config.fpga.locator = QStringLiteral("mock");
        config.sensor_transport_path = SensorTransportPath::FpgaRelay;
        manager.loadConfig(config);
        if (scenario == 1) manager.setFpgaTransportForTesting(std::make_unique<FailingFpgaTransport>());
        else {
            auto transport = std::make_unique<ScriptedTransport>();
            if (scenario == 2) transport->holdResponses = true;
            manager.setFpgaTransportForTesting(std::move(transport));
        }
        if (scenario == 2) SkyRuntimeEpsilonContextTestAccess::setFpgaTimeout(manager, 50);
        const QString id = QStringLiteral("fpga-async-connect-%1").arg(scenario);
        const QString session = QStringLiteral("session-for-fpga-connect");
        QVector<LogRecord> records;
        QObject::connect(&manager, &SkyDeviceManager::logRecord, &manager, [&](const LogRecord& record) {
            if (record.fields.value(QStringLiteral("event")) == QStringLiteral("fpga_async_connection_result")) records.push_back(record);
        });
        CommandErrorCode accepted;
        require(manager.connectDevice(SkyDeviceId::Fpga, &accepted, id, session) && accepted == CommandErrorCode::Ok,
                "asynchronous FPGA connection retains scheduling behavior");
        waitUntil([&] { return !records.isEmpty(); }, "asynchronous FPGA connection emits result");
        require(records.size() == 1 && records.first().correlation_id == id && records.first().session_id == session,
                "FPGA connection result retains original context once");
        require((records.first().fields.value(QStringLiteral("result_code")).toInt() == int(CommandErrorCode::Ok)) == (scenario == 0),
                "FPGA connection result distinguishes success from failure");
        if (scenario == 2) require(records.first().fields.value(QStringLiteral("detail")).toString().contains(QStringLiteral("timed out")),
                                   "FPGA timeout retains real diagnostic detail");
        manager.shutdown();
    }
}

static QJsonObject calibrationSnapshot()
{
    const QString fileId = QStringLiteral("11111111-1111-4111-8111-111111111111");
    const QString fileHash(64, QLatin1Char('a'));
    QJsonObject channels;
    for (int wavelength : {816, 1368}) {
        channels[QString::number(wavelength)] = QJsonObject{
            {"wavelength", wavelength}, {"channel", wavelength == 816 ? 0x31 : 0x30},
            {"model", "linear"}, {"model_version", 1},
            {"parameter_id", "22222222-2222-4222-8222-222222222222"},
            {"a", 1.0}, {"b", 0.0}, {"r_min", 0.0}, {"r_max", 10.0},
            {"c_min", 0.0}, {"c_max", 10.0}, {"r_squared", 1.0}, {"rmse", 0.0},
            {"sample_count", 2}, {"concentration_count", 2}, {"unit", WaterCalibrationUnits::integratedColumn}};
    }
    QJsonObject runtime{{"schema_version", 1}, {"kind", "water_runtime_parameters"},
        {"file_id", fileId}, {"file_sha256", fileHash}, {"peak_algorithm", "h2_over_cycle_mean_h1_v2"},
        {"model", "validation_linear_v1"}, {"compensation", "unconfigured"},
        {"hardware_mapping", QJsonObject{{"816", 0x31}, {"1368", 0x30}}},
        {"task_id", "33333333-3333-4333-8333-333333333333"}, {"task_name", "storage test"},
        {"created_utc", "2026-01-01T00:00:00.000Z"}, {"channels", channels}};
    runtime["sha256"] = QString::fromLatin1(Session::runtimeCalibrationDigest(runtime));
    return {{"kind", "vaporview_session_calibration"}, {"schema_version", 1},
        {"file_id", fileId}, {"file_sha256", fileHash}, {"runtime", runtime}};
}

static void remoteRecordingSelectionTest()
{
    QTemporaryDir directory;
    require(directory.isValid(), "isolate remote recording selection");
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky.json");
    options.recording_directory = directory.filePath("sessions");
    options.telemetry_tcp_port = 0;
    auto config = SkyConfig::defaults();
    config.sensor_transport_path = SensorTransportPath::DirectDevices;
    require(config.saveToFile(options.config_path), "save isolated direct recording config");
    SkyRuntime runtime(options);
    require(runtime.start(), "start remote recording fixture");
    auto* manager = runtime.findChild<SkyDeviceManager*>();
    require(manager, "remote recording has a device manager");
    auto& recorder = SkyRuntimeStorageFailureTestAccess::recorder(runtime);
    const auto command = [&](CommandId id, const QByteArray& payload = {}) {
        CommandMessage message;
        message.command_id = id;
        message.payload = payload;
        return runtime.executeCommand(message).ack.error_code;
    };
    Session::RecordingSelection selection;
    selection.rawPtb = false;
    const auto snapshot = calibrationSnapshot();
    QJsonObject request{{"recording_selection", selection.toJson()}};
    const auto start = [&] {
        return command(CommandId::StartRecording, QJsonDocument(request).toJson(QJsonDocument::Compact));
    };
    require(start() == CommandErrorCode::InvalidPayload && recorder.recordingState() == 0,
            "selection alone cannot start a session");
    auto invalid = snapshot;
    invalid["file_sha256"] = QString(64, QLatin1Char('b'));
    request["calibration"] = invalid;
    require(start() == CommandErrorCode::InvalidPayload && recorder.recordingState() == 0,
            "selection cannot bypass mismatched calibration hashes");
    request["calibration"] = snapshot;
    require(start() == CommandErrorCode::Ok && recorder.isRecording(), "accept remote recording selection");
    const QDir session(recorder.sessionDirectory());
    const auto sample = [&](const QByteArray& bytes) {
        const auto now = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
        manager->ptbRawResponseReceived(now, bytes);
        manager->hc2aRawResponseReceived(now, bytes);
    };
    sample("before-pause");
    require(command(CommandId::PauseRecording) == CommandErrorCode::Ok && recorder.isPaused(), "pause selected session");
    sample("while-paused");
    require(command(CommandId::StartRecording) == CommandErrorCode::Ok && recorder.isRecording() &&
            recorder.sessionDirectory() == session.path(), "empty start resumes the same selected session");
    sample("after-resume");
    require(command(CommandId::StopRecording) == CommandErrorCode::Ok && recorder.recordingState() == 0,
            "stop selected session");
    QFile calibration(session.filePath("calibration_snapshot.json"));
    require(calibration.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(calibration.readAll()).object() == snapshot,
            "save only the original calibration snapshot");
    require(recorder.rawPressureRecordCount() == 0 &&
            QFileInfo(session.filePath("raw/pressure.dat")).size() <= SessionRawDat::kFileHeaderSize,
            "deselected PTB writes no records, including after resume");
    QFile humidity(session.filePath("raw/temperature_humidity.dat"));
    require(humidity.open(QIODevice::ReadOnly), "open selected HC2A data");
    const auto data = humidity.readAll();
    require(recorder.rawTemperatureHumidityRecordCount() == 2 && data.contains("before-pause") &&
            data.contains("after-resume") && !data.contains("while-paused"), "HC2A records only active segments");
    runtime.stop();
}

static void ppkObservationRoutingTest(SensorTransportPath path, bool directEpsilon)
{
    const bool relay = path == SensorTransportPath::FpgaRelay;
    QTemporaryDir directory;
    require(directory.isValid(), "isolate PPK recording");
    auto config = SkyConfig::defaults();
    config.sensor_transport_path = path;
    config.epsilon.enabled = directEpsilon;
    config.fpga.enabled = true;
    config.fpga.locator = "mock";
    SkyRuntimeOptions options;
    options.config_path = directory.filePath("sky.json");
    options.recording_directory = directory.filePath("sessions");
    options.telemetry_tcp_port = 0;
    options.simulate_data = directEpsilon;
    require(config.saveToFile(options.config_path), "save PPK routing configuration");
    SkyRuntime runtime(options);
    if (!directEpsilon) runtime.setFpgaTransportForTesting(std::make_unique<ScriptedTransport>());
    require(runtime.start(), "start SkyCore in selected PPK topology");

    const auto connectDevice = [&](SkyDeviceId id) {
        CommandMessage command;
        command.command_id = CommandId::ConnectDevice;
        command.payload = TelemetryCodec::serializeDeviceCommand(id);
        require(runtime.executeCommand(command).ack.error_code == CommandErrorCode::Ok,
                "explicit observation device connection accepted");
        if (id == SkyDeviceId::Fpga) {
            waitUntil([&] { return runtime.currentFpgaStatus().value("ready").toBool(); },
                      "FPGA completes the handshake");
        }
    };
    if (relay) connectDevice(SkyDeviceId::Fpga);
    if (directEpsilon) connectDevice(SkyDeviceId::Epsilon);

    if (relay) {
        QList<int> receivers;
        const auto connection = QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady,
            [&](MsgType type, const QByteArray& payload) {
                if (type != MsgType::EpsilonObservationEpoch) return;
                Ppk::RawSatelliteEpoch decoded;
                require(Ppk::decodeEpoch(payload, decoded) && decoded.observations.size() == 1 &&
                        decoded.observations.front().prn == 14, "satellite preview carries a complete epoch");
                receivers.append(decoded.receiver);
            });
        Ppk::RawSatelliteEpoch preview;
        preview.unixSeconds = 1700000000;
        preview.observations.emplace_back().prn = 14;
        for (int receiver : {1, 1, 2}) {
            preview.receiver = receiver;
            SkyRuntimeEpsilonContextTestAccess::deliverFpgaObservation(runtime, preview);
        }
        QCoreApplication::processEvents();
        QObject::disconnect(connection);
        require(receivers == QList<int>{1, 2}, "preview works without recording and is limited per receiver");
    }

    CommandMessage record;
    record.command_id = CommandId::StartRecording;
    record.payload = QJsonDocument(calibrationSnapshot()).toJson(QJsonDocument::Compact);
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok &&
            runtime.currentStatus().recording_state == 1, "start a formal PPK session");
    const auto file = Ppk::ObservationStore::filename(
        SkyRuntimeStorageFailureTestAccess::recorder(runtime).sessionDirectory());
    if (directEpsilon) {
        waitUntil([&] { return QFileInfo(file).size() > 0; }, "direct EPSILON produces PPK observations");
    } else {
        if (!relay) {
            require(reportedDevice(runtime, SkyDeviceId::Epsilon).state == DeviceState::Disabled,
                    "direct EPSILON is disabled in the bypass scenario");
            connectDevice(SkyDeviceId::Fpga);
        }
        Ppk::RawSatelliteEpoch epoch;
        epoch.unixSeconds = static_cast<quint32>(QDateTime::currentSecsSinceEpoch());
        epoch.hostTimestampUs = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
        epoch.receiver = 1;
        Ppk::RawSatelliteObservation observation;
        observation.system = 1;
        observation.prn = 7;
        observation.pseudoRangeM = 23456789.0;
        epoch.observations.push_back(observation);
        SkyRuntimeEpsilonContextTestAccess::deliverFpgaObservation(runtime, epoch);
        QCoreApplication::processEvents();
    }

    record.command_id = CommandId::StopRecording;
    record.payload.clear();
    require(runtime.executeCommand(record).ack.error_code == CommandErrorCode::Ok &&
            runtime.currentStatus().recording_state == 0, "stop the PPK session cleanly");
    if (relay || directEpsilon) {
        quint8 firstPrn = 0;
        const auto result = Ppk::ObservationStore::read(file, [&](const Ppk::RawSatelliteEpoch& epoch) {
            if (!epoch.observations.empty() && !firstPrn) firstPrn = epoch.observations.front().prn;
            return true;
        });
        require(result.success && result.epochs > 0 && firstPrn == (relay ? 7 : 1),
                "PPK file contains decoded observations from the active source");
    } else {
        require(QFileInfo(file).size() == 0, "FPGA observations cannot enter a direct PPK session");
    }
    runtime.stop();
}

static void batchedCalibrationFeaturesTest()
{
    QTemporaryDir root;
    SkyRuntimeOptions options;
    options.config_path = root.filePath("sky_config.json");
    options.recording_directory = root.path();
    options.telemetry_tcp_port = 0;
    auto config = SkyConfig::defaults();
    config.telemetry.basic_rate_hz = 50.0;
    config.telemetry.waveform_rate_hz = 100.0;
    require(config.saveToFile(options.config_path), "save isolated calibration configuration");
    SkyRuntime runtime(options);
    require(runtime.start(), "start calibration batch fixture");
    require(SkyRuntimeEpsilonContextTestAccess::telemetryTimerTypes(runtime),
            "only sub-20 ms telemetry uses high precision, including the Win32 20 ms boundary");
    const auto run = QUuid::createUuid().toString(QUuid::WithoutBraces);
    DeviceOperationRequest request;
    request.request_id = 1;
    request.device_id = SkyDeviceId::Fpga;
    request.operation = DeviceOperation::FpgaControl;
    request.payload = FpgaRemote::encodeControl(
        {{"op", "calibration_waves"}, {"run", run}, {"wavelength", 816}, {"enabled", true}});
    CommandMessage command;
    command.command_id = CommandId::DeviceOperation;
    command.command_seq = 1;
    command.payload = TelemetryCodec::serializeDeviceOperationRequest(request);
    bool started = false;
    runtime.submitCommand(command, [&](const SkyCommandResult& result) {
        require(result.ack.error_code == CommandErrorCode::Ok, "start calibration evidence via FPGA command");
        started = true;
    });
    waitUntil([&] { return started; }, "calibration acquisition is armed");
    auto* manager = runtime.findChild<SkyDeviceManager*>();
    require(manager && !SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime),
            "empty calibration feature batch has no timer");

    FpgaWave::CompletedStream stream;
    stream.source = 0x31;
    stream.message = 0x1001;
    stream.complete = true;
    stream.totalPoints = 1;
    stream.timestamp = 1;
    stream.dliaPoints.resize(1);
    stream.normalizedFeature.emplace();
    stream.normalizedFeature->peak = 2.5;
    stream.normalizedFeature->peakIndex = 0;
    stream.normalizedFeature->validPoints = 1;
    constexpr quint64 hostTime = 1700000000000000ULL;
    const auto feature = FpgaRemote::encodeCycleFeatureObject(hostTime, stream);
    require(!feature.isEmpty() && QJsonDocument(feature).toJson(QJsonDocument::Compact)
            == FpgaRemote::encodeCycleFeature(hostTime, stream), "object encoder preserves the cycle feature wire payload");

    const auto deliver = [&](quint32 first, quint32 last) {
        std::thread producer([&] {
            for (quint32 cycle = first; cycle <= last; ++cycle) {
                stream.cycleId = cycle;
                emit manager->fpgaHarmonicCycleReady(hostTime, stream);
            }
        });
        producer.join();
    };
    QVector<quint32> received;
    QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady, manager, [&](MsgType type, const QByteArray& payload) {
        if (type != MsgType::FpgaCycleFeature) return;
        quint64 host = 0;
        FpgaWave::CompletedStream parsed;
        require(FpgaRemote::parseCycleFeature(payload, host, parsed) && host == hostTime
                && parsed.calibrationWave.value("run").toString() == run,
                "batched calibration feature retains its evidence reference");
        received.append(parsed.cycleId);
        require(parsed.featureSequence == quint64(received.size()), "batched feature sequences stay contiguous");
        if (received.size() == 1) deliver(3, 3);
    });
    deliver(1, 2);
    require(!SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime),
            "worker queues activation on the runtime thread");
    waitUntil([&] {
        return received.size() == 3 && !SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime);
    }, "feature pushed during a drain is sent before the timer stops");
    deliver(4, 4);
    waitUntil([&] {
        return received.size() == 4 && !SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime);
    }, "an idle batch wakes and sends the last feature");
    require(received == QVector<quint32>({1, 2, 3, 4}), "calibration features arrive once and in order");
    deliver(5, 5);
    require(received.size() == 4 && !SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime),
            "calibration tail is queued without waiting for the batch timer");
    runtime.stop();
    require(received == QVector<quint32>({1, 2, 3, 4, 5}),
            "stopping synchronously sends the queued calibration tail");
}

static void relayFeatureTailTest()
{
    QTemporaryDir root;
    SkyRuntimeOptions options;
    options.config_path = root.filePath("sky_config.json");
    options.telemetry_host = QStringLiteral("127.0.0.1");
    options.telemetry_tcp_port = 0;
    auto config = SkyConfig::defaults();
    config.sensor_transport_path = SensorTransportPath::FpgaRelay;
    config.fpga.enabled = true;
    require(config.saveToFile(options.config_path), "save isolated FPGA relay configuration");
    SkyRuntime runtime(options);
    quint16 telemetryPort = 0;
    bool accepted = false;
    QObject::connect(&runtime, &SkyRuntime::logRecord, [&](const LogRecord& record) {
        const auto event = record.fields.value("event").toString();
        if (event == "telemetry_tcp_server_listening") telemetryPort = record.fields.value("local_port").toUInt();
        if (event == "telemetry_tcp_client_connected") accepted = true;
    });
    require(runtime.start() && telemetryPort, "start FPGA relay with a TCP link");
    QTcpSocket radio;
    radio.connectToHost(QHostAddress::LocalHost, telemetryPort);
    waitUntil([&] { return accepted; }, "connect the FPGA relay tail receiver");

    QVector<QByteArray> sent;
    QObject::connect(&runtime, &SkyRuntime::telemetryFrameReady, &radio, [&](MsgType type, const QByteArray& payload) {
        if (type == MsgType::FpgaCycleFeature) sent.append(payload);
    });
    auto* manager = runtime.findChild<SkyDeviceManager*>();
    require(manager, "relay runtime exposes the FPGA source");
    FpgaWave::CompletedStream stream;
    stream.totalPoints = 1;
    stream.timestamp = 1;
    stream.normalizedFeature.emplace();
    stream.normalizedFeature->peak = 2.5;
    stream.normalizedFeature->peakIndex = 0;
    stream.normalizedFeature->validPoints = 1;
    constexpr quint64 hostTime = 1700000000000000ULL;
    for (const quint16 channel : {0x31, 0x30}) {
        stream.source = channel;
        stream.cycleId = channel;
        emit manager->fpgaHarmonicCycleReady(hostTime, stream);
    }
    require(sent.isEmpty() && !SkyRuntimeEpsilonContextTestAccess::featureBatchActive(runtime),
            "both latest channels are waiting for the feature timer");
    runtime.stop();
    require(sent.size() == 2, "stopping synchronously sends both latest channels");
    QString streamId;
    for (qsizetype i = 0; i < sent.size(); ++i) {
        FpgaWave::CompletedStream parsed;
        quint64 host = 0;
        const bool parsedOk = FpgaRemote::parseCycleFeature(sent.at(i), host, parsed);
        require(parsedOk && host == hostTime
                && parsed.source == 0x30 + i && parsed.cycleId == parsed.source
                && parsed.featureSequence == quint64(i + 1) && !parsed.featureStreamId.isEmpty(),
                "relay tail uses channel order, contiguous sequences and the original feature fields");
        if (i == 0) streamId = parsed.featureStreamId;
        require(parsed.featureStreamId == streamId, "both relay channels keep the same stream ID");
    }
    TelemetryCodec codec;
    QVector<QByteArray> received;
    waitUntil([&] {
        for (const auto& frame : codec.feedBytes(radio.readAll())) {
            if (frame.type == MsgType::FpgaCycleFeature) received.append(frame.payload);
        }
        return radio.state() == QAbstractSocket::UnconnectedState;
    }, "relay TCP link closes after transmitting the shutdown tail");
    require(received == sent, "TCP peer receives both relay tails in order");
}

static void lazyTcpWaveformTest()
{
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "listen for Wave TCP fixture");
    SkyDeviceManager manager;
    auto config = SkyConfig::defaults();
    config.sensor_transport_path = SensorTransportPath::DirectDevices;
    config.wave_tcp.enabled = true;
    config.wave_tcp.host = QStringLiteral("127.0.0.1");
    config.wave_tcp.port = server.serverPort();
    manager.loadConfig(config);
    require(manager.connectDevice(SkyDeviceId::WaveTcp), "connect Wave TCP fixture");
    waitUntil([&] {
        return server.hasPendingConnections() && manager.status(SkyDeviceId::WaveTcp).state == DeviceState::Connected;
    }, "Wave TCP fixture established");
    auto* peer = server.nextPendingConnection();
    const auto payloadWithHeader = [](const QVector<float>& samples) {
        QByteArray bytes(4 + samples.size() * 4, Qt::Uninitialized);
        qToLittleEndian<quint32>(quint32(samples.size() * 4), bytes.data());
        for (qsizetype i = 0; i < samples.size(); ++i) {
            quint32 bits;
            std::memcpy(&bits, &samples.at(i), sizeof(bits));
            qToLittleEndian(bits, bytes.data() + 4 + i * 4);
        }
        return bytes;
    };
    const QVector<float> harmonic{-0.5f, 0.25f, 1.25f, 2.0f, 1.75f, 0.5f};
    const auto harmonicBytes = payloadWithHeader(harmonic);
    const QVector<float> raw{-4.5f, 3.25f, 12.0f};
    const QVector<float> nextRaw{0.25f, -2.0f, 0.75f, 1.125f};
    const auto third = payloadWithHeader(nextRaw) + harmonicBytes;
    const auto batch = payloadWithHeader({1, 2, 3}) + harmonicBytes
        + payloadWithHeader(raw) + harmonicBytes + third.left(7);
    require(peer->write(batch) == batch.size(), "send two Wave TCP frames and a partial tail");
    waitUntil([&] { return manager.status(SkyDeviceId::WaveTcp).rx_count == 2; }, "receive complete frames from TCP batch");
    require(SkyRuntimeEpsilonContextTestAccess::rawDecodePending(manager) && manager.latestWaveform() == harmonic,
            "harmonic samples are available while raw samples remain encoded");
    require(manager.latestRawWaveform() == raw && !SkyRuntimeEpsilonContextTestAccess::rawDecodePending(manager)
            && manager.latestRawWaveform() == raw, "first raw read decodes the latest frame and caches the result");
    require(peer->write(third.mid(7)) == third.size() - 7, "finish the buffered third Wave TCP frame");
    waitUntil([&] { return manager.status(SkyDeviceId::WaveTcp).rx_count == 3; }, "batch compaction preserves the partial frame");
    require(SkyRuntimeEpsilonContextTestAccess::rawDecodePending(manager) && manager.latestRawWaveform() == nextRaw,
            "new frame replaces cached samples without changing decoded values");
    manager.disconnectDevice(SkyDeviceId::WaveTcp);
    require(manager.latestRawWaveform().isEmpty(), "disconnect invalidates raw waveform cache");
}

static void airborneWaterPreviewTest()
{
    QTemporaryDir root;
    SkyRuntimeOptions options;
    options.config_path = root.filePath("sky_config.json");
    options.telemetry_tcp_port = 0;
    options.simulate_data = true;
    auto config = SkyConfig::defaults();
    config.sensor_transport_path = SensorTransportPath::FpgaRelay;
    config.fpga.enabled = true;
    config.telemetry.feature_rate_hz = 5;
    require(config.saveToFile(options.config_path), "save 5 Hz feature rate");
    SkyRuntime runtime(options);
    require(runtime.start(), "start airborne feature timer");
    const auto file = [](int wave, double slope, char hashDigit) {
        auto run = calibrationSnapshot()["runtime"].toObject();
        const auto key = QString::number(wave);
        auto lane = run["channels"].toObject()[key].toObject();
        lane["unit"] = WaterCalibrationUnits::integratedColumn;
        lane["a"] = slope;
        run["channels"] = QJsonObject{{key,lane}};
        run["wavelength_nm"] = wave;
        run["file_sha256"] = QString(64,QLatin1Char(hashDigit));
        run["temperature_pressure_factor"] = 1.0;
        run.remove("sha256");
        run["sha256"] = QString::fromLatin1(Session::runtimeCalibrationDigest(run));
        return run;
    };
    auto parameters = file(816, 10, 'a');
    parameters["companion"] = file(1368, 0.25, 'b');
    parameters.remove("sha256");
    parameters["sha256"] = QString::fromLatin1(Session::runtimeCalibrationDigest(parameters));
    CommandMessage command;
    command.command_id = CommandId::SetWaterCalibration;
    auto oldFile = file(816, 1, 'c');
    auto column = oldFile["channels"].toObject()["816"].toObject();
    column["unit"] = "ppmv";
    oldFile["channels"] = QJsonObject{{"816", column}};
    oldFile.remove("sha256");
    oldFile["sha256"] = QString::fromLatin1(Session::runtimeCalibrationDigest(oldFile));
    command.payload = QJsonDocument(oldFile).toJson(QJsonDocument::Compact);
    require(runtime.executeCommand(command).ack.error_code == CommandErrorCode::InvalidPayload,
            "Sky rejects a legacy column model for live preview");
    auto legacySnapshot = calibrationSnapshot();
    legacySnapshot["file_sha256"] = oldFile["file_sha256"];
    legacySnapshot["runtime"] = oldFile;
    require(Session::validateSessionRuntimeSnapshot(legacySnapshot).isEmpty(), "archived ppmv snapshots are readable");
    QString legacyError;
    require(!SkyRuntimeStorageFailureTestAccess::recorder(runtime).setCalibrationSnapshot(legacySnapshot, &legacyError),
            "a legacy column model cannot start a new recording");
    command.payload = QJsonDocument(parameters).toJson(QJsonDocument::Compact);
    require(runtime.executeCommand(command).ack.error_code==CommandErrorCode::Ok, "Sky accepts paired preview parameters");
    auto* manager=runtime.findChild<SkyDeviceManager*>();
    require(manager, "Sky has a measurement source");
    QMap<int,double> observed;
    QVector<qint64> arrivals;
    QElapsedTimer clock;
    clock.start();
    QObject::connect(&runtime,&SkyRuntime::telemetryFrameReady,[&](MsgType type,const QByteArray& payload){
        if(type!=MsgType::FpgaCycleFeature) return;
        FpgaWave::CompletedStream frame;
        quint64 time=0;
        require(FpgaRemote::parseCycleFeature(payload,time,frame) && time==1700000000000000ULL,
                "preview carries the airborne acquisition time before any navigation fix");
        require(frame.waterFileSha==QString(64,frame.source==0x31 ? 'a' : 'b'),"preview identifies the channel's own file");
        arrivals.append(clock.elapsed());
        require(frame.featureSequence == quint64(arrivals.size()), "published feature sequences are contiguous");
        observed[frame.source]=frame.waterIntegral;
    });
    for (int channel : {0x30,0x31}) {
        FpgaWave::CompletedStream frame;
        frame.source=channel;
        frame.totalPoints=3;
        frame.normalizedFeature.emplace();
        frame.normalizedFeature->peak=2;
        frame.normalizedFeature->peakIndex=1;
        frame.normalizedFeature->validPoints=3;
        for (int i = 0; i < 20; ++i) {
            frame.cycleId = i;
            emit manager->fpgaHarmonicCycleReady(1700000000000000ULL,frame);
        }
    }
    waitUntil([&]{return observed.size()==2;},"Sky reports both results before recording starts");
    require(arrivals.size() == 2 && arrivals.last() - arrivals.first() >= 150,
            "5 Hz is a shared reporting budget across both DLIA channels");
    require(observed[0x30]==0.5 && observed[0x31]==20, "distinct onboard coefficients produce both integrals");
}

static void sessionLogFailureContextTest()
{
    QTemporaryDir directory;
    require(directory.isValid(), "session log failure fixture directory");
    const auto configPath = directory.filePath(QStringLiteral("sky.json"));
    require(SkyConfig::defaults().saveToFile(configPath), "save session log failure config");
    QVector<LogRecord> failures;
    QMutex failuresMutex;
    VaporView::LogService logs(QStringLiteral("SkySessionLogFailureTest"), nullptr,
                               directory.path(), directory.path());
    SkyRuntimeOptions options;
    options.config_path = configPath;
    options.telemetry_tcp_port = 0;
    options.simulate_data = true;
    SkyRuntime runtime(options);
    // The constructor installs the session log sink. Starting the devices would
    // also produce unrelated log writes while this test holds a file closed.
    auto& recorder = SkyRuntimeStorageFailureTestAccess::recorder(runtime);
    QString error;
    require(recorder.start(directory.path(), QStringLiteral("session-log-test"), 0, &error),
            "start isolated session for log failure test");
    const QString session = recorder.sessionDirectory();
    require(!session.isEmpty(), "session log failure fixture has a session");
    QObject::connect(&logs, &VaporView::LogService::recordPublished, &runtime,
                     [&](const LogRecord& record) {
        if (record.fields.value(QStringLiteral("event")) == QStringLiteral("sky_session_log_append_failed")) {
            QMutexLocker locker(&failuresMutex);
            failures.push_back(record);
        }
    }, Qt::DirectConnection);

    for (int scenario = 0; scenario < 3; ++scenario) {
        const bool eventFile = scenario == 0;
        const QString id = QStringLiteral("session-log-failure-%1").arg(scenario);
        const QString recordSession = scenario == 2 ? QString() : session;
        SkyRuntimeStorageFailureTestAccess::closeLog(runtime, eventFile);
        qsizetype previous = 0;
        {
            QMutexLocker locker(&failuresMutex);
            previous = failures.size();
        }
        logs.publish(eventFile ? LogLevel::Info : LogLevel::Warning,
                     QStringLiteral("SkyCore"), QStringLiteral("test.session"),
                     QStringLiteral("session log failure fixture"), {}, id, recordSession);
        QCoreApplication::processEvents();
        QVector<LogRecord> observed;
        {
            QMutexLocker locker(&failuresMutex);
            observed = failures;
        }
        if (observed.size() != previous + 1) {
            std::fprintf(stderr, "scenario=%d previous=%lld current=%lld expected_id=%s\n",
                         scenario, static_cast<long long>(previous), static_cast<long long>(observed.size()),
                         qPrintable(id));
            for (qsizetype index = previous; index < observed.size(); ++index) {
                const auto& record = observed.at(index);
                std::fprintf(stderr, "diagnostic[%lld] correlation_id=%s session_id=%s source=%s category=%s event=%s thread_id=%llu\n",
                             static_cast<long long>(index), qPrintable(record.correlation_id),
                             qPrintable(record.session_id), qPrintable(record.source), qPrintable(record.category),
                             qPrintable(record.fields.value(QStringLiteral("event")).toString()),
                             static_cast<unsigned long long>(record.thread_id));
            }
        }
        require(observed.size() == previous + 1, "one diagnostic and no recursive sink failure");
        const auto& failure = observed.last();
        require(failure.correlation_id == id && failure.session_id == recordSession &&
                    failure.fields.value(QStringLiteral("session_sink_failure")).toBool() &&
                    failure.fields.value(QStringLiteral("event_ok")).toBool() == !eventFile &&
                    failure.fields.value(QStringLiteral("error_ok")).toBool() == eventFile,
                "session sink diagnostic retains context and actual failing file");
        require(SkyRuntimeStorageFailureTestAccess::reopenLog(runtime, eventFile),
                "restore isolated session log file");
    }
    require(runtime.stopRecording(&error), "stop isolated session after log failure test");
    runtime.stop();
}

static void storageFailureContextTest(bool stale, bool writerFailure = false, bool stopBeforeRecovery = false)
{
    QTemporaryDir directory; require(directory.isValid(), "storage failure fixture directory");
    auto config = SkyConfig::defaults();
    const auto configPath = directory.filePath("sky.json");
    require(config.saveToFile(configPath), "save storage failure configuration");
    SkyRuntimeOptions options; options.config_path = configPath; options.telemetry_tcp_port = 0;
    options.simulate_fpga = true;
    SkyRuntime runtime(options);
    auto storage = std::make_shared<FailingRecordingStorage>();
    SkyRuntimeStorageFailureTestAccess::storage(runtime, storage);
    QVector<LogRecord> records;
    QObject::connect(&runtime, &SkyRuntime::logRecord, [&records](const LogRecord& record) { records.push_back(record); });
    require(runtime.start(), "start storage failure runtime");
    require(runtime.connectDevice(SkyDeviceId::Fpga), "connect storage failure simulator");
    // The ready status can arrive before the backend releases its connect request.
    waitUntil([&] {
        for (const auto& record : records)
            if (record.fields.value("event") == "fpga_async_connection_result")
                return record.fields.value("result_code", -1).toInt() == int(CommandErrorCode::Ok);
        return false;
    }, "storage failure fixture completes the FPGA connection");
    QString error;
    auto& recorder = SkyRuntimeStorageFailureTestAccess::recorder(runtime);
    const auto snapshot = calibrationSnapshot();
    const bool snapshotValid = recorder.setCalibrationSnapshot(snapshot, &error);
    require(snapshotValid, qPrintable(error));
    const bool sessionStarted = runtime.startRecording(&error);
    require(sessionStarted, qPrintable(error));
    const QString failedSession = recorder.sessionDirectory();
    if (writerFailure) {
        const QString waveformFile = SkyRuntimeStorageFailureTestAccess::waveformFileName(runtime);
        require(!waveformFile.isEmpty(), "waveform failure target is configured");
        storage->setFailWriteFile(waveformFile);
    }
    storage->failWrites = true;
    const quint64 now = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
    if (writerFailure) {
        FpgaWave::CompletedStream stream;
        stream.source = 0x30; stream.message = 0x1001; stream.schema = 2; stream.format = 0;
        stream.totalPoints = 1; stream.bytesPerPoint = 8; stream.rate = 10000; stream.complete = true;
        FpgaWave::CompletedStream::DliaPoint point; point.hasHarmonics = true;
        stream.dliaPoints.append(point);
        require(recorder.recordFpgaHarmonics(now, stream), "writer accepts waveform before short write");
        QElapsedTimer clock; clock.start();
        while (!recorder.storageFailed() && clock.elapsed() < 10000) QThread::msleep(1);
    } else {
        WaveformFeature feature; feature.host_time_us = now;
        recorder.recordWaveformFeature(feature);
    }
    require(recorder.storageFailed(), "real short write marks storage failure");
    if (writerFailure) require(storage->shortWriteObserved.load(), "waveform write was shortened");
    storage->failWrites = false;
    if (stale) {
        runtime.stopRecording(&error);
        error.clear();
        const bool newSnapshotValid = recorder.setCalibrationSnapshot(snapshot, &error);
        require(newSnapshotValid, qPrintable(error));
        const bool newSessionStarted = runtime.startRecording(&error);
        require(newSessionStarted, qPrintable(error));
        const QString newSession = recorder.sessionDirectory();
        require(newSession != failedSession, "new session uses another directory");
        waitUntil([&] {
            for (const auto& r : records) if (r.fields.value("event") == "recording_data_write_failed") return true;
            return false;
        }, "queued old failure observed");
        require(recorder.isRecording() && recorder.sessionDirectory() == newSession,
                "old queued failure does not stop or pause new session");
        for (const auto& r : records) {
            if (r.fields.value("event") == "recording_data_write_failed")
                require(r.session_id == failedSession && !r.correlation_id.isEmpty(), "old failure keeps old context");
            require(r.fields.value("event") != "fpga_recording_storage_failed", "old callback never recovers new session");
        }
        runtime.stopRecording(&error);
    } else {
        if (stopBeforeRecovery) {
            require(!runtime.stopRecording(&error), "failed session stops as incomplete");
            require(!recorder.isRecording() && !recorder.isPaused(), "failed session is closed before recovery");
        }
        require(QMetaObject::invokeMethod(&runtime, "sendTelemetryStatus", Qt::DirectConnection), "timer runs before queued failure");
        waitUntil([&] {
            bool failed = false, finished = false;
            for (const auto& r : records) {
                failed |= r.fields.value("event") == "recording_data_write_failed";
                finished |= r.fields.value("event") == "fpga_storage_recovery_finished";
            }
            return failed && finished;
        }, "storage recovery callback completed");
        QString id; int stages = 0;
        for (const auto& r : records) {
            const auto event = r.fields.value("event").toString();
            if (event != "recording_data_write_failed" && event != "fpga_recording_storage_failed" &&
                event != "fpga_worker_started" && event != "fpga_storage_recovery_finished") continue;
            if (event == "fpga_worker_started" && r.session_id != failedSession) continue;
            if (stopBeforeRecovery && event == "fpga_recording_storage_failed")
                require(r.message.contains(QStringLiteral("会话已结束")) && !r.message.contains(QStringLiteral("会话已暂停")),
                        "recovery describes the already closed session accurately");
            if (id.isEmpty()) id = r.correlation_id;
            require(!id.isEmpty() && r.correlation_id == id && r.session_id == failedSession,
                    "failure, worker and callback retain one session context");
            ++stages;
        }
        require(stages >= 4, "all storage recovery stages observed");
        if (!stopBeforeRecovery) runtime.stopRecording(&error);
    }
    runtime.stop();
}

static void usbSerialPortTest()
{
    using namespace VaporView::SkySerialPorts;
    const QList<QPair<QString, QString>> devices = {
        {"COM12", "USB"}, {"COM3", "FTDIBUS"}, {"COM1", "ACPI"}, {"COM7", "PCI"},
        {"COM8", "F1709_ENUM"}, {"COM50", "ROOT"}, {"COM51", "COM0COM"}
    };
    QStringList ports;
    for (const auto& [port, enumerator] : devices)
        if (isUsbEnumerator(enumerator)) ports.append(port);
    require(sortedUnique(ports) == QStringList{"COM3", "COM12"}, "only USB and FTDI ports are advertised");
    require(isUsbEnumerator("usb") && isUsbEnumerator("FtdiBus"), "PnP enumerators are case insensitive");
    require(sortedUnique({"COM12", "COM2", "COM10", "COM2"}) == QStringList{"COM2", "COM10", "COM12"},
            "COM ports are unique and sorted numerically");
    require(sortedUnique({"Zebra", "", "alpha", "COM3"}) == QStringList{"COM3", "alpha", "Zebra"},
            "nonempty device paths follow COM ports in case insensitive order");
}

int main(int argc,char **argv)
{
    QCoreApplication app(argc,argv);
    if (app.arguments().contains("--epsilon-mailbox")) {
        fpgaEpsilonTest(true);
        fpgaEpsilonTest(false);
        return 0;
    }
    usbSerialPortTest();
    ai8FaultStatusTest();
    if (app.arguments().contains("--ai8-fault-status")) return 0;
    if (app.arguments().contains("--storage-failure-context")) {
        sessionLogFailureContextTest();
        storageFailureContextTest(false);
        storageFailureContextTest(true);
        storageFailureContextTest(false, true);
        storageFailureContextTest(false, false, true);
        return 0;
    }
    if (!app.arguments().contains("--discovery-only")) {
        batchedCalibrationFeaturesTest();
        relayFeatureTailTest();
        lazyTcpWaveformTest();
        airborneWaterPreviewTest();
        tcpSensorThrottleTest();
        tcpBackpressureTest();
        tcpStatusThrottleTest();
        bunchedWaveformPreviewsTest();
        fpgaAi8PageTest(FpgaSimulatorFirmware::HistoricalExtensions);
        fpgaAi8PageTest(FpgaSimulatorFirmware::Rd105Integrated);
        fpgaAi8PageTest(FpgaSimulatorFirmware::SkySimulation);
        fpgaAi8PageTest(FpgaSimulatorFirmware::SkySimulation, Ai8Startup::DirectSimulation);
        fpgaAi8PageTest(FpgaSimulatorFirmware::SkySimulation, Ai8Startup::SavedRelaySimulation);
        skySimulationNativeAdc1To1Test();
        fpgaAutoSaveTest();
        firstStartFpgaTest();
        directStandbyTest();
        remoteRecordingSelectionTest();
        ppkObservationRoutingTest(SensorTransportPath::DirectDevices, false);
        ppkObservationRoutingTest(SensorTransportPath::FpgaRelay, false);
        ppkObservationRoutingTest(SensorTransportPath::DirectDevices, true);
        asyncConnectionLogTest();
    }
    QTemporaryDir directory; require(directory.isValid(),"isolated config directory");
    auto config=SkyConfig::defaults(); config.fpga.enabled=true; config.fpga.locator="mock";
    const bool discoveryOnly=app.arguments().contains("--discovery-only");
    config.sensor_transport_path=discoveryOnly ? SensorTransportPath::DirectDevices : SensorTransportPath::FpgaRelay;
    config.epsilon_rtcm.enabled=true; config.epsilon_rtcm.forward_port="FORBIDDEN_DIRECT_SERIAL";
    auto file=directory.filePath("sky.json"); require(config.saveToFile(file),"save FPGA deployment configuration");
    SkyRuntimeOptions options; options.config_path=file; options.telemetry_tcp_port=0;
    SkyRuntime runtime(options);
    quint16 telemetryPort=0;int connectedPeers=0,disconnectedPeers=0;
    QObject::connect(&runtime,&SkyRuntime::logRecord,[&](const LogRecord& record) {
        const QString event=record.fields.value("event").toString();
        if(event=="telemetry_tcp_server_listening") telemetryPort=quint16(record.fields.value("local_port").toUInt());
        if(event=="telemetry_tcp_client_connected") ++connectedPeers;
        if(event=="telemetry_tcp_client_disconnected") ++disconnectedPeers;
    });
    auto mock=std::make_unique<ScriptedTransport>();auto *wire=mock.get();
    mock->regs[0x6004]=mock->regs[0x6404]=1;
    std::vector<std::uint8_t> pressure;append16(pressure,1);append16(pressure,1);append16(pressure,0x12);
    pressure.push_back(7);pressure.push_back(4);append32(pressure,101459000);
    const auto sensor=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,99,0x40,0x1100,pressure,true,3,100000000,0);
    mock->sensorWire=QByteArray(reinterpret_cast<const char*>(sensor.data()),qsizetype(sensor.size()));
    std::vector<std::uint8_t> humidity;append16(humidity,1);append16(humidity,3);
    for(auto entry:{std::pair<quint16,quint32>{0x10,22000},{0x11,33000}}) {
        append16(humidity,entry.first);humidity.push_back(entry.first==0x10?7:3);humidity.push_back(4);append32(humidity,entry.second);
    }
    append16(humidity,1);humidity.push_back(3);humidity.push_back(4);append32(humidity,0);
    const auto sht=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,100,0x44,0x1100,humidity,true,3,100000000,0);
    mock->sensorWire.append(reinterpret_cast<const char*>(sht.data()),qsizetype(sht.size()));
    bool internalReceived=false;
    bool pressureReceived=false,fpgaSensorReceived=false;
    QObject::connect(&runtime,&SkyRuntime::telemetryFrameReady,[&](MsgType type,const QByteArray& bytes) {
        if(type==MsgType::TelemetryBasic) { TelemetryBasic data;
            if(TelemetryCodec::parseBasicTelemetry(bytes,data)) require(!(data.validity_flags&(BasicHasTemperature|BasicHasHumidity)),"SHT45 never becomes environmental HC2A telemetry");
            if(TelemetryCodec::parseBasicTelemetry(bytes,data) && (data.validity_flags&BasicHasPressure))
                pressureReceived=std::abs(data.pressure_hpa-1014.59)<0.02;
        } else if(type==MsgType::FpgaSensor) { FpgaSensor::Reading reading;
            if(FpgaRemote::parseSensor(bytes,reading)) {
                fpgaSensorReceived |= reading.source==0x40 && reading.pressurePa.has_value();
                internalReceived |= reading.source==0x44 && reading.temperatureC && reading.humidityPct;
            }
        }
    });
    runtime.setFpgaTransportForTesting(std::move(mock));
    require(runtime.start(),"start FPGA-only SkyCore");
    if(!discoveryOnly) {
        require(runtime.connectDevice(SkyDeviceId::Fpga),"connect scripted FPGA");
        waitUntil([&]{return runtime.currentFpgaStatus().value("ready").toBool();},"Sky FPGA handshake ready");
        require(runtime.currentFpgaStatus().value("locator")=="mock" && runtime.currentFpgaStatus().value("usb").isObject(),
                "remote calibration receives stable USB connection identity");
    }
    DeviceOperationRequest discoveryRequest;discoveryRequest.request_id=100;discoveryRequest.device_id=SkyDeviceId::Fpga;
    discoveryRequest.operation=DeviceOperation::FpgaControl;discoveryRequest.payload=FpgaRemote::encodeControl({{"op","discover"}});
    CommandMessage discoveryCommand;discoveryCommand.command_id=CommandId::DeviceOperation;discoveryCommand.command_seq=100;
    discoveryCommand.payload=TelemetryCodec::serializeDeviceOperationRequest(discoveryRequest);
    bool discoveryCompleted=false;
    runtime.submitCommand(discoveryCommand,[&](const SkyCommandResult& result) {
        QJsonObject status;
        require(result.ack.error_code==CommandErrorCode::Ok && FpgaRemote::parseStatus(result.device_operation_response.payload,status),"runtime serializes USB discovery response");
        const auto devices=status.value("usb_discovery").toObject().value("devices").toArray();
        require(devices.size()==1 && devices.first().toObject().value("locator").toString()=="mock","runtime preserves Sky USB candidates");
        discoveryCompleted=true;
    },"discovery-client");
    waitUntil([&]{return discoveryCompleted;},"runtime discovery completed");
    if(discoveryOnly) {
        require(wire->openCount.load()==0 && wire->commands.isEmpty(),"runtime discovery never opens USB or sends VLP1");
        require(!runtime.currentFpgaStatus().contains("usb_discovery"),"device paths are absent from periodic Sky status");
        runtime.stop();return 0;
    }
    SkyRuntimeEpsilonContextTestAccess::rawGnssFallback(runtime);
    require(wire->openCount.load()==1,"explicit connection opens one USB receive loop");
    DeviceOperationRequest operation;operation.request_id=7;operation.device_id=SkyDeviceId::Fpga;operation.operation=DeviceOperation::FpgaControl;
    operation.payload=FpgaRemote::encodeControl({{"op","temperature"},{"celsius",26.0}});
    CommandMessage command;command.command_id=CommandId::DeviceOperation;command.command_seq=12;
    command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    int completions=0;
    auto finished=[&](const SkyCommandResult& result) {
        require(result.ack.error_code==CommandErrorCode::Ok,"temperature readback succeeds");
        require(result.device_operation_response.request_id==7,"logical request ID retained");++completions;
    };
    runtime.submitCommand(command,finished,"ipc-A");
    auto retransmission=command;retransmission.command_seq=13;
    runtime.submitCommand(retransmission,[&](const SkyCommandResult& result) {
        require(result.ack.command_seq==13,"pending retransmission ACK uses its new sequence");finished(result);
    },"ipc-A");
    require(completions==0,"SkyCore ACK follows hardware final result");
    auto conflicting=operation;conflicting.payload=FpgaRemote::encodeControl({{"op","temperature"},{"celsius",27.0}});
    auto conflictCommand=command;conflictCommand.command_seq=14;
    conflictCommand.payload=TelemetryCodec::serializeDeviceOperationRequest(conflicting);
    int conflicts=0;
    auto conflict=[&](const SkyCommandResult& result) {
        require(result.ack.error_code==CommandErrorCode::InvalidPayload && result.ack.command_seq==14,
            "same request ID with changed payload rejected with current ACK sequence");++conflicts;
    };
    runtime.submitCommand(conflictCommand,conflict,"ipc-A");
    require(conflicts==1,"pending request payload conflicts are rejected before Busy handling");
    bool rejected=false;
    runtime.submitCommand(command,[&](const SkyCommandResult& result) {
        require(result.ack.error_code==CommandErrorCode::DeviceOperationBusy,"competing client scope receives Busy"); rejected=true;
    },"telemetry");
    require(rejected,"concurrent clients cannot submit second USB transaction");
    CommandMessage status;status.command_id=CommandId::RequestStatus;bool statusServed=false;
    runtime.submitCommand(status,[&](const SkyCommandResult& result){statusServed=result.ack.error_code==CommandErrorCode::Ok;});
    require(statusServed,"status stays responsive during hardware transaction");
    waitUntil([&]{return completions==2;},"duplicates complete from one operation");
    retransmission.command_seq=15;
    runtime.submitCommand(retransmission,[&](const SkyCommandResult& result) {
        require(result.ack.command_seq==15,"cached retransmission ACK uses latest sequence");finished(result);
    },"ipc-A");require(completions==3,"completed retry with new sequence reuses result cache");
    runtime.submitCommand(conflictCommand,conflict,"ipc-A");require(conflicts==2,"completed request ID cannot be reused with changed payload");
    require(wire->temperatureWrites.load()==1,"retransmitted requests do not repeat physical writes");
    waitUntil([&]{return pressureReceived && fpgaSensorReceived && internalReceived;},"FPGA pressure reaches both standardized telemetry and diagnostic sensor message");
    CommandErrorCode error;
    SkyDeviceManager manager;manager.loadConfig(config);
    auto selectionTransport=std::make_unique<ScriptedTransport>();auto *selectionWire=selectionTransport.get();
    manager.setFpgaTransportForTesting(std::move(selectionTransport));
    bool selectionConnected=false;
    manager.submitFpgaControl({{"op","connect"}},[&](CommandErrorCode code,QString,QJsonObject document) {
        require(code==CommandErrorCode::Ok&&document.value("ready").toBool(),"source selection test opens FPGA");selectionConnected=true;
    });
    waitUntil([&]{return selectionConnected;},"source selection FPGA ready");
    bool settingsApplied=false;
    manager.submitFpgaControl({{"op","sensor"},{"source",0x46},{"enabled",true},{"poll_ms",500}},[&](CommandErrorCode code,QString,QJsonObject) {
        require(code==CommandErrorCode::Ok&&manager.config().fpga.configuration.ai8.pollIntervalMs==500,
            "Sky configuration model retains confirmed AI8 polling for later source changes");settingsApplied=true;
    });
    waitUntil([&]{return settingsApplied;},"manager sensor configuration synchronized");
    config.fpga.configuration.ai8.pollIntervalMs=500;
    auto selected=config;selected.fpga.configuration.pressureSource=0x43;
    require(manager.applyConfig(selected).json.value("success").toBool(),"pressure source selection applies");
    require(manager.fpgaStatus().value("ready").toBool()&&selectionWire->openCount.load()==1&&
        manager.config().fpga.configuration.pressureSource==0x40,
        "legacy pressure selection is ignored and preserves the active FPGA USB session");
    auto rtcmConfig = manager.config();
    rtcmConfig.epsilon_rtcm.enabled = false;
    rtcmConfig.epsilon_rtcm.forward_port.clear();
    require(manager.applyConfig(rtcmConfig).json.value("success").toBool() &&
            !manager.receiveRtcmCorrectionData("rtcm", &error) && error == CommandErrorCode::ConfigInvalid,
            "FPGA requires a configured Sky RTCM port");
    rtcmConfig.epsilon_rtcm.enabled = true;
    rtcmConfig.epsilon_rtcm.forward_port = "SKY-COM1";
    rtcmConfig.epsilon_rtcm.baud_rate = 230400;
    require(manager.applyConfig(rtcmConfig).json.value("success").toBool() &&
            manager.fpgaStatus().value("ready").toBool() && selectionWire->openCount.load() == 1,
            "RTCM changes preserve FPGA acquisition");
    manager.setSimulateData(true);
    require(manager.receiveRtcmCorrectionData("rtcm", &error) && error == CommandErrorCode::Ok &&
            manager.rtcmCorrectionStats().chunks_received == 2 && manager.rtcmCorrectionStats().dropped_chunks == 1,
            "FPGA counts rejected and forwarded Sky RTCM chunks");
    CommandMessage readPorts;
    readPorts.command_id = CommandId::GetSkyConfig;
    readPorts.command_seq = 125;
    readPorts.correlation_id = "sky-ports";
    readPorts.config_result_context_requested = true;
    SkyCommandResult portsResult;
    runtime.submitCommand(readPorts, [&](const SkyCommandResult& result) { portsResult = result; }, "ipc-A");
    waitUntil([&] { return portsResult.send_sky_config; }, "GetSkyConfig returns a configuration");
    QJsonObject wireConfig;
    QString portCorrelation;
    quint16 portSequence = 0;
    require(TelemetryCodec::parseSkyConfigContext(portsResult.sky_config_context, wireConfig, portCorrelation, portSequence) &&
            wireConfig.take("available_serial_ports").isArray() && wireConfig == runtime.currentConfig().toJson() &&
            runtime.currentStatus().rtcm_forward_enabled, "Sky reports transient ports without changing configuration equality");
    require(!manager.connectDevice(SkyDeviceId::Epsilon,&error),"FPGA topology blocks direct sensor collector");
    require(telemetryPort!=0,"ephemeral telemetry port reported");
    QTcpSocket radio;TelemetryCodec radioCodec;int acknowledgements=0;
    QSet<quint16> radioConnectionSuccesses,radioConnectionFailures;
    bool radioHandshakeLogged = false;
    QObject::connect(&radio,&QTcpSocket::readyRead,[&] {
        for(const auto& frame:radioCodec.feedBytes(radio.readAll())) if(frame.type==MsgType::LogEvent) {
            LogRecord record;require(TelemetryCodec::parseLogRecord(frame.payload,record),"parse actual radio connection log");
            require(record.source=="SkyCore","FPGA diagnostic comes from SkyCore");
            const auto event = record.fields.value("event").toString();
            if (event == "fpga_operation_finished") {
                require(record.category == "device.fpga" && record.fields.value("fpga_op") == "connect" &&
                        record.correlation_id == "radio-fpga-connect" && record.level == LogLevel::Info &&
                        record.fields.contains("ack_error_code") && record.fields.value("ack_error_code").toUInt() == 0,
                        "only the FPGA connect operation result is forwarded with its correlation and result code");
                radioHandshakeLogged = true;
            } else if (event == "fpga_device_connection_result") {
                require(record.fields.contains("fpga_source") && !record.fields.value("device").toString().isEmpty() &&
                        !record.fields.value("reason_code").toString().isEmpty() &&
                        !record.fields.value("reason").toString().isEmpty(),
                        "FPGA device log carries source and diagnostic details");
                const auto source = quint16(record.fields.value("fpga_source").toUInt());
                if (record.fields.value("result") == "succeeded") radioConnectionSuccesses.insert(source);
                if (record.fields.value("result") == "failed") radioConnectionFailures.insert(source);
            } else {
                require(event == "fpga_firmware_event" || event == "fpga_raw_acquisition_result",
                        "unrelated log events are excluded from FPGA telemetry");
            }
        } else if(frame.type==MsgType::CommandAck) {
            CommandAck ack;require(TelemetryCodec::parseCommandAck(frame.payload,ack),"parse actual radio ACK");
            require(ack.error_code==CommandErrorCode::Ok,"reconnected radio request executes instead of conflicting with old cache");
            require(ack.command_seq==21,"actual radio ACK sequence retained");++acknowledgements;
        }
    });
    radio.connectToHost("127.0.0.1",telemetryPort);
    waitUntil([&]{return connectedPeers==1;},"radio connection accepted");
    operation.request_id=1;operation.payload=FpgaRemote::encodeControl({{"op","temperature"},{"celsius",28.0}});
    command.command_seq=21;command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    command.correlation_id = "radio-temperature";
    TelemetryCodec encoder;
    radio.write(encoder.encodeFrame(MsgType::Command,TelemetryCodec::serializeCommand(command),1,1));
    waitUntil([&]{return acknowledgements==1;},"first radio controller request completes");
    radio.disconnectFromHost();waitUntil([&]{return disconnectedPeers==1;},"radio disconnect resets stream generation");
    radioCodec.reset();radio.connectToHost("127.0.0.1",telemetryPort);
    waitUntil([&]{return connectedPeers==2;},"new radio controller connects");
    operation.payload=FpgaRemote::encodeControl({{"op","temperature"},{"celsius",29.0}});
    command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    radio.write(encoder.encodeFrame(MsgType::Command,TelemetryCodec::serializeCommand(command),1,1));
    waitUntil([&]{return acknowledgements==2;},"new link generation may restart logical request ID at one");
    require(wire->temperatureWrites.load()==3,"new link generation executes fresh request instead of cached previous controller result");
    operation.request_id=2;operation.payload=FpgaRemote::encodeControl({{"op","connect"},{"backend","auto"},{"locator","mock"}});
    command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    command.correlation_id = "radio-fpga-connect";
    radio.write(encoder.encodeFrame(MsgType::Command,TelemetryCodec::serializeCommand(command),1,1));
    waitUntil([&]{return acknowledgements==3&&radioHandshakeLogged&&radioConnectionSuccesses.contains(0x40)&&radioConnectionSuccesses.contains(0x44);},
        "unified FPGA reconnect sends independent PTB and SHT success logs through actual TCP");
    operation.request_id=3;operation.payload=FpgaRemote::encodeControl({{"op","sensor"},{"source",0x45},{"enabled",true}});
    command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    command.correlation_id = "radio-fpga-sensor";
    radio.write(encoder.encodeFrame(MsgType::Command,TelemetryCodec::serializeCommand(command),1,1));
    waitUntil([&]{return acknowledgements==4&&radioConnectionFailures.contains(0x45);},
        "missing sensor data sends a device-specific failure through actual TCP",11000);
    radio.disconnectFromHost();waitUntil([&]{return disconnectedPeers==2;},"test radio socket cleaned up");
    runtime.stop();
    auto producerClosed=std::make_shared<std::atomic_bool>(false);
    auto stoppedMock=std::make_unique<ScriptedTransport>();stoppedMock->destroyedClosed=producerClosed;
    runtime.setFpgaTransportForTesting(std::move(stoppedMock));
    operation.request_id=500;
    operation.payload=FpgaRemote::encodeControl({{"op","connect"},{"backend","auto"},{"locator","mock"}});
    command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    runtime.submitCommand(command,[](const SkyCommandResult&) {},"ipc-after-stop");
    waitUntil([&]{return runtime.currentFpgaStatus().value("ready").toBool();},
        "post-stop IPC fixture starts a USB producer before testing repeated-stop teardown");
    runtime.stop();
    require(producerClosed->load(),"stop joins and closes USB producer even when runtime was already stopped");
    auto cancelledMock=std::make_unique<ScriptedTransport>();
    QPointer<ScriptedTransport> cancelledProducer(cancelledMock.get());
    runtime.setFpgaTransportForTesting(std::move(cancelledMock));
    operation.request_id=501;command.payload=TelemetryCodec::serializeDeviceOperationRequest(operation);
    runtime.submitCommand(command,[](const SkyCommandResult&) {},"queued-ipc-after-stop");
    runtime.stop();
    require(!cancelledProducer,"immediate repeated stop destroys a producer even if its queued open was cancelled");
    QCoreApplication::processEvents();
    require(!runtime.currentFpgaStatus().value("connected").toBool() && !cancelledProducer,
        "a cancelled post-stop request cannot open the USB producer later");
    return 0;
}
