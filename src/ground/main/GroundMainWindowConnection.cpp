#include "SkyHostHistory.h"
#include "ground/widgets/DeviceActionButton.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "FpgaSensorAdapter.h"
#include "shared/diagnostics/UiStallTracer.h"
#include "ground/calibration/CalibrationService.h"
#include "shared/session/HarmonicWaveform.h"
#include "ground/devices/DeviceRatePolicy.h"
#include "ground/widgets/SerialPortComboSupport.h"
#include "SerialBaudRateCapabilities.h"
#include "SerialBaudRate.h"

#include <QJsonArray>

namespace
{

constexpr const char *kHomeDeviceIconKeyProperty = "_vv_home_device_icon_key";

bool setDynamicPropertyIfChanged(QObject *object, const char *name, const QVariant& value)
{
    if (!object || object->property(name) == value)
    {
        return false;
    }
    object->setProperty(name, value);
    return true;
}

void setLabelTextIfChanged(QLabel *label, const QString& text)
{
    if (label && label->text() != text)
    {
        label->setText(text);
    }
}

void setWidgetToolTipIfChanged(QWidget *widget, const QString& text)
{
    if (widget && widget->toolTip() != text)
    {
        widget->setToolTip(text);
    }
}

}  // namespace

void MainWindow::updateConnectionStatus(bool connected)
{
    if (isUiTestMode())
    {
        Q_UNUSED(connected);
        const std::array devices{VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb,
                                 VaporView::SkyDeviceId::Hc2a, VaporView::SkyDeviceId::Lidar,
                                 VaporView::SkyDeviceId::TemperatureController,
                                 VaporView::SkyDeviceId::Tec103Remote,
                                 VaporView::SkyDeviceId::Ai8TemperatureController,
                                 VaporView::SkyDeviceId::WaveTcp};
        const bool anyConnected = isFpgaRelayPath() ? state_->fpga_page_->uiTestConnected() : std::any_of(devices.cbegin(), devices.cend(),
            [this](VaporView::SkyDeviceId device) {
                return state_->ui_test_model_->deviceState(device) == VaporView::DeviceState::Connected;
            });
        const bool fpgaBusy = isFpgaRelayPath() && (state_->fpga_sim_busy_
            || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All || !state_->fpga_home_connect_queue_.isEmpty());
        state_->connect_btn_->setEnabled(!anyConnected && !state_->ui_test_connection_in_progress_ && !fpgaBusy);
        state_->cancel_connect_btn_->setEnabled(state_->ui_test_connection_in_progress_);
        state_->disconnect_btn_->setEnabled(anyConnected && !state_->ui_test_connection_in_progress_);
        state_->refresh_ports_btn_->setEnabled(!state_->ui_test_connection_in_progress_);
        if (state_->device_config_.auto_detect_ports_btn)
        {
            state_->device_config_.auto_detect_ports_btn->setEnabled(!state_->ui_test_connection_in_progress_);
            state_->device_config_.auto_detect_ports_btn->setText(state_->is_english_ ? QStringLiteral("Auto Detect Ports")
                                                                                       : QStringLiteral("自动识别串口"));
        }
        for (QAction *action : {state_->epsilon_reconfigure_action_, state_->epsilon_rtcm_port_action_,
                                state_->epsilon_packet_rates_action_, state_->rtk_config_action_})
        {
            if (action) action->setEnabled(true);
        }
        updateRecordingActionStates();
        updateHomeDeviceStatusCapsules();
        updateTemperatureTitleButtonsState();
        updateDeviceConfigState();
        return;
    }
    const bool localWaveformConnected = !isRemoteSkyMode() && state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected();
    const bool localWaveformConnecting = !isRemoteSkyMode() && state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnecting();
    connected = connected || localWaveformConnected || state_->fpga_ready_;
    state_->is_connected_ = connected;
    const bool uiBusy = state_->connection_attempt_in_progress_ || state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_ || localWaveformConnecting;
    const bool inputsEnabled = !connected && !state_->fpga_connected_ && !state_->fpga_busy_ && !state_->fpga_replaying_ && !uiBusy;

    state_->connect_btn_->setEnabled(inputsEnabled);
    state_->cancel_connect_btn_->setEnabled(state_->connection_attempt_in_progress_);
    state_->disconnect_btn_->setEnabled((connected || state_->fpga_connected_) && !state_->connection_attempt_in_progress_ && !state_->epsilon_reconfigure_in_progress_);
    state_->refresh_ports_btn_->setEnabled(inputsEnabled);
    if (state_->epsilon_reconfigure_action_)
    {
        state_->epsilon_reconfigure_action_->setEnabled(!uiBusy);
    }
    if (state_->epsilon_rtcm_port_action_)
    {
        state_->epsilon_rtcm_port_action_->setEnabled(!uiBusy);
    }
    if (state_->epsilon_packet_rates_action_)
    {
        state_->epsilon_packet_rates_action_->setEnabled(!uiBusy);
    }
    if (state_->device_config_.auto_detect_ports_btn)
    {
        const bool remoteDetectionAvailable = isRemoteSkyMode() &&
            (isUiTestMode() || (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()));
        state_->device_config_.auto_detect_ports_btn->setEnabled(isRemoteSkyMode()
            ? remoteDetectionAvailable
            : (!connected && !state_->fpga_connected_ && !state_->fpga_busy_ && !state_->fpga_replaying_ && !state_->connection_attempt_in_progress_ && !state_->epsilon_reconfigure_in_progress_));
        state_->device_config_.auto_detect_ports_btn->setText(state_->port_detection_in_progress_
            ? (state_->is_english_ ? "Cancel Auto Detect" : "取消自动识别")
            : (state_->is_english_ ? "Auto Detect Ports" : "自动识别串口"));
        state_->device_config_.auto_detect_ports_btn->setToolTip(state_->port_detection_in_progress_
            ? (state_->is_english_ ? "Stop the current serial-port detection task." : "停止当前串口自动识别任务。")
            : (state_->is_english_ ? "Probe available serial ports and automatically assign detected devices."
                           : "扫描可用串口，并将识别出的设备自动填入对应端口。"));
    }

    for (QComboBox *combo : {state_->device_config_.epsilon_port_combo,
                             state_->device_config_.ptb_port_combo,
                             state_->device_config_.hc2a_port_combo,
                             state_->device_config_.lidar_port_combo,
                             state_->device_config_.temperature_port_combo,
                             state_->device_config_.tec_remote_port_combo,
                             state_->device_config_.ai8_temperature_port_combo})
    {
        if (combo) combo->setEnabled(inputsEnabled);
    }
    updateTemperatureControllerTitleText();
    for (QComboBox *combo : {state_->device_config_.epsilon_baud_combo,
                             state_->device_config_.ptb_baud_combo,
                             state_->device_config_.hc2a_baud_combo,
                             state_->device_config_.lidar_baud_combo,
                             state_->device_config_.temperature_baud_combo,
                             state_->device_config_.tec_remote_baud_combo,
                             state_->device_config_.ai8_temperature_baud_combo})
    {
        if (combo) combo->setEnabled(inputsEnabled);
    }
    for (QPushButton* button : {state_->imu_apply_btn_, state_->imu_hi91_btn_, state_->imu_hi92_btn_, state_->imu_baud_115200_btn_, state_->imu_baud_921600_btn_,
                                state_->imu_rate_100_btn_, state_->imu_rate_200_btn_, state_->imu_rate_500_btn_, state_->imu_rate_1000_btn_})
    {
        if (button)
        {
            button->setEnabled(!state_->connection_attempt_in_progress_ && !state_->port_detection_in_progress_ && !state_->epsilon_reconfigure_in_progress_);
        }
    }

    updateSourceModeUi();
    updateRecordingActionStates();
}

bool MainWindow::homeDeviceConnected(VaporView::SkyDeviceId device) const
{
    if (isFpgaRelayPath()) return homeFpgaDeviceState(device)==VaporView::DeviceState::Connected;
    if (isUiTestMode())
    {
        return state_->ui_test_model_->deviceState(device) == VaporView::DeviceState::Connected;
    }
    if (isRemoteSkyMode())
    {
        return state_->remote_sky_controller_->deviceState(device) == VaporView::DeviceState::Connected;
    }

    const CollectorSnapshot collectors = snapshotCollectors();
    switch (device)
    {
    case VaporView::SkyDeviceId::Bmp390:
    case VaporView::SkyDeviceId::Sht45:
        return state_->internal_serial_controller_&&state_->internal_serial_controller_->state(device)==VaporView::DeviceState::Connected;
    case VaporView::SkyDeviceId::Epsilon:
        return collectors.epsilon && collectors.epsilon->isRunning();
    case VaporView::SkyDeviceId::Ptb:
        return collectors.ptb && collectors.ptb->isRunning();
    case VaporView::SkyDeviceId::Hc2a:
        return collectors.hc2a && collectors.hc2a->isRunning();
    case VaporView::SkyDeviceId::Lidar:
        return collectors.lidar && collectors.lidar->isRunning();
    case VaporView::SkyDeviceId::Tec103InSitu:
    case VaporView::SkyDeviceId::TemperatureController:
        return collectors.temperature_controller && collectors.temperature_controller->isRunning();
    case VaporView::SkyDeviceId::Tec103Remote:
        return collectors.tec103_remote && collectors.tec103_remote->isRunning();
    case VaporView::SkyDeviceId::Ai8TemperatureController:
        return collectors.ai8_temperature_controller && collectors.ai8_temperature_controller->isRunning();
    case VaporView::SkyDeviceId::WaveTcp:
        return state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected();
    case VaporView::SkyDeviceId::All:
        return false;
    }
    return false;
}

bool MainWindow::localDeviceEnabled(VaporView::SkyDeviceId device) const
{
    if (isUiTestMode() || isRemoteSkyMode())
    {
        return true;
    }

    switch (device)
    {
    case VaporView::SkyDeviceId::Bmp390: return state_->local_device_config_.bmp390.enabled;
    case VaporView::SkyDeviceId::Sht45: return state_->local_device_config_.sht45.enabled;
    case VaporView::SkyDeviceId::Epsilon:
        return state_->local_device_config_.epsilon.enabled;
    case VaporView::SkyDeviceId::Ptb:
        return state_->local_device_config_.ptb.enabled;
    case VaporView::SkyDeviceId::Hc2a:
        return state_->local_device_config_.hc2a.enabled;
    case VaporView::SkyDeviceId::Lidar:
        return state_->local_device_config_.lidar.enabled;
    case VaporView::SkyDeviceId::Tec103InSitu:
    case VaporView::SkyDeviceId::TemperatureController:
        return state_->local_device_config_.temperatureController.enabled;
    case VaporView::SkyDeviceId::Tec103Remote:
        return state_->local_device_config_.tecRemote.enabled;
    case VaporView::SkyDeviceId::Ai8TemperatureController:
        return state_->local_device_config_.ai8TemperatureController.enabled;
    case VaporView::SkyDeviceId::All:
        return true;
    case VaporView::SkyDeviceId::WaveTcp:
        return state_->local_device_config_.waveTcpEnabled;
    }
    return true;
}

bool MainWindow::homeDevicePortSelected(VaporView::SkyDeviceId device) const
{
    if (device == VaporView::SkyDeviceId::WaveTcp)
    {
        return state_->tcp_wave_panel_ != nullptr;
    }

    auto portSelected = [](const QString& text, bool manualEntry) {
        return !manualEntry && !text.isEmpty() && !text.startsWith(QStringLiteral("--"));
    };

    switch (device)
    {
    case VaporView::SkyDeviceId::Bmp390: return portSelected(state_->local_device_config_.bmp390.port,false);
    case VaporView::SkyDeviceId::Sht45: return portSelected(state_->local_device_config_.sht45.port,false);
    case VaporView::SkyDeviceId::Epsilon:
        return portSelected(state_->local_device_config_.epsilon.port, false);
    case VaporView::SkyDeviceId::Ptb:
        return portSelected(state_->local_device_config_.ptb.port, false);
    case VaporView::SkyDeviceId::Hc2a:
        return portSelected(state_->local_device_config_.hc2a.port, false);
    case VaporView::SkyDeviceId::Lidar:
        return portSelected(state_->local_device_config_.lidar.port, false);
    case VaporView::SkyDeviceId::Tec103InSitu:
    case VaporView::SkyDeviceId::TemperatureController:
        return portSelected(state_->local_device_config_.temperatureController.port, false);
    case VaporView::SkyDeviceId::Tec103Remote:
        return portSelected(state_->local_device_config_.tecRemote.port, false);
    case VaporView::SkyDeviceId::Ai8TemperatureController:
        return portSelected(state_->local_device_config_.ai8TemperatureController.port, false);
    case VaporView::SkyDeviceId::All:
    case VaporView::SkyDeviceId::WaveTcp:
        return false;
    }
    return false;
}

bool MainWindow::localDeviceActionEnabled(VaporView::SkyDeviceId device, bool connected) const
{
    using VaporView::SkyDeviceId;
    if (device == SkyDeviceId::WaveTcp) return state_->tcp_wave_panel_ != nullptr;
    if (device == SkyDeviceId::Tec103InSitu || device == SkyDeviceId::Tec103Remote)
        return !state_->connection_attempt_in_progress_ && !state_->port_detection_in_progress_ &&
               !state_->epsilon_reconfigure_in_progress_ && !state_->fpga_busy_ && !state_->fpga_replaying_;
    const auto button = connected ? state_->disconnect_btn_ : state_->connect_btn_;
    return button && button->isEnabled();
}

VaporView::DeviceState MainWindow::homeDeviceActionState(VaporView::SkyDeviceId device) const
{
    if (isRemoteSkyMode() && (state_->remote_config_session_.applying || state_->remote_config_session_.reading)) return VaporView::DeviceState::Disabled;
    if (isFpgaRelayPath()) return homeFpgaDeviceActionState(device);
    if (isUiTestMode())
    {
        return state_->ui_test_model_->deviceState(device);
    }
    if (isRemoteSkyMode())
    {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
        {
            return VaporView::DeviceState::Disabled;
        }
        if (device == VaporView::SkyDeviceId::WaveTcp && state_->remote_wave_stream_enable_pending_)
        {
            return VaporView::DeviceState::Connecting;
        }
        const VaporView::DeviceState state = state_->remote_sky_controller_->deviceState(device);
        return state == VaporView::DeviceState::Reconnecting ? VaporView::DeviceState::Connecting : state;
    }

    if (device == VaporView::SkyDeviceId::WaveTcp)
    {
        if (!state_->tcp_wave_panel_)
        {
            return VaporView::DeviceState::Disabled;
        }
        if (state_->tcp_wave_panel_->isConnecting())
        {
            return VaporView::DeviceState::Connecting;
        }
        if (state_->tcp_wave_panel_->isConnected())
        {
            return VaporView::DeviceState::Connected;
        }
        return localDeviceEnabled(device)
            ? VaporView::DeviceState::Disconnected
            : VaporView::DeviceState::Disabled;
    }

    if((device==VaporView::SkyDeviceId::Bmp390||device==VaporView::SkyDeviceId::Sht45)&&state_->internal_serial_controller_
        &&state_->internal_serial_controller_->state(device)==VaporView::DeviceState::Connecting)return VaporView::DeviceState::Connecting;
    if (homeDeviceConnected(device))
    {
        return VaporView::DeviceState::Connected;
    }
    if (!localDeviceEnabled(device))
    {
        return VaporView::DeviceState::Disabled;
    }
    if (!homeDevicePortSelected(device))
    {
        return VaporView::DeviceState::Disabled;
    }
    if (state_->connection_attempt_in_progress_)
    {
        const QVariant singleConnectTargetValue = property(kHomeDeviceSingleConnectTargetProperty);
        if (!singleConnectTargetValue.isValid() ||
            static_cast<VaporView::SkyDeviceId>(singleConnectTargetValue.toInt()) == device)
        {
            return VaporView::DeviceState::Connecting;
        }
    }
    return VaporView::DeviceState::Disconnected;
}

VaporView::DeviceState MainWindow::homeOverviewState(VaporView::SkyDeviceId device, VaporView::DeviceState state) const
{
    using VaporView::DeviceState;
    if (!isFpgaRelayPath()) return state;
    if (!homeFpgaDeviceSelected(device)) return DeviceState::Disabled;
    const auto source = homeFpgaSensorSource(device);
    if (source==0x42 && state==DeviceState::Connected &&
        (isRemoteSkyMode() ? state_->fpga_session_.remoteStatus.value("epsilon_config_paused").toBool()
                           : state_->fpga_epsilon_config_paused_))
        return state; // The transport is connected; FDILink is paused, not a fresh measurement.
    if (state == DeviceState::Connected && source >= 0x40 && source <= 0x46 &&
        !state_->home_online_fpga_sensors_.contains(source)) return DeviceState::Disconnected;
    return state;
}

