#include "gateway_test_certificate.h"
#include "test_settings_sandbox.h"
#include "shared/config/ApplicationConfig.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "ground/main/MainWindow.h"
#include "ground/main/GroundMainWindowState.h"
#include "ground/devices/RemoteSkyController.h"
#include "ground/devices/Ai8DeviceSession.h"
#include "ground/devices/Rd105DeviceSession.h"
#include "ground/widgets/SegmentedSwitchButton.h"
#include "ground/calibration/CalibrationService.h"
#include "ground/wave/TcpWavePanel.h"
#include "TcpTelemetryLink.h"
#include <QPushButton>
#include <mutex>
#include "FpgaTelemetry.h"
#include "FpgaExtensions.h"
#include "BaudRateComboSupport.h"
#include <QApplication>
#include <QAbstractButton>
#include <QDoubleSpinBox>
#include <QAction>
#include <QMenu>
#include <QEnterEvent>
#include <QFrame>
#include <QLabel>
#include <QPointer>
#include <QToolButton>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QLineEdit>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QTcpServer>
#include <QThread>
#include <cstdlib>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <stdexcept>

struct MainWindowRtcmTestAccess {
    static void refresh(MainWindow& window) { window.updateRemoteTelemetrySummaryLabel(); }
    static auto& state(MainWindow& window) { return *window.state_; }
    static void connectWave(MainWindow& window, const QString& host, int port) {
        window.requestRemoteWaveTcpConnection(true, host, port);
    }
    static bool valid(MainWindow& window, VaporView::SkyDeviceId id) { return window.remoteDeviceDataValid(id, 3000); }
    static QString invalid(MainWindow& window, VaporView::SkyDeviceId id) { return window.remoteDeviceInvalidText(id, 3000); }
    static void setTemperature(MainWindow& window,quint8 channel,double target) {
        VaporView::TemperatureControllerCommand command;command.channel=channel;command.target_temperature_c=target;
        window.sendTemperatureCommand(VaporView::CommandId::SetTemperatureTarget,command);
    }
};
static void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
template<class Predicate> static bool waitUntil(Predicate predicate, int timeout = 5000) {
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < timeout) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (predicate()) return true;
        QThread::msleep(1);
    }
    return predicate();
}
static void workflow(bool fpga)
{
    std::cout << "Workflow fpga=" << fpga << std::endl;
    using namespace VaporView;
    QTemporaryDir logsDirectory;
    LogService logs("RemoteWorkflow", nullptr, logsDirectory.path(), logsDirectory.path());
    QVector<LogRecord> results;
    TcpTelemetryLink server; require(server.listen("127.0.0.1", 0), "fake Sky listens");
    MainWindow window(nullptr, std::make_shared<VaporView::Ground::Calibration::CalibrationService>(logsDirectory.path()));
    QMetaObject::invokeMethod(&window, "onDataSourceModeChanged", Q_ARG(int, 1));
    auto &state = MainWindowRtcmTestAccess::state(window);
    state.developer_options_action_->setChecked(true);
    state.remote_sky_link_config_.transport = TelemetryTransportType::Tcp;
    state.remote_sky_link_config_.tcpHost = "127.0.0.1";
    state.remote_sky_link_config_.tcpPort = server.localPort();
    state.fpga_home_disabled_sources_[1] = {0x42, 0x45, 0x46};
    SkyConfig config = SkyConfig::defaults();
    config.sensor_transport_path = fpga ? SensorTransportPath::FpgaRelay : SensorTransportPath::DirectDevices;
    QJsonObject registers;
    for (quint32 control : {0x6004u, 0x6104u, 0x6304u, 0x6404u, 0x4004u, 0x4104u, 0x5004u, 0x5104u})
        registers[QString::number(control)] = 0;
    registers[QString::number(0x6100)] = 0x00410106;
    registers[QString::number(0x614c)] = 0x48434432;
    registers[QString::number(0x6800)] = 0x00480100;
    registers[QString::number(0x6900)] = 0x00490100;
    registers[QString::number(0x6804)] = 0;registers[QString::number(0x6904)] = 0;
    QJsonObject status{{"version", 1}, {"connected", false}, {"ready", false}, {"busy", false},
        {"detail", "test board"}, {"archived_records", "0"}, {"tec103_connected",false},
        {"extensions", int(FpgaExtensions::RawSchema2 | FpgaExtensions::EpsilonMailbox | FpgaExtensions::DliaCutoff)},
        {"configuration", config.fpga.configuration.toJson()}};
    TelemetryCodec encoder, decoder; quint16 sequence = 1;
    QVector<DeviceOperation> ai8Requests;
    QVector<int> sensorRequests;
    int bulk = 0, operations = 0, failures = 0, disconnects = 0;
    int configRequests = 0;
    CommandMessage configCommand;
    const auto send = [&](MsgType type, const QByteArray &payload) {
        require(server.writeBytes(encoder.encodeFrame(type, payload, sequence++, 1)) > 0, "Sky frame delivered");
    };
    const auto publishStatus = [&] {
        status["registers"] = registers;
        QJsonObject parsed;
        require(FpgaRemote::parseStatus(FpgaRemote::encodeStatus(status), parsed), "valid fake board status");
        send(MsgType::FpgaStatus, FpgaRemote::encodeStatus(status));
        TelemetryStatus telemetry;
        send(MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus(telemetry));
    };
    QObject::connect(&logs, &LogService::recordPublished, &window, [&](const LogRecord &record) {
        if (record.fields.value("event") == "ground_device_operation_response") results.append(record);
    });
    QObject::connect(&server, &TelemetryLink::bytesReceived, &window, [&](const QByteArray &bytes) {
        for (const auto &frame : decoder.feedBytes(bytes)) {
            CommandMessage command;
            if (frame.type != MsgType::Command || !TelemetryCodec::parseCommand(frame.payload, command)) continue;
            if (command.command_id == CommandId::SetSkyConfig) {
                ++configRequests;
                configCommand = command;
                continue; // The test controls when the apply result arrives.
            }
            CommandAck ack; ack.command_id = command.command_id; ack.command_seq = command.command_seq;
            send(MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
            if (command.command_id == CommandId::RequestStatus) publishStatus();
            if (command.command_id == CommandId::GetSkyConfig)
                send(MsgType::SkyConfig, QJsonDocument(config.toJson()).toJson(QJsonDocument::Compact));
            if (command.command_id == CommandId::ConnectAllDevices) ++bulk;
            if (command.command_id == CommandId::DisconnectAllDevices) ++disconnects;
            if (command.command_id != CommandId::DeviceOperation) continue;
            DeviceOperationRequest request; QJsonObject control;
            require(TelemetryCodec::parseDeviceOperationRequest(command.payload, request), "device request parses");
            if (request.device_id == SkyDeviceId::Ai8TemperatureController) {
                Ai8TemperatureControllerProtocol::PageData page;
                require(TelemetryCodec::parseAi8PageData(request.payload, page), "AI-8 request carries one page");
                ai8Requests.append(request.operation);
                page.writeFields = 0;
                DeviceOperationResponse response{request.request_id, request.device_id, request.operation, CommandErrorCode::Ok, {},
                                                 TelemetryCodec::serializeAi8PageData(page)};
                send(MsgType::DeviceOperationResponse, TelemetryCodec::serializeDeviceOperationResponse(response));
                continue;
            }
            require(FpgaRemote::parseControl(request.payload, control), "FPGA request parses");
            ++operations;
            const auto op = control.value("op").toString();
            DeviceOperationResponse response;
            response.request_id = request.request_id; response.device_id = request.device_id; response.operation = request.operation;
            if (op == "connect") { status["connected"] = true; status["ready"] = true; }
            else if (op == "disconnect") { ++disconnects; status["connected"] = false; status["ready"] = false;status["tec103_connected"]=false; }
            else if (op == "sensor") {
                const auto source = control.value("source").toInt();
                sensorRequests.append(source);
                require(source != 0x42 && source != 0x45 && source != 0x46, "unchecked devices are excluded");
                if (source == 0x40) {
                    ++failures; response.error_code = CommandErrorCode::ConfigApplyFailed;
                    response.error_message = "test sensor port busy";
                } else if(source==0x48 || source==0x49) {
                    const int base = source == 0x48 ? 0x6800 : 0x6900;
                    registers[QString::number(base+4)]=1;registers[QString::number(base+0x10)]=38400;
                    auto ports=status.value("tec103_ports").toObject();
                    ports[source==0x48?"1":"2"]=QJsonObject{{"connected",true},{"valid",false}};
                    status["tec103_ports"]=ports;
                    status["tec103_connected"]=true;status["tec103_detail"]="two identified GPIO TEC103 fixtures; no temperature sample published";
                } else registers[QString::number(0x6004 + (source - 0x40) * 0x100)] = 1;
            } else if (op == "acquisition") {
                for (quint32 address : {0x4004u, 0x4104u, 0x5004u, 0x5104u}) registers[QString::number(address)] = 1;
            } else require(false, "bulk connect never starts recording, laser or DAC");
            status["registers"] = registers;
            response.payload = FpgaRemote::encodeStatus(status);
            send(MsgType::DeviceOperationResponse, TelemetryCodec::serializeDeviceOperationResponse(response));
        }
    });
    auto *link = window.findChild<QAction*>("telemetryLinkAction");
    require(link && link->isVisible() && link->isEnabled() && link->text().contains("打开"), "remote link action is available before connection");
    const auto openIcon = link->icon().cacheKey();
    require(!state.connect_btn_->isEnabled(), "device connect waits for an open telemetry link");
    link->trigger();
    require(waitUntil([&] { return state.remote_config_session_.loaded && state.remote_sky_online_; }), "link action completes handshake and configuration read");
    require(bulk == 0 && operations == 0, "opening the telemetry link never starts devices");
    require(link->text().contains("断开") && link->icon().cacheKey() != openIcon, "open link changes title and icon");
    require(state.connect_btn_->isEnabled() && state.disconnect_btn_->isEnabled(), "remote device actions use remote link state");
    if (!fpga) {
        int statusFrames = 0;
        const auto statusObserver = QObject::connect(state.remote_sky_controller_.get(),
            &Ground::Devices::RemoteSkyController::statusUpdated, &window, [&](const auto&) { ++statusFrames; });
        enum class ApplyReply { Rejected, NoAck, AckWithoutResult };
        for (const auto reply : {ApplyReply::Rejected, ApplyReply::NoAck, ApplyReply::AckWithoutResult}) {
            // An explicit click can already be waiting for the first online status.
            state.remote_sky_online_ = false;
            state.connect_btn_->trigger();
            require(state.remote_connect_devices_pending_, "connection can wait for online status");
            state.remote_sky_online_ = true;

            const int previousRequests = configRequests;
            state.sensor_transport_switch_->selectionRequested(true);
            require(state.remote_config_session_.applying && !state.connect_btn_->isEnabled(),
                    "applying a topology disables the title-bar connect action immediately");
            require(waitUntil([&] { return configRequests > previousRequests; }), "fake Sky receives topology change");
            if (reply != ApplyReply::NoAck) {
                CommandAck ack;
                ack.command_id = CommandId::SetSkyConfig;
                ack.command_seq = configCommand.command_seq;
                if (reply == ApplyReply::Rejected) ack.error_code = CommandErrorCode::ConfigApplyFailed;
                send(MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
            }
            require(waitUntil([&] {
                return !state.remote_config_session_.pending() &&
                       state.remote_config_session_.baseline.sensor_transport_path == SensorTransportPath::DirectDevices;
            }, 35000), "rejection or timeout leaves the previous topology in place");
            require(!state.remote_connect_devices_pending_ && state.connect_btn_->isEnabled(),
                    "failed configuration discards the queued connection and re-enables the action");

            const int previousStatusFrames = statusFrames;
            publishStatus();
            require(waitUntil([&] { return statusFrames > previousStatusFrames; }), "receive status after unsuccessful apply");
            require(bulk == 0 && operations == 0, "status never connects devices on the previous topology");
        }
        QObject::disconnect(statusObserver);

        // Apply a direct-device setting successfully before testing the normal title-bar connection.
        const int previousRequests = configRequests;
        auto* wavePort = state.device_config_.tcp_wave_port_spin;
        wavePort->setValue(wavePort->value() == 20000 ? 20001 : 20000);
        QMetaObject::invokeMethod(&window, "onRemoteSkyConfigApplyClicked");
        require(state.remote_config_session_.applying && !state.connect_btn_->isEnabled(),
                "successful config uses the same interlock while waiting for Sky");
        state.connect_btn_->trigger();
        QMetaObject::invokeMethod(&window, "onConnectClicked");
        require(!state.remote_connect_devices_pending_, "actions during apply cannot queue a connection");
        require(waitUntil([&] { return configRequests > previousRequests; }), "fake Sky receives direct settings");
        CommandAck ack;
        ack.command_id = CommandId::SetSkyConfig;
        ack.command_seq = configCommand.command_seq;
        ack.correlation_id = configCommand.correlation_id;
        ack.config_result_context_expected = true;
        send(MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
        send(MsgType::SkyConfigApplyResult, QByteArrayLiteral("{\"success\":true}"));
        send(MsgType::SkyConfigApplyResultContext, TelemetryCodec::serializeSkyConfigApplyResultContext(
            {{"success", true}}, configCommand.correlation_id, {}, ack.command_seq));
        require(waitUntil([&] {
            return !state.remote_config_session_.applying && state.connect_btn_->isEnabled();
        }), "successful apply enables the next explicit connection");
    }
    window.resize(1600, 1000); window.show();
    QElapsedTimer initialLayout; initialLayout.start();
    waitUntil([&] { return initialLayout.elapsed() > 200; });
    QToolButton *linkButton = nullptr, *refreshButton = nullptr;
    for (auto *button : window.findChildren<QToolButton*>("titleBarButton")) {
        if (button->accessibleName() == link->text()) linkButton = button;
        if (button->toolTip() == state.refresh_ports_btn_->toolTip()) refreshButton = button;
    }
    require(linkButton && refreshButton && linkButton->isVisible()
        && linkButton->geometry().right() < refreshButton->geometry().left(), "link toggle precedes Refresh in the title bar");
    MainWindowRtcmTestAccess::refresh(window);
    QList<QPointer<QFrame>> pills;
    for (auto *pill : window.findChildren<QFrame*>("homeTelemetrySummaryPill")) pills.append(pill);
    require(!pills.isEmpty(), "summary fields exist before device connection");
    state.connect_btn_->trigger();
    // The initial queue drains into pending actions before any device replies. Opening
    // the board also queues the first sensor again, behind the other devices.
    const auto fpgaBatchFinished = [&] {
        return state.fpga_home_connect_queue_.isEmpty() && state.fpga_pending_home_actions_.isEmpty()
            && state.fpga_action_queue_.isEmpty() && state.fpga_home_action_device_ == SkyDeviceId::All
            && !state.fpga_session_.requestId;
    };
    const bool completed = waitUntil([&] {
        for (const auto& pill : pills) require(pill, "connecting devices never rebuilds or clears summary fields");
        for (auto *label : state.data_telemetry_summary_card_->findChildren<QLabel*>("homeTelemetrySummaryNameLabel"))
            require(label->isVisible(), "summary labels remain visible during connection");
        return fpga ? operations >= 6 && fpgaBatchFinished() : bulk == 1; });
    if (!completed) std::cerr << "bulk=" << bulk << " operations=" << operations << " pending=" << state.remote_connect_devices_pending_
        << " online=" << state.remote_sky_online_ << " loaded=" << state.remote_config_session_.loaded
        << " generation=" << state.remote_config_session_.loadedGeneration << '/' << window.testRemoteSkyController()->linkGeneration()
        << " reading=" << state.remote_config_session_.reading << " queue=" << state.fpga_home_connect_queue_.size() << std::endl;
    require(completed, "one title click completes configured connection workflow");
    if (fpga) {
        require(failures == 1 && bulk == 0, "partial FPGA failure continues remaining devices without legacy bulk command");
        require(waitUntil([&] { return std::any_of(results.begin(), results.end(), [](const LogRecord &r) {
            return r.message.contains("失败") && r.message.contains("sensor") && r.message.contains("10") && r.message.contains("port busy");
        }); }), "visible result identifies operation, error code and remote reason");
        publishStatus();
        require(!MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Hc2a),
            "enabled HC2A remains unavailable until a valid measurement arrives");
        for (quint16 source : {0x41, 0x43, 0x44}) {
            FpgaSensor::Reading reading; reading.source = source; reading.validity = {true, true, true, true};
            reading.temperatureC = 24.; reading.pressurePa = 101300.; reading.humidityPct = 40.;
            send(MsgType::FpgaSensor, FpgaRemote::encodeSensor(reading, 1));
        }
        require(waitUntil([&] { return MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Bmp390)
            && MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Sht45)
            && MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Hc2a); }), "per sensor FPGA freshness agrees with HC2A and internal environment details");
        require(!MainWindowRtcmTestAccess::valid(window, SkyDeviceId::TemperatureController),
            "identified GPIO connection without typed temperature data does not claim fresh measurement");
        FpgaSensor::Reading invalid; invalid.source = 0x43;
        send(MsgType::FpgaSensor, FpgaRemote::encodeSensor(invalid, 2));
        require(waitUntil([&] { return !MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Bmp390); }), "invalid reading clears summary freshness");
        invalid.source = 0x41;
        send(MsgType::FpgaSensor, FpgaRemote::encodeSensor(invalid, 3));
        require(waitUntil([&] { return !MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Hc2a); }),
            "invalid HC2A reading clears environmental freshness");
        require(MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Sht45),
            "HC2A failure leaves independent SHT45 freshness intact");
        FpgaSensor::Reading recovered; recovered.source = 0x41; recovered.validity = {true, true, true, true};
        recovered.temperatureC = 25.; recovered.humidityPct = 42.;
        send(MsgType::FpgaSensor, FpgaRemote::encodeSensor(recovered, 4));
        require(waitUntil([&] { return MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Hc2a); }) &&
            !MainWindowRtcmTestAccess::valid(window, SkyDeviceId::Bmp390),
            "new valid HC2A measurement restores only its own freshness");
    }
    const int before = operations + bulk;
    for (int i = 0; i < 5; ++i) publishStatus();
    QElapsedTimer settle; settle.start();
    waitUntil([&] { return settle.elapsed() > 250; });
    require(operations + bulk == before, "repeated status does not duplicate startup");
    for (int i = 0; i < 12; ++i) {
        send(MsgType::TelemetryBasic, TelemetryCodec::serializeBasicTelemetry(TelemetryBasic{}));
        publishStatus();
        QCoreApplication::processEvents();
        MainWindowRtcmTestAccess::refresh(window);
        for (const auto& pill : pills) require(pill, "changing rates and data availability preserve existing summary widgets");
    }
    for (auto *label : state.data_telemetry_summary_card_->findChildren<QLabel*>("homeTelemetrySummaryNameLabel"))
        require(label->isVisible(), "frequency, link rate and device fields remain visible while connected");
    link->trigger();
    require(waitUntil([&] { return !state.remote_sky_online_; }), "link toggle clears handshake state");
    require(disconnects == 0 && link->text().contains("打开"), "closing link preserves remote device acquisition");
    link->trigger();
    require(waitUntil([&] { return state.remote_config_session_.loadedGeneration == window.testRemoteSkyController()->linkGeneration()
        && state.remote_sky_online_; }), "reopening reads configuration for the new link");
    const auto previousRequests = sensorRequests.size();
    state.connect_btn_->trigger();
    require(waitUntil([&] { return fpga ? operations > before && fpgaBatchFinished() : bulk == 2; }),
        "explicit reconnect uses fresh configuration");
    if (fpga) {
        const auto retries = sensorRequests.sliced(previousRequests);
        require(retries.contains(0x40) && retries.contains(0x43) && std::all_of(retries.begin(), retries.end(), [](int source){
            return source == 0x40 || source == 0x43;
        }), "reconnect retries failed pressure and invalid BMP measurements and preserves both TEC103 sessions");
    }
    if (fpga) {
        namespace Ai8 = Ai8TemperatureControllerProtocol;
        const auto beforeFpga = operations;
        registers[QString::number(0x6604)] = 1;
        status["extensions"] = 0x3f;
        publishStatus();
        auto& session = *state.ai8_device_session_;
        require(waitUntil([&] { return ai8Requests.size() == 1 && session.operationsAvailable(); }), "0x3F enables the initial remote page read");
        Ai8::PageData page;
        page.writeFields = Ai8::writeFieldBit(Ai8::WriteField::Setpoint);
        page.channel.setpointC = 25;
        session.writePage(page);
        require(waitUntil([&] { return ai8Requests.size() == 2 && session.operationsAvailable(); }), "partial write receives one remote page reply");
        require(ai8Requests == QVector<DeviceOperation>{DeviceOperation::ReadParameters, DeviceOperation::WriteAi8ParameterChanges} &&
                operations == beforeFpga, "read and write each send exactly one device operation frame");
        status["extensions"] = 0x3b;
        publishStatus();
        require(waitUntil([&] { return !session.operationsAvailable(); }), "0x3B disables page commands");
    }
    require(state.disconnect_btn_->isEnabled(), "title disconnect remains usable with remote devices connected");
    state.disconnect_btn_->trigger();
    require(waitUntil([&] { return disconnects == 1 && (!fpga || !state.fpga_session_.requestId); }), "title disconnect sends a device disconnect operation");
    require(window.testRemoteSkyController()->isOpen(), "device disconnect keeps the telemetry link open");
    link->trigger(); window.close(); server.close();
}
enum class ConfigRetryTest { None, LegacyRead, ContextualRead, LegacyApply };