void MainWindow::triggerHomeDeviceAction(VaporView::SkyDeviceId device, bool overview)
{
    if (!isFpgaRelayPath() && device == VaporView::SkyDeviceId::TemperatureController)
        device = VaporView::SkyDeviceId::Tec103InSitu;
    if (isRemoteSkyMode() && (state_->remote_config_session_.applying || state_->remote_config_session_.reading)) return;
    const auto actionState = homeDeviceActionState(device);
    const auto state = overview ? homeOverviewState(device, actionState) : actionState;
    if (state == VaporView::DeviceState::Disabled ||
        state == VaporView::DeviceState::Connecting ||
        state == VaporView::DeviceState::Reconnecting)
    {
        return;
    }
    const bool connected = state == VaporView::DeviceState::Connected;
    const bool connectRequested = !connected;
    if (isFpgaRelayPath()) {
        setHomeFpgaDeviceEnabled(device,connectRequested);
        return;
    }
    if(!isUiTestMode()&&!isRemoteSkyMode()&&(device==VaporView::SkyDeviceId::Bmp390||device==VaporView::SkyDeviceId::Sht45)) {
        if(connected)state_->internal_serial_controller_->disconnectDevice(device);
        else {
            const auto &config=device==VaporView::SkyDeviceId::Bmp390?state_->local_device_config_.bmp390:state_->local_device_config_.sht45;
            state_->internal_serial_controller_->configure(device,{config.enabled,config.port,config.baudText.toInt(),double(config.sampleRateHz),{}});
            state_->internal_serial_controller_->connectDevice(device);
        }
        return;
    }
    if (isUiTestMode())
    {
        if (!connectRequested)
        {
            state_->ui_test_model_->setDeviceState(device, VaporView::DeviceState::Disconnected);
            if (device == VaporView::SkyDeviceId::WaveTcp && state_->tcp_wave_panel_)
            {
                state_->tcp_wave_panel_->setUiTestConnected(false);
            }
            publishUiTestEvent(QStringLiteral("ui_test_device_disconnected"),
                               (state_->is_english_ ? QStringLiteral("Disconnected %1") : QStringLiteral("已断开%1"))
                                   .arg(homeDeviceDisplayName(device, state_->is_english_)),
                               {{QStringLiteral("device_id"), VaporView::skyDeviceIdName(device)}});
            updateConnectionStatus(false);
            return;
        }
        state_->ui_test_model_->setDeviceState(device, VaporView::DeviceState::Connecting);
        startHomeDeviceActionSpinner(device);
        updateConnectionStatus(false);
        QTimer::singleShot(350, this, [this, device]() {
            if (!isUiTestMode() || state_->ui_test_model_->deviceState(device) != VaporView::DeviceState::Connecting)
            {
                return;
            }
            state_->ui_test_model_->setDeviceState(device, VaporView::DeviceState::Connected);
            if (device == VaporView::SkyDeviceId::WaveTcp && state_->tcp_wave_panel_)
            {
                state_->tcp_wave_panel_->setUiTestConnected(true);
            }
            publishUiTestEvent(QStringLiteral("ui_test_device_connected"),
                               (state_->is_english_ ? QStringLiteral("Connected %1") : QStringLiteral("已连接%1"))
                                   .arg(homeDeviceDisplayName(device, state_->is_english_)),
                               {{QStringLiteral("device_id"), VaporView::skyDeviceIdName(device)}});
            updateConnectionStatus(false);
        });
        return;
    }
    if (isRemoteSkyMode())
    {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
        {
            return;
        }
        if (connectRequested)
        {
            startHomeDeviceActionSpinner(device);
        }
        if (device == VaporView::SkyDeviceId::WaveTcp)
        {
            requestRemoteWaveTcpConnection(connectRequested);
            return;
        }
        sendRemoteDeviceCommand(connectRequested ? VaporView::CommandId::ConnectDevice : VaporView::CommandId::DisconnectDevice,
                                device);
        state_->remote_sky_controller_->setDeviceState(
            device,
            connectRequested ? VaporView::DeviceState::Connecting : VaporView::DeviceState::Disconnected);
        updateRemoteDeviceButtonText(device, state_->remote_sky_controller_->deviceState(device));
        updateHomeDeviceStatusCapsules();
        return;
    }

    if (device == VaporView::SkyDeviceId::Tec103InSitu || device == VaporView::SkyDeviceId::Tec103Remote) {
        if (connected) disconnectLocalTemperatureController(device);
        else connectLocalTemperatureController(device);
        return;
    }
    if (device == VaporView::SkyDeviceId::WaveTcp)
    {
        if (state_->tcp_wave_panel_)
        {
            if (connectRequested)
            {
                startHomeDeviceActionSpinner(device);
            }
            state_->tcp_wave_panel_->toggleConnection();
            updateHomeDeviceStatusCapsules();
        }
        return;
    }

    QAction *action = connected ? state_->disconnect_btn_ : state_->connect_btn_;
    if (action && action->isEnabled())
    {
        if (connectRequested)
        {
            startHomeDeviceActionSpinner(device);
            setProperty(kHomeDeviceSingleConnectTargetProperty, static_cast<int>(device));
        }
        action->trigger();
        if (connectRequested && !state_->connection_attempt_in_progress_)
        {
            setProperty(kHomeDeviceSingleConnectTargetProperty, QVariant());
        }
    }
}

void MainWindow::startHomeDeviceActionSpinner(VaporView::SkyDeviceId device)
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 currentUntilMs = state_->home_device_action_spinner_until_ms_.value(device, 0);
    if (!state_->home_device_action_spinner_started_ms_.contains(device) || currentUntilMs <= nowMs)
    {
        state_->home_device_action_spinner_started_ms_.insert(device, nowMs);
    }
    const qint64 untilMs = nowMs + kHomeDeviceActionSpinnerMinimumMs;
    state_->home_device_action_spinner_until_ms_.insert(device, std::max(currentUntilMs, untilMs));
    if (state_->home_device_action_spinner_timer_ && !state_->home_device_action_spinner_timer_->isActive())
    {
        state_->home_device_action_spinner_timer_->start();
    }
}

bool MainWindow::homeDeviceActionSpinnerActive(VaporView::SkyDeviceId device, qint64 nowMs) const
{
    return state_->home_device_action_spinner_until_ms_.value(device, 0) > nowMs;
}

int MainWindow::homeDeviceActionSpinnerDegrees(VaporView::SkyDeviceId device, qint64 nowMs) const
{
    const qint64 startMs = state_->home_device_action_spinner_started_ms_.value(device, nowMs);
    const qint64 elapsedMs = std::max<qint64>(0, nowMs - startMs);
    const int frame = static_cast<int>((elapsedMs / kHomeDeviceActionSpinnerIntervalMs) %
                                       kHomeDeviceActionSpinnerFrames);
    return (frame * 360) / kHomeDeviceActionSpinnerFrames;
}

void MainWindow::startHomeMotionDeviceActionSpinner(bool disconnecting)
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (state_->home_motion_action_spinner_until_ms_ <= nowMs)
        state_->home_motion_action_spinner_started_ms_ = nowMs;
    state_->home_motion_action_spinner_until_ms_ = nowMs + kHomeDeviceActionSpinnerMinimumMs;
    state_->home_motion_disconnecting_ = disconnecting;
    updateHomeDeviceStatusCapsules();
}

void MainWindow::triggerHomeMotionDeviceAction()
{
    if (state_->virtual_fpga_port_) return;
    if (!state_->motion_page_) return;
    auto *session = state_->motion_page_->session();
    const auto motionState = session->state();
    if (motionState.busy || state_->home_motion_action_spinner_until_ms_ > QDateTime::currentMSecsSinceEpoch() ||
        (!motionState.connected && state_->motion_page_->portName().isEmpty())) return;
    startHomeMotionDeviceActionSpinner(motionState.connected);
    if (motionState.connected) session->disconnectDevice();
    else state_->motion_page_->connectDevice();
}

bool MainWindow::updateHomeMotionDeviceControls(qint64 nowMs, bool animationOnly)
{
    const auto motionState = state_->motion_page_
        ? state_->motion_page_->session()->state() : VaporView::Ground::Motion::EmFwc3State{};
    const bool connected = motionState.connected;
    const bool ready = connected || (state_->motion_page_ && !state_->motion_page_->portName().isEmpty());
    const bool spinnerActive = state_->home_motion_action_spinner_until_ms_ > nowMs ||
        (motionState.busy && (!connected || state_->home_motion_disconnecting_));
    const auto buttons = {state_->home_motion_action_btn_, state_->home_motion_title_action_btn_};
    if (spinnerActive)
    {
        if (state_->home_motion_action_spinner_started_ms_ == 0)
            state_->home_motion_action_spinner_started_ms_ = nowMs;
        const qint64 elapsedMs = std::max<qint64>(0, nowMs - state_->home_motion_action_spinner_started_ms_);
        const int frame = static_cast<int>((elapsedMs / kHomeDeviceActionSpinnerIntervalMs) % kHomeDeviceActionSpinnerFrames);
        const auto icon = createRotatedLucideIcon(QStringLiteral("refresh-cw"),
            toolbarColor(AppThemeColor::ToolbarGreen), (frame * 360) / kHomeDeviceActionSpinnerFrames);
        for (auto *button : buttons)
            if (button && (!animationOnly || button->isVisible())) setDeviceActionAnimationFrame(button, icon);
        if (animationOnly) return true;
    }
    else
    {
        state_->home_motion_action_spinner_started_ms_ = 0;
        state_->home_motion_action_spinner_until_ms_ = 0;
        state_->home_motion_disconnecting_ = false;
        if (animationOnly && std::none_of(buttons.begin(), buttons.end(), [](QToolButton *button) {
            return button && button->property("state").toString() == QStringLiteral("connecting");
        })) return false;
    }
    const QString stateKey = connected ? QStringLiteral("connected")
        : motionState.busy ? QStringLiteral("connecting")
        : ready ? QStringLiteral("disconnected") : QStringLiteral("disabled");
    QString statusText = connected
        ? (state_->is_english_ ? QStringLiteral("Connected") : QStringLiteral("已连接"))
        : motionState.busy ? (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中"))
        : ready ? (state_->is_english_ ? QStringLiteral("Ready to connect") : QStringLiteral("可以连接"))
        : (state_->is_english_ ? QStringLiteral("Not ready") : QStringLiteral("未就绪"));
    const bool warning = connected && !motionState.valid[0];
    if (warning)
        statusText = state_->is_english_ ? QStringLiteral("Connected; no valid angle feedback")
                                         : QStringLiteral("已连接；未收到有效角度反馈");
    if (auto *label = state_->home_motion_status_lbl_)
    {
        setLabelTextIfChanged(label, state_->is_english_ ? QStringLiteral("EM-FWC3 Motor") : QStringLiteral("EM-FWC3电机"));
        setWidgetToolTipIfChanged(label, state_->is_english_
            ? QStringLiteral("EM-FWC3 motor controller status: %1 (local USB direct)").arg(statusText)
            : QStringLiteral("EM-FWC3 电机控制器状态：%1（本机 USB 直连）").arg(statusText));
        bool changed = setDynamicPropertyIfChanged(label, "connected", connected);
        changed |= setDynamicPropertyIfChanged(label, "state", warning ? QStringLiteral("warning") : stateKey);
        if (label->accessibleDescription() != label->toolTip())
            label->setAccessibleDescription(label->toolTip());
        if (changed)
        {
            label->style()->unpolish(label);
            label->style()->polish(label);
            label->update();
        }
    }
    const QString actionText = spinnerActive
        ? (state_->home_motion_disconnecting_
            ? (state_->is_english_ ? QStringLiteral("Disconnecting") : QStringLiteral("断开中"))
            : (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中")))
        : connected ? (state_->is_english_ ? QStringLiteral("Disconnect") : QStringLiteral("断开"))
        : ready ? (state_->is_english_ ? QStringLiteral("Connect") : QStringLiteral("连接"))
        : (state_->is_english_ ? QStringLiteral("Select port first") : QStringLiteral("请先选择串口"));
    const QString toolTip = state_->is_english_
        ? QStringLiteral("%1 EM-FWC3 (local USB direct)").arg(actionText)
        : QStringLiteral("%1 EM-FWC3（本机 USB 直连）").arg(actionText);
    for (auto *button : buttons)
    {
        if (!button) continue;
        button->setEnabled(ready && !motionState.busy && !spinnerActive);
        setWidgetToolTipIfChanged(button, toolTip);
        button->setAccessibleName(toolTip);
        if (spinnerActive) button->setProperty(kHomeDeviceIconKeyProperty, QStringLiteral("spinner"));
        else
        {
            const QString iconName = connected ? QStringLiteral("unlink") : QStringLiteral("link");
            const QColor iconColor = toolbarColor(connected ? AppThemeColor::ToolbarRed
                : (ready ? AppThemeColor::ToolbarGreen : AppThemeColor::ToolbarDisabled));
            const QString iconKey = QStringLiteral("%1|%2").arg(iconName, iconColor.name(QColor::HexArgb));
            if (button->property(kHomeDeviceIconKeyProperty).toString() != iconKey)
            {
                button->setProperty(kHomeDeviceIconKeyProperty, iconKey);
                button->setIcon(createLucideIcon(iconName, iconColor));
            }
        }
        bool changed = setDynamicPropertyIfChanged(button, "connected", connected);
        changed |= setDynamicPropertyIfChanged(button, "state", spinnerActive ? QStringLiteral("connecting") : stateKey);
        if (changed) { button->style()->unpolish(button); button->style()->polish(button); }
    }
    if (state_->home_motion_card_)
        if (auto *combo = state_->home_motion_card_->findChild<QComboBox *>(QStringLiteral("homeMotionPort")))
            combo->setFixedWidth(std::clamp(
                combo->fontMetrics().horizontalAdvance(combo->currentText()) + scalePixels(kSerialPortWideChromeWidth),
                scalePixels(kHomeMotionPortMinimumWidth), scalePixels(kTemperatureTitlePortMaximumWidth)));
    return spinnerActive;
}

bool MainWindow::localDeviceDataFresh(VaporView::SkyDeviceId device, qint64 timeoutMs) const
{
    const auto fresh = [timeoutMs](const auto &sample) {
        const auto age = std::chrono::steady_clock::now() - sample.timestamp;
        return sample.valid && sample.timestamp != std::chrono::steady_clock::time_point{} &&
            age >= std::chrono::steady_clock::duration::zero() &&
            age < std::chrono::milliseconds(timeoutMs);
    };
    switch (device)
    {
    case VaporView::SkyDeviceId::Epsilon: return fresh(state_->current_epsilon_);
    case VaporView::SkyDeviceId::Ptb: return fresh(state_->current_ptb_);
    case VaporView::SkyDeviceId::Hc2a: return fresh(state_->current_hc2a_);
    case VaporView::SkyDeviceId::Lidar: return fresh(state_->current_lidar_);
    case VaporView::SkyDeviceId::Tec103InSitu:
    case VaporView::SkyDeviceId::Tec103Remote: {
        const auto& endpoint = state_->current_temperature_controller_.endpoints[device == VaporView::SkyDeviceId::Tec103Remote];
        return fresh(endpoint);
    }
    case VaporView::SkyDeviceId::TemperatureController: return fresh(state_->current_temperature_controller_);
    case VaporView::SkyDeviceId::Ai8TemperatureController: {
        const auto collectors = snapshotCollectors();
        return collectors.ai8_temperature_controller && collectors.ai8_temperature_controller->getLatestData().valid;
    }
    case VaporView::SkyDeviceId::Bmp390:
    case VaporView::SkyDeviceId::Sht45: {
        const quint16 source = device == VaporView::SkyDeviceId::Bmp390 ? 0x43 : 0x44;
        const auto age = std::chrono::steady_clock::now() - state_->internal_environment_times_.value(source);
        return state_->internal_environment_.value(source).validity.measurement &&
            age >= std::chrono::steady_clock::duration::zero() && age < std::chrono::milliseconds(timeoutMs);
    }
    case VaporView::SkyDeviceId::WaveTcp:
        return state_->tcp_wave_panel_ && state_->tcp_wave_panel_->hasRecentData(timeoutMs);
    default: return false;
    }
}

QString MainWindow::homeDeviceMeasurementWarning(VaporView::SkyDeviceId device, qint64 nowMs)
{
    using VaporView::SkyDeviceId;
    auto &history = state_->home_device_data_state_[device];
    if (history.connectedSinceMs == 0)
        history.connectedSinceMs = nowMs;

    const bool english = state_->is_english_;
    const bool fpga = isFpgaRelayPath();
    const bool remote = isRemoteSkyMode() && !isUiTestMode();
    const bool internal = device == SkyDeviceId::Bmp390 || device == SkyDeviceId::Sht45;
    qint64 timeoutMs = internal ? 4000 : 3000;
    const quint16 source = fpga ? homeFpgaSensorSource(device) : 0;
    if (fpga && (source == 0x48 || source == 0x49)) {
        const auto port = homeTec103Port(device);
        if ((remote && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime >= std::chrono::seconds(4)) || !port.value("valid").toBool()) return english ? QStringLiteral("No valid temperature") : QStringLiteral("尚无有效温度");
        if (port.value("error").toInt()) return english ? QStringLiteral("Controller fault") : QStringLiteral("温控仪故障");
        return {};
    }
    if (fpga)
    {
        quint32 pollAddress = 0;
        switch (source)
        {
        case 0x40: pollAddress = 0x6018; break;
        case 0x41: pollAddress = 0x611c; break;
        case 0x43: pollAddress = 0x6314; break;
        case 0x44: pollAddress = 0x6414; break;
        case 0x46: {
            const auto& regs = homeFpgaRegisters();
            timeoutMs = VaporView::FpgaSensor::ai8ScanWindowMs(regs.value(0x662c), regs.value(0x6660), regs.value(0x6664));
            break;
        }
        }
        if (pollAddress)
            timeoutMs = qMax(timeoutMs, qint64(homeFpgaRegisters().value(pollAddress)) * 3);
    }

    const auto fresh = [timeoutMs](std::chrono::steady_clock::time_point timestamp) {
        const auto age = std::chrono::steady_clock::now() - timestamp;
        return timestamp != std::chrono::steady_clock::time_point{} && age >= std::chrono::steady_clock::duration::zero() &&
            age < std::chrono::milliseconds(timeoutMs);
    };
    bool valid = false;
    QString fault;
    if (isUiTestMode() && !fpga)
    {
        valid = !state_->ui_test_model_->dataStalled(nowMs - state_->ui_test_started_ms_);
    }
    else if (remote)
    {
        valid = remoteDeviceDataValid(device, timeoutMs);
        if (fpga && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime >= std::chrono::seconds(4))
            valid = false;
        if (!valid && nowMs - history.connectedSinceMs >= timeoutMs)
            fault = remoteDeviceInvalidText(device, timeoutMs);
        if (valid && device == SkyDeviceId::Ai8TemperatureController && state_->remote_ai8_system_fault_)
            fault = english ? QStringLiteral("Temperature controller reported a system fault")
                            : QStringLiteral("温控仪上报系统故障");
    }
    else if (fpga)
    {
        if (device == SkyDeviceId::WaveTcp)
        {
            valid = std::any_of(state_->fpga_wave_times_.cbegin(), state_->fpga_wave_times_.cend(), fresh);
        }
        else
        {
            const auto timestamp = device == SkyDeviceId::TemperatureController
                ? state_->current_temperature_controller_.timestamp : state_->fpga_sensor_times_.value(source);
            if (fresh(timestamp))
            {
                valid = state_->fpga_sources_.contains(source);
                if (!valid)
                    fault = english ? QStringLiteral("FPGA reported an invalid measurement")
                                    : QStringLiteral("FPGA 上报的测量无效");
            }
        }
    }
    else
    {
        valid = localDeviceDataFresh(device, timeoutMs);
        const auto sampleFault = [fresh](const auto &sample) {
            return !sample.valid && fresh(sample.timestamp)
                ? QString::fromStdString(sample.error_message) : QString();
        };
        switch (device)
        {
        case SkyDeviceId::Ptb: fault = sampleFault(state_->current_ptb_); break;
        case SkyDeviceId::Hc2a: fault = sampleFault(state_->current_hc2a_); break;
        case SkyDeviceId::Lidar: fault = sampleFault(state_->current_lidar_); break;
        case SkyDeviceId::Tec103InSitu:
        case SkyDeviceId::Tec103Remote:
            fault = sampleFault(state_->current_temperature_controller_.endpoints[device == SkyDeviceId::Tec103Remote]);
            break;
        case SkyDeviceId::TemperatureController: fault = sampleFault(state_->current_temperature_controller_); break;
        case SkyDeviceId::Ai8TemperatureController:
        {
            const qint64 timestamp = state_->local_ai8_sample_ms_;
            if (timestamp <= 0 || nowMs - timestamp >= timeoutMs)
                valid = false;
            else if (!valid)
            {
                const auto collectors = snapshotCollectors();
                if (collectors.ai8_temperature_controller)
                    fault = collectors.ai8_temperature_controller->getLatestData().errorMessage;
            }
            break;
        }
        default: break;
        }
    }
    if (valid)
    {
        history.receivedData = true;
        const auto &rd105 = state_->current_temperature_controller_;
        const auto error = device == SkyDeviceId::Tec103InSitu ? rd105.endpoints[0].error
            : device == SkyDeviceId::Tec103Remote ? rd105.endpoints[1].error
            : device == SkyDeviceId::TemperatureController ? rd105.error_code : 0;
        if (error != 0)
        {
            const QString code = QString::number(error, 16).rightJustified(4, QLatin1Char('0')).toUpper();
            fault = (english ? QStringLiteral("Controller fault 0x%1") : QStringLiteral("温控仪故障 0x%1")).arg(code);
        }
    }
    if (!fault.isEmpty())
        return fault;
    if (valid)
        return {};
    if (history.receivedData)
        return english ? QStringLiteral("Measurement data timed out") : QStringLiteral("测量数据超时");
    return english ? QStringLiteral("No valid measurement received") : QStringLiteral("尚未收到有效测量数据");
}

bool MainWindow::anySensorDeviceConnectedOrBusy() const
{
    using Id = VaporView::SkyDeviceId;
    using State = VaporView::DeviceState;
    if (state_->connection_attempt_in_progress_ || state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_) return true;
    const auto busy = [](State state) {
        return state == State::Connected || state == State::Connecting || state == State::Reconnecting;
    };
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (Id id : {Id::Epsilon, Id::Ptb, Id::Hc2a, Id::Lidar, Id::TemperatureController, Id::Tec103InSitu,
                  Id::Tec103Remote, Id::Ai8TemperatureController, Id::WaveTcp, Id::Bmp390, Id::Sht45}) {
        if (busy(homeDeviceActionState(id)) || (isFpgaRelayPath() && busy(homeFpgaDeviceState(id))) || homeDeviceActionSpinnerActive(id, now)) return true;
    }
    return false;
}

void MainWindow::updateHomeDeviceStatusCapsules()
{
    updateTelemetryLinkAction();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (state_->device_config_.restore_defaults_btn) {
        state_->device_config_.restore_defaults_btn->setVisible(isFpgaRelayPath());
        const bool busy = isFpgaRelayPath() && anySensorDeviceConnectedOrBusy();
        state_->device_config_.restore_defaults_btn->setEnabled(isFpgaRelayPath() && !busy);
        state_->device_config_.restore_defaults_hint_lbl->setVisible(busy);
    }
    auto syncConfigCapsule = [this](VaporView::SkyDeviceId id, const QString &status, bool connected) {
        auto *frame = state_->device_config_.device_capsules.value(id);
        if (!frame) return;
        for (QWidget *widget : {static_cast<QWidget *>(frame), static_cast<QWidget *>(frame->findChild<QLabel *>())}) {
            if (!widget) continue;
            bool changed = setDynamicPropertyIfChanged(widget, "state", status);
            changed |= setDynamicPropertyIfChanged(widget, "connected", connected);
            if (changed) {
                widget->style()->unpolish(widget);
                widget->style()->polish(widget);
                widget->update();
            }
        }
    };
    bool anySpinnerActive = false;
    auto updateCapsule = [this, &anySpinnerActive, &syncConfigCapsule, nowMs](QLabel *label, QToolButton *button, VaporView::SkyDeviceId device) {
        if (!label)
        {
            return;
        }
        const qint64 spinnerUntilMs = state_->home_device_action_spinner_until_ms_.value(device, 0);
        if (spinnerUntilMs > 0 && spinnerUntilMs <= nowMs)
        {
            state_->home_device_action_spinner_until_ms_.remove(device);
            // This refresh can consume expiry before the animation timer sees it.
            updateDeviceConfigRemoteActionButton(device);
            if (device == selectedTemperatureDevice() ||
                device == VaporView::SkyDeviceId::Ai8TemperatureController)
                updateTemperatureTitleButtonsState();
        }
        const VaporView::DeviceState actionState = homeDeviceActionState(device);
        // A serialized FPGA command locks actions without changing channel connectivity.
        const auto state = homeOverviewState(device, isFpgaRelayPath() && actionState == VaporView::DeviceState::Disabled
            ? homeFpgaDeviceState(device) : actionState);
        const bool connected = state == VaporView::DeviceState::Connected;
        const bool connecting = state == VaporView::DeviceState::Connecting || state == VaporView::DeviceState::Reconnecting;
        const bool spinnerActive = connecting || homeDeviceActionSpinnerActive(device, nowMs);
        if (spinnerActive)
        {
            anySpinnerActive = true;
        }
        else
        {
            state_->home_device_action_spinner_started_ms_.remove(device);
            state_->home_device_disconnecting_.remove(device);
        }
        const QString stateKey = connected
            ? QStringLiteral("connected")
            : connecting
                ? QStringLiteral("connecting")
                : state == VaporView::DeviceState::Disabled
                    ? QStringLiteral("disabled")
                    : QStringLiteral("disconnected");
        QString stateText = connected
            ? (state_->is_english_ ? QStringLiteral("Connected") : QStringLiteral("已连接"))
            : connecting
                ? (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中"))
                : state == VaporView::DeviceState::Disabled
                    ? (state_->is_english_ ? QStringLiteral("Not ready") : QStringLiteral("未就绪"))
                    : (state_->is_english_ ? QStringLiteral("Ready to connect") : QStringLiteral("可以连接"));
        QString warning;
        if (connected)
        {
            warning = homeDeviceMeasurementWarning(device, nowMs);
            if (!warning.isEmpty())
                stateText += (state_->is_english_ ? QStringLiteral("; ") : QStringLiteral("；")) + warning;
        }
        else
        {
            state_->home_device_data_state_.remove(device);
        }
        const bool fpga = isFpgaRelayPath();
        const bool channelEnabled = fpga ? homeFpgaDeviceSelected(device)
            : !isRemoteSkyMode() && !isUiTestMode() ? localDeviceEnabled(device)
            : state != VaporView::DeviceState::Disabled;
        const bool displayConnected = channelEnabled && connected;
        QString displayState;
        if (!channelEnabled) {
            displayState = QStringLiteral("disabled");
            stateText = state_->is_english_ ? QStringLiteral("Channel disabled") : QStringLiteral("通道未启用");
        } else if (fpga && isRemoteSkyMode() && !isUiTestMode() && !connecting &&
                   !state_->fpga_session_.remoteReady()) {
            displayState = QStringLiteral("unknown");
            stateText = state_->is_english_ ? QStringLiteral("Awaiting FPGA device status")
                                            : QStringLiteral("等待 FPGA 确认设备状态");
        } else if (!displayConnected) {
            displayState = QStringLiteral("disconnected");
            if (!connecting)
                stateText = state_->is_english_ ? QStringLiteral("Disconnected") : QStringLiteral("未连接");
        } else {
            displayState = warning.isEmpty() ? QStringLiteral("connected") : QStringLiteral("warning");
        }
        if (channelEnabled && connecting) displayState = QStringLiteral("connecting");
        syncConfigCapsule(device, displayState, displayConnected);

        const QString deviceName = homeDeviceDisplayName(device, state_->is_english_);
        QString connectionState = displayState;
        if (channelEnabled) {
            if (state == VaporView::DeviceState::Error) connectionState = QStringLiteral("error");
            else if (state == VaporView::DeviceState::Reconnecting) connectionState = QStringLiteral("reconnecting");
            else if (connecting) connectionState = QStringLiteral("connecting");
            else if (spinnerActive) connectionState = state_->home_device_disconnecting_.contains(device)
                ? QStringLiteral("disconnecting") : QStringLiteral("connecting");
        }
        setDynamicPropertyIfChanged(label, "connectionState", connectionState);
        setLabelTextIfChanged(label, deviceName);
        bool labelStyleChanged = false;
        labelStyleChanged |= setDynamicPropertyIfChanged(label, "connected", displayConnected);
        labelStyleChanged |= setDynamicPropertyIfChanged(label, "state",
            displayState);
        QString tooltip = state_->is_english_ ? QStringLiteral("%1 status: %2").arg(deviceName, stateText)
                                                    : QStringLiteral("%1状态：%2").arg(deviceName, stateText);
        if (!isFpgaRelayPath() && (device == VaporView::SkyDeviceId::Tec103InSitu || device == VaporView::SkyDeviceId::Tec103Remote)) {
            const auto port = localSerialPortComboValue(device == VaporView::SkyDeviceId::Tec103Remote
                ? state_->device_config_.tec_remote_port_combo : state_->device_config_.temperature_port_combo);
            if (!port.isEmpty()) tooltip += QStringLiteral(" · ") + port;
        }
        setWidgetToolTipIfChanged(label, tooltip.toHtmlEscaped());
        if (label->accessibleDescription() != tooltip)
            label->setAccessibleDescription(tooltip);
        if (labelStyleChanged)
        {
            label->style()->unpolish(label);
            label->style()->polish(label);
            label->update();
        }

        if (!button)
        {
            return;
        }
        const bool remoteMode = isRemoteSkyMode();
        const bool linkOpen = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
        const bool buttonDisabled = !channelEnabled || actionState == VaporView::DeviceState::Disabled ||
            state == VaporView::DeviceState::Disabled;
        const bool enabled = buttonDisabled || spinnerActive
            ? false
            : isFpgaRelayPath() || isUiTestMode()
                ? true
                : remoteMode
                    ? linkOpen
                    : localDeviceActionEnabled(device, connected);
        const QString actionText = [&]() {
            if (spinnerActive)
            {
                return state_->home_device_disconnecting_.contains(device)
                    ? (state_->is_english_ ? QStringLiteral("Disconnecting") : QStringLiteral("断开中"))
                    : (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中"));
            }
            if (connected)
            {
                return state_->is_english_ ? QStringLiteral("Disconnect") : QStringLiteral("断开");
            }
            if (buttonDisabled)
            {
                if (isFpgaRelayPath()) return homeFpgaUnavailableReason(device);
                if (remoteMode)
                {
                    return state_->is_english_ ? QStringLiteral("Connect telemetry first") : QStringLiteral("请先连接数传");
                }
                if (device == VaporView::SkyDeviceId::WaveTcp)
                {
                    return state_->is_english_ ? QStringLiteral("TCP wave panel unavailable") : QStringLiteral("TCP 波形面板未就绪");
                }
                return state_->is_english_ ? QStringLiteral("Select port first") : QStringLiteral("请先选择串口");
            }
            return state_->is_english_ ? QStringLiteral("Connect") : QStringLiteral("连接");
        }();
        QString modeHint;
        if (isFpgaRelayPath())
        {
            modeHint=state_->is_english_ ? QStringLiteral("FPGA relay device") : QStringLiteral("FPGA 中转设备");
            if (!buttonDisabled && !connected && remoteMode && !isUiTestMode() &&
                !state_->fpga_session_.remoteReady() && state_->fpga_session_.remoteStatus.value("connected").toBool())
            {
                const QString detail = state_->fpga_session_.remoteStatus.value("detail").toString().trimmed();
                modeHint += state_->is_english_
                    ? (detail.isEmpty() ? QStringLiteral("; FPGA not ready, click to reconnect")
                                        : QStringLiteral("; FPGA not ready (%1), click to reconnect").arg(detail))
                    : (detail.isEmpty() ? QStringLiteral("；FPGA 未就绪，点击重连")
                                        : QStringLiteral("；FPGA 未就绪（%1），点击重连").arg(detail));
            }
        }
        else if (remoteMode)
        {
            modeHint = state_->is_english_ ? QStringLiteral("remote Sky device") : QStringLiteral("天空端设备");
        }
        else if (device == VaporView::SkyDeviceId::WaveTcp)
        {
            modeHint = state_->is_english_ ? QStringLiteral("local TCP wave source") : QStringLiteral("本地 TCP 波形源");
        }
        else
        {
            modeHint = state_->is_english_ ? QStringLiteral("local serial devices") : QStringLiteral("本地串口设备");
        }
        button->setEnabled(enabled);
        if (spinnerActive)
        {
            button->setProperty(kHomeDeviceIconKeyProperty, QStringLiteral("spinner"));
            setDeviceActionAnimationFrame(button, createRotatedLucideIcon(QStringLiteral("refresh-cw"),
                                                    toolbarColor(AppThemeColor::ToolbarGreen),
                                                    homeDeviceActionSpinnerDegrees(device, nowMs)));
        }
        else
        {
            const QString iconName = connected ? QStringLiteral("unlink") : QStringLiteral("link");
            const QColor iconColor = toolbarColor(buttonDisabled
                ? AppThemeColor::ToolbarDisabled : (connected ? AppThemeColor::ToolbarRed : AppThemeColor::ToolbarGreen));
            const QString iconKey = QStringLiteral("%1|%2").arg(iconName, iconColor.name(QColor::HexArgb));
            if (button->property(kHomeDeviceIconKeyProperty).toString() != iconKey)
            {
                button->setProperty(kHomeDeviceIconKeyProperty, iconKey);
                button->setIcon(createLucideIcon(iconName, iconColor));
            }
        }
        const QString buttonToolTip = state_->is_english_
            ? QStringLiteral("%1 %2 (%3)").arg(actionText, deviceName, modeHint)
            : QStringLiteral("%1%2（%3）").arg(actionText, deviceName, modeHint);
        if (button->toolTip() != buttonToolTip)
        {
            button->setToolTip(buttonToolTip);
        }
        if (button->accessibleName() != buttonToolTip)
        {
            button->setAccessibleName(buttonToolTip);
        }
        bool buttonStyleChanged = false;
        buttonStyleChanged |= setDynamicPropertyIfChanged(button, "connected", connected);
        buttonStyleChanged |= setDynamicPropertyIfChanged(button, "state",
            spinnerActive ? QStringLiteral("connecting") : (buttonDisabled ? QStringLiteral("disabled") : stateKey));
        if (buttonStyleChanged)
        {
            button->style()->unpolish(button);
            button->style()->polish(button);
        }
    };

    updateCapsule(state_->home_epsilon_status_lbl_, state_->home_epsilon_action_btn_, VaporView::SkyDeviceId::Epsilon);
    updateCapsule(state_->home_ptb_status_lbl_, state_->home_ptb_action_btn_, VaporView::SkyDeviceId::Ptb);
    updateCapsule(state_->home_hc2a_status_lbl_, state_->home_hc2a_action_btn_, VaporView::SkyDeviceId::Hc2a);
    updateCapsule(state_->home_lidar_status_lbl_, state_->home_lidar_action_btn_, VaporView::SkyDeviceId::Lidar);
    const bool dualTec = true;
    updateCapsule(state_->home_temperature_status_lbl_, state_->home_temperature_action_btn_, dualTec ? VaporView::SkyDeviceId::Tec103InSitu : VaporView::SkyDeviceId::TemperatureController);
    if (state_->home_tec_remote_lbl_) state_->home_tec_remote_lbl_->setVisible(dualTec);
    if (state_->home_tec_remote_btn_) state_->home_tec_remote_btn_->setVisible(dualTec);
    if (state_->home_motion_status_lbl_)
    {
        // The last device starts a new row when both TECs are visible.
        QWidget *motorColumn = (dualTec ? state_->home_epsilon_status_lbl_ : state_->home_ptb_status_lbl_)->parentWidget();
        if (state_->home_motion_status_lbl_->parentWidget() != motorColumn)
        {
            auto *grid = static_cast<QGridLayout *>(motorColumn->layout());
            const int row = grid->count() / 2; // Each device has a capsule and a button.
            grid->addWidget(state_->home_motion_status_lbl_, row, 0);
            grid->addWidget(state_->home_motion_action_btn_, row, 1, Qt::AlignVCenter);
            state_->home_motion_status_lbl_->show();
            state_->home_motion_action_btn_->show();
        }
    }
    if (dualTec) updateCapsule(state_->home_tec_remote_lbl_, state_->home_tec_remote_btn_, VaporView::SkyDeviceId::Tec103Remote);
    if (isFpgaRelayPath() && state_->home_temperature_status_lbl_ && state_->home_tec_remote_lbl_) {
        using Id = VaporView::SkyDeviceId;
        auto *first = state_->home_temperature_status_lbl_;
        auto *second = state_->home_tec_remote_lbl_;
        const bool connected = first->property("connected").toBool() || second->property("connected").toBool();
        const QString a = first->property("state").toString(), b = second->property("state").toString();
        const bool selected = homeFpgaDeviceSelected(Id::TemperatureController);
        const QString status = !selected ? QStringLiteral("disabled")
            : a == "connecting" || b == "connecting" ? QStringLiteral("connecting")
            : a == "connected" && b == "connected" ? QStringLiteral("connected")
            : connected ? QStringLiteral("warning") : QStringLiteral("disconnected");
        syncConfigCapsule(Id::Tec103InSitu, status, selected && connected);
    }
    updateCapsule(state_->home_wave_status_lbl_, state_->home_wave_action_btn_, VaporView::SkyDeviceId::WaveTcp);
    updateHomeFpgaWaveActions();
    updateCapsule(state_->home_ai8_temperature_status_lbl_, state_->home_ai8_temperature_action_btn_, VaporView::SkyDeviceId::Ai8TemperatureController);
    updateCapsule(state_->home_bmp390_status_lbl_, state_->home_bmp390_action_btn_, VaporView::SkyDeviceId::Bmp390);
    updateCapsule(state_->home_sht45_status_lbl_, state_->home_sht45_action_btn_, VaporView::SkyDeviceId::Sht45);
    anySpinnerActive |= updateHomeMotionDeviceControls(nowMs);
    if (state_->home_device_action_spinner_timer_)
    {
        if (anySpinnerActive)
        {
            if (!state_->home_device_action_spinner_timer_->isActive())
            {
                state_->home_device_action_spinner_timer_->start();
            }
        }
        else
        {
            state_->home_device_action_spinner_timer_->stop();
            state_->home_device_action_spinner_started_ms_.clear();
        }
    }
}

void MainWindow::updateHomeDeviceActionSpinnerIcons()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    bool anySpinnerActive = false;
    bool needsFullRefresh = false;
    auto updateButton = [this, nowMs, &anySpinnerActive, &needsFullRefresh](QToolButton *button, VaporView::SkyDeviceId device) {
        if (!button)
        {
            return;
        }

        const qint64 spinnerUntilMs = state_->home_device_action_spinner_until_ms_.value(device, 0);
        if (spinnerUntilMs > 0 && spinnerUntilMs <= nowMs)
        {
            state_->home_device_action_spinner_until_ms_.remove(device);
            needsFullRefresh = true;
        }
        const VaporView::DeviceState state = homeDeviceActionState(device);
        const bool spinnerActive =
            state == VaporView::DeviceState::Connecting ||
            state == VaporView::DeviceState::Reconnecting ||
            homeDeviceActionSpinnerActive(device, nowMs);
        if (!spinnerActive)
        {
            state_->home_device_action_spinner_started_ms_.remove(device);
            state_->home_device_disconnecting_.remove(device);
            return;
        }

        anySpinnerActive = true;
        if (!button->isVisible()) return;
        const auto icon = createRotatedLucideIcon(QStringLiteral("refresh-cw"),
            toolbarColor(AppThemeColor::ToolbarGreen), homeDeviceActionSpinnerDegrees(device, nowMs));
        setDeviceActionAnimationFrame(button, icon);
    };

    updateButton(state_->home_epsilon_action_btn_, VaporView::SkyDeviceId::Epsilon);
    updateButton(state_->home_ptb_action_btn_, VaporView::SkyDeviceId::Ptb);
    updateButton(state_->home_hc2a_action_btn_, VaporView::SkyDeviceId::Hc2a);
    updateButton(state_->home_lidar_action_btn_, VaporView::SkyDeviceId::Lidar);
    const auto primaryTec = isFpgaRelayPath() ? VaporView::SkyDeviceId::TemperatureController : VaporView::SkyDeviceId::Tec103InSitu;
    updateButton(state_->home_temperature_action_btn_, VaporView::SkyDeviceId::Tec103InSitu);
    updateButton(state_->home_tec_remote_btn_, VaporView::SkyDeviceId::Tec103Remote);
    updateButton(state_->home_wave_action_btn_, VaporView::SkyDeviceId::WaveTcp);
    updateButton(state_->home_ai8_temperature_action_btn_, VaporView::SkyDeviceId::Ai8TemperatureController);
    updateButton(state_->home_bmp390_action_btn_, VaporView::SkyDeviceId::Bmp390);
    updateButton(state_->home_sht45_action_btn_, VaporView::SkyDeviceId::Sht45);
    updateButton(state_->device_config_.epsilon_remote_action_btn, VaporView::SkyDeviceId::Epsilon);
    updateButton(state_->device_config_.ptb_remote_action_btn, VaporView::SkyDeviceId::Ptb);
    updateButton(state_->device_config_.hc2a_remote_action_btn, VaporView::SkyDeviceId::Hc2a);
    updateButton(state_->device_config_.lidar_remote_action_btn, VaporView::SkyDeviceId::Lidar);
    updateButton(state_->device_config_.temperature_remote_action_btn, primaryTec);
    updateButton(state_->device_config_.tec_remote_remote_action_btn,
                 VaporView::SkyDeviceId::Tec103Remote);
    updateButton(state_->device_config_.ai8_temperature_remote_action_btn,
                 VaporView::SkyDeviceId::Ai8TemperatureController);
    updateButton(state_->device_config_.tcp_wave_remote_action_btn,
                 VaporView::SkyDeviceId::WaveTcp);
    updateButton(state_->temperature_title_action_btn_, selectedTemperatureDevice());
    updateButton(state_->ai8_temperature_title_action_btn_,
                 VaporView::SkyDeviceId::Ai8TemperatureController);
    anySpinnerActive |= updateHomeMotionDeviceControls(nowMs, true);
    if (needsFullRefresh)
    {
        updateHomeDeviceStatusCapsules();
        updateTemperatureTitleButtonsState();
        for (auto device : {VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb,
                 VaporView::SkyDeviceId::Hc2a, VaporView::SkyDeviceId::Lidar,
                 primaryTec, VaporView::SkyDeviceId::Tec103Remote, VaporView::SkyDeviceId::Ai8TemperatureController,
                 VaporView::SkyDeviceId::WaveTcp}) updateDeviceConfigRemoteActionButton(device);
        return;
    }
    if (!anySpinnerActive && state_->home_device_action_spinner_timer_)
    {
        state_->home_device_action_spinner_timer_->stop();
        state_->home_device_action_spinner_started_ms_.clear();
    }
}

bool MainWindow::anyCollectorRunning() const
{
    return (state_->internal_serial_controller_&&state_->internal_serial_controller_->active())
        ||(state_->local_connection_controller_ && state_->local_connection_controller_->anyCollectorRunning());
}

bool MainWindow::anyLocalDeviceConnected() const
{
    return (isFpgaRelayPath() && state_->fpga_ready_) || anyCollectorRunning() ||
        (!isRemoteSkyMode() && state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected());
}

void MainWindow::configureLocalConnectionCoordinator()
{
    VaporView::Ground::Devices::LocalConnectionCoordinatorHooks hooks;
    hooks.startSerial = [this](VaporView::Ground::Devices::LocalConnectionRequest request) {
        return state_->local_connection_controller_ &&
               state_->local_connection_controller_->connectAsync(std::move(request));
    };
    hooks.cancelSerial = [this]() {
        if (state_->local_connection_controller_)
        {
            state_->local_connection_controller_->requestCancel();
        }
    };
    hooks.stopSerial = [this]() {
        if (state_->local_connection_controller_)
        {
            state_->local_connection_controller_->disconnect();
        }
    };
    hooks.waveformAvailable = [this]() {
        return !isRemoteSkyMode() && state_->tcp_wave_panel_ != nullptr;
    };
    hooks.waveformConnected = [this]() {
        return !isRemoteSkyMode() && state_->tcp_wave_panel_ &&
               state_->tcp_wave_panel_->isConnected();
    };
    hooks.startWaveform = [this]() {
        if (state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_ || isRemoteSkyMode() || !state_->tcp_wave_panel_ ||
            state_->tcp_wave_panel_->isConnected() || state_->tcp_wave_panel_->isConnecting())
        {
            return false;
        }
        state_->tcp_wave_panel_->toggleConnection();
        updateConnectionStatus(anyLocalDeviceConnected());
        return state_->tcp_wave_panel_->isConnected() || state_->tcp_wave_panel_->isConnecting();
    };
    hooks.cancelWaveform = [this]() {
        if (isRemoteSkyMode() || !state_->tcp_wave_panel_)
        {
            return;
        }
        if (state_->tcp_wave_panel_->isConnected() || state_->tcp_wave_panel_->isConnecting())
        {
            state_->tcp_wave_panel_->toggleConnection();
        }
    };
    hooks.stopWaveform = hooks.cancelWaveform;
    hooks.finished = [this](const VaporView::Ground::Devices::LocalConnectionResult& result) {
        QTimer::singleShot(0, this, [this, result]() {
            QTimer::singleShot(0, this, [this, result]() {
                const bool connected = result.connected();
                auto outcomeCode = [](VaporView::Ground::Devices::LocalConnectionOutcome outcome) {
                    using Outcome = VaporView::Ground::Devices::LocalConnectionOutcome;
                    switch (outcome)
                    {
                    case Outcome::Completed: return QStringLiteral("COMPLETED");
                    case Outcome::Failed: return QStringLiteral("FAILED");
                    case Outcome::Cancelled: return QStringLiteral("CANCELLED");
                    case Outcome::TimedOut: return QStringLiteral("TIMED_OUT");
                    case Outcome::Rejected: return QStringLiteral("REJECTED");
                    }
                    return QStringLiteral("UNKNOWN");
                };
                const QString outcome = outcomeCode(result.outcome);
                const bool attention =
                    result.outcome == VaporView::Ground::Devices::LocalConnectionOutcome::Failed ||
                    result.outcome == VaporView::Ground::Devices::LocalConnectionOutcome::TimedOut ||
                    result.outcome == VaporView::Ground::Devices::LocalConnectionOutcome::Rejected;
                publishGroundLog(attention ? VaporView::LogLevel::Warning : VaporView::LogLevel::Info,
                                 QStringLiteral("device.connection"),
                                 QStringLiteral("local_connection_summary"),
                                 QStringLiteral("本地连接流程已结束。"),
                                 {{QStringLiteral("serial_connected"), result.serialConnected},
                                  {QStringLiteral("tcp_wave_connected"), result.waveformConnected},
                                  {QStringLiteral("outcome"), outcome},
                                  {QStringLiteral("ui_visibility"), attention
                                      ? QStringLiteral("attention")
                                      : QStringLiteral("details")}});
                finishConnectionAttempt(connected);
            });
        });
    };
    state_->local_connection_coordinator_->setHooks(std::move(hooks));
}

CollectorSnapshot MainWindow::snapshotCollectors() const
{
    return state_->local_connection_controller_
        ? state_->local_connection_controller_->snapshotCollectors()
        : CollectorSnapshot{};
}

void MainWindow::invalidateTemperatureControllerDataUi()
{
    state_->current_temperature_controller_ = VaporView::TemperatureControllerData();
    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateTemperatureRate(0.0);
        state_->device_panel_coordinator_->updateTemperatureData(state_->current_temperature_controller_);
    }
}

void MainWindow::stopAllCollectors()
{
    if(state_->internal_serial_controller_)state_->internal_serial_controller_->disconnectAll();
    if (state_->local_connection_controller_)
    {
        state_->local_connection_controller_->disconnect();
    }
    if (state_->ai8_temperature_controller_panel_)
    {
        state_->ai8_temperature_controller_panel_->setBackendConnected(false);
        state_->ai8_temperature_controller_panel_->applyLiveData({});
    }
    if (state_->ai8_temperature_overview_panel_)
    {
        state_->ai8_temperature_overview_panel_->applyLiveData({});
    }
    if (state_->ai8_device_session_)
    {
        state_->ai8_device_session_->setLocalAvailable(false);
    }
    if (state_->epsilon_device_session_)
    {
        state_->epsilon_device_session_->setLocalAvailable(false);
    }
    if (state_->rd105_device_session_)
    {
        state_->rd105_device_session_->setLocalAvailable(false);
    }
    updateAi8TemperatureTitleStatus();
}

void MainWindow::finishConnectionAttempt(bool connected)
{
    state_->connection_attempt_in_progress_ = false;
    state_->cancel_connection_requested_.store(false);
    setProperty(kHomeDeviceSingleConnectTargetProperty, QVariant());
    const bool overallConnected = connected || anyLocalDeviceConnected();
    if (!overallConnected && state_->recording_service_->isSessionOpen())
    {
        stopRecording(true);
    }
    updateConnectionStatus(overallConnected);
    bool ai8Connected = false;
    if (state_->ai8_temperature_controller_panel_)
    {
        const CollectorSnapshot collectors = snapshotCollectors();
        ai8Connected = collectors.ai8_temperature_controller &&
                       collectors.ai8_temperature_controller->isRunning();
        const QString detail = ai8Connected
            ? QStringLiteral("%1 @ %2")
                  .arg(state_->local_device_config_.ai8TemperatureController.port,
                       state_->local_device_config_.ai8TemperatureController.baudText)
            : QString();
        state_->ai8_temperature_controller_panel_->setBackendConnected(ai8Connected, detail);
        if (state_->ai8_device_session_)
        {
            state_->ai8_device_session_->setLocalAvailable(ai8Connected, detail);
        }
    }
    if (state_->epsilon_device_session_)
    {
        const CollectorSnapshot collectors = snapshotCollectors();
        const bool epsilonConnected = collectors.epsilon && collectors.epsilon->isRunning();
        const QString detail = epsilonConnected
            ? QStringLiteral("%1 @ %2")
                  .arg(state_->local_device_config_.epsilon.port,
                       state_->local_device_config_.epsilon.baudText)
            : QString();
        state_->epsilon_device_session_->setLocalAvailable(epsilonConnected, detail);
    }
    if (state_->rd105_device_session_)
    {
        const CollectorSnapshot collectors = snapshotCollectors();
        const bool rd105Connected = (collectors.temperature_controller && collectors.temperature_controller->isRunning()) ||
            (collectors.tec103_remote && collectors.tec103_remote->isRunning());
        const QString detail = rd105Connected
            ? QStringLiteral("%1 @ %2")
                  .arg(state_->local_device_config_.temperatureController.port,
                       state_->local_device_config_.temperatureController.baudText)
            : QString();
        state_->rd105_device_session_->setLocalAvailable(rd105Connected, detail);
    }
    updateAi8TemperatureTitleStatus();
    if (ai8Connected)
    {
        QTimer::singleShot(0, this, [this]() {
            const CollectorSnapshot collectors = snapshotCollectors();
            if (!state_->ai8_temperature_controller_panel_ ||
                !collectors.ai8_temperature_controller ||
                !collectors.ai8_temperature_controller->isRunning())
            {
                return;
            }
            onAi8ReadPageRequested();
        });
    }
}

void MainWindow::onRefreshPortsClicked()
{
    QStringList ports = isUiTestMode()
        ? QStringList{QStringLiteral("UI-TEST-EPSILON"), QStringLiteral("UI-TEST-PTB"),
                      QStringLiteral("UI-TEST-HC2A"), QStringLiteral("UI-TEST-LIDAR"),
                      QStringLiteral("UI-TEST-TEC103"), QStringLiteral("UI-TEST-SKY"),
                      QStringLiteral("UI-TEST-AI8")}
        : getAvailablePorts();

    auto updateCombo = [this, &ports](QComboBox* combo) {
        if (!combo)
        {
            return;
        }
        refreshLocalSerialPortComboOptions(combo, ports, localSerialPortComboValue(combo));
    };

    if (state_->motion_page_) state_->motion_page_->refreshPorts();
    updateCombo(state_->device_config_.epsilon_port_combo);
    updateCombo(state_->device_config_.ptb_port_combo);
    updateCombo(state_->device_config_.hc2a_port_combo);
    updateCombo(state_->device_config_.lidar_port_combo);
    updateCombo(state_->device_config_.temperature_port_combo);
    updateCombo(state_->device_config_.tec_remote_port_combo);
    updateCombo(state_->device_config_.sky_telemetry_port_combo);
    updateCombo(state_->device_config_.ai8_temperature_port_combo);
    refreshAi8TemperatureTitlePortOptions(
        ports,
        localSerialPortComboValue(state_->device_config_.ai8_temperature_port_combo));
    updateLocalDeviceConfigFromUi();
    updateRemoteSkyLinkConfigFromUi();
    updateTemperatureControllerTitleText();
    updateTemperatureTitleButtonsState();

    if (isUiTestMode())
    {
        publishUiTestEvent(QStringLiteral("ui_test_serial_ports_refreshed"),
                           state_->is_english_ ? QStringLiteral("Returned fixed test serial ports")
                                               : QStringLiteral("已返回固定测试串口"));
        return;
    }
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("serial_ports_refreshed"),
                     QStringLiteral("串口列表已刷新。"),
                     {{QStringLiteral("serial_port_count"), ports.size()},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
}

void MainWindow::startRemoteSerialPortDetection()
{
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen() ||
        state_->port_detection_in_progress_)
    {
        return;
    }
    state_->port_detection_in_progress_ = true;
    state_->remote_serial_detection_seq_ =
        state_->remote_sky_controller_->sendCommand(VaporView::CommandId::AutoDetectSerialPorts);
    if (state_->remote_serial_detection_seq_ == 0)
    {
        state_->port_detection_in_progress_ = false;
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Remote serial-port detection was not sent.")
            : QStringLiteral("未发送远程串口自动识别命令。"), true);
        updateConnectionStatus(state_->is_connected_);
        return;
    }
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("remote_serial_port_detection_started"),
                     QStringLiteral("已请求天空端自动识别串口。"),
                     {{QStringLiteral("command_seq"), state_->remote_serial_detection_seq_},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    setRemoteSkyConfigStatus(state_->is_english_
        ? QStringLiteral("Sky is detecting serial ports...")
        : QStringLiteral("天空端正在自动识别串口..."));
    updateConnectionStatus(state_->is_connected_);
}

void MainWindow::onRemoteSerialPortDetectionResult(const QJsonObject& result)
{
    if (!isRemoteSkyMode() || !state_->remote_sky_controller_ ||
        !state_->remote_sky_controller_->isOpen())
    {
        return;
    }
    state_->port_detection_in_progress_ = false;
    state_->remote_serial_detection_seq_ = 0;
    state_->remote_serial_detection_cancel_seq_ = 0;
    const bool canceled = result.value(QStringLiteral("canceled")).toBool();
    const bool success = result.value(QStringLiteral("success")).toBool();
    if (success && !canceled)
    {
        VaporView::SkyConfig config = state_->remote_config_session_.desired;
        const auto baudCapabilities = [&config](const QString& key)
            -> const VaporView::BaudRateCapabilities& {
            if (key == QStringLiteral("epsilon"))
            {
                return VaporView::epsilonConnectionBaudCapabilities();
            }
            if (key == QStringLiteral("ptb"))
            {
                return config.ptb.source.trimmed() == QStringLiteral("bmp390")
                    ? VaporView::bmp390SerialAdapterBaudCapabilities()
                    : VaporView::ptb210BaudCapabilities();
            }
            if (key == QStringLiteral("hc2a"))
            {
                return config.hc2a.source.trimmed() == QStringLiteral("sht45")
                    ? VaporView::sht45SerialAdapterBaudCapabilities()
                    : VaporView::hc2aBaudCapabilities();
            }
            if (key == QStringLiteral("temperature") || key == QStringLiteral("tec_remote"))
            {
                return VaporView::rd105BaudCapabilities();
            }
            if (key == QStringLiteral("ai8"))
            {
                return VaporView::ai8TemperatureControllerBaudCapabilities();
            }
            return VaporView::lidarBaudCapabilities();
        };
        bool acceptedDetection = false;
        const QJsonArray detections = result.value(QStringLiteral("detections")).toArray();
        for (const QJsonValue& value : detections)
        {
            const QJsonObject item = value.toObject();
            const QString key = item.value(QStringLiteral("device_key")).toString();
            const QString port = item.value(QStringLiteral("port")).toString().trimmed();
            const auto baud = VaporView::parseSerialBaudRate(
                item.value(QStringLiteral("baud")).toVariant().toString());
            if (port.isEmpty() || !baud)
            {
                continue;
            }
            if (!VaporView::isBaudRateSupported(baudCapabilities(key), *baud))
            {
                publishGroundLog(VaporView::LogLevel::Warning,
                                 QStringLiteral("device.connection"),
                                 QStringLiteral("remote_serial_port_detection_rejected_unsupported_baud"),
                                 QStringLiteral("已忽略天空端自动识别返回的不受支持波特率。"),
                                 {{QStringLiteral("device_key"), key},
                                  {QStringLiteral("port"), port},
                                  {QStringLiteral("configured_baud"),
                                   item.value(QStringLiteral("baud")).toVariant().toString()},
                                  {QStringLiteral("error_code"),
                                   QStringLiteral("UNSUPPORTED_BAUD_RATE")},
                                  {QStringLiteral("reason_code"),
                                   QStringLiteral("UNSUPPORTED_BAUD_RATE")}});
                continue;
            }
            if (key == QStringLiteral("epsilon")) { config.epsilon.port = port; config.epsilon.baud_rate = *baud; }
            else if (key == QStringLiteral("ptb")) { config.ptb.port = port; config.ptb.baud_rate = *baud; }
            else if (key == QStringLiteral("hc2a")) { config.hc2a.port = port; config.hc2a.baud_rate = *baud; }
            else if (key == QStringLiteral("lidar")) { config.lidar.port = port; config.lidar.baud_rate = *baud; }
            else if (key == QStringLiteral("temperature")) { config.temperature_controller.port = port; config.temperature_controller.baud_rate = *baud; }
            else if (key == QStringLiteral("tec_remote")) { config.tec103_remote.port = port; config.tec103_remote.baud_rate = *baud; }
            else if (key == QStringLiteral("ai8")) { config.ai8_temperature_controller.port = port; config.ai8_temperature_controller.baud_rate = *baud; }
            else { continue; }
            acceptedDetection = true;
        }
        if (acceptedDetection)
        {
            state_->remote_config_session_.desired = config;
            state_->remote_config_session_.loaded = true;
            state_->remote_config_session_.loadedGeneration =
                state_->remote_sky_controller_ ? state_->remote_sky_controller_->linkGeneration() : 0;
            state_->remote_config_session_.dirty = true;
            setRemoteSkyConfigUi(config);
        }
        setRemoteSkyConfigStatus(state_->is_english_
            ? (acceptedDetection
                ? QStringLiteral("Remote detection completed; review and apply/save the detected ports.")
                : QStringLiteral("Remote detection completed; unsupported baud results were ignored.") )
            : (acceptedDetection
                ? QStringLiteral("远程串口自动识别完成，结果已填入配置，请检查后点击应用/保存。")
                : QStringLiteral("远程串口自动识别完成，已忽略不受支持的波特率结果。")));
    }
    else
    {
        setRemoteSkyConfigStatus(canceled
            ? (state_->is_english_ ? QStringLiteral("Remote serial-port detection canceled.")
                                   : QStringLiteral("远程串口自动识别已取消。"))
            : (state_->is_english_ ? QStringLiteral("Remote serial-port detection failed.")
                                   : QStringLiteral("远程串口自动识别失败。")),
            !canceled);
    }
    updateConnectionStatus(state_->is_connected_);
}

void MainWindow::onAutoDetectPortsClicked()
{
    if (state_->virtual_fpga_port_) return;
    if (isUiTestMode())
    {
        onRefreshPortsClicked();
        state_->local_device_config_.epsilon.port = QStringLiteral("UI-TEST-EPSILON");
        state_->local_device_config_.ptb.port = QStringLiteral("UI-TEST-PTB");
        state_->local_device_config_.hc2a.port = QStringLiteral("UI-TEST-HC2A");
        state_->local_device_config_.lidar.port = QStringLiteral("UI-TEST-LIDAR");
        state_->local_device_config_.temperatureController.port = QStringLiteral("UI-TEST-TEC103");
        state_->local_device_config_.ai8TemperatureController.port = QStringLiteral("UI-TEST-AI8");
        refreshDeviceConfigUiFromLocalModel();
        saveRememberedInputState();
        publishUiTestEvent(QStringLiteral("ui_test_auto_detection_completed"),
                           state_->is_english_ ? QStringLiteral("Automatic detection completed with fixed test devices")
                                               : QStringLiteral("自动识别已完成，已填入固定测试设备"),
                           {{QStringLiteral("detected_devices"), 6}});
        return;
    }
    if (isRemoteSkyMode())
    {
        if (state_->port_detection_in_progress_)
        {
            if (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen())
            {
                state_->remote_serial_detection_cancel_seq_ =
                    state_->remote_sky_controller_->sendCommand(
                        VaporView::CommandId::CancelSerialPortDetection);
                publishGroundLog(VaporView::LogLevel::Info,
                                 QStringLiteral("device.connection"),
                                 QStringLiteral("serial_port_detection_cancel_requested"),
                                 QStringLiteral("已请求天空端取消自动识别串口。"),
                                 {{QStringLiteral("reason_code"), QStringLiteral("USER_CANCELLED")},
                                  {QStringLiteral("ui_visibility"), QStringLiteral("attention")} });
            }
            return;
        }
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
        {
            return;
        }
        if (!state_->remote_config_session_.loaded)
        {
            state_->remote_serial_detection_pending_ = true;
            requestRemoteSkyConfigIfAvailable(false);
            setRemoteSkyConfigStatus(state_->is_english_
                ? QStringLiteral("Reading Remote Sky config before detection...")
                : QStringLiteral("正在读取远程配置，读取完成后开始自动识别串口..."));
            return;
        }
        startRemoteSerialPortDetection();
        return;
    }
    if (state_->port_detection_in_progress_)
    {
        state_->cancel_connection_requested_.store(true);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.connection"),
                         QStringLiteral("serial_port_detection_cancel_requested"),
                         QStringLiteral("已请求取消，正在停止自动识别串口。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("USER_CANCELLED")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
        updateConnectionStatus(state_->is_connected_);
        QApplication::processEvents(QEventLoop::AllEvents);
        return;
    }

    if (state_->is_connected_ || state_->connection_attempt_in_progress_)
    {
        return;
    }

    if (state_->port_detection_thread_.joinable())
    {
        state_->port_detection_thread_.join();
    }

    onRefreshPortsClicked();
    state_->port_detection_in_progress_ = true;
    state_->cancel_connection_requested_.store(false);
    updateConnectionStatus(state_->is_connected_);
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("serial_port_detection_started"),
                     QStringLiteral("开始自动识别串口。"),
                     {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    updateLocalDeviceConfigFromUi();
    const auto& localConfig = state_->local_device_config_;
    const QString selectedEpsilonPort = localConfig.epsilon.port;
    const QString selectedPtbPort = localConfig.ptb.port;
    const QString selectedHc2aPort = localConfig.hc2a.port;
    const QString selectedLidarPort = localConfig.lidar.port;
    const QString selectedTemperaturePort = localConfig.temperatureController.port;
    const QString selectedAi8TemperaturePort = localConfig.ai8TemperatureController.port;
    const QString selectedEpsilonBaud = localConfig.epsilon.baudText;
    const QString selectedPtbBaud = localConfig.ptb.baudText;
    const QString selectedHc2aBaud = localConfig.hc2a.baudText;
    const QString selectedLidarBaud = localConfig.lidar.baudText;
    const QString selectedTemperatureBaud = localConfig.temperatureController.baudText;
    const QString selectedAi8TemperatureBaud = localConfig.ai8TemperatureController.baudText;
    const bool english = state_->is_english_;

    VaporView::Ground::Devices::SerialPortDetectionRequest request;
    request.english = english;
    request.epsilon = {selectedEpsilonPort, selectedEpsilonBaud};
    request.ptb = {selectedPtbPort, selectedPtbBaud};
    request.hc2a = {selectedHc2aPort, selectedHc2aBaud};
    request.lidar = {selectedLidarPort, selectedLidarBaud};
    request.temperatureController = {selectedTemperaturePort, selectedTemperatureBaud};
    request.tecRemote = {localConfig.tecRemote.port, localConfig.tecRemote.baudText};
    request.ai8TemperatureController = {selectedAi8TemperaturePort, selectedAi8TemperatureBaud};
    request.pressureProtocol = localConfig.pressureProtocol;
    request.humidityProtocol = localConfig.humidityProtocol;
    request.temperatureSlaveAddress = rememberedTemperatureSlaveAddress();
    request.tecRemoteSlaveAddress = rememberedTemperatureSlaveAddress(true);
    request.ai8SlaveAddress = state_->ai8_temperature_controller_panel_
        ? state_->ai8_temperature_controller_panel_->currentPageData().global.address
        : 1;

    state_->port_detection_thread_ = std::thread([this, request = std::move(request)]() mutable {
        request.availablePorts =
            VaporView::Ground::Devices::SerialPortDetectionService::availablePorts();
        const auto outcome =
            VaporView::Ground::Devices::SerialPortDetectionService::detect(
                request,
                [this]() { return state_->cancel_connection_requested_.load(); },
                [this](const VaporView::Ground::Devices::SerialPortDetectionService::LogEntry& entry) {
                    QMetaObject::invokeMethod(this, [this, entry]() {
                        publishGroundLog(entry.level,
                                         QStringLiteral("device.connection"),
                                         entry.event,
                                         entry.message,
                                         entry.fields);
                    }, Qt::QueuedConnection);
                });
        QMetaObject::invokeMethod(this, [this, detections = outcome.detections]() {
            applyLocalPortDetections(detections);

            state_->port_detection_in_progress_ = false;
            state_->cancel_connection_requested_.store(false);
            updateConnectionStatus(state_->is_connected_);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::applyLocalPortDetections(
    const QVector<VaporView::Ground::Devices::SerialPortDetectionResult>& detections)
{
    const QString selectText = state_->is_english_ ? "-- Select --" : "未选择";
    auto normalizePort = [&selectText](const QString& value) {
        return (value.isEmpty() || value == selectText) ? selectText : value;
    };
    QHash<QString, QString> currentPorts{
        {QStringLiteral("epsilon"), state_->local_device_config_.epsilon.port},
        {QStringLiteral("ptb"), state_->local_device_config_.ptb.port},
        {QStringLiteral("hc2a"), state_->local_device_config_.hc2a.port},
        {QStringLiteral("lidar"), state_->local_device_config_.lidar.port},
        {QStringLiteral("temperature"), state_->local_device_config_.temperatureController.port},
        {QStringLiteral("tec_remote"), state_->local_device_config_.tecRemote.port},
        {QStringLiteral("ai8"), state_->local_device_config_.ai8TemperatureController.port},
    };
    QHash<QString, QString> detectedPorts;
    QHash<QString, QString> detectedBauds;
    QSet<QString> detectedKeys;
    QSet<QString> detectedPortNames;
    const auto baudCapabilities = [this](const QString& key)
        -> const VaporView::BaudRateCapabilities& {
        if (key == QStringLiteral("epsilon"))
        {
            return VaporView::epsilonConnectionBaudCapabilities();
        }
        if (key == QStringLiteral("ptb"))
        {
            return state_->local_device_config_.pressureSource == QStringLiteral("bmp390")
                ? VaporView::bmp390SerialAdapterBaudCapabilities()
                : VaporView::ptb210BaudCapabilities();
        }
        if (key == QStringLiteral("hc2a"))
        {
            return state_->local_device_config_.humiditySource == QStringLiteral("sht45")
                ? VaporView::sht45SerialAdapterBaudCapabilities()
                : VaporView::hc2aBaudCapabilities();
        }
        if (key == QStringLiteral("temperature") || key == QStringLiteral("tec_remote"))
        {
            return VaporView::rd105BaudCapabilities();
        }
        if (key == QStringLiteral("ai8"))
        {
            return VaporView::ai8TemperatureControllerBaudCapabilities();
        }
        return VaporView::lidarBaudCapabilities();
    };
    for (const auto& detection : detections)
    {
        const QString port = normalizePort(detection.port);
        if (port == selectText || !currentPorts.contains(detection.deviceKey))
        {
            continue;
        }
        const auto baudRate = VaporView::parseSerialBaudRate(detection.baud);
        if (!baudRate)
        {
            continue;
        }
        if (!VaporView::isBaudRateSupported(
                baudCapabilities(detection.deviceKey), *baudRate))
        {
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("device.connection"),
                             QStringLiteral("local_serial_port_detection_rejected_unsupported_baud"),
                             QStringLiteral("已忽略本地自动识别返回的不受支持波特率。"),
                             {{QStringLiteral("device_key"), detection.deviceKey},
                              {QStringLiteral("port"), detection.port},
                              {QStringLiteral("configured_baud"), detection.baud},
                              {QStringLiteral("error_code"),
                               QStringLiteral("UNSUPPORTED_BAUD_RATE")},
                              {QStringLiteral("reason_code"),
                               QStringLiteral("UNSUPPORTED_BAUD_RATE")}});
            continue;
        }
        detectedPorts[detection.deviceKey] = port;
        detectedBauds[detection.deviceKey] = QString::number(*baudRate);
        detectedKeys.insert(detection.deviceKey);
        detectedPortNames.insert(port);
    }
    auto clearModelPort = [this](const QString& key) {
        if (key == QStringLiteral("epsilon")) state_->local_device_config_.epsilon.port.clear();
        else if (key == QStringLiteral("ptb")) state_->local_device_config_.ptb.port.clear();
        else if (key == QStringLiteral("hc2a")) state_->local_device_config_.hc2a.port.clear();
        else if (key == QStringLiteral("lidar")) state_->local_device_config_.lidar.port.clear();
        else if (key == QStringLiteral("temperature")) state_->local_device_config_.temperatureController.port.clear();
        else if (key == QStringLiteral("tec_remote")) state_->local_device_config_.tecRemote.port.clear();
        else if (key == QStringLiteral("ai8")) state_->local_device_config_.ai8TemperatureController.port.clear();
    };
    for (auto it = currentPorts.begin(); it != currentPorts.end(); ++it)
    {
        const QString current = normalizePort(it.value());
        if (!detectedKeys.contains(it.key()) && detectedPortNames.contains(current))
        {
            clearModelPort(it.key());
        }
    }
    auto assign = [this](const QString& key, const QString& port, const QString& baud) {
        const QString normalizedPort = port == (state_->is_english_ ? "-- Select --" : "未选择") ? QString() : port;
        if (key == QStringLiteral("epsilon")) { state_->local_device_config_.epsilon.port = normalizedPort; state_->local_device_config_.epsilon.baudText = baud; }
        else if (key == QStringLiteral("ptb")) { state_->local_device_config_.ptb.port = normalizedPort; state_->local_device_config_.ptb.baudText = baud; }
        else if (key == QStringLiteral("hc2a")) { state_->local_device_config_.hc2a.port = normalizedPort; state_->local_device_config_.hc2a.baudText = baud; }
        else if (key == QStringLiteral("lidar")) { state_->local_device_config_.lidar.port = normalizedPort; state_->local_device_config_.lidar.baudText = baud; }
        else if (key == QStringLiteral("temperature")) { state_->local_device_config_.temperatureController.port = normalizedPort; state_->local_device_config_.temperatureController.baudText = baud; }
        else if (key == QStringLiteral("tec_remote")) { state_->local_device_config_.tecRemote.port = normalizedPort; state_->local_device_config_.tecRemote.baudText = baud; }
        else if (key == QStringLiteral("ai8")) { state_->local_device_config_.ai8TemperatureController.port = normalizedPort; state_->local_device_config_.ai8TemperatureController.baudText = baud; }
        if (!normalizedPort.isEmpty()) VaporView::rememberSerialPort(normalizedPort);
    };
    for (const auto& detection : detections)
    {
        const QString port = detectedPorts.value(detection.deviceKey);
        if (!port.isEmpty())
        {
            assign(detection.deviceKey, port, detectedBauds.value(detection.deviceKey));
        }
    }
    refreshDeviceConfigUiFromLocalModel();
    saveRememberedInputState();
}

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
QJsonObject MainWindow::testLocalDeviceConfigSnapshot() const
{
    const auto& config = state_->local_device_config_;
    auto serial = [](const VaporView::Ground::Devices::LocalSerialDeviceSettings& value) {
        return QJsonObject{{QStringLiteral("port"), value.port},
                           {QStringLiteral("baud"), value.baudText},
                           {QStringLiteral("rate_hz"), value.sampleRateHz},
                           {QStringLiteral("enabled"), value.enabled}};
    };
    return QJsonObject{
        {QStringLiteral("epsilon"), serial(config.epsilon)},
        {QStringLiteral("ptb"), serial(config.ptb)},
        {QStringLiteral("hc2a"), serial(config.hc2a)},
        {QStringLiteral("bmp390"), serial(config.bmp390)},
        {QStringLiteral("sht45"), serial(config.sht45)},
        {QStringLiteral("lidar"), serial(config.lidar)},
        {QStringLiteral("temperature"), serial(config.temperatureController)},
        {QStringLiteral("tec_remote"), serial(config.tecRemote)},
        {QStringLiteral("ai8"), serial(config.ai8TemperatureController)},
        {QStringLiteral("wave_tcp_enabled"), config.waveTcpEnabled},
        {QStringLiteral("pressure_source"), config.pressureSource},
        {QStringLiteral("humidity_source"), config.humiditySource},
    };
}

QJsonObject MainWindow::testRemoteSkyLinkConfigSnapshot() const
{
    const auto& config = state_->remote_sky_link_config_;
    return QJsonObject{
        {QStringLiteral("transport"), VaporView::telemetryTransportName(config.transport)},
        {QStringLiteral("tcp_host"), config.tcpHost},
        {QStringLiteral("tcp_port"), config.tcpPort},
        {QStringLiteral("serial_port"), config.serialPort},
        {QStringLiteral("serial_baud"), config.serialBaudRate},
    };
}

void MainWindow::testInjectRemoteSerialPortDetectionResult(const QJsonObject& result)
{
    onRemoteSerialPortDetectionResult(result);
}

void MainWindow::testApplyLocalPortDetection(const QString& deviceKey,
                                             const QString& port,
                                             const QString& baud)
{
    applyLocalPortDetections({{deviceKey, port, baud}});
}
#endif

void MainWindow::updateTelemetryLinkAction()
{
    if (!state_->telemetry_link_btn_) return;
    const bool remote = isRemoteSkyMode();
    const bool active = state_->remote_sky_controller_ &&
        (state_->remote_sky_controller_->isOpen() || state_->remote_sky_controller_->telemetryService()->isConnecting());
    const QString text = active
        ? (state_->is_english_ ? QStringLiteral("Close sky-ground link") : QStringLiteral("断开天地链路"))
        : (state_->is_english_ ? QStringLiteral("Open sky-ground link") : QStringLiteral("打开天地链路"));
    state_->telemetry_link_btn_->setVisible(remote);
    state_->telemetry_link_btn_->setEnabled(remote && !isUiTestMode());
    state_->telemetry_link_btn_->setText(text);
    state_->telemetry_link_btn_->setToolTip(text);
    const QString iconKey = QStringLiteral("%1|%2").arg(active).arg(state_->dark_theme_enabled_);
    if (state_->telemetry_link_btn_->property("linkIconKey").toString() != iconKey) {
        state_->telemetry_link_btn_->setProperty("linkIconKey", iconKey);
        state_->telemetry_link_btn_->setIcon(createLucideIcon(active ? QStringLiteral("unplug") : QStringLiteral("plug"),
            toolbarColor(active ? AppThemeColor::ToolbarRed : AppThemeColor::ToolbarBlue)));
    }
    if (remote && !isUiTestMode() && state_->connect_btn_) {
        const bool open = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
        const bool busy = state_->remote_config_session_.applying ||
            state_->remote_connect_devices_pending_ || !state_->fpga_home_connect_queue_.isEmpty()
            || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All
            || state_->fpga_session_.requestId || !state_->fpga_action_queue_.isEmpty();
        state_->connect_btn_->setEnabled(open && !busy);
        state_->disconnect_btn_->setEnabled(open);
        state_->refresh_ports_btn_->setEnabled(!state_->connection_attempt_in_progress_);
    }
}

void MainWindow::onTelemetryLinkClicked()
{
    if (!isRemoteSkyMode() || isUiTestMode() || !state_->remote_sky_controller_) return;
    if (state_->remote_sky_controller_->isOpen() || state_->remote_sky_controller_->telemetryService()->isConnecting()) {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_disconnection_started"),
                         QStringLiteral("正在断开天空端数传。"),
                         {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        state_->connection_attempt_in_progress_ = false;
        state_->remote_connect_devices_pending_ = false;
        cancelFpgaActions();
        state_->fpga_home_connect_queue_.clear();
        state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
        state_->remote_sky_controller_->close();
        clearRemoteSkyDataUi();
        updateConnectionStatus(false);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_disconnected"),
                         QStringLiteral("天空端数传已断开。"),
                         {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        return;
    }
    openRemoteSkyLink();
}

void MainWindow::openRemoteSkyLink()
{
    if (state_->virtual_fpga_port_) return;
    clearRemoteSkyDataUi();
    state_->remote_connect_devices_pending_ = false;
    const auto& skyLink = state_->remote_sky_link_config_;
    const bool tcpTelemetry = skyLink.transport == VaporView::TelemetryTransportType::Tcp;
    bool opened = false;
    QString openedText;
    if (tcpTelemetry)
    {
        const QString host = skyLink.tcpHost.trimmed();
        const int tcpPort = skyLink.tcpPort;
        if (host.isEmpty())
        {
            state_->remote_connect_devices_pending_ = false;
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("telemetry.connection"),
                             QStringLiteral("remote_sky_connection_rejected_missing_host"),
                             QStringLiteral("请先输入天空端数传 IP。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("MISSING_ENDPOINT")},
                              {QStringLiteral("transport"), QStringLiteral("tcp")},
                              {QStringLiteral("ui_dedupe_key"), QStringLiteral("remote_sky:tcp:missing_host")}});
            return;
        }
        openedText = QStringLiteral("%1:%2").arg(host).arg(tcpPort);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_connection_started"),
                         QStringLiteral("正在连接天空端 TCP 数传。"),
                         {{QStringLiteral("transport"), QStringLiteral("tcp")},
                          {QStringLiteral("endpoint"), openedText},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        state_->connection_attempt_in_progress_ = true;
        opened = state_->remote_sky_controller_ && state_->remote_sky_controller_->openTcpAsync(host, static_cast<quint16>(tcpPort));
        if (opened) {
            auto settings = VaporView::applicationConfigSettings();
            const auto history = VaporView::recordSkyHostUse(
                settings.value(VaporView::kSkyHostHistoryKey).toList(), host,
                QDateTime::currentMSecsSinceEpoch());
            VaporView::setPersistentSetting(settings, VaporView::kSkyHostHistoryKey, history);
            if (auto *combo = state_->device_config_.sky_telemetry_tcp_host_combo) {
                const QSignalBlocker blocker(combo);
                combo->clear();
                combo->addItems(VaporView::skyHostOptions(history));
                combo->setCurrentText(host);
            }
            updateConnectionStatus(false);
            return;
        }
    }
    else
    {
        const QString port = skyLink.serialPort.trimmed();
        const int baud = skyLink.serialBaudRate;
        if (port.isEmpty())
        {
            state_->remote_connect_devices_pending_ = false;
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("telemetry.connection"),
                             QStringLiteral("remote_sky_connection_rejected_missing_port"),
                             QStringLiteral("请先选择天空端数传串口。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("MISSING_ENDPOINT")},
                              {QStringLiteral("transport"), QStringLiteral("serial")},
                              {QStringLiteral("ui_dedupe_key"), QStringLiteral("remote_sky:serial:missing_port")}});
            return;
        }
        if (!VaporView::isValidSerialBaudRate(baud))
        {
            state_->remote_connect_devices_pending_ = false;
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("telemetry.connection"),
                             QStringLiteral("remote_sky_connection_rejected_invalid_baud"),
                             QStringLiteral("天空端数传串口波特率无效。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("INVALID_BAUD_RATE")},
                              {QStringLiteral("error_code"), QStringLiteral("INVALID_BAUD_RATE")},
                              {QStringLiteral("transport"), QStringLiteral("serial")},
                              {QStringLiteral("port"), port},
                              {QStringLiteral("configured_baud"), baud},
                              {QStringLiteral("ui_dedupe_key"), QStringLiteral("remote_sky:serial:invalid_baud")}});
            return;
        }
        openedText = QStringLiteral("%1 @ %2").arg(port).arg(baud);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_connection_started"),
                         QStringLiteral("正在打开天空端数传串口。"),
                         {{QStringLiteral("transport"), QStringLiteral("serial")},
                          {QStringLiteral("endpoint"), openedText},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        opened = state_->remote_sky_controller_ && state_->remote_sky_controller_->open(port, baud);
    }
    if (opened)
    {
        updateConnectionStatus(true);
        state_->remote_sky_controller_->sendCommand(VaporView::CommandId::DisableWaveformStreaming);
        state_->remote_sky_controller_->sendCommand(VaporView::CommandId::RequestStatus);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_connection_opened"),
                         QStringLiteral("数传链路已打开，正在等待天空端握手。"),
                         {{QStringLiteral("endpoint"), openedText},
                          {QStringLiteral("transport"), tcpTelemetry ? QStringLiteral("tcp") : QStringLiteral("serial")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        state_->remote_connect_devices_pending_ = false;
        state_->connection_attempt_in_progress_ = false;
        updateConnectionStatus(false);
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("telemetry.connection"),
                         QStringLiteral("remote_sky_connection_open_failed"),
                         QStringLiteral("打开天空端数传链路失败。"),
                         {{QStringLiteral("error_code"), QStringLiteral("TELEMETRY_LINK_OPEN_FAILED")},
                          {QStringLiteral("endpoint"), openedText},
                          {QStringLiteral("transport"), tcpTelemetry ? QStringLiteral("tcp") : QStringLiteral("serial")},
                          {QStringLiteral("ui_message"),
                           QStringLiteral("无法打开天空端数传链路（%1）。请确认 SkyCore 已启动并监听该地址。")
                               .arg(openedText)},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("remote_sky:connection_open_failed")}});
    }
}

void MainWindow::onConnectClicked()
{
    if (isRemoteSkyMode() && !isUiTestMode())
    {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen()
            || state_->remote_config_session_.applying || state_->remote_connect_devices_pending_
            || !state_->fpga_home_connect_queue_.isEmpty()
            || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All) return;
        state_->remote_connect_devices_pending_ = true;
        maybeConnectRemoteDevices();
        updateConnectionStatus(true);
        return;
    }
    if (isFpgaRelayPath() &&
        (state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_))
    {
        logFpgaDiagnostic(state_->is_english_ ? QStringLiteral("Disconnect FPGA before connecting serial sources.") : QStringLiteral("连接串口前请先断开 FPGA。"));
        return;
    }
    if (isFpgaRelayPath() && (!isRemoteSkyMode() || isUiTestMode())) {
        using VaporView::SkyDeviceId;
        if ((isUiTestMode() && state_->fpga_sim_busy_) || !state_->fpga_home_connect_queue_.isEmpty()
            || state_->fpga_home_action_device_ != SkyDeviceId::All) return;
        if (state_->motion_page_ && !state_->motion_page_->session()->state().connected &&
            state_->motion_page_->session()->isUiTestMode() == isUiTestMode())
            triggerHomeMotionDeviceAction();
        state_->fpga_home_connect_queue_ = {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a,
            SkyDeviceId::Lidar, SkyDeviceId::Ai8TemperatureController, SkyDeviceId::Bmp390,
            SkyDeviceId::Sht45, SkyDeviceId::Tec103InSitu, SkyDeviceId::Tec103Remote, SkyDeviceId::WaveTcp};
        connectNextHomeFpgaDevice();
        updateConnectionStatus(false);
        return;
    }
    if (isUiTestMode())
    {
        if (state_->ui_test_connection_in_progress_)
        {
            return;
        }
        state_->ui_test_connection_in_progress_ = true;
        if (state_->tcp_wave_panel_) state_->tcp_wave_panel_->setUiTestConnected(false);
        state_->ui_test_model_->setAllDevicesConnected(false);
        for (VaporView::SkyDeviceId device : {VaporView::SkyDeviceId::Epsilon,
                                              VaporView::SkyDeviceId::Ptb,
                                              VaporView::SkyDeviceId::Hc2a,
                                              VaporView::SkyDeviceId::Lidar,
                                              VaporView::SkyDeviceId::TemperatureController,
                                              VaporView::SkyDeviceId::Tec103Remote,
                                              VaporView::SkyDeviceId::WaveTcp})
        {
            state_->ui_test_model_->setDeviceState(device, VaporView::DeviceState::Connecting);
        }
        updateConnectionStatus(false);
        publishUiTestEvent(QStringLiteral("ui_test_connection_started"),
                           state_->is_english_ ? QStringLiteral("Simulated connection started")
                                               : QStringLiteral("模拟连接已开始"));
        QTimer::singleShot(500, this, [this]() {
            if (!isUiTestMode() || !state_->ui_test_connection_in_progress_)
            {
                return;
            }
            state_->ui_test_connection_in_progress_ = false;
            state_->ui_test_model_->setAllDevicesConnected(true);
            if (state_->tcp_wave_panel_) state_->tcp_wave_panel_->setUiTestConnected(true);
            updateConnectionStatus(false);
            publishUiTestEvent(QStringLiteral("ui_test_all_devices_connected"),
                               state_->is_english_ ? QStringLiteral("All simulated devices connected")
                                                   : QStringLiteral("所有模拟设备已连接"));
        });
        return;
    }

    state_->connection_attempt_in_progress_ = true;
    state_->cancel_connection_requested_.store(false);
    updateConnectionStatus(false);

    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("device_connection_started"),
                     QStringLiteral("正在连接本地设备。"),
                     {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});

    state_->current_epsilon_ = VaporView::EpsilonData();
    state_->current_gnss_ = VaporView::GnssData();
    state_->current_imu_ = VaporView::ImuData();
    clearExternalSensorReadings();
    state_->current_temperature_controller_ = VaporView::TemperatureControllerData();

    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateAllData(
            state_->current_epsilon_, state_->current_gnss_, 0,
            state_->current_imu_, 0, state_->current_ptb_, state_->current_hc2a_,
            state_->current_lidar_, state_->current_temperature_controller_);
        state_->device_panel_coordinator_->clearRates();
    }
    if (state_->epsilon_config_panel_)
    {
        state_->epsilon_config_panel_->setLivePacketRates(state_->current_epsilon_);
    }
    updateEnvironmentStatusIcons(false, false, false);

    const bool english = state_->is_english_;
    const QString selectText = english ? "-- Select --" : "未选择";
    updateLocalDeviceConfigFromUi();
    const auto& localConfig = state_->local_device_config_;
    const QString epsilonPort = localConfig.epsilon.port;
    const QString epsilonBaudText = localConfig.epsilon.baudText;
    const QString ptbRateText = localConfig.ptbRateText;
    const QString hc2aRateText = localConfig.hc2aRateText;
    const VaporView::PressureSensorProtocol pressureProtocol = localConfig.pressureProtocol;
    const VaporView::HumiditySensorProtocol humidityProtocol = localConfig.humidityProtocol;
    const QString lidarRateText = localConfig.lidarRateText;
    const QString temperatureRateText = localConfig.temperatureRateText;
    const QString ai8TemperatureRateText = localConfig.ai8RateText;
    const bool skipPtbDeviceRate = isRateUnspecified(ptbRateText);
    const bool skipHc2aDeviceRate = isRateUnspecified(hc2aRateText);
    const bool skipLidarDeviceRate = isRateUnspecified(lidarRateText);
    const bool skipTemperatureDeviceRate = isRateUnspecified(temperatureRateText);
    const int epsilonRate = std::clamp(state_->epsilon_sample_rate_, 20, 200);
    const int ptbRate = clampPtbSampleRate(effectiveRateOrDefault(ptbRateText, kDefaultPtbSampleRateHz, kPtbMaxSampleRateHz));
    const int hc2aRate = effectiveRateOrDefault(hc2aRateText, kDefaultHc2aSampleRateHz);
    const int lidarRate = effectiveRateOrDefault(lidarRateText, kDefaultLidarSampleRateHz, 1000);
    const int temperatureRate = effectiveRateOrDefault(temperatureRateText, kDefaultTemperatureSampleRateHz, kMaxTemperatureSampleRateHz);
    const int ai8TemperatureRate = effectiveRateOrDefault(ai8TemperatureRateText, 5, 20);
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    const std::map<uint8_t, int> epsilonDesiredPacketRates =
        effectiveEpsilonPacketRates(settings);
    const QVariant singleConnectTargetValue = property(kHomeDeviceSingleConnectTargetProperty);
    const bool singleDeviceConnect = singleConnectTargetValue.isValid();
    const VaporView::SkyDeviceId singleConnectTarget = singleDeviceConnect
        ? static_cast<VaporView::SkyDeviceId>(singleConnectTargetValue.toInt())
        : VaporView::SkyDeviceId::All;
    auto localRequestedFor = [&](VaporView::SkyDeviceId device) {
        return !singleDeviceConnect || singleConnectTarget == device;
    };
    const bool epsilonEnabled = localRequestedFor(VaporView::SkyDeviceId::Epsilon) &&
        localConfig.epsilon.enabled;

    if (epsilonEnabled &&
        !epsilonPort.isEmpty() &&
        epsilonPort != selectText &&
        !validateEpsilonPacketBandwidth(epsilonDesiredPacketRates, epsilonBaudText, true))
    {
        state_->connection_attempt_in_progress_ = false;
        updateConnectionStatus(anyCollectorRunning());
        return;
    }
    const int epsilonCallbackRate = epsilonPacketCallbackRate(epsilonDesiredPacketRates, epsilonRate);
    const QString epsilonDesiredPacketSignature = epsilonPacketRatesSignature(epsilonDesiredPacketRates);
    const QString epsilonDesiredPacketSummary = epsilonPacketRatesSummary(epsilonDesiredPacketRates);
    const bool epsilonConfigLikelyMatches =
        epsilonEnabled &&
        !epsilonPort.isEmpty() &&
        epsilonPort != selectText &&
        settings.value("epsilon_last_config_apply_version").toInt() ==
            VaporView::Ground::EpsilonConfigurationService::PacketConfigurationVersion &&
        settings.value("epsilon_last_config_port").toString() == epsilonPort &&
        settings.value("epsilon_last_config_baud").toString() == epsilonBaudText &&
        settings.value("epsilon_last_config_signature").toString() == epsilonDesiredPacketSignature;
    state_->epsilon_sample_rate_ = epsilonRate;
    state_->ptb_sample_rate_ = ptbRate;
    state_->hc2a_sample_rate_ = hc2aRate;
    state_->lidar_sample_rate_ = lidarRate;
    state_->temperature_sample_rate_ = temperatureRate;

    stopAllCollectors();

    VaporView::Ground::Devices::LocalConnectionRequest request;
    request.english = english;
    request.includeWaveform = !singleDeviceConnect;
    request.selectText = selectText;
    request.epsilon = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.epsilon, localRequestedFor(VaporView::SkyDeviceId::Epsilon),
        epsilonCallbackRate, false);
    request.ptb = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.ptb, localRequestedFor(VaporView::SkyDeviceId::Ptb),
        ptbRate, skipPtbDeviceRate);
    request.hc2a = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.hc2a, localRequestedFor(VaporView::SkyDeviceId::Hc2a),
        hc2aRate, skipHc2aDeviceRate);
    request.lidar = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.lidar, localRequestedFor(VaporView::SkyDeviceId::Lidar),
        lidarRate, skipLidarDeviceRate);
    request.temperatureController = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.temperatureController,
        localRequestedFor(VaporView::SkyDeviceId::TemperatureController),
        temperatureRate,
        skipTemperatureDeviceRate);
    request.tecRemote = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.tecRemote, localRequestedFor(VaporView::SkyDeviceId::Tec103Remote),
        localConfig.tecRemote.sampleRateHz, localConfig.tecRemote.skipDeviceRate);
    request.ai8TemperatureController = VaporView::Ground::Devices::makeLocalConnectionSettings(
        localConfig.ai8TemperatureController,
        localRequestedFor(VaporView::SkyDeviceId::Ai8TemperatureController),
        ai8TemperatureRate,
        false);
    request.pressureProtocol = pressureProtocol;
    request.humidityProtocol = humidityProtocol;
    request.temperatureSlaveAddress = rememberedTemperatureSlaveAddress();
    request.tecRemoteSlaveAddress = rememberedTemperatureSlaveAddress(true);
    request.ai8SlaveAddress = state_->ai8_temperature_controller_panel_
        ? state_->ai8_temperature_controller_panel_->currentPageData().global.address
        : 1;
    request.epsilonPacketRates = epsilonDesiredPacketRates;
    request.epsilonConfiguredRateHz = epsilonRate;
    request.epsilonPacketRateSignature = epsilonDesiredPacketSignature;
    request.epsilonPacketRateSummary = epsilonDesiredPacketSummary;
    request.epsilonPacketRatesMatchDefault =
        VaporView::Ground::DeviceRates::epsilonPacketRatesMatchDefault(epsilonDesiredPacketRates);
    request.epsilonConfigLikelyMatches = epsilonConfigLikelyMatches;
    for(auto id:{VaporView::SkyDeviceId::Bmp390,VaporView::SkyDeviceId::Sht45}) {
        const auto &internal=id==VaporView::SkyDeviceId::Bmp390?localConfig.bmp390:localConfig.sht45;
        if(localRequestedFor(id)&&internal.enabled&&!internal.port.isEmpty()) {
            state_->internal_serial_controller_->configure(id,{internal.enabled,internal.port,internal.baudText.toInt(),double(internal.sampleRateHz),{}});
            state_->internal_serial_controller_->connectDevice(id);
        }
    }
    if (!state_->local_connection_coordinator_->begin(std::move(request)))
    {
        state_->connection_attempt_in_progress_ = false;
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.connection"),
                         QStringLiteral("device_connection_rejected_busy"),
                         QStringLiteral("已有设备连接流程正在进行。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("INVALID_STATE")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("device_connection:busy")}});
        updateConnectionStatus(anyCollectorRunning());
        return;
    }
}
void MainWindow::onDisconnectClicked()
{
    using VaporView::SkyDeviceId;
    const auto startDisconnectAnimation = [this](SkyDeviceId device) {
        if (homeDeviceConnected(device) || homeDeviceActionSpinnerActive(device, QDateTime::currentMSecsSinceEpoch())) {
            state_->home_device_disconnecting_.insert(device);
            startHomeDeviceActionSpinner(device);
        }
    };
    for (auto device : {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a, SkyDeviceId::Lidar,
             SkyDeviceId::Ai8TemperatureController, SkyDeviceId::WaveTcp, SkyDeviceId::Bmp390, SkyDeviceId::Sht45})
        startDisconnectAnimation(device);
    startDisconnectAnimation(SkyDeviceId::Tec103InSitu);
    startDisconnectAnimation(SkyDeviceId::Tec103Remote);
    updateHomeDeviceStatusCapsules();
    cancelFpgaActions();
    state_->fpga_home_connect_queue_.clear();
    state_->fpga_home_raw_start_pending_=false;
    state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
    state_->fpga_home_action_started_=false;
    if (isFpgaRelayPath() && !isRemoteSkyMode() &&
        (state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_))
    {
        QMetaObject::invokeMethod(state_->fpga_session_.controller(), &VaporView::Ground::Devices::FpgaDeviceController::disconnectDevice, Qt::QueuedConnection);
        return;
    }
    if (isUiTestMode())
    {
        state_->ui_test_connection_in_progress_ = false;
        state_->ui_test_model_->setAllDevicesConnected(false);
        if (isFpgaRelayPath()) state_->fpga_page_->simulateOperation({{"op","disconnect"}});
        if (state_->tcp_wave_panel_) state_->tcp_wave_panel_->setUiTestConnected(false);
        resetUiTestRecording();
        updateConnectionStatus(false);
        updateRecordingStatusLabel();
        publishUiTestEvent(QStringLiteral("ui_test_all_devices_disconnected"),
                           state_->is_english_ ? QStringLiteral("All simulated devices disconnected")
                                               : QStringLiteral("所有模拟设备已断开"));
        return;
    }
    if (isRemoteSkyMode())
    {
        state_->remote_connect_devices_pending_ = false;
        state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen()) return;
        if (isFpgaRelayPath())
            queueFpgaAction([this] { sendRemoteFpgaControl({{"op", "disconnect"}}); },
                [this](const QString& error) { logFpgaDiagnostic(error); });
        else
            state_->remote_sky_controller_->sendCommand(VaporView::CommandId::DisconnectAllDevices);
        updateConnectionStatus(true);
        return;
    }

    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("device_disconnection_started"),
                     QStringLiteral("正在断开本地设备。"),
                     {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});

    stopRecording(true);
    if (state_->local_connection_coordinator_)
    {
        state_->local_connection_coordinator_->disconnect();
    }
    stopAllCollectors();
    invalidateTemperatureControllerDataUi();
    finishConnectionAttempt(false);
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("local_device_disconnected"),
                     QStringLiteral("本地设备已断开。"),
                     {{QStringLiteral("ui_visibility"), QStringLiteral("details")}});
}