static void configApplyWorkflow(bool wave, bool readTimeout, bool invalidRead,
                                ConfigRetryTest retry = ConfigRetryTest::None)
{
    using namespace VaporView;
    TcpTelemetryLink server;
    require(server.listen("127.0.0.1", 0), "config test Sky listens");
    MainWindow window;
    QMetaObject::invokeMethod(&window, "onDataSourceModeChanged", Q_ARG(int, 1));
    auto& state = MainWindowRtcmTestAccess::state(window);
    state.developer_options_action_->setChecked(true);
    auto& session = state.remote_config_session_;
    SkyConfig actual = SkyConfig::defaults();
    actual.sensor_transport_path = SensorTransportPath::DirectDevices;
    TelemetryCodec encoder, decoder;
    quint16 frameSequence = 1;
    int reads = 0, statusFrames = 0, connectionCommands = 0, serialDetections = 0;
    quint16 acknowledgedRead = 0;
    bool holdReadBody = false;
    bool holdReadAck = false;
    bool contextualRead = false;
    CommandMessage latestRead;
    int latestReadCopies = 0, latestApplyCopies = 0;
    QList<CommandMessage> applies;
    QList<CommandId> connectionTypes;
    const QJsonObject success{{"success", true}};
    const QByteArray plainResult = QJsonDocument(success).toJson(QJsonDocument::Compact);
    const auto send = [&](MsgType type, const QByteArray& bytes) {
        require(server.writeBytes(encoder.encodeFrame(type, bytes, frameSequence++, 1)) > 0, "send config-test frame");
    };
    const auto publishStatus = [&] {
        send(MsgType::TelemetryStatus, TelemetryCodec::serializeTelemetryStatus({}));
    };
    const auto sendAck = [&](const CommandMessage& command, bool contextual = false) {
        CommandAck ack;
        ack.command_id = command.command_id;
        ack.command_seq = command.command_seq;
        if (contextual) {
            ack.correlation_id = command.correlation_id;
            ack.config_result_context_expected = true;
        }
        send(MsgType::CommandAck, TelemetryCodec::serializeCommandAck(ack));
    };
    QObject::connect(&server, &TelemetryLink::bytesReceived, &window, [&](const QByteArray& bytes) {
        for (const auto& frame : decoder.feedBytes(bytes)) {
            CommandMessage command;
            if (frame.type != MsgType::Command || !TelemetryCodec::parseCommand(frame.payload, command)) continue;
            if (command.command_id == CommandId::SetSkyConfig) {
                if (applies.isEmpty() || applies.constLast().command_seq != command.command_seq) {
                    applies.append(command);
                    latestApplyCopies = 0;
                }
                ++latestApplyCopies;
                continue;
            }
            const bool contextual = command.command_id == CommandId::GetSkyConfig && contextualRead;
            if (command.command_id != CommandId::GetSkyConfig || !holdReadAck) sendAck(command, contextual);
            if (command.command_id == CommandId::GetSkyConfig) {
                ++reads;
                if (latestRead.command_seq != command.command_seq) latestReadCopies = 0;
                ++latestReadCopies;
                latestRead = command;
                if (!holdReadBody)
                    send(MsgType::SkyConfig, QJsonDocument(actual.toJson()).toJson(QJsonDocument::Compact));
            } else if (command.command_id == CommandId::RequestStatus) {
                publishStatus();
            } else if (command.command_id == CommandId::ConnectAllDevices || command.command_id == CommandId::ConnectDevice ||
                       command.command_id == CommandId::DeviceOperation) {
                ++connectionCommands;
                connectionTypes.append(command.command_id);
            } else if (command.command_id == CommandId::AutoDetectSerialPorts) {
                ++serialDetections;
            }
        }
    });
    auto* remote = state.remote_sky_controller_.get();
    QObject::connect(remote, &Ground::Devices::RemoteSkyController::statusUpdated,
                     &window, [&](const auto&) { ++statusFrames; });
    QObject::connect(remote, &Ground::Devices::RemoteSkyController::commandAckReceived,
                     &window, [&](const CommandAck& ack) {
        if (ack.command_id == CommandId::GetSkyConfig && ack.result == 0 && ack.error_code == CommandErrorCode::Ok)
            acknowledgedRead = ack.command_seq;
    });
    state.remote_sky_link_config_.transport = TelemetryTransportType::Tcp;
    state.remote_sky_link_config_.tcpHost = "127.0.0.1";
    state.remote_sky_link_config_.tcpPort = server.localPort();
    auto* link = window.findChild<QAction*>("telemetryLinkAction");
    require(link && link->isEnabled(), "config-test link action is available");
    link->trigger();
    require(waitUntil([&] { return session.loadedGeneration == remote->linkGeneration() && state.remote_sky_online_; }),
            "load the initial config from Sky");
    const auto drainStatus = [&] {
        const int previous = statusFrames;
        publishStatus();
        require(waitUntil([&] { return statusFrames > previous; }), "receive status following the result");
    };
    const auto acceptConfigOnSky = [&](const CommandMessage& command) {
        require(SkyConfig::fromJson(QJsonDocument::fromJson(command.payload).object(), actual), "parse applied config");
    };
    if (retry == ConfigRetryTest::LegacyApply) {
        const auto generation = remote->linkGeneration();
        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25000);
        require(waitUntil([&] { return applies.size() == 1 && latestApplyCopies == 2; }),
                "receive the same SetSkyConfig twice before its ACK");
        const int readsBeforeA = reads;
        acceptConfigOnSky(applies[0]);
        sendAck(applies[0]);
        send(MsgType::SkyConfigApplyResult, plainResult);
        require(waitUntil([&] { return !session.pending() && reads > readsBeforeA; }) &&
                session.loadedGeneration == generation && session.baseline.wave_tcp.port == 25000,
                "the retried apply is verified by a read of the actual endpoint");
        require(connectionCommands == 0, "the untagged result does not send a Wave connect");

        state.sensor_transport_switch_->selectionRequested(true);
        require(waitUntil([&] { return applies.size() == 2; }) &&
                session.desired.sensor_transport_path == SensorTransportPath::FpgaRelay,
                "receive B's FPGA config request");
        holdReadBody = true;
        const int readsBeforeB = reads;
        sendAck(applies[1]);
        send(MsgType::SkyConfigApplyResult, plainResult); // Late duplicate response for A.
        require(waitUntil([&] { return !session.applying && session.reading && reads > readsBeforeB; }),
                "A's duplicate cannot confirm B and prompts a read of the actual config");
        require(session.loadedGeneration == 0 && session.applyReadbackTarget.has_value() &&
                session.baseline.sensor_transport_path == SensorTransportPath::DirectDevices,
                "B's desired topology does not become authoritative during readback");
        send(MsgType::SkyConfig, QJsonDocument(actual.toJson()).toJson(QJsonDocument::Compact));
        require(waitUntil([&] { return !session.pending() && session.loadedGeneration == generation; }) &&
                session.baseline.sensor_transport_path == SensorTransportPath::DirectDevices,
                "actual config still differs from the unconfirmed request");
        drainStatus();
        require(connectionCommands == 0, "ambiguous apply and readback do not send a device command");
        return;
    }
    if (retry != ConfigRetryTest::None) {
        const auto generation = remote->linkGeneration();
        const bool contextual = retry == ConfigRetryTest::ContextualRead;
        const QJsonObject configA = actual.toJson();
        const QByteArray ordinaryA = QJsonDocument(configA).toJson(QJsonDocument::Compact);
        const auto sendContext = [&](const CommandMessage& command, const QJsonObject& config) {
            send(MsgType::SkyConfigContext,
                 TelemetryCodec::serializeSkyConfigContext(config, command.correlation_id, command.command_seq));
        };
        holdReadBody = holdReadAck = true;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] { return latestReadCopies == 2; }),
                "receive the same GetSkyConfig twice before its ACK");
        const CommandMessage requestA = latestRead;
        sendAck(requestA, contextual);
        send(MsgType::SkyConfig, ordinaryA);
        drainStatus();
        require(session.reading && session.readAcknowledged && session.loadedGeneration == 0,
                "the first untagged body after a real retry cannot confirm A");
        if (contextual) {
            sendContext(requestA, configA);
            require(waitUntil([&] { return !session.reading && session.loadedGeneration == generation; }),
                    "the matching contextual response still completes retried A");
        } else {
            require(waitUntil([&] { return !session.reading; }, 35000) && session.loadedGeneration == 0,
                    "the ambiguous legacy read expires with the config unauthoritative");
        }

        actual.sensor_transport_path = SensorTransportPath::FpgaRelay;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] { return latestRead.command_seq != requestA.command_seq; }), "receive read B on the same link");
        const CommandMessage requestB = latestRead;
        sendAck(requestB, contextual);
        send(MsgType::SkyConfig, ordinaryA);
        if (contextual) sendContext(requestA, configA);
        drainStatus();
        require(session.reading && session.readAcknowledged && session.readSequence == requestB.command_seq &&
                session.loadedGeneration == 0 && session.baseline.sensor_transport_path == SensorTransportPath::DirectDevices,
                "A's duplicate cannot confirm B or validate the old topology");
        state.connect_btn_->trigger();
        drainStatus();
        require(connectionCommands == 0, "clicking Connect cannot send a bulk command using the stale topology");
        if (contextual) {
            state.remote_connect_devices_pending_ = false;
            sendContext(requestB, actual.toJson());
            require(waitUntil([&] { return !session.reading && session.loadedGeneration == generation; }) &&
                    session.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay,
                    "the exact sequence and correlation ID confirm B on the retried link");
        } else {
            send(MsgType::SkyConfig, QJsonDocument(actual.toJson()).toJson(QJsonDocument::Compact));
            drainStatus();
            require(session.reading && session.loadedGeneration == 0,
                    "B's untagged body is also unverifiable on this link");
        }
        drainStatus();
        require(connectionCommands == 0, "no automatic device connection after handling the responses");
        return;
    }
    if (invalidRead) {
        const auto firstGeneration = remote->linkGeneration();
        link->trigger();
        require(waitUntil([&] { return !remote->isOpen(); }), "close the first link generation");
        link->trigger();
        require(waitUntil([&] {
            return remote->linkGeneration() != firstGeneration && state.remote_sky_online_ &&
                session.loadedGeneration == remote->linkGeneration();
        }), "load a valid configuration in the second link generation");

        holdReadBody = true;
        holdReadAck = true;
        const int previousReads = reads;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] { return reads > previousReads; }), "receive manual refresh before ACK");
        send(MsgType::SkyConfig, QJsonDocument(actual.toJson()).toJson(QJsonDocument::Compact));
        drainStatus();
        require(session.reading && !session.readAcknowledged && session.loadedGeneration == 0,
                "ordinary config cannot confirm a refresh before its ACK");
        holdReadAck = false;
        sendAck(latestRead);
        require(waitUntil([&] { return session.reading && session.readAcknowledged; }), "ACK the manual refresh");
        state.remote_serial_detection_pending_ = true;
        QMetaObject::invokeMethod(&window, "onConnectClicked");
        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25001);
        require(state.remote_connect_devices_pending_ && state.remote_wave_connect_after_config_read_,
                "invalid-body test has pending bulk and Wave connections");
        auto invalidConfig = actual.toJson();
        invalidConfig["sensor_transport_path"] = "invalid_test_transport";
        send(MsgType::SkyConfig, QJsonDocument(invalidConfig).toJson(QJsonDocument::Compact));
        require(waitUntil([&] { return !session.reading; }), "invalid JSON fields end the refresh");
        require(session.loadedGeneration == 0 && !state.remote_serial_detection_pending_ &&
                !state.remote_connect_devices_pending_ && !state.remote_wave_connect_after_config_read_ &&
                !state.remote_wave_connect_after_config_apply_ && state.device_config_.remote_sky_read_btn->isEnabled(),
                "invalid config clears all three intents and allows retry");
        require(window.testRemoteSkyConfigStatusText().contains("Invalid config from sky") &&
                state.remote_sky_config_raw_mode_, "invalid response retains the diagnostic and raw editor");

        holdReadBody = false;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] { return session.loadedGeneration == remote->linkGeneration(); }),
                "retry accepts valid config from the same legacy peer");
        drainStatus();
        require(serialDetections == 0 && connectionCommands == 0, "retry cannot consume any old intent");
        state.remote_connect_devices_pending_ = true;
        state.remote_wave_connect_after_config_read_ = true;
        state.remote_serial_detection_pending_ = true;
        {
            const bool previous = settingsWritesSuspended();
            const auto restore = qScopeGuard([previous] { setSettingsWritesSuspended(previous); });
            setSettingsWritesSuspended(true);
            state.device_config_.remote_sky_read_btn->click();
        }
        require(!session.reading && session.loadedGeneration == 0 && !state.remote_connect_devices_pending_ &&
                !state.remote_wave_connect_after_config_read_ && !state.remote_serial_detection_pending_,
                "failed send uses the same cleanup as an invalid response");
        return;
    }
    if (readTimeout) {
        const auto generation = remote->linkGeneration();
        const int previousReads = reads;
        holdReadBody = true;
        contextualRead = true;
        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25001);
        require(waitUntil([&] { return applies.size() == 1; }), "Sky receives the Wave config request");
        acceptConfigOnSky(applies[0]);
        sendAck(applies[0]);
        require(waitUntil([&] { return session.applyAcknowledged; }), "Sky acknowledges apply without its result");
        require(waitUntil([&] {
            return reads > previousReads && session.reading && acknowledgedRead == session.readSequence;
        }, 35000), "apply timeout starts an acknowledged GetSkyConfig with no response body");
        const CommandMessage expiredRead = latestRead;
        const QJsonObject expiredConfig = actual.toJson();
        require(expiredRead.config_result_context_requested && !expiredRead.correlation_id.isEmpty(),
                "Ground advertises contextual reads with a unique correlation ID");
        require(session.loadedGeneration == 0 && !session.applying, "recovery read cannot use the previous config");
        QMetaObject::invokeMethod(&window, "onConnectClicked");
        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25001);
        require(state.remote_connect_devices_pending_ && state.remote_wave_connect_after_config_read_,
                "bulk and Wave connections wait for the recovery read");
        drainStatus();
        require(connectionCommands == 0, "status cannot connect devices during recovery");

        require(waitUntil([&] { return !session.pending(); }, 35000),
                "missing SkyConfig body releases reading");
        require(session.loadedGeneration == 0 && !state.remote_connect_devices_pending_ &&
                !state.remote_wave_connect_after_config_read_ && !state.remote_wave_connect_after_config_apply_ &&
                state.connect_btn_->isEnabled() && state.device_config_.remote_sky_read_btn->isEnabled(),
                "read timeout discards pending connections and enables manual retry");
        drainStatus();
        require(connectionCommands == 0, "status cannot connect devices after the recovery read times out");

        actual.sensor_transport_path = SensorTransportPath::FpgaRelay;
        const int retryReads = reads;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] {
            return reads > retryReads && session.reading && session.readAcknowledged;
        }), "manual retry starts a fresh read on the same link");
        const CommandMessage retry = latestRead;
        const auto sendConfigContext = [&](const CommandMessage& request, const QJsonObject& config) {
            send(MsgType::SkyConfigContext,
                 TelemetryCodec::serializeSkyConfigContext(config, request.correlation_id, request.command_seq));
        };
        sendConfigContext(expiredRead, expiredConfig);
        send(MsgType::SkyConfig, QJsonDocument(expiredConfig).toJson(QJsonDocument::Compact));
        auto wrongCorrelation = retry;
        wrongCorrelation.correlation_id = expiredRead.correlation_id;
        sendConfigContext(wrongCorrelation, expiredConfig);
        drainStatus();
        require(session.reading && session.loadedGeneration == 0 && session.readSequence == retry.command_seq &&
                session.baseline.sensor_transport_path == SensorTransportPath::DirectDevices,
                "expired and untagged bodies cannot confirm the new request");
        state.connect_btn_->trigger();
        drainStatus();
        require(connectionCommands == 0, "a click after the late bodies cannot connect through the old topology");
        state.remote_connect_devices_pending_ = false; // Cancel this test click before the valid result.

        sendConfigContext(retry, actual.toJson());
        require(waitUntil([&] {
            return !session.pending() && session.loadedGeneration == generation;
        }), "matching response confirms the retry on the same link");
        require(remote->linkGeneration() == generation && session.baseline.wave_tcp.port == 25001 &&
                session.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay,
                "retry confirms the actual endpoint and FPGA topology");
        send(MsgType::FpgaStatus, FpgaRemote::encodeStatus({
            {"version", 1}, {"connected", false}, {"ready", false}, {"busy", false},
            {"detail", "test board"}, {"archived_records", "0"}, {"registers", QJsonObject{}},
            {"configuration", actual.fpga.configuration.toJson()}}));
        drainStatus();
        require(connectionCommands == 0, "successful retry does not auto-connect devices");
        state.connect_btn_->trigger();
        require(waitUntil([&] { return !connectionTypes.isEmpty(); }) &&
                connectionTypes.front() == CommandId::DeviceOperation && !connectionTypes.contains(CommandId::ConnectAllDevices),
                "explicit post-read connection uses FPGA commands");

        contextualRead = false;
        state.device_config_.remote_sky_read_btn->click();
        require(waitUntil([&] { return session.reading && session.readAcknowledged; }) && !session.readContextExpected,
                "a legacy ACK alone cannot remove timeout ambiguity for this link");
        send(MsgType::SkyConfig, QJsonDocument(expiredConfig).toJson(QJsonDocument::Compact));
        drainStatus();
        require(session.reading && session.loadedGeneration == 0 &&
                session.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay,
                "untagged config is ignored after timeout even with a legacy ACK");
        return;
    }
    if (wave) {
        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25000);
        require(waitUntil([&] { return applies.size() == 1; }), "Wave endpoint uses SetSkyConfig");
        acceptConfigOnSky(applies[0]);
        sendAck(applies[0]); // A legacy peer sends only a plain result following its ACK.
        send(MsgType::SkyConfigApplyResult, plainResult);
        require(waitUntil([&] { return !session.applying && connectionCommands == 1; }),
                "legacy apply on a fresh link completes the requested Wave connection");
        require(session.baseline.wave_tcp.port == 25000, "successful Wave apply confirms its endpoint");

        MainWindowRtcmTestAccess::connectWave(window, "127.0.0.1", 25001);
        require(waitUntil([&] { return applies.size() == 2; }), "new Wave endpoint is sent");
        require(session.applying && state.remote_wave_connect_after_config_apply_ && !state.connect_btn_->isEnabled(),
                "Wave applies with the shared title-action interlock");
        acceptConfigOnSky(applies[1]);
        const int previousReads = reads;
        sendAck(applies[1]);
        require(waitUntil([&] { return session.applyAcknowledged; }), "Wave apply gets ACK");
        require(waitUntil([&] { return !session.pending() && reads > previousReads; }, 35000),
                "missing Wave result times out and reads actual config");
        require(!state.remote_wave_connect_after_config_apply_ && !state.remote_connect_devices_pending_ &&
                state.connect_btn_->isEnabled() && session.baseline.wave_tcp.port == 25001,
                "Wave timeout clears both intentions, reads applied endpoint, and restores the title action");
        drainStatus();
        require(connectionCommands == 1, "Wave timeout and readback do not send another connection");
        return;
    }

    state.sensor_transport_switch_->selectionRequested(true);
    require(waitUntil([&] { return applies.size() == 1; }), "Sky receives config A");
    const int previousReads = reads;
    sendAck(applies[0]);
    require(waitUntil([&] { return session.applyAcknowledged; }), "config A gets ACK");
    require(waitUntil([&] { return !session.pending() && reads > previousReads; }, 35000), "config A times out and reads back");
    state.sensor_transport_switch_->selectionRequested(true);
    require(waitUntil([&] { return applies.size() == 2; }), "Sky receives config B in the same link");
    send(MsgType::SkyConfigApplyResult, plainResult);
    drainStatus();
    state.connect_btn_->trigger();
    QMetaObject::invokeMethod(&window, "onConnectClicked");
    drainStatus();
    require(session.applying && !session.applyAcknowledged &&
            session.baseline.sensor_transport_path == SensorTransportPath::DirectDevices &&
            !state.connect_btn_->isEnabled() && !state.remote_connect_devices_pending_ && connectionCommands == 0,
            "late ordinary result for A cannot confirm B before its ACK");

    const auto command = applies[1];
    const auto sendContext = [&](const QString& correlationId, quint16 sequence) {
        send(MsgType::SkyConfigApplyResultContext,
             TelemetryCodec::serializeSkyConfigApplyResultContext(success, correlationId, {}, sequence));
    };
    sendContext(command.correlation_id + "/wrong", command.command_seq);
    drainStatus();
    require(session.applying && !session.earlyApplyResult, "wrong correlation cannot complete or queue B");
    sendContext(command.correlation_id, command.command_seq);
    drainStatus();
    require(session.applying && session.earlyApplyResult.has_value(), "matching B result waits for its ACK");
    acceptConfigOnSky(command);
    sendAck(command, true);
    require(waitUntil([&] { return !session.applying && session.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay; }),
            "B completes with its own validated contextual result and ACK");
    require(connectionCommands == 0, "matching config B still requires an explicit device connection");

    state.sensor_transport_switch_->selectionRequested(false);
    require(waitUntil([&] { return applies.size() == 3; }), "Sky receives a new legacy apply request");
    const int readsBeforeAmbiguousResult = reads;
    sendAck(applies[2]);
    send(MsgType::SkyConfigApplyResult, plainResult);
    require(waitUntil([&] { return !session.pending() && reads > readsBeforeAmbiguousResult; }),
            "an ambiguous legacy result triggers authoritative readback");
    require(session.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay && connectionCommands == 0,
            "legacy result cannot confirm a configuration that differs from readback");
}