void MainWindow::onCancelConnectClicked()
{
    if (isUiTestMode())
    {
        if (!state_->ui_test_connection_in_progress_)
        {
            return;
        }
        state_->ui_test_connection_in_progress_ = false;
        state_->ui_test_model_->setAllDevicesConnected(false);
        if (state_->tcp_wave_panel_) state_->tcp_wave_panel_->setUiTestConnected(false);
        updateConnectionStatus(false);
        publishUiTestEvent(QStringLiteral("ui_test_connection_cancelled"),
                           state_->is_english_ ? QStringLiteral("Simulated connection canceled")
                                               : QStringLiteral("模拟连接已取消"),
                           {{QStringLiteral("reason_code"), QStringLiteral("USER_CANCELLED")}});
        return;
    }
    if (isRemoteSkyMode() && state_->connection_attempt_in_progress_)
    {
        state_->connection_attempt_in_progress_ = false;
        state_->remote_sky_controller_->close();
        markRemoteSkyLinkClosed();
        updateConnectionStatus(false);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.connection"),
                         QStringLiteral("device_connection_cancel_requested"),
                         QStringLiteral("已取消天空端 TCP 数传连接。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("USER_CANCELLED")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
        return;
    }
    if (!state_->connection_attempt_in_progress_ || !state_->local_connection_coordinator_)
    {
        return;
    }

    state_->cancel_connection_requested_.store(true);
    state_->local_connection_coordinator_->cancel();
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("device_connection_cancel_requested"),
                     QStringLiteral("已请求取消，正在停止连接流程。"),
                     {{QStringLiteral("reason_code"), QStringLiteral("USER_CANCELLED")},
                      {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
    QApplication::processEvents(QEventLoop::AllEvents);
}

void MainWindow::clearExternalSensorReadings()
{
    state_->current_ptb_ = {};
    state_->current_hc2a_ = {};
    state_->current_lidar_ = {};
    state_->ptb_from_raw_fpga_ = state_->hc2a_from_raw_fpga_ = state_->lidar_from_raw_fpga_ = false;
}

void MainWindow::syncExternalSensorRoute()
{
    const auto route = std::make_pair(isRemoteSkyMode(), currentSensorTransportPath());
    if (state_->external_sensor_route_ && *state_->external_sensor_route_ != route) {
        clearFlightMeasurements();
        clearExternalSensorReadings();
        state_->fpga_display_position_.reset();
        state_->current_epsilon_ = {};
        state_->current_remote_epsilon_validity_flags_ = 0;
        state_->current_temperature_controller_ = {};
    }
    state_->external_sensor_route_ = route;
}

void MainWindow::onGnssDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.gnss)
    {
        state_->current_gnss_ = collectors.gnss->getLatestData();
    }
}

void MainWindow::onEpsilonDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.epsilon)
    {
        state_->current_epsilon_ = collectors.epsilon->getLatestData();
        if (state_->epsilon_device_session_ &&
            !isRemoteSkyMode() &&
            !state_->epsilon_device_session_->operationPending())
        {
            const QString detail = QStringLiteral("%1 @ %2")
                .arg(state_->local_device_config_.epsilon.port,
                     state_->local_device_config_.epsilon.baudText);
            state_->epsilon_device_session_->setLocalAvailable(
                collectors.epsilon->isRunning(), detail);
        }
    }
    const auto timeUs = VaporView::Ground::Session::GroundRecordingService::currentTimestampUs();
    if (state_->current_epsilon_.valid && state_->current_epsilon_.gnss_fix_code > 0)
        noteFlightAltitude(timeUs, state_->current_epsilon_.height_m);