static void checkGatewayRecording(MainWindow& window, const QTemporaryDir& directory,
                                  const QString& interpreter, const QString& script)
{
    auto& state = MainWindowRtcmTestAccess::state(window);
    require(waitUntil([&] { return state.gateway_service_->listenerPort() != 0; }), "external gateway listening");
    require(waitUntil([&] { return state.calibration_service_->view().selected.valid; }), "simulation calibration selected");
    QProcess client;
    client.setProcessChannelMode(QProcess::MergedChannels);
    client.start(interpreter, {script, QStringLiteral("https://127.0.0.1:%1").arg(state.gateway_service_->listenerPort()),
                          directory.filePath("cert.pem"), directory.filePath("simulated_sessions")});
    require(client.waitForStarted(5000), "external gateway client started");
    bool sawRecording = false;
    const bool finished = waitUntil([&] {
        sawRecording |= state.remote_status_.recording_state == 1;
        return client.state() == QProcess::NotRunning;
    }, 75000);
    std::cout << client.readAll().constData() << std::flush;
    require(finished && client.exitStatus() == QProcess::NormalExit && client.exitCode() == 0, "external recording workflow");
    require(sawRecording && state.remote_status_.recording_state == 0, "ground UI observed start and stop");
}
// Sample the actual H1 buffers at paint delivery. Status/trend repaints can reuse
// the same samples many times between two new DLIA cycles.
class WavePaintProbe final : public QObject {
public:
    TcpWavePanel *panel = nullptr;
    std::array<QWidget *, 2> plots{};
    std::array<QVector<float>, 2> previous;
    std::array<QVector<qint64>, 2> paints;
    QElapsedTimer clock;
    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Paint) {
            const int channel = object == plots[1] ? 1 : 0;
            const auto samples = panel->testWavePageFirstHarmonicSamples(channel);
            if (!samples.isEmpty() && samples != previous[channel]) {
                paints[channel].append(clock.elapsed());
                previous[channel] = samples;
            }
        }
        return false;
    }
};