#ifdef VAPORVIEW_HAS_OSGEARTH
    maybeForwardMap3DSample(state_->current_epsilon_, timeUs);
#endif
}

void MainWindow::onImuDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.imu)
    {
        state_->current_imu_ = collectors.imu->getLatestData();
    }
}

void MainWindow::onPtbDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.ptb)
    {
        state_->current_ptb_ = collectors.ptb->getLatestData();
        const auto& p=state_->current_ptb_;
        state_->flight_measurements_.fields[FlightMeasurements::Pressure].add(
            VaporView::Session::harmonicReceptionTimeUs(),p.valid ? p.pressure_hpa : qQNaN());
        state_->calibration_service_->noteSensor(QStringLiteral("serial_pressure"),
            {{"host_received_utc_us",QString::number(VaporView::Session::harmonicReceptionTimeUs())},
             {"sensor_sample_utc",QJsonValue(QJsonValue::Null)},{"alignment","host_receipt_uncertain"},{"valid",p.valid},
             {"pressure_hpa",p.valid?QJsonValue(p.pressure_hpa):QJsonValue(QJsonValue::Null)}});
    }
}

void MainWindow::onHc2aDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.hc2a)
    {
        state_->current_hc2a_ = collectors.hc2a->getLatestData();
        const auto& h=state_->current_hc2a_;
        const auto timeUs=VaporView::Session::harmonicReceptionTimeUs();
        state_->flight_measurements_.fields[FlightMeasurements::Temperature].add(timeUs,h.valid ? h.temperature : qQNaN());
        state_->flight_measurements_.fields[FlightMeasurements::Humidity].add(timeUs,h.valid ? h.humidity : qQNaN());
        state_->calibration_service_->noteSensor(QStringLiteral("serial_humidity"),
            {{"host_received_utc_us",QString::number(VaporView::Session::harmonicReceptionTimeUs())},
             {"sensor_sample_utc",QJsonValue(QJsonValue::Null)},{"alignment","host_receipt_uncertain"},{"valid",h.valid},
             {"temperature_c",h.valid?QJsonValue(h.temperature):QJsonValue(QJsonValue::Null)},
             {"humidity_percent",h.valid?QJsonValue(h.humidity):QJsonValue(QJsonValue::Null)}});
    }
}

void MainWindow::onLidarDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (collectors.lidar)
    {
        state_->current_lidar_ = collectors.lidar->getLatestData();
        state_->flight_measurements_.fields[FlightMeasurements::Distance].add(VaporView::Session::harmonicReceptionTimeUs(),
            state_->current_lidar_.valid ? state_->current_lidar_.distance_m : qQNaN());
    }
}

void MainWindow::onTemperatureControllerDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    if (isRemoteSkyMode() || isFpgaRelayPath()) return;
    bool running = false;
    for (int i = 0; i < 2; ++i) {
        const auto& collector = i ? collectors.tec103_remote : collectors.temperature_controller;
        const bool active = collector && collector->isRunning();
        running |= active;
        state_->current_temperature_controller_.updateTec103(i, active ? collector->getLatestData() : VaporView::TemperatureControllerData{});
    }
    if (state_->rd105_device_session_) state_->rd105_device_session_->setLocalAvailable(running);
    if (running && state_->current_temperature_controller_.valid && state_->recording_service_)
        state_->recording_service_->recordTemperatureControllerStatus(
            VaporView::Ground::Session::GroundRecordingService::currentTimestampUs(), state_->current_temperature_controller_);
}

void MainWindow::onAi8TemperatureControllerDataReady()
{
    const CollectorSnapshot collectors = snapshotCollectors();
    const bool available = collectors.ai8_temperature_controller &&
        collectors.ai8_temperature_controller->isRunning();
    if (state_->ai8_device_session_ && !isRemoteSkyMode())
    {
        const QString detail = available
            ? QStringLiteral("%1 @ %2")
                  .arg(state_->local_device_config_.ai8TemperatureController.port,
                       state_->local_device_config_.ai8TemperatureController.baudText)
            : QString();
        state_->ai8_device_session_->setLocalAvailable(available, detail);
    }
    if (available)
    {
        state_->local_ai8_sample_ms_ = QDateTime::currentMSecsSinceEpoch();
        const auto liveData = collectors.ai8_temperature_controller->getLatestData();
        if (state_->ai8_device_session_) state_->ai8_device_session_->observeControlStates(liveData);
        if (state_->ai8_temperature_controller_panel_)
        {
            state_->ai8_temperature_controller_panel_->applyLiveData(liveData);
        }
        if (state_->ai8_temperature_overview_panel_)
        {
            state_->ai8_temperature_overview_panel_->applyLiveData(liveData);
        }
    }
    updateAi8TemperatureTitleStatus();
}