static void measureWavePage(MainWindow& window)
{
    using namespace VaporView;
    auto *page = window.findChild<QWidget *>("waveformMonitorPage");
    for (auto *button : window.findChildren<QPushButton *>("appSidebarButton"))
        if (button->accessibleName() == QStringLiteral("波形") || button->accessibleName() == "Waveforms") button->click();
    require(page && page->isVisible(), "normal waveform navigation opens page");
    WavePaintProbe probe;
    probe.panel = window.findChild<TcpWavePanel *>();
    for (int i = 0; i < 2; ++i) {
        probe.plots[i] = page->findChild<QWidget *>(QString("wavePageH1Channel%1").arg(i));
        require(probe.plots[i] && probe.plots[i]->isVisible(), "both H1 plots visible");
        probe.plots[i]->installEventFilter(&probe);
    }
    probe.clock.start();
    struct Arrivals {
        std::mutex mutex;
        std::array<QVector<qint64>, 2> times;
    };
    auto arrivals = std::make_shared<Arrivals>();
    auto *service = window.testRemoteSkyController()->telemetryService();
    const auto observer = QObject::connect(service, &GroundTelemetryService::fpgaWaveformUpdated, service,
        [arrivals, clock = probe.clock](const FpgaWave::CompletedStream& stream) {
            if (stream.source != 0x30 && stream.source != 0x31) return;
            std::lock_guard lock(arrivals->mutex);
            arrivals->times[stream.source - 0x30].append(clock.elapsed());
        }, Qt::DirectConnection);
    QEventLoop loop;
    QTimer pulse;
    QVector<qint64> pulses;
    pulse.setTimerType(Qt::PreciseTimer);
    QObject::connect(&pulse, &QTimer::timeout, &loop, [&] { pulses.append(probe.clock.elapsed()); });
    pulse.start(10);
    QTimer::singleShot(12000, &loop, &QEventLoop::quit);
    loop.exec();
    QObject::disconnect(observer);
    auto summarize = [](const char *label, int channel, const QVector<qint64>& times) {
        require(times.size() >= 2, "enough distinct samples to measure");
        QVector<qint64> gaps;
        for (qsizetype i = 1; i < times.size(); ++i) gaps.append(times[i] - times[i-1]);
        std::sort(gaps.begin(), gaps.end());
        const auto p95 = gaps[(gaps.size()-1)*95/100];
        std::cout << label << " " << channel << " n=" << gaps.size() << " p50=" << gaps[(gaps.size()-1)/2]
            << " p95=" << p95 << " max=" << gaps.last() << " >250ms="
            << std::count_if(gaps.begin(), gaps.end(), [](auto ms) { return ms > 250; }) << std::endl;
        return std::pair{p95, gaps.last()};
    };
    bool smooth = true;
    for (int i = 0; i < 2; ++i) {
        std::lock_guard lock(arrivals->mutex);
        summarize("receiver", i, arrivals->times[i]);
        const auto [p95, longest] = summarize("paint", i, probe.paints[i]);
        smooth &= p95 < 250 && longest < 500 && probe.paints[i].size() > 48;
    }
    summarize("GUI heartbeat", 0, pulses);
    require(smooth, "both visible channels sustain new waveforms through realistic remote TCP");
}