void MainWindow::onAi8ReadPageRequested()
{
    if (!state_->ai8_temperature_controller_panel_ || !state_->ai8_device_session_)
    {
        return;
    }
    const auto requested = state_->ai8_temperature_controller_panel_->currentPageData();
    state_->ai8_device_session_->activatePage(requested.page, requested.selection);
    state_->ai8_device_session_->readPage(requested.page, requested.selection);
}

void MainWindow::onAi8WritePageRequested(const VaporView::Ai8TemperatureControllerProtocol::PageData& changes)
{
    if (state_->ai8_device_session_ && state_->ai8_device_session_->operationsAvailable())
    {
        state_->ai8_device_session_->writePage(changes);
    }
}

void MainWindow::onAi8SessionAvailabilityChanged(bool available, const QString& reason)
{
    if (!state_->ai8_temperature_controller_panel_)
    {
        return;
    }
    if (isFpgaRelayPath()) { scheduleFpgaDeviceConfigUi(); return; }
    state_->ai8_temperature_controller_panel_->setPageCommandsEnabled(
        available, available ? QString() : reason,
        state_->ai8_device_session_ && state_->ai8_device_session_->operationPending());
}

void MainWindow::onAi8SessionOperationStarted(
    quint64 requestId, VaporView::Ground::Devices::Ai8Operation operation)
{
    Q_UNUSED(requestId);
    if (isRemoteSkyMode() && isFpgaRelayPath()) updateFpgaPageBackend();
    if (!state_->ai8_temperature_controller_panel_)
    {
        return;
    }
    const bool writing = operation != VaporView::Ground::Devices::Ai8Operation::Read;
    state_->ai8_temperature_controller_panel_->setOperationStatus(
        writing
            ? (state_->is_english_ ? QStringLiteral("Writing and reading back...")
                                   : QStringLiteral("正在写入并回读确认…"))
            : (state_->is_english_ ? QStringLiteral("Reading current page...")
                                   : QStringLiteral("正在读取当前页…")),
        true);
    state_->ai8_temperature_controller_panel_->setPageCommandsEnabled(
        false,
        state_->is_english_ ? QStringLiteral("Waiting for the device backend...")
                            : QStringLiteral("正在等待设备后端响应…"), true);
}

void MainWindow::onAi8SessionOperationFinished(
    const VaporView::Ground::Devices::Ai8SessionResult& result)
{
    if (isFpgaRelayPath()) {
        QTimer::singleShot(0, this, [this] {
            processFpgaActions();
            connectNextHomeFpgaDevice();
            if (isRemoteSkyMode()) updateFpgaPageBackend();
        });
    }
    if (!state_->ai8_temperature_controller_panel_ || !state_->ai8_device_session_)
    {
        return;
    }

    using Operation = VaporView::Ground::Devices::Ai8Operation;
    using Outcome = VaporView::Ground::Devices::Ai8OperationOutcome;
    using namespace VaporView::Ai8TemperatureControllerProtocol;
    if (result.tuning.observedMs >= 0) {
        const int channel = result.requested.selection.channel;
        const auto& pid = result.data.channel;
        const bool apid = result.success() && !result.tuning.stopped && pid.workMode == 0;
        const bool en = state_->is_english_;
        QString text = (en ? QStringLiteral("AI-8288 CH%1 left auto tuning (observed %2 s). ")
                           : QStringLiteral("AI-8288 CH%1 已退出自整定（观测 %2 秒）。"))
                           .arg(channel).arg(result.tuning.observedMs / 1000);
        if (result.tuning.stopped) text += en ? QStringLiteral("Output stopped. ") : QStringLiteral("停止输出。");
        if (result.success()) {
            state_->ai8_temperature_controller_panel_->applyPageData(result.data, true);
            text += apid ? (en ? QStringLiteral("APID control") : QStringLiteral("APID 调节"))
                         : (en ? QStringLiteral("Mode At=%1") : QStringLiteral("当前模式 At=%1")).arg(pid.workMode);
            text += QStringLiteral(" · P=%1, I=%2 s, D=%3 s").arg(pid.proportionalBand).arg(pid.integralTimeS).arg(pid.derivativeTimeS);
        } else {
            text += (en ? QStringLiteral("PID readback failed: ") : QStringLiteral("PID 回读失败：")) + (result.message.isEmpty()
                ? commandErrorCodeIdentifier(result.error_code) : result.message);
        }
        state_->ai8_temperature_controller_panel_->setOperationStatus(text, result.success());
        publishGroundLog(apid ? VaporView::LogLevel::Info : VaporView::LogLevel::Warning,
                         QStringLiteral("device.temperature.command"), QStringLiteral("ai8_tuning_exit"), text,
                         {{QStringLiteral("device"), QStringLiteral("AI-8288")},
                          {QStringLiteral("channel"), channel},
                          {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
        return;
    }
    const bool offsetWritten = result.success() && result.operation == Operation::Write
        && result.requested.page == Page::InputGroup
        && result.requested.writeFields == writeFieldBit(WriteField::MeasurementOffset);
    QString statusText = result.message;
    if (result.success())
    {
        statusText = result.operation == Operation::Read
            ? (state_->is_english_ ? QStringLiteral("Parameters were read.")
                                   : QStringLiteral("参数读取完成。"))
            : (state_->is_english_
                   ? QStringLiteral("Parameters were written and confirmed by read-back.")
                   : QStringLiteral("参数已写入并回读确认。"));
    }
    else if (statusText.isEmpty())
    {
        statusText = state_->is_english_ ? QStringLiteral("AI-8 operation failed.")
                                         : QStringLiteral("AI-8 操作失败。");
    }

    if (offsetWritten) {
        const int channel = result.data.selection.channel;
        const double offset = result.data.input.measurementOffset;
        state_->ai8_temperature_controller_panel_->applyMeasurementOffsetReadback(channel, offset);
        statusText = (state_->is_english_ ? QStringLiteral("CH%1 measurement offset Sc written and confirmed: %2 °C")
                                          : QStringLiteral("CH%1 测量平移 Sc 已写入并回读确认：%2 °C"))
                         .arg(channel).arg(offset, 0, 'f', 1);
    }
    state_->ai8_temperature_controller_panel_->setOperationStatus(
        statusText, result.success());
    if (!result.success()) state_->ai8_temperature_controller_panel_->discardPendingWrites();
    state_->ai8_temperature_controller_panel_->setPageCommandsEnabled(
        state_->ai8_device_session_->operationsAvailable(),
        state_->ai8_device_session_->operationsAvailable() ? QString() : statusText);

    QString operationName;
    switch (result.operation)
    {
    case Operation::Read: operationName = QStringLiteral("read"); break;
    case Operation::Write: operationName = QStringLiteral("write"); break;
    case Operation::FactoryReset: operationName = QStringLiteral("factory_reset"); break;
    }
    QString outcomeName;
    switch (result.outcome)
    {
    case Outcome::Success: outcomeName = QStringLiteral("success"); break;
    case Outcome::Failed: outcomeName = QStringLiteral("failed"); break;
    case Outcome::Timeout: outcomeName = QStringLiteral("timeout"); break;
    case Outcome::Disconnected: outcomeName = QStringLiteral("disconnected"); break;
    case Outcome::Unsupported: outcomeName = QStringLiteral("unsupported"); break;
    }
    QVariantMap fields{{QStringLiteral("device"), QStringLiteral("AI-8288")},
                       {QStringLiteral("device_id"), QStringLiteral("ai8_temperature_controller")},
                       {QStringLiteral("request_id"), result.request_id},
                       {QStringLiteral("operation"), operationName},
                       {QStringLiteral("outcome"), outcomeName},
                       {QStringLiteral("page"), static_cast<int>(result.requested.page)},
                       {QStringLiteral("channel"), result.requested.selection.channel},
                       {QStringLiteral("input_group"), result.requested.selection.inputGroup},
                       {QStringLiteral("output_group"), result.requested.selection.outputGroup},
                       {QStringLiteral("command_error_code"),
                        commandErrorCodeIdentifier(result.error_code)},
                       {QStringLiteral("ui_visibility"), result.success()
                            ? QStringLiteral("details") : QStringLiteral("attention")},
                       {QStringLiteral("details"), statusText}};
    if (offsetWritten) fields.insert(QStringLiteral("measurement_offset_c"), result.data.input.measurementOffset);
    if (!result.success())
    {
        fields.insert(QStringLiteral("error_code"), QStringLiteral("AI8_OPERATION_FAILED"));
        fields.insert(QStringLiteral("ui_dedupe_key"),
                      QStringLiteral("ai8:%1:%2").arg(operationName, outcomeName));
    }
    publishGroundLog(result.success() ? VaporView::LogLevel::Info : VaporView::LogLevel::Error,
                     QStringLiteral("device.temperature.command"),
                     result.success() ? QStringLiteral("ai8_operation_completed")
                                      : QStringLiteral("ai8_operation_failed"),
                     result.success() ? QStringLiteral("AI-8288 参数操作完成。")
                                      : QStringLiteral("AI-8288 参数操作失败。"),
                     fields);
}

void MainWindow::onAi8SessionPageDataAvailable(
    const VaporView::Ai8TemperatureControllerProtocol::PageData& pageData)
{
    if (auto *panel = state_->ai8_temperature_controller_panel_;
        panel && VaporView::Ai8TemperatureControllerProtocol::samePageTarget(pageData, panel->currentPageData()))
    {
        panel->applyPageData(pageData);
    }
}

void MainWindow::onRefreshTimer()
{
    VV_UI_STALL_SPAN("MainWindow::onRefreshTimer");
    refreshInternalEnvironment();
    refreshFpgaTemperaturePanels();
    if (isUiTestMode())
    {
        applyUiTestSnapshot();
        return;
    }
    // A healthy navigation stream alone does not make an offline PPK recording usable.
    const auto& nav = state_->current_epsilon_;
    const bool missingObservations = isFpgaRelayPath() && !state_->session_replay_ && !state_->fpga_replaying_ &&
        !state_->epsilon_reconfigure_in_progress_ && nav.valid && nav.raw_satellite_epoch_rate_hz <= 0 &&
        std::chrono::steady_clock::now() - nav.timestamp < std::chrono::seconds(2) &&
        homeFpgaRegisters().value(0x6280) != 1;
    if (!missingObservations)
    {
        state_->fpga_ppk_missing_since_.invalidate();
        state_->fpga_ppk_warned_ = false;
    }
    else if (!state_->fpga_ppk_missing_since_.isValid())
        state_->fpga_ppk_missing_since_.start();
    else if (!state_->fpga_ppk_warned_ && state_->fpga_ppk_missing_since_.elapsed() >= 5000)
    {
        state_->fpga_ppk_warned_ = true;
        using Source = VaporView::Ground::Navigation::SatelliteSignalFeed::Source;
        auto settings = VaporView::applicationConfigSettings();
        settings.beginGroup(QStringLiteral("MainWindow"));
        const auto rates = isRemoteSkyMode() ? state_->remote_config_session_.baseline.epsilon.packet_rates
                                             : effectiveEpsilonPacketRates(settings);
        const auto requested = rates.find(VaporView::Ppk::kMsgRawSatellite);
        if (requested != rates.end() && requested->second > 0 &&
            state_->satellite_signals_.recent(isRemoteSkyMode() ? Source::Remote : Source::Fpga).empty())
            publishGroundLog(VaporView::LogLevel::Warning, QStringLiteral("device.navigation.ppk"),
                             QStringLiteral("fpga_ppk_observations_missing"),
                             QStringLiteral("PPK 设为 %1 Hz，尚未检测到完整观测。请核对【组合导航 → 通信输出】的实时频率，避免缺少离线解算数据。").arg(requested->second),
                             {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                              {QStringLiteral("requested_hz"), requested->second},
                              {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
    }
    if (isRemoteSkyMode())
    {
        refreshRemoteSkyDataUi();
        return;
    }

    const CollectorSnapshot collectors = snapshotCollectors();

    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateEnvironmentData(
            state_->current_epsilon_, state_->current_ptb_, state_->current_hc2a_, state_->current_lidar_,
            isFpgaRelayPath() && state_->fpga_display_position_ ? &*state_->fpga_display_position_ : nullptr);
    }
    if (state_->epsilon_config_panel_)
    {
        state_->epsilon_config_panel_->setLivePacketRates(state_->current_epsilon_);
    }
    updateEnvironmentStatusIcons(state_->current_lidar_.valid, state_->current_ptb_.valid, state_->current_hc2a_.valid);

    DevicePanelRates panelRates;
    if (collectors.ptb)
    {
        panelRates.ptbHz = collectors.ptb->getActualRate();
    }
    if (collectors.hc2a)
    {
        panelRates.hc2aHz = collectors.hc2a->getActualRate();
    }
    if (collectors.lidar)
    {
        panelRates.lidarHz = collectors.lidar->getActualRate();
    }
    if (collectors.epsilon)
    {
        panelRates.epsilonHz = collectors.epsilon->getActualRate();
    }
    if (collectors.gnss)
    {
        panelRates.gnssHz = collectors.gnss->getActualRate();
    }
    if (collectors.imu)
    {
        panelRates.imuHz = collectors.imu->getActualRate();
    }
    const auto& selected = selectedTemperatureDevice() == VaporView::SkyDeviceId::Tec103Remote
        ? collectors.tec103_remote : collectors.temperature_controller;
    if (selected) panelRates.temperatureHz = selected->getActualRate();
    if (currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay)
    {
        panelRates.epsilonHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Epsilon);
        panelRates.ptbHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Ptb);
        panelRates.hc2aHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Hc2a);
        panelRates.lidarHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Lidar);
    }
    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateRates(panelRates);
        if (!isFpgaRelayPath())
            state_->device_panel_coordinator_->updateTemperatureData(state_->current_temperature_controller_);
    }
    updateRemoteTelemetrySummaryLabel();
    updateHomeDeviceStatusCapsules();
}