// Windows can defer timers while the GUI continues dispatching paints. Observe
// both the periodic probe and the visible window's own update requests.
class WindowHeartbeat final : public QObject {
public:
    explicit WindowHeartbeat(QWidget& window) : window_(window) {
        clock.start();
        window_.installEventFilter(this);
        timer_.setTimerType(Qt::PreciseTimer);
        connect(&timer_, &QTimer::timeout, this, &WindowHeartbeat::sample);
        timer_.start(10);
    }
    void stop() {
        timer_.stop();
        window_.removeEventFilter(this);
        sample();
    }
    QElapsedTimer clock;
    QVector<qint64> delays;
    int paintCount = 0;

private:
    void sample() {
        const auto now = clock.elapsed();
        if (now - previous_ < 10) return;
        delays.append(now - previous_);
        previous_ = now;
    }
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Paint) ++paintCount;
        if (event->type() == QEvent::UpdateRequest) sample();
        return false;
    }
    QWidget& window_;
    QTimer timer_;
    qint64 previous_ = 0;
};

static void simulatedSkyWorkflow(const QString& gatewayInterpreter = {}, const QString& gatewayScript = {},
                                 bool switchTransportOnly = false, bool measureWave = false)
{
    using namespace VaporView;
    QTemporaryDir directory;
    require(directory.isValid(), "temporary Sky configuration");
    LogService logs("RemoteSimulatorWorkflow", nullptr, directory.filePath("logs"), directory.filePath("logs"));
    QTcpServer reservation;
    require(reservation.listen(QHostAddress::LocalHost, 0), "reserve simulator port");
    const auto port = reservation.serverPort(); reservation.close();
    struct Child {
        QProcess process;
        ~Child() {
            if (process.state() == QProcess::NotRunning) return;
            process.write("quit\n"); process.closeWriteChannel();
            if (!process.waitForFinished(5000)) { process.kill(); process.waitForFinished(3000); }
        }
    } child;
    const auto executable = QCoreApplication::applicationDirPath() + "/VaporViewSkyCore"
#ifdef Q_OS_WIN
        ".exe"
#endif
        ;
    child.process.setProcessChannelMode(QProcess::MergedChannels);
    auto childExecutable = executable;
    if (measureWave) {
        // SkyCore writes its primary log next to its executable. Isolate that too.
        childExecutable = directory.filePath(QFileInfo(executable).fileName());
        require(QFile::copy(executable, childExecutable), "stage simulator in the temporary directory");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("LOCALAPPDATA", directory.path());
        environment.insert("VAPORVIEW_SETTINGS_DIR", directory.path());
        environment.insert("PATH", QCoreApplication::applicationDirPath() + QDir::listSeparator() + environment.value("PATH"));
        child.process.setProcessEnvironment(environment);
        child.process.setWorkingDirectory(directory.path());
    }
    child.process.start(childExecutable, {"--simulate", "--sky-config", directory.filePath("sky.json"),
        "--telemetry-transport", "tcp", "--telemetry-host", "127.0.0.1",
        "--telemetry-tcp-port", QString::number(port), "--ipc-port", "0"});
    require(child.process.waitForStarted(5000), "real SkyCore simulator starts");
    require(waitUntil([&] { return child.process.bytesAvailable() > 0; }), "SkyCore creates startup output");
    if (!gatewayInterpreter.isEmpty()) {
        require(reservation.listen(QHostAddress::LocalHost, 0), "reserve isolated ground gateway port");
        auto settings = applicationConfigSettings();
        settings.setValue(QStringLiteral("Gateway/device_id"), QStringLiteral("simulated-ground"));
        settings.setValue(QStringLiteral("Gateway/listener_port"), reservation.serverPort());
        VaporView::Ground::Gateway::GatewayListenerConfig listener;
        const auto pemError = VaporView::Test::prepareGatewayTestTls(directory.path(), listener);
        require(pemError.isEmpty(), qPrintable(pemError));
        settings.setValue("Gateway/listener_enabled", true);
        settings.setValue("Gateway/listener_address", "127.0.0.1");
        settings.setValue("Gateway/listener_certificate_file", listener.certificateFile);
        settings.setValue("Gateway/listener_private_key_file", listener.privateKeyFile);
        reservation.close();
    }
    if (measureWave) applicationConfigSettings().setValue("Gateway/listener_enabled", false);
    MainWindow window(nullptr, std::make_shared<VaporView::Ground::Calibration::CalibrationService>(directory.path()));
    QMetaObject::invokeMethod(&window, "onDataSourceModeChanged", Q_ARG(int, 1));
    auto &state = MainWindowRtcmTestAccess::state(window);
    state.developer_options_action_->setChecked(true);
    state.remote_sky_link_config_.transport = TelemetryTransportType::Tcp;
    state.remote_sky_link_config_.tcpHost = "127.0.0.1";
    state.remote_sky_link_config_.tcpPort = port;
    state.fpga_home_disabled_sources_[1].clear();
#ifdef Q_OS_WIN
    // Keep Qt painting, but avoid blocking on GDI presentation to an isolated desktop.
    if (gatewayInterpreter.isEmpty() && gatewayScript.isEmpty() && !switchTransportOnly && !measureWave)
        window.setAttribute(Qt::WA_DontShowOnScreen);
#endif
    window.show();
    QMetaObject::invokeMethod(&window, "onTelemetryLinkClicked");
    require(waitUntil([&] { return state.remote_config_session_.loaded && state.remote_sky_online_; }), "simulator telemetry handshake");
    if (switchTransportOnly) {
        const auto linkGeneration = window.testRemoteSkyController()->linkGeneration();
        require(state.remote_config_session_.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay,
                "unified simulator starts in FPGA mode");
        state.sensor_transport_switch_->selectionRequested(false);
        require(waitUntil([&] {
            return !state.remote_config_session_.applying &&
                   state.remote_config_session_.baseline.sensor_transport_path == SensorTransportPath::DirectDevices;
        }), "switch to simulated direct devices on the same telemetry link");
        require(window.testRemoteSkyController()->deviceState(SkyDeviceId::Ptb) == DeviceState::Disconnected &&
                !state.current_ptb_.valid, "simulated direct devices wait for the title-bar connection command");
        QMetaObject::invokeMethod(&window, "onConnectClicked");
        require(waitUntil([&] {
            return state.current_ptb_.valid && state.current_ptb_.pressure_hpa > 989 && state.current_ptb_.pressure_hpa < 1015;
        }), "title-bar connection starts direct simulated sensor data");

        state.sensor_transport_switch_->selectionRequested(true);
        require(waitUntil([&] {
            return !state.remote_config_session_.applying &&
                   state.remote_config_session_.baseline.sensor_transport_path == SensorTransportPath::FpgaRelay;
        }), "switch back to simulated FPGA on the same telemetry link");
        QSet<quint16> harmonicSources;
        const auto cycleConnection = QObject::connect(window.testRemoteSkyController()->telemetryService(),
            &GroundTelemetryService::fpgaCycleFeatureUpdated, &window, [&](quint64, const auto& stream) {
                if (stream.complete && stream.normalizedFeature && stream.normalizedFeature->validPoints > 0 &&
                    std::isfinite(stream.normalizedFeature->peak)) {
                    harmonicSources.insert(stream.source);
                }
            });
        QMetaObject::invokeMethod(&window, "onConnectClicked");
        require(waitUntil([&] {
            return state.fpga_session_.remoteStatus.value("ready").toBool() &&
                   state.fpga_session_.remoteStatus.value("simulation").toBool() &&
                   harmonicSources.contains(0x30) && harmonicSources.contains(0x31);
        }, 15000), "switching back receives both simulated FPGA DLIA channels");
        QObject::disconnect(cycleConnection);
        require(window.testRemoteSkyController()->linkGeneration() == linkGeneration,
                "transport switches do not reopen the telemetry connection");
        auto *enable = window.findChild<QAbstractButton*>("fpgaMotorEnable");
        auto *run = window.findChild<QAbstractButton*>("fpgaMotorRun");
        auto *disable = window.findChild<QAbstractButton*>("fpgaMotorDisable");
        auto *steps = window.findChild<QDoubleSpinBox*>("fpgaMotorSteps");
        auto *progress = window.findChild<QLabel*>("fpgaMotorProgress");
        require(enable && run && disable && steps && progress, "remote simulator motor controls exist");
        const auto readMotor = [&](quint32 address) {
            return quint32(state.fpga_session_.remoteStatus.value("registers").toObject()
                .value(QString::number(address)).toDouble());
        };
        require(waitUntil([&] { return enable->isEnabled() && readMotor(0x6700) == 0x00470200; }, 10000),
                "simulated motor is ready on the real SkyCore connection");
        enable->click();
        require(waitUntil([&] { return run->isEnabled() && readMotor(0x6704) == 1; }, 10000),
                "SkyCore confirms simulated drive enable");
        for (const int displacement : {100, -100}) {
            const auto priorId = readMotor(0x6734);
            const auto priorPosition = readMotor(0x6724);
            steps->setValue(displacement);
            run->click();
            require(!run->isEnabled(), "Run locks immediately for each move");
            const bool completed = waitUntil([&] {
                return run->isEnabled() && progress->text().contains(QStringLiteral("设备已确认运动结束"))
                    && readMotor(0x6734) == priorId + 1 && readMotor(0x6724) == priorPosition + quint32(displacement);
            }, 10000);
            if (!completed) std::cerr << "Motor progress " << progress->text().toUtf8().constData()
                << " enabled " << run->isEnabled() << " id " << readMotor(0x6734)
                << " position " << readMotor(0x6724) << " remaining " << readMotor(0x6728)
                << " status " << readMotor(0x6708) << " error " << readMotor(0x670c) << '\n';
            require(completed, "SkyCore forwards each natural completion and position so Ground permits the next move");
            require(readMotor(0x6704) == 1, "natural completion preserves drive enable");
        }
        disable->click();
        require(waitUntil([&] { return run->isEnabled() && readMotor(0x6704) == 0; }, 10000),
                "remote simulator workflow ends with the drive disabled");
        std::cout << "Two successive natural relative moves passed through the real SkyCore TCP workflow\n";
        std::cout << "SkyCore simulation switched FPGA -> direct -> FPGA on one connection\n";
        return;
    }
    QElapsedTimer initialLayout; initialLayout.start();
    waitUntil([&] { return initialLayout.elapsed() >= 500; });
    WindowHeartbeat connectHeartbeat(window);
    QMetaObject::invokeMethod(&window, "onConnectClicked");
    const auto ready = [&] {
        for (const auto device : {SkyDeviceId::Ptb, SkyDeviceId::Epsilon, SkyDeviceId::Hc2a, SkyDeviceId::Lidar,SkyDeviceId::TemperatureController,
                 SkyDeviceId::Ai8TemperatureController, SkyDeviceId::Bmp390, SkyDeviceId::Sht45,
                 SkyDeviceId::WaveTcp})
            if (!MainWindowRtcmTestAccess::valid(window, device)) return false;
        return state.fpga_home_connect_queue_.isEmpty() && !state.fpga_session_.requestId
            && window.testRemoteSkyController()->waveformPacketRate(4) > 0;
    };
    const bool connected = waitUntil(ready, 20000);
    connectHeartbeat.stop();
    if (!connected) {
        for (auto device : {SkyDeviceId::Ptb, SkyDeviceId::Epsilon, SkyDeviceId::Hc2a, SkyDeviceId::Lidar,
            SkyDeviceId::Ai8TemperatureController, SkyDeviceId::Bmp390, SkyDeviceId::Sht45, SkyDeviceId::TemperatureController, SkyDeviceId::WaveTcp})
            std::cerr << "DEVICE " << int(device) << " valid=" << MainWindowRtcmTestAccess::valid(window,device)
                << " reason=" << MainWindowRtcmTestAccess::invalid(window,device).toStdString() << std::endl;
        std::cerr << "queue=" << state.fpga_home_connect_queue_.size() << " request=" << state.fpga_session_.requestId
            << " wave=" << window.testRemoteSkyController()->waveformPacketRate(4) << std::endl;
        std::cerr << child.process.readAll().constData() << std::endl;
    }
    require(connected, "one title click connects real SkyCore simulated sensors, summaries and waveform rate");
    require(state.fpga_session_.remoteStatus.value("simulation").toBool(), "Sky identifies simulation");
    if (measureWave) {
        measureWavePage(window);
        return;
    }
    if (!gatewayInterpreter.isEmpty()) {
        checkGatewayRecording(window, directory, gatewayInterpreter, gatewayScript);
        window.testRemoteSkyController()->close();
        window.close();
        return;
    }
    const auto actualRegisters=state.fpga_session_.remoteStatus.value("registers").toObject();
    require(actualRegisters.value(QString::number(0x6800)).toInt()==0x00480100
            &&actualRegisters.value(QString::number(0x6900)).toInt()==0x00490100
            &&state.fpga_session_.remoteStatus.value("tec103_connected").toBool() &&
            MainWindowRtcmTestAccess::valid(window, SkyDeviceId::TemperatureController),
            "default production simulator exposes two identified native TEC103 controllers alongside HC2A");
    auto &connectDelays = connectHeartbeat.delays;
    require(!connectDelays.isEmpty(), "connection heartbeat samples");
    std::sort(connectDelays.begin(), connectDelays.end());
    std::cout << "Connecting: p95Ms=" << connectDelays[(connectDelays.size()-1)*95/100]
        << " maxMs=" << connectDelays.last() << std::endl;
    require(connectDelays[(connectDelays.size()-1)*95/100] < 100 && connectDelays.last() < 250,
        "GUI stays responsive throughout connect-all animations");
    require(waitUntil([&]{return state.current_temperature_controller_.valid
        &&std::isfinite(state.current_temperature_controller_.channels[0].measured_temperature_c)
        &&std::isfinite(state.current_temperature_controller_.channels[1].measured_temperature_c);}),
        "both physical TEC103 internal TC1 channels reach Ground through a real SkyCore TCP connection");
    bool temperatureConfirmed=false;
    const auto temperatureObserver=QObject::connect(state.rd105_device_session_.get(),
        &VaporView::Ground::Devices::Rd105DeviceSession::operationFinished,&window,
        [&](const VaporView::Ground::Devices::Rd105SessionResult& result) {
            if(result.command==CommandId::SetTemperatureTarget&&result.payload.channel==2)temperatureConfirmed=result.success();
        });
    MainWindowRtcmTestAccess::setTemperature(window,2,-10.12345);
    require(waitUntil([&]{return temperatureConfirmed
        &&std::abs(state.current_temperature_controller_.channels[1].target_temperature_c+10.12345)<1e-8;},10000),
        "remote TEC103 physical channel two setpoint completes only after native device readback");
    require(std::abs(state.current_temperature_controller_.channels[0].target_temperature_c-25.0)<1e-8,
        "remote physical channel two write preserves the first TEC103 target");
    QObject::disconnect(temperatureObserver);
    require(waitUntil([&] { return state.current_hc2a_.valid && state.current_hc2a_.temperature > 17.5
        && state.current_hc2a_.temperature < 21.6 && state.current_hc2a_.humidity > 55.0
        && state.current_hc2a_.humidity < 76.0; }), "simulator environmental values reach ground UI");
    const auto initialTemperature = state.current_hc2a_.temperature, initialHumidity = state.current_hc2a_.humidity;
    require(waitUntil([&] { return std::abs(state.current_hc2a_.temperature - initialTemperature) > 0.001
        && std::abs(state.current_hc2a_.humidity - initialHumidity) > 0.001; }), "environmental values fluctuate");
    require(waitUntil([&] { const auto cycles = state.fpga_session_.remoteStatus.value("acquisition_cycles").toObject();
        return cycles.value("count").toString().toULongLong() > 0 && cycles.value("window_ms").toDouble() > 0
            && cycles.value("rate_hz").toDouble() > 0; }), "Sky reports actual acquisition cycle count and window");
    const auto registers = state.fpga_session_.remoteStatus.value("registers").toObject();
    // WMS supplies acquisition cycle labels; physical DAC outputs remain independent.
    for (const quint32 address : {0x3004u, 0x3104u})
        require(registers.value(QString::number(address)).toInt() == 0, "title connection leaves DAC off");
    require(state.remote_status_.recording_state == 0, "title connection leaves recording off");
    QElapsedTimer settle; settle.start(); waitUntil([&] { return settle.elapsed() >= 500; });
    WindowHeartbeat liveHeartbeat(window);
    waitUntil([&] { return liveHeartbeat.clock.elapsed() >= 2500; }, 4000);
    liveHeartbeat.stop();
    auto &delays = liveHeartbeat.delays;
    require(!delays.isEmpty(), "live remote GUI heartbeat samples");
    std::sort(delays.begin(), delays.end());
    const auto p95 = delays[(delays.size() - 1) * 95 / 100];
    std::cout << "Remote simulator: heartbeatSamples=" << delays.size() << " p95Ms=" << p95
        << " maxMs=" << delays.last() << " paintCount=" << liveHeartbeat.paintCount << std::endl;
    require(liveHeartbeat.paintCount > 1, "main window paints repeatedly during live simulated telemetry");
    require(p95 < 100 && delays.last() < 250, "display event loop stays responsive during live simulated telemetry");
    state.disconnect_btn_->trigger();
    require(state.home_device_disconnecting_.contains(SkyDeviceId::Epsilon)
        && state.home_device_action_spinner_timer_->isActive(), "bulk disconnect starts capsule animation");
    require(waitUntil([&] { return !state.fpga_session_.requestId
        && !state.fpga_session_.remoteStatus.value("connected").toBool(); }), "bulk disconnect completes");
    require(waitUntil([&] { return state.home_device_disconnecting_.isEmpty(); }), "disconnect animation settles");
    window.testRemoteSkyController()->close(); window.close();
    child.process.write("quit\n"); child.process.closeWriteChannel();
    require(child.process.waitForFinished(8000) && child.process.exitStatus() == QProcess::NormalExit
        && child.process.exitCode() == 0, "SkyCore exits normally");
}
int main(int argc, char **argv)
{
    require(VaporViewTest::SettingsSandbox::initialized, "isolated application settings");
    qputenv("QT_STYLE_OVERRIDE", "Fusion");
    QApplication app(argc, argv);
    try {
    const auto args = app.arguments();
    if (args.contains("--config-legacy-read-retry")) {
        configApplyWorkflow(false, false, false, ConfigRetryTest::LegacyRead);
        return 0;
    }
    if (args.contains("--config-contextual-read-retry")) {
        configApplyWorkflow(false, false, false, ConfigRetryTest::ContextualRead);
        return 0;
    }
    if (args.contains("--config-legacy-apply-retry")) {
        configApplyWorkflow(false, false, false, ConfigRetryTest::LegacyApply);
        return 0;
    }
    if (args.contains("--config-late-result") || args.contains("--wave-config-timeout") ||
        args.contains("--config-read-timeout") || args.contains("--config-invalid-result")) {
        configApplyWorkflow(args.contains("--wave-config-timeout"), args.contains("--config-read-timeout"),
                            args.contains("--config-invalid-result"));
        return 0;
    }
    if (args.contains("--wave-page-cadence")) {
        simulatedSkyWorkflow({}, {}, false, true);
        return 0;
    }
    if (args.contains("--simulation-switch-only")) {
        simulatedSkyWorkflow({}, {}, true);
        return 0;
    }
    if (args.size() >= 2 && (args[1] == "--gateway-browser" || args[1] == "--gateway") &&
        VaporView::Test::gatewayOpenSslExecutable().isEmpty()) return 77;
    if (args.size() == 3 && args[1] == "--gateway-browser") {
        const auto node = qEnvironmentVariable("VAPORVIEW_TEST_GATEWAY_NODE");
        if (node.isEmpty()) {
            std::cout << "SKIP: set VAPORVIEW_TEST_GATEWAY_NODE to enable the Playwright browser workflow\n";
            return 77;
        }
        simulatedSkyWorkflow(node, args[2]);
        return 0;
    }
    if (args.size() == 4 && args[1] == "--gateway") {
        const auto python = qEnvironmentVariable("VAPORVIEW_TEST_GATEWAY_PYTHON", args[2]);
        if (QProcess::execute(python, {"-c", "import websocket"}) != 0) {
            std::cout << "SKIP: gateway workflow requires Python with websocket-client\n";
            return 77;
        }
        simulatedSkyWorkflow(python, args[3]);
        return 0;
    }
#ifdef Q_OS_WIN
    if (args.contains("--developer-simulation-only")) {
        MainWindow window;
        auto& state = MainWindowRtcmTestAccess::state(window);
        QTcpServer reservation;
        require(reservation.listen(QHostAddress::LocalHost, 0), "reserve loopback port for menu simulation");
        state.remote_sky_link_config_.tcpPort = reservation.serverPort();
        reservation.close();
        auto *action = window.findChild<QAction *>("remoteSimulationAction");
        require(action && state.developer_menu_->actions().contains(action), "developer menu has remote simulation");
        window.show();
        auto *menuButton = state.title_menu_btn_;
        menuButton->click();
        auto *developer = window.findChild<QToolButton *>("titleMenuDeveloperSectionAction");
        require(developer, "developer section is present in the title menu");
        const QPoint center = developer->rect().center();
        QEnterEvent enter(center, center, developer->mapToGlobal(center));
        QApplication::sendEvent(developer, &enter);
        QToolButton *entry = nullptr;
        require(waitUntil([&] {
            for (auto *row : window.findChildren<QToolButton *>())
                if (row->objectName() == "titleMenuRemoteSimulationAction" &&
                    row->isVisible()) { entry = row; return true; }
            return false;
        }), "remote simulation is visible in the title menu");
        entry->click();
        require(waitUntil([&] { return state.remote_sky_online_ && state.remote_config_session_.loaded &&
            state.remote_config_session_.desired.sensor_transport_path == VaporView::SensorTransportPath::FpgaRelay &&
            MainWindowRtcmTestAccess::valid(window, VaporView::SkyDeviceId::Epsilon); }, 20000),
            "developer action launches and connects real SkyCore simulated FPGA devices");
        require(action->isChecked() && state.remote_sky_mode_ && state.remote_sky_link_config_.tcpHost == "127.0.0.1",
            "remote simulation selects the loopback Sky link");
        action->trigger();
        require(waitUntil([&] { return action->isEnabled() && !state.remote_sky_controller_->isOpen() &&
            !window.findChild<QProcess *>("remoteSimulationProcess"); }), "unchecking stops the owned simulator");
        return 0;
    }
#endif
    workflow(false); workflow(true);
    if (!app.arguments().contains("--title-actions-only")) simulatedSkyWorkflow();
    QComboBox baud;
    const auto capabilities = VaporView::hostSerialLinkBaudCapabilities();
    VaporView::configureSerialBaudRateCombo(&baud, capabilities, "115200");
    baud.lineEdit()->setSelection(1, 2);
    for (int i = 0; i < 100; ++i) VaporView::configureSerialBaudRateCombo(&baud, capabilities, "115200");
    require(baud.lineEdit()->selectedText() == "15", "unchanged refresh preserves editing and avoids model reset");
    std::cout << "Remote connection workflow passed\n";
    } catch (const std::exception &error) { std::cerr << "FAIL: " << error.what() << std::endl; return 1; }
}
