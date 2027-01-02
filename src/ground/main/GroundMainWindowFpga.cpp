#include "ground/wave/FpgaTrendPeak.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "ground/widgets/EnvironmentValueFormat.h"
#include "ground/calibration/CalibrationService.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "FpgaVirtualTcpTransport.h"
#include "ground/devices/UiTestDataModel.h"
#include "BaudRateComboSupport.h"
#include "Sdfm300Protocol.h"
#include "ground/devices/DeviceRatePolicy.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QDateTime>
#include <QGridLayout>
#include <QPointer>
#include <QDoubleValidator>
#include <QIntValidator>
#include "FpgaTelemetry.h"
#include "shared/session/FpgaRecordingContinuity.h"
#include "FpgaExtensions.h"
#include "ground/devices/FpgaInstrumentService.h"
#include "ppk/ObservationStore.h"
#include "ground/widgets/DeviceEnabledCheckBox.h"

namespace {
bool tec103BridgesAvailable(const QMap<quint32,quint32>& values)
{
    return values.value(0x6800)==0x00480100 && values.value(0x6900)==0x00490100;
}
bool instrumentBusy(const VaporView::Ground::Main::MainWindowState& state)
{
    return (state.ai8_device_session_ && state.ai8_device_session_->operationPending())
        || (state.rd105_device_session_ && state.rd105_device_session_->operationPending())
        || (state.epsilon_device_session_ && state.epsilon_device_session_->operationPending());
}
void dispatchLocalWhenIdle(QPointer<VaporView::Ground::Devices::FpgaDeviceController> controller,
    const std::shared_ptr<std::atomic<quint64>>& generation,quint64 expected,qint64 deadline,
    std::function<void()> action,std::function<void()> expired)
{
    if(!controller)return;
    if(generation->load(std::memory_order_acquire)!=expected) {expired();return;}
    if(!controller->connected() || QDateTime::currentMSecsSinceEpoch()>=deadline) {expired();return;}
    if(controller->busy()) {
        QTimer::singleShot(10,controller,[controller,generation,expected,deadline,
            action=std::move(action),expired=std::move(expired)]() mutable {
            dispatchLocalWhenIdle(controller,generation,expected,deadline,std::move(action),std::move(expired));
        });return;
    }
    action();
}
}

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
VaporView::Ground::Devices::FpgaDeviceController *MainWindow::testFpgaController()
{
    return state_->fpga_session_.controller();
}

void MainWindow::testEmitRealtimePeakTrend(quint16 source, quint32 cycle, quint64 tick,
                                           quint64 hostUs, double peak, double raw)
{
    emit state_->calibration_peak_bus_->cycleTrendReady(source, cycle, tick, hostUs, peak, raw,
        VaporView::FpgaWave::settingsFor(source & 1).revision);
}

VaporView::Ground::Devices::RemoteSkyController *MainWindow::testRemoteSkyController()
{
    return state_->remote_sky_controller_.get();
}
#endif

void MainWindow::logFpgaDiagnostic(const QString &message, VaporView::LogLevel level)
{
    QVariantMap fields;
    if (level >= VaporView::LogLevel::Error)
        fields.insert(QStringLiteral("error_code"), QStringLiteral("FPGA_OPERATION_FAILED"));
    publishGroundLog(level, QStringLiteral("fpga.control"), QStringLiteral("fpga_operation"), message, fields);
}

void MainWindow::scheduleFpgaDeviceConfigUi()
{
    if (state_->fpga_config_refresh_pending_) return;
    state_->fpga_config_refresh_pending_ = true;
    QTimer::singleShot(100, this, [this] {
        state_->fpga_config_refresh_pending_ = false;
        syncFpgaDeviceConfigUi();
    });
}

void MainWindow::syncFpgaDeviceConfigUi()
{
    const bool relay = isFpgaRelayPath();
    updateTemperatureControllerTitleText();
    auto &config = state_->device_config_;
    if (config.ai8_temperature_port_combo && state_->ai8_temperature_title_port_combo_ &&
        (state_->ai8_temperature_title_port_combo_->currentText() == QStringLiteral("FPGA")) != relay) {
        QStringList ports;
        for (int i = 0; i < config.ai8_temperature_port_combo->count(); ++i)
            ports.append(localSerialPortItemValue(config.ai8_temperature_port_combo, i));
        refreshAi8TemperatureTitlePortOptions(ports, localSerialPortComboValue(config.ai8_temperature_port_combo));
    }
    const auto extensions=homeFpgaExtensions();
    const auto values=homeFpgaRegisters();
    if (relay && values.contains(0x6604) && !(values.value(0x6604) & 1))
        state_->home_online_fpga_sensors_.remove(0x46);
    using namespace VaporView::Ground::Devices;
    auto call=relay?makeFpgaInstrumentCall(this,[this](const QJsonObject& request,FpgaInstrumentReply reply){submitFpgaInstrument(request,std::move(reply));}):FpgaInstrumentCall{};
    const QString ai8Unsupported = state_->is_english_
        ? QStringLiteral("AI8 page writes require firmware with parameter support.")
        : QStringLiteral("当前固件不支持 AI8 参数页写入，请加载支持参数读写的固件。");
    const QString epsilonUnsupported = state_->is_english_
        ? QStringLiteral("VLP1 does not expose EPSILON parameter commands or RTCM forwarding.")
        : QStringLiteral("当前 VLP1 不支持 EPSILON 参数命令或 RTCM 转发。");
    const bool remoteRelay = relay && isRemoteSkyMode() && !isUiTestMode();
    const bool bulkConnecting = !state_->fpga_home_connect_queue_.isEmpty()
        || !state_->fpga_pending_home_actions_.isEmpty() || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All;
    if (state_->ai8_device_session_) {
        const bool pageReady = !bulkConnecting && (extensions & VaporView::FpgaExtensions::Ai8Parameters) && (values.value(0x6604) & 1);
        state_->ai8_device_session_->setFpgaTransport(remoteRelay ? FpgaInstrumentCall{} : call, !remoteRelay && pageReady);
        if (remoteRelay && !(bulkConnecting && state_->ai8_device_session_->operationPending()))
            state_->ai8_device_session_->setRemoteAvailable(pageReady);
        state_->ai8_device_session_->setTransportSupported(!relay || (extensions&VaporView::FpgaExtensions::Ai8Parameters),relay?ai8Unsupported:QString());
    }
    if (state_->epsilon_device_session_) {
        const bool supportsEpsilon=(extensions&VaporView::FpgaExtensions::EpsilonMailbox) && values.value(0x6280)!=1;
        const bool epsilonReady = !bulkConnecting && supportsEpsilon && (values.value(0x6204) & 1);
        state_->epsilon_device_session_->setFpgaTransport(remoteRelay ? FpgaInstrumentCall{} : call, !remoteRelay && epsilonReady);
        if (remoteRelay && !(bulkConnecting && state_->epsilon_device_session_->operationPending()))
            state_->epsilon_device_session_->setRemoteAvailable(epsilonReady);
        state_->epsilon_device_session_->setTransportSupported(!relay || supportsEpsilon,relay?epsilonUnsupported:QString());
    }
    if(state_->rd105_device_session_)state_->rd105_device_session_->setFpgaTransport(call,
        homeFpgaDeviceState(VaporView::SkyDeviceId::TemperatureController)==VaporView::DeviceState::Connected);
    if (state_->temperature_controller_panel_) state_->temperature_controller_panel_->setDualTec103(true);
    if (state_->temperature_overview_panel_) state_->temperature_overview_panel_->setDualTec103(true);
    const QString rd105CommunicationDetail=state_->is_english_
        ? QStringLiteral("Two TEC103 controllers use LC0/LC1 TTL at 38400/8N1. Each uses internal TC1. Communication settings and factory reset are unavailable through this connection.")
        : QStringLiteral("两台 TEC103 分别通过 LC0/LC1 TTL、38400/8N1 连接，每台均使用内部 TC1；此路径不提供通信参数修改和恢复出厂。");
    for(const auto& name:{QStringLiteral("temperatureDeviceAddressSpin"),QStringLiteral("temperatureRs485BaudCombo"),QStringLiteral("temperatureFactoryResetButton"),
        QStringLiteral("temperatureControllerModeCombo"),QStringLiteral("temperatureOvertempOutputModeCombo")})
        if(auto* control=findChild<QWidget*>(name)) {control->setEnabled(!relay);control->setToolTip(relay?rd105CommunicationDetail:QString());}
    if (state_->ai8_temperature_controller_panel_)
        state_->ai8_temperature_controller_panel_->setFpgaSetpointMode(relay);
    if (relay && state_->ai8_temperature_controller_panel_) {
        state_->ai8_temperature_controller_panel_->setBackendConnected(
            homeFpgaDeviceState(VaporView::SkyDeviceId::Ai8TemperatureController) == VaporView::DeviceState::Connected,
            state_->is_english_ ? QStringLiteral("FPGA relay") : QStringLiteral("FPGA 中转"));
        state_->ai8_temperature_controller_panel_->setPageCommandsEnabled(state_->ai8_device_session_ && state_->ai8_device_session_->operationsAvailable(), ai8Unsupported,
            state_->ai8_device_session_ && state_->ai8_device_session_->operationPending());
    }
    const auto registers = homeFpgaRegisters();
    if(auto* read=findChild<QToolButton*>(QStringLiteral("temperatureFpgaReadParameters"))) {
        read->show();read->setEnabled( state_->rd105_device_session_ && state_->rd105_device_session_->operationsAvailable(relay ? VaporView::SkyDeviceId::TemperatureController : selectedTemperatureDevice()));
        read->setToolTip(state_->is_english_?QStringLiteral("Read both TEC103 controllers and their parameters")
            :QStringLiteral("分别读取原位与遥测两台 TEC103 的参数"));
    }
    if(state_->rtk_config_dialog_ && (state_->rtk_config_dialog_->property("fpgaExtensions").toUInt()!=extensions || state_->rtk_config_dialog_->property("fpgaRelay").toBool()!=relay || state_->rtk_config_dialog_->property("fpgaNavigationDevice").toUInt()!=values.value(0x6280))) {
        state_->rtk_config_dialog_->setProperty("fpgaNavigationDevice",values.value(0x6280));
        state_->rtk_config_dialog_->setProperty("fpgaExtensions",extensions);state_->rtk_config_dialog_->setProperty("fpgaRelay",relay);syncRtkConfigPageState();
    }
    const auto enabledSelection = [&](QCheckBox *check, VaporView::SkyDeviceId device, bool supported = true) {
        if (!check || !relay) return;
        const QSignalBlocker blocker(check);
        check->setChecked(homeFpgaDeviceSelected(device));
        check->setEnabled(supported && (!isRemoteSkyMode()
            || (!state_->remote_config_session_.reading && !state_->remote_config_session_.applying)));
        const QString tooltip = !supported
            ? (state_->is_english_ ? QStringLiteral("This device is not supported by the FPGA protocol.")
                : QStringLiteral("当前 FPGA 协议不支持此设备。"))
            : (state_->is_english_
                ? QStringLiteral("Include this device in bulk connection. Changing this selection does not start or stop it; use the action button on the right.")
                : QStringLiteral("勾选后参与批量连接。修改勾选不会立即启停设备；单独启停请使用右侧操作按钮。"));
        check->setToolTip(tooltip);
        check->setAccessibleDescription(tooltip);
    };
    const QString hint = state_->is_english_
        ? QStringLiteral("Disconnect this device to edit. Changes are staged and verified when connecting; Direct presets are separate.")
        : QStringLiteral("断开此设备后可修改；参数暂存，连接时下发并核对读回。直连预设独立保留。");
    const bool busy = state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All || (isUiTestMode()
        ? state_->ui_test_connection_in_progress_ || state_->fpga_sim_busy_ : isRemoteSkyMode()
        ? state_->fpga_session_.requestId || state_->fpga_session_.remoteStatus.value("busy").toBool() || state_->remote_config_session_.applying
        : state_->fpgaUiBusy() || state_->fpga_replaying_);
    const bool usbConnected = isUiTestMode() ? state_->fpga_sim_ready_ : isRemoteSkyMode()
        ? state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen() && state_->fpga_session_.remoteStatus.value("connected").toBool()
        : state_->fpga_connected_;
    const auto field = [&](QComboBox *preset, quint16 source, const QString &key, quint32 address, const QString &fixed = {}) {
        if (!preset) return;
        auto *parent=preset->parentWidget();
        auto *grid=qobject_cast<QGridLayout*>(parent->layout());if(!grid)return;
        int row,column,rowSpan,columnSpan;
        grid->getItemPosition(grid->indexOf(preset),&row,&column,&rowSpan,&columnSpan);
        auto *label=parent->findChild<QLabel*>(preset->objectName()+QStringLiteral("FpgaReadback"));
        if(!label) {
            label=new QLabel(parent);label->setObjectName(preset->objectName()+QStringLiteral("FpgaReadback"));
            label->setAlignment(Qt::AlignCenter);grid->addWidget(label,row,column,rowSpan,columnSpan);
        }
        const bool supported = !key.isEmpty();
        auto *editor=parent->findChild<QComboBox*>(preset->objectName()+QStringLiteral("FpgaEditor"));
        if(supported && !editor) {
            editor=new VaporView::SingleLevelPopupComboBox(parent);editor->setObjectName(preset->objectName()+QStringLiteral("FpgaEditor"));
            editor->setEditable(true);editor->setInsertPolicy(QComboBox::NoInsert);editor->setMaxVisibleItems(15);
            configureComboPopup(editor);grid->addWidget(editor,row,column,rowSpan,columnSpan,Qt::AlignVCenter);
            connect(editor,&QComboBox::currentTextChanged,this,[this,editor](const QString &text) {
                if(!isFpgaRelayPath() || !editor->isEnabled())return;
                const auto source=quint16(editor->property("source").toUInt());
                const auto key=editor->property("parameter").toString();
                fpgaSensorDrafts()[source][key]=text;
                editor->setToolTip(state_->is_english_?QStringLiteral("Staged; applied and verified when connecting.")
                    :QStringLiteral("已暂存，连接时下发并核对读回。"));
            });
        }
        preset->setVisible(!relay);
        if(relay)preset->setEnabled(false);
        label->setText(fixed);label->setToolTip(hint);label->setVisible(relay&&!supported);
        if(!editor)return;
        editor->setVisible(relay&&supported);
        if(!supported)return;
        const QSignalBlocker blocker(editor);
        if(editor->property("source").toUInt()!=source) {
            editor->clear();editor->setProperty("source",source);editor->setProperty("parameter",key);
            const auto *oldValidator=editor->validator();editor->setValidator(nullptr);delete oldValidator;
            if(key=="baud") {
                if(source==0x45) {
                    VaporView::configureSerialBaudRateCombo(editor, VaporView::lidarBaudCapabilities(), QStringLiteral("460800"));
                } else {
                    const int minimum=(source==0x40 || source==0x41)?1200:9600;
                    const int maximum=source==0x40?19200:source==0x41?115200:6250000;
                    editor->setValidator(new QIntValidator(minimum,maximum,editor));
                    for(int baud:{1200,2400,4800,9600,19200,38400,57600,115200,230400,460800,500000,921600,1000000,2000000,6250000})
                        if(baud>=minimum&&baud<=maximum)editor->addItem(QString::number(baud));
                }
            } else {
                auto *validator=new QDoubleValidator(1000.0/3600000,1000,9,editor);validator->setLocale(QLocale::c());editor->setValidator(validator);
                for (int hz : VaporView::Ground::DeviceRates::frequencyPresets(1000, 1))
                    editor->addItem(QString::number(hz));
            }
        }
        editor->setFixedSize(preset->size());editor->setFont(preset->font());
        const auto draft=fpgaSensorDrafts().value(source);
        const auto value=draft.value(key);
        const auto numberText=[&](double value) {return QString::number(key=="baud"?value:1000.0/value,'g',9);};
        const QString text=draft.contains(key)?value.toString()
            :registers.value(address)?numberText(registers.value(address)):QString();
        if(!editor->isEditable() && text.isEmpty())editor->setCurrentIndex(-1);
        else if(editor->currentText()!=text)editor->setCurrentText(text);
        if(editor->lineEdit())editor->lineEdit()->setPlaceholderText(state_->is_english_?(key=="baud"?"Baud":"Hz"):(key=="baud"?"波特率":"Hz"));
        const quint32 control=0x6004+(source-0x40)*0x100;
        editor->setEnabled(relay&&!busy&&(!usbConnected||(registers.contains(control)&&!(registers.value(control)&1))));
        editor->setToolTip(hint+(key=="poll_ms"?(state_->is_english_?QStringLiteral(" Frequency in Hz; polling cadence, not measured sample rate.")
            :QStringLiteral(" 频率单位 Hz，表示轮询节奏，不是实测数据频率。")):QString()));
    };
    for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
        const auto &widgets=it.value();
        field(qobject_cast<QComboBox*>(widgets[4]),it.key(),"poll_ms",it.key()==0x43?0x6314:0x6414);
        field(qobject_cast<QComboBox*>(widgets[2]),it.key(),{},0,QStringLiteral("I²C"));
        auto *check=qobject_cast<QCheckBox*>(widgets[5]);
        const auto id=it.key()==0x43?VaporView::SkyDeviceId::Bmp390:VaporView::SkyDeviceId::Sht45;
        enabledSelection(check,id);
        if(!relay) {check->setToolTip(QString());check->setAccessibleDescription(QString());}
        if (!relay) check->setEnabled(homeDeviceActionState(id)!=VaporView::DeviceState::Connected
            &&homeDeviceActionState(id)!=VaporView::DeviceState::Connecting
            &&(!isRemoteSkyMode()||state_->remote_sky_controller_->isOpen()));
        qobject_cast<QLabel*>(widgets[3])->setText(relay?(state_->is_english_?QStringLiteral("Rate:"):QStringLiteral("频率："))
            :(state_->is_english_?QStringLiteral("Receive:"):QStringLiteral("接收：")));
        auto *button=qobject_cast<QToolButton*>(widgets[6]);
        updateDeviceConfigRemoteActionButton(id);
        widgets[0]->show();widgets[3]->show();widgets[5]->show();button->parentWidget()->show();
        if(!relay) {
            const auto action=homeDeviceActionState(id);
            const bool editable=action!=VaporView::DeviceState::Connected&&action!=VaporView::DeviceState::Connecting
                &&(!isRemoteSkyMode()||(!state_->remote_config_session_.reading&&!state_->remote_config_session_.applying));
            for(int index:{1,2,4}){widgets[index]->show();widgets[index]->setEnabled(editable);}
            widgets[4]->setToolTip(state_->is_english_?QStringLiteral("Receive update limit in Hz. The USB serial bridge controls physical sampling; no polling command is sent.")
                :QStringLiteral("接收更新频率上限，单位 Hz。物理采样由 USB 串口桥控制；不发送轮询命令。"));
        }
    }
    refreshInternalEnvironment();
    const quint16 pressure = homeFpgaSensorSource(VaporView::SkyDeviceId::Ptb);
    field(state_->device_config_.epsilon_baud_combo,0x42,"baud",0x6210);
    field(state_->device_config_.ptb_baud_combo,pressure,pressure==0x40?"baud":"",0x6010,QStringLiteral("I²C"));
    field(state_->device_config_.hc2a_baud_combo,0x41,"baud",0x6110);
    field(state_->device_config_.lidar_baud_combo,0x45,"baud",0x6510);
    field(state_->device_config_.ai8_temperature_baud_combo,0x46,{},0,registers.contains(0x6610)?QString::number(registers.value(0x6610)):QStringLiteral("19200"));
    field(state_->device_config_.temperature_baud_combo,0x4a,{},0,tec103BridgesAvailable(values)?QStringLiteral("38400 / 8N1 (TTL)"):state_->is_english_?QStringLiteral("Unsupported"):QStringLiteral("不支持"));
    field(state_->device_config_.ptb_rate_combo,pressure,"poll_ms",pressure==0x43?0x6314:0x6018);
    field(state_->device_config_.hc2a_rate_combo,0x41,"poll_ms",0x611c);
    field(state_->device_config_.ai8_temperature_rate_combo,0x46,"poll_ms",0x662c);
    field(state_->device_config_.lidar_rate_combo,0x45,{},0,QStringLiteral("50/1000 Hz"));
    field(state_->device_config_.temperature_rate_combo,0x4a,"poll_ms",0x6a2c);
    if (auto *check=state_->device_config_.fpga_wave_enabled_check) {
        check->setVisible(relay);
        enabledSelection(check,VaporView::SkyDeviceId::WaveTcp);
    }
    if (relay && state_->device_config_.tcp_wave_transport_hint_lbl) {
        const auto rate=[&](quint32 address) {return registers.value(address)?QString::number(registers.value(address)):QStringLiteral("—");};
        auto *label=state_->device_config_.tcp_wave_transport_hint_lbl;
        label->setText((state_->is_english_?QStringLiteral("Sampling: %1 Hz"):QStringLiteral("采样：%1 Hz")).arg(rate(0x4014)));
        label->setToolTip((state_->is_english_
            ? QStringLiteral("ADC0/1 share this sampling rate. DLIA0 (1368 nm in-situ): %1 Hz; DLIA1 (816 nm remote): %2 Hz. Edit sampling and demodulation rates on the FPGA parameter page. RAW upload and received waveform frame rates are separate.")
            : QStringLiteral("ADC0/1 共用此采样率。DLIA0（1368 nm 原位）%1 Hz，DLIA1（816 nm 遥测）%2 Hz。采样率与解调输出率在 FPGA 参数页修改；RAW 上传和收到的波形帧频另计。")).arg(rate(0x504c),rate(0x514c)));
    }
    if (!relay) {
        for (auto *check : {state_->device_config_.epsilon_enabled_check, state_->device_config_.ptb_enabled_check,
                 state_->device_config_.hc2a_enabled_check, state_->device_config_.lidar_enabled_check,
                 state_->device_config_.temperature_enabled_check, state_->device_config_.ai8_temperature_enabled_check,
                 state_->device_config_.tcp_wave_enabled_check})
            if (check) {check->setToolTip(QString());check->setAccessibleDescription(QString());}
        return;
    }
    if (state_->device_config_.ptb_lbl) state_->device_config_.ptb_lbl->setText(
        (pressure == 0x43 ? QStringLiteral("BMP390\n") : QStringLiteral("PTB210\n")) +
        (state_->is_english_ ? QStringLiteral("Barometer") : QStringLiteral("气压计")));

    if (state_->device_config_.epsilon_packet_rates_btn) {
        const bool supported=(extensions&VaporView::FpgaExtensions::EpsilonMailbox) && registers.value(0x6280)!=1;
        state_->device_config_.epsilon_packet_rates_btn->setEnabled(supported && state_->epsilon_device_session_ && state_->epsilon_device_session_->operationsAvailable());
        state_->device_config_.epsilon_packet_rates_btn->setToolTip(supported
            ? (state_->is_english_?QStringLiteral("Configure EPSILON packet rates through the FPGA mailbox, then verify readback."):QStringLiteral("通过 FPGA 邮箱设置 EPSILON 包频率并读回确认。"))
            : epsilonUnsupported);
    }
    using VaporView::SkyDeviceId;
    for (const auto &item : {qMakePair(state_->device_config_.epsilon_enabled_check,SkyDeviceId::Epsilon),
             qMakePair(state_->device_config_.ptb_enabled_check,SkyDeviceId::Ptb),
             qMakePair(state_->device_config_.hc2a_enabled_check,SkyDeviceId::Hc2a),
             qMakePair(state_->device_config_.lidar_enabled_check,SkyDeviceId::Lidar),
             qMakePair(state_->device_config_.temperature_enabled_check,SkyDeviceId::TemperatureController),
             qMakePair(state_->device_config_.ai8_temperature_enabled_check,SkyDeviceId::Ai8TemperatureController)}) {
        const bool supported = item.second != SkyDeviceId::TemperatureController || registers.isEmpty()
                || tec103BridgesAvailable(registers);
        enabledSelection(item.first,item.second,supported);
        // Selection is independent of readback; the action must show actual state.
        if (relay) updateDeviceConfigRemoteActionButton(item.second);
    }
    if (relay) updateDeviceConfigRemoteActionButton(SkyDeviceId::WaveTcp);

}

bool MainWindow::homeFpgaDeviceSelected(VaporView::SkyDeviceId device) const
{
    const auto source = homeFpgaSensorSource(device);
    return !state_->fpga_home_disabled_sources_[isRemoteSkyMode() ? 1 : 0].contains(source == 0x48 || source == 0x49 ? 0x4a : source);
}

void MainWindow::onRestoreDeviceConfigDefaultsClicked()
{
    if (!isFpgaRelayPath() || anySensorDeviceConnectedOrBusy()) return;

    // Stage the same editable parameters as the relay card. Hardware readback and
    // mailbox operations remain under the individual device connection actions.
    auto &drafts = fpgaSensorDrafts();
    drafts[0x42]["baud"] = QString::number(VaporView::Ground::DeviceRates::kDefaultEpsilonSerialBaud);
    drafts[0x40]["baud"] = "9600";
    drafts[0x41]["baud"] = "19200";
    drafts[0x45]["baud"] = QString::number(VaporView::Sdfm300::kDefaultBaudRate);
    for (quint16 source : {0x40, 0x41, 0x43, 0x44}) drafts[source]["poll_ms"] = "1";
    drafts[0x46]["poll_ms"] = QString::number(1000.0 / FpgaControlConfig::factoryDefaults().ai8.pollIntervalMs);

    using Id = VaporView::SkyDeviceId;
    for (Id id : {Id::Epsilon, Id::Ptb, Id::Hc2a, Id::Lidar, Id::TemperatureController,
                  Id::Ai8TemperatureController, Id::Bmp390, Id::Sht45, Id::WaveTcp}) {
        if (!homeFpgaDeviceSelected(id)) setHomeFpgaDeviceSelected(id, true);
    }
    syncFpgaDeviceConfigUi();
    updateHomeDeviceStatusCapsules();
    updateDeviceConfigState();
    updateTemperatureTitleButtonsState();
}

void MainWindow::setHomeFpgaDeviceSelected(VaporView::SkyDeviceId device, bool selected)
{
    auto &disabled = state_->fpga_home_disabled_sources_[isRemoteSkyMode() ? 1 : 0];
    const auto source = homeFpgaSensorSource(device);
    if (selected) disabled.remove(source); else disabled.insert(source);
    QStringList sources;
    for (auto id : disabled) sources.append(QString::number(id));
    sources.sort();
    auto settings = VaporView::applicationConfigSettings();
    VaporView::setPersistentSetting(settings, isRemoteSkyMode()
        ? QStringLiteral("Fpga/remoteDisabledHomeSources") : QStringLiteral("Fpga/localDisabledHomeSources"), sources);
    updateHomeDeviceStatusCapsules();
    updateTemperatureTitleButtonsState();
    updateDeviceConfigRemoteActionButton(device);
}

QMap<quint16, QJsonObject>& MainWindow::fpgaSensorDrafts()
{
    return state_->fpga_sensor_drafts_[(isRemoteSkyMode()?1:0)+(isUiTestMode()?2:0)];
}

QJsonObject MainWindow::fpgaSensorConnectRequest(quint16 source)
{
    if(source>=0x48 && source<=0x4a)return {{"op","sensor"},{"source",source},{"enabled",true}};
    auto request=fpgaSensorDrafts().value(source);
    // Keep the typed text intact during refresh; convert only for the transaction.
    for(auto it=request.begin();it!=request.end();++it) {
        bool ok=false;const double number=it.value().toString().toDouble(&ok);
        const double value=it.key()=="baud"?number:(number>0?std::round(1000.0/number):0);
        if(ok&&std::isfinite(value))it.value()=value;
    }
    const auto& config=isRemoteSkyMode()?state_->fpga_session_.remoteConfig:state_->fpga_config_;
    if(!config.sensorParameters.value(source).isEmpty())request["parameters"]=config.sensorParameters.value(source);
    request["op"]="sensor";request["source"]=source;request["enabled"]=true;
    return request;
}

void MainWindow::confirmFpgaSensorDraft(quint16 source, const QMap<quint32, quint32>& registers)
{
    auto &drafts=fpgaSensorDrafts();
    const auto draft=drafts.value(source);
    const auto request=fpgaSensorConnectRequest(source);
    const quint32 base=0x6000+(source-0x40)*0x100;
    for(const auto &key:draft.keys()) {
        const quint32 address=base+(key=="baud"?0x10:source==0x40?0x18:source==0x41?0x1c:(source==0x46 || source==0x4a)?0x2c:0x14);
        if(request.value(key).isDouble()&&registers.contains(address)&&registers.value(address)==request.value(key).toDouble())
            drafts[source].remove(key);
    }
    if(drafts.value(source).isEmpty())drafts.remove(source);
}

quint16 MainWindow::homeFpgaSensorSource(VaporView::SkyDeviceId device) const
{
    using VaporView::SkyDeviceId;
    switch (device) {
    case SkyDeviceId::Epsilon: return 0x42;
    case SkyDeviceId::Ptb: return 0x40;
    case SkyDeviceId::Bmp390: return 0x43;
    case SkyDeviceId::Sht45: return 0x44;
    case SkyDeviceId::Hc2a: return 0x41;
    case SkyDeviceId::Lidar: return 0x45;
    case SkyDeviceId::Ai8TemperatureController: return 0x46;
    case SkyDeviceId::Tec103InSitu: return 0x48;
    case SkyDeviceId::Tec103Remote: return 0x49;
    case SkyDeviceId::TemperatureController: return 0x4a;
    default: return 0;
    }
}

double MainWindow::homeFpgaSensorRate(VaporView::SkyDeviceId device) const
{
    if (homeFpgaDeviceState(device) != VaporView::DeviceState::Connected) return 0.0;
    const auto source = homeFpgaSensorSource(device);
    const double hz = isRemoteSkyMode()&&!isUiTestMode()
        ? state_->fpga_session_.remoteStatus.value("sensor_rates_hz").toObject().value(QString::number(source)).toDouble()
        : state_->fpga_sensor_rates_.value(source);
    return std::isfinite(hz) && hz > 0.0 ? hz : 0.0;
}

VaporView::DeviceState MainWindow::homeFpgaDeviceActionState(VaporView::SkyDeviceId device) const
{
    using VaporView::DeviceState;
    using VaporView::SkyDeviceId;
    if (!homeFpgaSensorSource(device) && device != SkyDeviceId::WaveTcp) return DeviceState::Disabled;
    if(device==SkyDeviceId::TemperatureController && !homeFpgaRegisters().isEmpty() && !tec103BridgesAvailable(homeFpgaRegisters()))return DeviceState::Disabled;
    if (state_->fpga_home_action_device_ == device || state_->fpga_pending_home_actions_.contains(device))
        return DeviceState::Connecting;
    if (isUiTestMode()) {
        if (state_->ui_test_connection_in_progress_) return DeviceState::Connecting;
        if (state_->fpga_sim_busy_ && !state_->fpga_sim_ready_) return DeviceState::Disabled;
    } else if (isRemoteSkyMode()) {
        if (!state_->fpga_session_.remoteReady() && (state_->fpga_session_.requestId
            || state_->fpga_session_.remoteStatus.value("busy").toBool())) return DeviceState::Disabled;
    } else if ((state_->fpga_busy_ && !state_->fpga_ready_) || state_->fpga_replaying_ || anyCollectorRunning()
        || state_->connection_attempt_in_progress_) return DeviceState::Disabled;
    const auto actual = homeFpgaDeviceState(device);
    return actual != DeviceState::Connected && !homeFpgaDeviceSelected(device) ? DeviceState::Disabled : actual;
}

QString MainWindow::homeFpgaUnavailableReason(VaporView::SkyDeviceId device) const
{
    const bool english = state_->is_english_;
    if (!homeFpgaDeviceSelected(device))
        return english ? QStringLiteral("Select Enabled first") : QStringLiteral("请先勾选启用");
    if (isRemoteSkyMode() && !isUiTestMode()) {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
            return english ? QStringLiteral("Connect telemetry first") : QStringLiteral("请先连接数传");
        if (state_->remote_config_session_.reading || state_->remote_config_session_.applying)
            return english ? QStringLiteral("Syncing Sky config") : QStringLiteral("正在同步天空端配置");
        if (!state_->fpga_session_.remoteReady() &&
            (state_->fpga_session_.requestId || state_->fpga_session_.remoteStatus.value("busy").toBool()))
            return english ? QStringLiteral("FPGA initializing") : QStringLiteral("FPGA 正在初始化");
    } else {
        const bool initBusy = isUiTestMode()
            ? (state_->fpga_sim_busy_ && !state_->fpga_sim_ready_)
            : (state_->fpga_busy_ && !state_->fpga_ready_);
        if (initBusy)
            return english ? QStringLiteral("FPGA initializing") : QStringLiteral("FPGA 正在初始化");
        if (!isUiTestMode() && state_->fpga_replaying_)
            return english ? QStringLiteral("FPGA replaying") : QStringLiteral("FPGA 回放中");
    }
    return english ? QStringLiteral("FPGA device unavailable") : QStringLiteral("FPGA 设备不可用");
}

QMap<quint32, quint32> MainWindow::homeFpgaRegisters() const
{
    if (isUiTestMode()) return state_->fpga_sim_ready_ ? state_->fpga_sim_registers_ : QMap<quint32, quint32>{};
    if (!isRemoteSkyMode()) return state_->fpga_ready_ && !state_->fpga_replaying_
        ? state_->fpga_registers_ : QMap<quint32, quint32>{};
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen() || !state_->fpga_session_.remoteStatus.value("ready").toBool()
        || std::chrono::steady_clock::now() - state_->fpga_session_.statusTime >= std::chrono::seconds(4)) return {};
    return state_->fpga_session_.remoteRegisterValues();
}

quint32 MainWindow::homeFpgaExtensions() const
{
    return isUiTestMode()?state_->fpga_page_->extensions():isRemoteSkyMode()
        ?quint32(state_->fpga_session_.remoteStatus.value("extensions").toDouble()):state_->fpga_extensions_;
}

void MainWindow::queueFpgaAction(std::function<void()> action, std::function<void(const QString&)> cancel,
    std::function<bool()> canRun)
{
    if (!state_->fpga_action_timer_) {
        state_->fpga_action_timer_ = new QTimer(this);
        connect(state_->fpga_action_timer_, &QTimer::timeout, this, &MainWindow::processFpgaActions);
    }
    const bool remote = isRemoteSkyMode();
    state_->fpga_action_queue_.append({std::move(action), std::move(cancel), std::move(canRun), remote, isUiTestMode(),
        remote && state_->remote_sky_controller_ ? state_->remote_sky_controller_->linkGeneration() : 0,
        std::chrono::steady_clock::now() + std::chrono::seconds(20)});
    // Dispatch on the next timer turn so a burst of readbacks cannot starve paints and input.
    // During remote bulk connection, leave a display refresh between devices.
    const bool remoteBatch = remote && !isUiTestMode() && !state_->fpga_home_connect_queue_.isEmpty();
    state_->fpga_action_timer_->start(remoteBatch ? 100 : 20);
}

void MainWindow::processFpgaActions()
{
    int index = 0;
    while (index < state_->fpga_action_queue_.size()) {
        const auto &next = state_->fpga_action_queue_[index];
        const bool obsolete = !isFpgaRelayPath() || next.remote != isRemoteSkyMode() || next.simulation != isUiTestMode()
            || (next.remote && !next.simulation && (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen()
                || next.linkGeneration != state_->remote_sky_controller_->linkGeneration()));
        const bool expired = std::chrono::steady_clock::now() >= next.deadline;
        if (obsolete || expired) {
            auto action = state_->fpga_action_queue_.takeAt(index);
            action.cancel(obsolete ? QStringLiteral("FPGA 连接或传输路径已改变，排队操作已取消。")
                : QStringLiteral("FPGA 排队等待超时，命令未发送。"));
            continue;
        }
        // A queued disconnect must let the older instrument command finish its remaining reads.
        if (next.canRun ? !next.canRun() : instrumentBusy(*state_)) { ++index; continue; }
        const bool busy = state_->fpga_instrument_reply_ || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All
            || (isUiTestMode() ? state_->fpga_sim_busy_ : isRemoteSkyMode()
                ? state_->fpga_session_.requestId || state_->fpga_session_.remoteStatus.value("busy").toBool()
                    || state_->remote_config_session_.applying
                : state_->fpga_busy_ || state_->fpga_replaying_ || state_->connection_attempt_in_progress_);
        if (busy) return;
        auto action = state_->fpga_action_queue_.takeAt(index);
        action.run();
        break; // Wait for asynchronous busy/readback signals before dispatching another action.
    }
    if (state_->fpga_action_queue_.isEmpty() && state_->fpga_action_timer_) state_->fpga_action_timer_->stop();
}

void MainWindow::cancelFpgaActions()
{
    state_->fpga_local_dispatch_generation_->fetch_add(1,std::memory_order_acq_rel);
    if(state_->fpga_page_)state_->fpga_page_->cancelPendingUiTestOperations();
    if (state_->fpga_action_timer_) state_->fpga_action_timer_->stop();
    const auto actions = std::exchange(state_->fpga_action_queue_, {});
    for (const auto &action : actions) action.cancel(QStringLiteral("FPGA 排队操作已取消，命令未发送。"));
}

void MainWindow::submitFpgaInstrument(const QJsonObject& request,std::function<void(const QJsonObject&)> reply)
{
    queueFpgaAction([this, request, reply] { executeFpgaInstrument(request, reply); },
        [reply](const QString &error) { reply({{"ok", false}, {"detail", error}}); },
        [this] {
            // Remote AI-8 and EPSILON operations use a separate request on the same SkyCore command channel.
            // Local FPGA instrument reads must still advance their own pending session.
            return !isRemoteSkyMode() || isUiTestMode() ||
                ((!state_->ai8_device_session_ || !state_->ai8_device_session_->operationPending()) &&
                 (!state_->epsilon_device_session_ || !state_->epsilon_device_session_->operationPending()));
        });
}

void MainWindow::executeFpgaInstrument(const QJsonObject& request,std::function<void(const QJsonObject&)> reply)
{
    if(!isFpgaRelayPath() && request.value("op")!="save_device_defaults" && request.value("op")!="restore_device_defaults") {reply({{"ok",false},{"detail",QStringLiteral("设备传输路径已切换。")}});return;}
    if(isRemoteSkyMode() && !isUiTestMode()) {
        if(state_->fpga_instrument_reply_ || state_->fpga_session_.requestId || !state_->fpga_session_.remoteReady()) {
            reply({{"ok",false},{"detail",QStringLiteral("天空端 FPGA 未就绪或正在执行其它事务。")}});return;
        }
        state_->fpga_instrument_reply_=std::move(reply);sendRemoteFpgaControl(request);
        if(!state_->fpga_session_.requestId) {auto done=std::move(state_->fpga_instrument_reply_);done({{"ok",false},{"detail",QStringLiteral("天空端 FPGA 命令未发送。")}});}
        return;
    }
    auto* controller=isUiTestMode()?state_->fpga_page_->uiTestController():state_->fpga_session_.controller();
    if(!controller) {reply({{"ok",false},{"detail",QStringLiteral("FPGA 设备未连接。")}});return;}
    if(state_->fpga_instrument_reply_) {reply({{"ok",false},{"detail",QStringLiteral("FPGA 已有设备事务正在执行。")}});return;}
    const auto ticket=QString::number(++state_->fpga_instrument_sequence_);
    auto submitted=request;submitted["ticket"]=ticket;
    state_->fpga_instrument_reply_=std::move(reply);
    auto observer=std::make_shared<QMetaObject::Connection>();auto finished=std::make_shared<bool>(false);
    *observer=connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::extensionCompleted,this,
        [this,ticket,observer,finished](const QJsonObject& result) {
            if(*finished || result.value("ticket").toString()!=ticket)return;*finished=true;QObject::disconnect(*observer);
            if(auto done=std::move(state_->fpga_instrument_reply_))done(result);
            connectNextHomeFpgaDevice();
        });
    QTimer::singleShot(30000,this,[this,observer,finished] {
        if(*finished)return;*finished=true;QObject::disconnect(*observer);
        if(auto done=std::move(state_->fpga_instrument_reply_))done({{"ok",false},{"detail",QStringLiteral("FPGA 设备事务超时；执行结果未知。")}});
        connectNextHomeFpgaDevice();
    });
    QMetaObject::invokeMethod(controller,[controller,submitted]{controller->executeOperation(submitted);},Qt::QueuedConnection);
}

void MainWindow::updateHomeFpgaWaveActions()
{
    if (!state_->tcp_wave_panel_) return;
    const auto registers = homeFpgaRegisters();
    bool acquiring = true;
    for (quint32 control : {0x4004u, 0x4104u, 0x5004u, 0x5104u}) acquiring &= (registers.value(control) & 1) != 0;
    bool raw = false;
    for (int channel = 0; channel < 2; ++channel)
        raw |= (registers.value(0x403c + channel * 0x100) & 1) && (registers.value(0x50) & (1u << channel));
    const auto action = homeFpgaDeviceActionState(VaporView::SkyDeviceId::WaveTcp);
    state_->tcp_wave_panel_->setFpgaAcquisitionState(isFpgaRelayPath() && registers.contains(0x4004),
        action == VaporView::DeviceState::Disabled || action == VaporView::DeviceState::Connecting
            || state_->fpga_home_raw_start_pending_, acquiring, raw);
}

void MainWindow::requestHomeFpgaWaveAction(bool raw, bool enabled)
{
    const auto action = homeFpgaDeviceActionState(VaporView::SkyDeviceId::WaveTcp);
    if (!isFpgaRelayPath() || !state_->fpga_page_ || homeFpgaRegisters().isEmpty()
        || action == VaporView::DeviceState::Disabled || action == VaporView::DeviceState::Connecting) return;
    const bool linkedStart = !raw && enabled && state_->fpga_page_->linkDacsOnStart();
    if (!raw && !linkedStart) { setHomeFpgaDeviceEnabled(VaporView::SkyDeviceId::WaveTcp, enabled); return; }
    const auto registers = homeFpgaRegisters();
    bool acquiring = true;
    for (quint32 control : {0x4004u, 0x4104u, 0x5004u, 0x5104u}) acquiring &= (registers.value(control) & 1) != 0;
    if (raw && enabled && !acquiring) {
        state_->fpga_home_raw_start_pending_ = true;
        setHomeFpgaDeviceEnabled(VaporView::SkyDeviceId::WaveTcp, true);
        return;
    }
    state_->fpga_pending_home_actions_.insert(VaporView::SkyDeviceId::WaveTcp);
    queueFpgaAction([this, enabled, linkedStart] {
        state_->fpga_pending_home_actions_.remove(VaporView::SkyDeviceId::WaveTcp);
        state_->fpga_home_action_device_ = VaporView::SkyDeviceId::WaveTcp;
        state_->fpga_home_action_started_ = false;
        if (linkedStart) emit state_->fpga_page_->acquisitionRequested(true, true);
        else emit state_->fpga_page_->rawRequested(enabled);
        if (!isUiTestMode() && isRemoteSkyMode() && !state_->fpga_session_.requestId)
            state_->fpga_home_action_device_ = VaporView::SkyDeviceId::All;
    }, [this](const QString &error) {
        state_->fpga_pending_home_actions_.remove(VaporView::SkyDeviceId::WaveTcp);
        state_->fpga_home_raw_start_pending_ = false;
        logFpgaDiagnostic(error);
        updateHomeDeviceStatusCapsules();
    });
    updateHomeDeviceStatusCapsules();
}

void MainWindow::finishHomeFpgaRawStart()
{
    if (!state_->fpga_home_raw_start_pending_) return;
    state_->fpga_home_raw_start_pending_ = false;
    const auto registers = homeFpgaRegisters();
    for (quint32 control : {0x4004u, 0x4104u, 0x5004u, 0x5104u})
        if (!(registers.value(control) & 1)) return;
    requestHomeFpgaWaveAction(true, true);
}

QJsonObject MainWindow::homeTec103Port(VaporView::SkyDeviceId device) const
{
    const auto ports = isUiTestMode() && state_->fpga_page_ ? state_->fpga_page_->property("tec103Ports").toJsonObject()
        : isRemoteSkyMode() ? state_->fpga_session_.remoteStatus.value("tec103_ports").toObject() : state_->local_tec103_ports_;
    return ports.value(device == VaporView::SkyDeviceId::Tec103InSitu ? "1" : "2").toObject();
}

VaporView::DeviceState MainWindow::homeFpgaDeviceState(VaporView::SkyDeviceId device) const
{
    using VaporView::DeviceState;
    const auto source = homeFpgaSensorSource(device);
    if (!source && device != VaporView::SkyDeviceId::WaveTcp) return DeviceState::Disabled;
    // Command serialization locks actions, but does not disconnect other devices.
    if (isUiTestMode()) {
        if (!state_->fpga_sim_ready_) return DeviceState::Disconnected;
    } else if (!isRemoteSkyMode()) {
        if (state_->fpga_replaying_) return DeviceState::Disabled;
        if (!state_->fpga_ready_) return DeviceState::Disconnected;
    } else {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen()) return DeviceState::Disabled;
        if (!state_->fpga_session_.remoteReady()) return DeviceState::Disconnected;
    }
    const auto registers = homeFpgaRegisters();
    if (source == 0x48 || source == 0x49) {
        const quint32 base = source == 0x48 ? 0x6800 : 0x6900;
        if(registers.value(base) != (source == 0x48 ? 0x00480100u : 0x00490100u)) return DeviceState::Disabled;
        const auto port = homeTec103Port(device);
        if (port.value("identifying").toBool()) return DeviceState::Connecting;
        return port.value("connected").toBool() ? DeviceState::Connected : DeviceState::Disconnected;
    }
    if(device==VaporView::SkyDeviceId::TemperatureController) {
        if(!tec103BridgesAvailable(registers))return DeviceState::Disabled;
        const bool connected=isUiTestMode()?state_->fpga_page_->property("tec103Connected").toBool():isRemoteSkyMode()
            ?state_->fpga_session_.remoteStatus.value("tec103_connected").toBool():state_->fpga_tec103_connected_;
        const bool identifying=isUiTestMode()?state_->fpga_page_->property("tec103Identifying").toBool():isRemoteSkyMode()
            ?state_->fpga_session_.remoteStatus.value("tec103_identifying").toBool():state_->fpga_tec103_identifying_;
        if (identifying) return DeviceState::Connecting;
        return connected?DeviceState::Connected:DeviceState::Disconnected;
    }
    if (source) {
        const quint32 control = 0x6004 + (source - 0x40) * 0x100;
        if (!registers.contains(control)) return DeviceState::Disabled;
        if (source==0x45 && registers.contains(0x656c)) {
            const auto guard=registers.value(0x656c);
            if (guard&2) return DeviceState::Connected; // RUNNING, including no echo
            if (guard&32) return DeviceState::Connecting; // START_TX or WAIT_FRAME
            return DeviceState::Disconnected;
        }
        return registers.value(control) & 1 ? DeviceState::Connected : DeviceState::Disconnected;
    }
    for (quint32 control : {0x4004u,0x4104u,0x5004u,0x5104u})
        if (registers.value(control) & 1) return DeviceState::Connected;
    return registers.contains(0x4004) ? DeviceState::Disconnected : DeviceState::Disabled;
}

bool MainWindow::homeFpgaNeedsConnect(VaporView::SkyDeviceId device)
{
    const auto source = homeFpgaSensorSource(device);
    if (homeFpgaDeviceState(device) != VaporView::DeviceState::Connected || !fpgaSensorDrafts().value(source).isEmpty())
        return true;
    if (device != VaporView::SkyDeviceId::Ptb && device != VaporView::SkyDeviceId::Bmp390) return false;
    return isRemoteSkyMode() && !isUiTestMode() ? !remoteDeviceDataValid(device, 4000)
                                               : !state_->fpga_sources_.contains(source);
}

void MainWindow::connectNextHomeFpgaDevice()
{
    if (!isFpgaRelayPath() || instrumentBusy(*state_) || state_->fpga_home_connect_queue_.isEmpty()
        || !state_->fpga_action_queue_.isEmpty() || state_->fpga_instrument_reply_
        || state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All
        || (isUiTestMode() ? state_->fpga_sim_busy_ : state_->fpga_busy_)) return;
    QList<VaporView::SkyDeviceId> batch;
    while (!state_->fpga_home_connect_queue_.isEmpty()) {
        const auto device = state_->fpga_home_connect_queue_.takeFirst();
        if (!homeFpgaDeviceSelected(device)) continue;
        const auto source = homeFpgaSensorSource(device);
        if ((source == 0x48 || source == 0x49) && !homeFpgaRegisters().isEmpty()
            && homeFpgaDeviceState(device) == VaporView::DeviceState::Disabled) continue;
        if (!homeFpgaNeedsConnect(device)) continue;
        batch.append(device);
    }
    // Submit every selected device in this turn. The FPGA controller still
    // serializes register transactions on the shared bus, while each device
    // gets its own pending connection state and spinner immediately.
    for (const auto device : batch) setHomeFpgaDeviceEnabled(device,true);
    syncFpgaDeviceConfigUi();
}

void MainWindow::handleHomeFpgaFailure(bool transportReady)
{
    const auto device = state_->fpga_home_action_device_;
    const bool singleTec = device == VaporView::SkyDeviceId::Tec103InSitu || device == VaporView::SkyDeviceId::Tec103Remote;
    const bool pendingDevices = !state_->fpga_pending_home_actions_.isEmpty();
    const bool continueBatch = transportReady &&
        (singleTec || !state_->fpga_home_connect_queue_.isEmpty() || pendingDevices);
    if (!continueBatch) {
        cancelFpgaActions();
        state_->fpga_home_connect_queue_.clear();
    }
    state_->fpga_home_action_device_ = VaporView::SkyDeviceId::All;
    state_->fpga_home_action_started_ = false;
    state_->fpga_home_raw_start_pending_ = false;
    if (continueBatch) connectNextHomeFpgaDevice();
}

void MainWindow::setHomeFpgaDeviceEnabled(VaporView::SkyDeviceId device, bool enabled)
{
    if (state_->fpga_pending_home_actions_.contains(device) || state_->fpga_home_action_device_ == device) return;
    state_->fpga_pending_home_actions_.insert(device);
    queueFpgaAction([this, device, enabled] {
        state_->fpga_pending_home_actions_.remove(device);
        executeHomeFpgaDeviceAction(device, enabled);
    }, [this, device](const QString &error) {
        state_->fpga_pending_home_actions_.remove(device);
        if (device == VaporView::SkyDeviceId::WaveTcp) state_->fpga_home_raw_start_pending_ = false;
        logFpgaDiagnostic(error);
        updateHomeDeviceStatusCapsules();
    });
    updateHomeDeviceStatusCapsules();
}

void MainWindow::executeHomeFpgaDeviceAction(VaporView::SkyDeviceId device, bool enabled)
{
    using VaporView::SkyDeviceId;
    const auto source = homeFpgaSensorSource(device);
    if (!source && device != SkyDeviceId::WaveTcp) return;
    state_->fpga_home_action_device_ = device;
    state_->fpga_home_action_started_ = false;
    if (enabled) startHomeDeviceActionSpinner(device);
    const bool remote=isRemoteSkyMode()&&!isUiTestMode();
    if (remote && enabled && !state_->fpga_session_.remoteStatus.value("ready").toBool()) {
        state_->fpga_home_connect_device_ = device;
        sendRemoteFpgaControl({{"op", "connect"}, {"locator", state_->remote_config_session_.desired.fpga.locator},
            {"backend", state_->remote_config_session_.desired.fpga.configuration.backend}, {"recover", false}});
        if (!state_->fpga_session_.requestId) {
            state_->fpga_home_connect_device_ = SkyDeviceId::All;
            state_->fpga_home_action_device_ = SkyDeviceId::All;
        }
    } else if (!remote && !(isUiTestMode()?state_->fpga_sim_ready_:state_->fpga_ready_)) {
        // Open the configured USB backend, then enable only the requested device.
        QPointer<MainWindow> window(this);
        auto *controller = isUiTestMode()?state_->fpga_page_->uiTestController():state_->fpga_session_.controller();
        const auto backend = isUiTestMode()?QStringLiteral("simulator"):state_->fpga_config_.backend;
        QMetaObject::invokeMethod(controller,[controller,window,device,backend] {
            controller->connectDevice({},backend,
                VaporView::Ground::Devices::FpgaDeviceController::ConnectMode::PreserveRunningModules);
            const auto enableDevice = [window,device] {
                if (window) QMetaObject::invokeMethod(window,[window,device] {
                    if (!window || window->state_->fpga_home_action_device_ != device) return;
                    window->state_->fpga_home_action_device_ = SkyDeviceId::All;
                    if (window->isFpgaRelayPath() && (!window->isRemoteSkyMode() || window->isUiTestMode())
                        && window->homeFpgaDeviceActionState(device) != VaporView::DeviceState::Disabled
                        && window->homeFpgaNeedsConnect(device))
                        window->setHomeFpgaDeviceEnabled(device,true);
                    else {
                        window->connectNextHomeFpgaDevice();
                        window->updateHomeDeviceStatusCapsules();
                        window->updateTemperatureTitleButtonsState();
                    }
                },Qt::QueuedConnection);
            };
            if (controller->ready() && !controller->busy()) enableDevice();
            else if (controller->busy()) {
                auto completion = std::make_shared<QMetaObject::Connection>();
                *completion = QObject::connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::connectionChanged,
                    controller,[completion,enableDevice](bool ready,bool busy,const QString&) {
                        if (busy) return;
                        QObject::disconnect(*completion);
                        if (ready) enableDevice();
                    });
            }
        },Qt::QueuedConnection);
    } else {
        if (device == SkyDeviceId::WaveTcp) emit state_->fpga_page_->acquisitionRequested(enabled, enabled && state_->fpga_page_->linkDacsOnStart());
        else emit state_->fpga_page_->sensorEnableRequested(source,enabled);
        if (remote && !state_->fpga_session_.requestId) state_->fpga_home_action_device_ = SkyDeviceId::All;
    }
    updateHomeDeviceStatusCapsules();
    updateTemperatureTitleButtonsState();
}

void MainWindow::setupFpgaControlPage()
{
    using Controller = VaporView::Ground::Devices::FpgaDeviceController;
    using VaporView::Ground::Devices::FpgaVirtualTcpBackend;
    qRegisterMetaType<VaporView::FpgaWave::CompletedStream>();
    QSettings settings = VaporView::applicationConfigSettings();
    for (int target = 0; target < 2; ++target) {
        const auto key = target ? QStringLiteral("Fpga/remoteDisabledHomeSources") : QStringLiteral("Fpga/localDisabledHomeSources");
        for (const auto &source : settings.value(key).toStringList())
            state_->fpga_home_disabled_sources_[target].insert(source.toUShort());
    }
    const auto saved = QJsonDocument::fromJson(settings.value(QStringLiteral("Fpga/desiredConfiguration")).toByteArray());
    state_->fpga_config_ = FpgaControlConfig::fromJson(saved.object());
    if (state_->virtual_fpga_port_) state_->fpga_config_.backend = QString::fromLatin1(FpgaVirtualTcpBackend);
    state_->fpga_session_.remoteConfig = FpgaControlConfig::fromJson(
        QJsonDocument::fromJson(settings.value(QStringLiteral("Fpga/remoteDesiredConfiguration")).toByteArray()).object());
    state_->fpga_page_ = new FpgaControlPage(state_->main_page_stack_,
                                                 state_->device_config_.motion_subcards_layout,
                                                 state_->home_motion_subcards_layout_);
    connect(state_->fpga_page_, &FpgaControlPage::readyChanged, this, &MainWindow::updateHomeDeviceStatusCapsules);
    state_->fpga_page_->setObjectName(QStringLiteral("fpgaControlPage"));
    state_->fpga_page_->setConfiguration(isRemoteSkyMode() ? state_->fpga_session_.remoteConfig : state_->fpga_config_);
    state_->fpga_page_->setLanguage(state_->is_english_);
    state_->fpga_page_->setTheme(state_->dark_theme_enabled_, state_->font_scale_percent_);
    state_->main_page_stack_->addWidget(state_->fpga_page_);
    state_->fpga_ai8_live_.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    if (state_->virtual_fpga_port_) state_->fpga_page_->setVirtualTcpMode();
    state_->fpga_session_.startWorker(state_->virtual_fpga_port_);
    auto *controller = state_->fpga_session_.controller();
    auto *page = state_->fpga_page_;
    page->bindLocalTec103Polling(controller);
    connect(page, &FpgaControlPage::openDeviceConfigurationRequested,
            this, [this] { state_->device_config_nav_btn_->click(); state_->device_config_.stepper_tab->click(); });
    connect(page,&FpgaControlPage::simulationStateChanged,this,[this](bool ready,bool busy,const QMap<quint32,quint32>& values,quint16 pressure) {
        if (!isUiTestMode()) return;
        const bool wasReady=state_->fpga_sim_ready_;
        const bool busyChanged = state_->fpga_sim_busy_ != busy;
        state_->fpga_sim_ready_=ready;state_->fpga_sim_busy_=busy;
        state_->fpga_sim_registers_=values;state_->fpga_sim_pressure_source_=pressure;
        if(wasReady&&!ready)invalidateFpgaMeasurements();
        if(ready&&busy&&state_->fpga_home_action_device_!=VaporView::SkyDeviceId::All)state_->fpga_home_action_started_=true;
        if(!busy&&state_->fpga_home_action_started_) {
            state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;state_->fpga_home_action_started_=false;
            if(state_->fpga_home_raw_start_pending_)finishHomeFpgaRawStart();
        }
        connectNextHomeFpgaDevice();
        if (wasReady != ready || busyChanged || state_->ui_test_connection_in_progress_) {
            updateConnectionStatus(false);
        } else {
            updateHomeDeviceStatusCapsules();
            updateTemperatureTitleButtonsState();
            scheduleFpgaDeviceConfigUi();
        }
    });
    connect(page,&FpgaControlPage::simulationSensorConfigurationApplied,this,[this](quint16 source,const QMap<quint32,quint32>& values) {
        if(isUiTestMode())confirmFpgaSensorDraft(source,values);
    });
    connect(page,&FpgaControlPage::simulationOperationFailed,this,[this](bool transportReady) {
        handleHomeFpgaFailure(transportReady);
        updateHomeDeviceStatusCapsules();
    });
    connect(page,&FpgaControlPage::simulationMeasurementsUpdated,this,&MainWindow::receiveFpgaMeasurements);
    connect(page,&FpgaControlPage::simulationTemperatureDataUpdated,this,[this](const VaporView::TemperatureControllerData& data) {
        if(!isUiTestMode())return;
        state_->current_temperature_controller_=data;state_->fpga_rd105_ui_dirty_=true;
        if(data.valid)state_->fpga_sources_.insert(0x4a);else state_->fpga_sources_.remove(0x4a);
        state_->fpga_sensor_rates_[0x4a]=data.valid?1.0:0.0;
    });
    connect(page,&FpgaControlPage::simulationWaveformUpdated,this,&MainWindow::receiveFpgaWaveform);
    connect(page, &FpgaControlPage::waveformDisplayUpdated, this,
        [this](quint16 source, const QVector<QVector<double>> &samples,
               const QStringList &components, const QString &detail, quint32 totalPoints, bool preview, quint64 sampleStride) {
            if (state_->tcp_wave_panel_)
                state_->tcp_wave_panel_->setFpgaWaveform(source, samples, components, detail, totalPoints, preview, sampleStride);
        });
    connect(page, &FpgaControlPage::secondHarmonicPeakReady, this,
        [this](quint16 source, quint32 cycleId, quint64 timestamp, double peak, bool preview, double rawPeak) {
            if ((state_->session_replay_ || state_->fpga_replaying_) && state_->tcp_wave_panel_)
                state_->tcp_wave_panel_->setFpgaSecondHarmonicPeak(source, cycleId, timestamp, peak, preview, rawPeak);
        });
    const auto dispatch = [this, controller](const QJsonObject& request, std::function<void()> local) {
        if (isUiTestMode()) state_->fpga_page_->simulateOperation(request);
        else if (isRemoteSkyMode()) sendRemoteFpgaControl(request);
        else if(request.value("op")=="disconnect") {
            state_->fpga_local_dispatch_generation_->fetch_add(1,std::memory_order_acq_rel);
            QMetaObject::invokeMethod(controller,std::move(local),Qt::QueuedConnection);
        } else {
            const auto generation=state_->fpga_local_dispatch_generation_;
            const auto expected=generation->load(std::memory_order_acquire);
            const auto deadline=QDateTime::currentMSecsSinceEpoch()+10000;
            QPointer<MainWindow> owner(this);
            const auto expired=[owner,generation,expected] {
                if(owner)QMetaObject::invokeMethod(owner,[owner,generation,expected] {
                    if(!owner || generation->load(std::memory_order_acquire)!=expected)return;
                    owner->cancelFpgaActions();owner->state_->fpga_home_connect_queue_.clear();
                    owner->state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
                    owner->state_->fpga_home_action_started_=false;
                    owner->logFpgaDiagnostic(QStringLiteral("等待 FPGA 空闲已取消或超时；操作未发送。"));
                    owner->updateFpgaPageBackend();
                },Qt::QueuedConnection);
            };
            QMetaObject::invokeMethod(controller,[controller,generation,expected,deadline,
                local=std::move(local),expired]() mutable {
                dispatchLocalWhenIdle(controller,generation,expected,deadline,std::move(local),expired);
            },Qt::QueuedConnection);
        }
    };
    connect(page, &FpgaControlPage::discoverDevicesRequested, this, [this, controller, page] {
        if (isUiTestMode()) {
            page->simulateOperation({{"op","discover"}});
            return;
        }
        if (isRemoteSkyMode()) { sendRemoteFpgaControl({{"op", "discover"}}); return; }
        const auto generation = page->usbDiscoveryGeneration();
        const auto backend = page->configuration().backend;
        QPointer<FpgaControlPage> target(page);
        QMetaObject::invokeMethod(controller, [controller, target, generation, backend] {
            const auto result = controller->discoverDevices(backend);
            if (target) QMetaObject::invokeMethod(target, [target, generation, result] {
                if (target && !target->property("fpgaUiTestMode").toBool() && target->usbDiscoveryGeneration() == generation) target->setUsbDiscoveryResult(result);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    });

    connect(page, &FpgaControlPage::connectRequested, this, [this, controller](const QString &locator, const QString &backend) {
        if (isUiTestMode())
        {
            state_->fpga_page_->simulateOperation({{"op","connect"}});
            return;
        }
        if (isRemoteSkyMode())
        {
            sendRemoteFpgaControl({{"op", "connect"}, {"locator", locator}, {"backend", backend}});
            return;
        }
        if (state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_ || isUiTestMode() || isRemoteSkyMode() || anyCollectorRunning() || state_->connection_attempt_in_progress_
            || (state_->tcp_wave_panel_ && (state_->tcp_wave_panel_->isConnected() || state_->tcp_wave_panel_->isConnecting())))
        {
            state_->fpga_page_->setConnectionState(state_->fpga_ready_, state_->fpgaUiBusy(), state_->is_english_
                ? QStringLiteral("Switch to Local and disconnect serial/TCP sources before connecting FPGA.")
                : QStringLiteral("请切换到本地模式并断开串口/TCP数据源后再连接 FPGA。"));
            return;
        }
        QMetaObject::invokeMethod(controller, [controller, locator, backend] { controller->connectDevice(locator,backend); }, Qt::QueuedConnection);
    });
    connect(page, &FpgaControlPage::disconnectRequested, this, [this, dispatch, controller] {
        cancelFpgaActions();
        state_->fpga_home_connect_queue_.clear();
        state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
        state_->fpga_home_action_started_=false;
        state_->fpga_home_raw_start_pending_=false;
        dispatch({{"op", "disconnect"}}, [controller] { controller->disconnectDevice(); });
    });
    connect(page, &FpgaControlPage::applyRequested, this, [dispatch, controller](const FpgaControlConfig& config, const QString& section) {
        dispatch({{"op", "configure"}, {"section", section}, {"configuration", config.toJson()}}, [controller, config, section] { controller->applyConfiguration(config,section); });
    });
    connect(page, &FpgaControlPage::applyWmsRequested, this, [dispatch, controller](const FpgaControlConfig& config) {
        dispatch({{"op", "configure"}, {"section", "wms"}, {"configuration", config.toJson()}}, [controller, config] { controller->applyConfiguration(config,"wms"); });
    });
    connect(page, &FpgaControlPage::applyDliaRequested, this, [dispatch, controller](const FpgaControlConfig& config) {
        dispatch({{"op", "configure"}, {"section", "dlia"}, {"configuration", config.toJson()}}, [controller, config] { controller->applyConfiguration(config,"dlia"); });
    });
    const auto motorOperationGeneration=std::make_shared<quint64>(0);
    connect(page,&FpgaControlPage::operationRequested,this,[this,dispatch,controller,page,motorOperationGeneration](const QJsonObject& request) {
        if(request.value("op")=="epsilon_mailbox" || request.value("op")=="uart_exchange") {
            if(scheduledRecordingSessionOpen() || state_->epsilon_reconfigure_in_progress_) {
                page->finishRawMailbox({{"ok",false},{"detail",state_->is_english_ ? QStringLiteral("Finish recording or configuration first.") : QStringLiteral("请先结束记录或参数操作。")}});
                return;
            }
            submitFpgaInstrument(request,[page](const QJsonObject& result){page->finishRawMailbox(result);});return;
        }
        if(request.value("op")=="save_device_defaults" || request.value("op")=="restore_device_defaults") {
            submitFpgaInstrument(request,[page](const QJsonObject& result){page->finishDeviceDefaults(result);});return;
        }
        const auto generation=request.value("op")=="motor"?++*motorOperationGeneration:0;
        if(request.value("op")!="motor" || isUiTestMode() || isRemoteSkyMode()) {
            dispatch(request,[controller,request]{controller->executeOperation(request);});return;
        }
        QPointer<FpgaControlPage> target(page);
        auto action=[controller,target,request,motorOperationGeneration,generation] {
            const auto reply=[target,request,motorOperationGeneration,generation](bool success) {
                if(target)QMetaObject::invokeMethod(target,[target,request,success,motorOperationGeneration,generation] {
                    if(target && *motorOperationGeneration==generation)target->finishMotorOperation(request,success);
                },Qt::QueuedConnection);
            };
            const bool stop=request.value("action").toInt()==2
                || (request.value("action").toInt()==4 && request.value("value").toInt()==0);
            if(!VaporView::FpgaRemote::validateControl(request) || !controller->connected()
                || controller->hardwareValues().value(0x6700)!=0x00470200
                || (!stop && (!controller->ready() || controller->busy()))) {reply(false);return;}
            const auto observer=std::make_shared<QMetaObject::Connection>();
            const auto finished=std::make_shared<bool>(false);
            const auto dispatching=std::make_shared<bool>(true);
            const auto finish=[observer,finished,reply](bool success) {
                if(*finished)return;*finished=true;QObject::disconnect(*observer);reply(success);
            };
            *observer=QObject::connect(controller,&Controller::snapshot,controller,
                [finish,stop,dispatching](quint64,const QJsonObject& result) {
                    const auto event=result.value("event").toString();
                    if(stop && *dispatching && result.value("interrupted_by_motor_stop").toBool())return;
                    if(event=="operation_failed" || event=="disconnected")finish(false);
                    else if(event=="operation_completed" && result.value("operation").toString()
                        ==(stop?QStringLiteral("DM422 停止与状态读回"):QStringLiteral("FPGA 高级控制与读回")))finish(true);
                });
            // The precheck, observer and dispatch share this worker invocation:
            // a periodic refresh cannot be mistaken for this motor transaction.
            controller->executeOperation(request);
            *dispatching=false;
            if(!controller->busy())finish(false);
        };
        const bool stop=request.value("action").toInt()==2
            || (request.value("action").toInt()==4 && request.value("value").toInt()==0);
        const auto cancellation=state_->fpga_local_dispatch_generation_;
        if(stop)cancellation->fetch_add(1,std::memory_order_acq_rel);
        const auto expected=cancellation->load(std::memory_order_acquire);
        const auto deadline=QDateTime::currentMSecsSinceEpoch()+10000;
        const auto expired=[target,request,motorOperationGeneration,generation] {
            if(target)QMetaObject::invokeMethod(target,[target,request,motorOperationGeneration,generation] {
                if(target && *motorOperationGeneration==generation)target->finishMotorOperation(request,false);
            },Qt::QueuedConnection);
        };
        QMetaObject::invokeMethod(controller,[controller,cancellation,expected,deadline,stop,
            action=std::move(action),expired]() mutable {
            if(cancellation->load(std::memory_order_acquire)!=expected) {expired();return;}
            if(stop)action();
            else dispatchLocalWhenIdle(controller,cancellation,expected,deadline,std::move(action),expired);
        },Qt::QueuedConnection);
    });
    connect(page,&FpgaControlPage::motorHeartbeatRequested,this,[this,controller] {
        const QJsonObject heartbeat{{"op","motor_heartbeat"}};
        if (isUiTestMode()) state_->fpga_page_->simulateOperation(heartbeat);
        else if (isRemoteSkyMode()) {
            if (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()
                && state_->fpga_session_.remoteReady()) state_->remote_sky_controller_->sendFpgaControl(heartbeat);
        } else if (state_->fpga_ready_)
            QMetaObject::invokeMethod(controller,[controller,heartbeat]{controller->executeOperation(heartbeat);},Qt::QueuedConnection);
    });
    const auto noteLocalSettings = [this] {
        QJsonObject registers;
        for (auto it = state_->fpga_registers_.cbegin(); it != state_->fpga_registers_.cend(); ++it)
            registers.insert(QString::number(it.key()), qint64(it.value()));
        state_->calibration_service_->noteConfiguration(false, {{"registers", registers}, {"configuration", state_->fpga_config_.toJson()}});
    };
    connect(page, &FpgaControlPage::configurationChanged, this, [this, controller, noteLocalSettings](const FpgaControlConfig &config) {
        if (isUiTestMode()) { state_->fpga_sim_pressure_source_ = config.pressureSource; syncFpgaDeviceConfigUi(); return; }
        if (isRemoteSkyMode())
        {
            const bool pressureChanged = state_->fpga_session_.remoteConfig.pressureSource != config.pressureSource;
            state_->fpga_session_.remoteConfig = config;
            QSettings settings = VaporView::applicationConfigSettings();
            VaporView::setPersistentSetting(settings, QStringLiteral("Fpga/remoteDesiredConfiguration"), QJsonDocument(config.toJson()).toJson(QJsonDocument::Compact));
            if (pressureChanged && state_->remote_config_session_.loaded) {
                state_->remote_config_session_.desired.fpga.configuration.pressureSource = config.pressureSource;
                markRemoteSkyConfigDirty();
                onRemoteSkyConfigApplyClicked();
            }
            syncFpgaDeviceConfigUi();
            return;
        }
        const bool pressureChanged = state_->fpga_config_.pressureSource != config.pressureSource;
        state_->fpga_config_ = config;
        if (state_->fpga_ready_) noteLocalSettings();
        QSettings settings = VaporView::applicationConfigSettings();
        if (!state_->virtual_fpga_port_)
            VaporView::setPersistentSetting(settings, QStringLiteral("Fpga/desiredConfiguration"), QJsonDocument(config.toJson()).toJson(QJsonDocument::Compact));
        QMetaObject::invokeMethod(controller, [controller, config] { controller->setConfiguration(config); }, Qt::QueuedConnection);
        if (pressureChanged && (state_->fpga_ready_ || state_->fpga_replaying_))
        {
            state_->current_ptb_ = VaporView::PtbData{};
            state_->fpga_sources_.remove(0x40); state_->fpga_sources_.remove(0x43);
            { const std::lock_guard<std::mutex> lock(state_->fpga_snapshot_mutex_); state_->fpga_recording_snapshot_.hasPtb=false; }
            onRefreshTimer();
        }
        syncFpgaDeviceConfigUi();
    });
    connect(page, &FpgaControlPage::refreshRequested, this, [dispatch, controller] {
        dispatch({{"op", "refresh"}}, [controller] { controller->refresh(); });
    });
    connect(page, &FpgaControlPage::acquisitionRequested, this, [page, dispatch, controller](bool enabled, bool enableDacs) {
        QJsonObject request{{"op", "acquisition"}, {"enabled", enabled}};
        if (enableDacs) request.insert("enableDacs", true);
        const auto config = page->configuration();
        if (enabled) request.insert("configuration", config.toJson());
        dispatch(request, [controller, enabled, enableDacs, config] { controller->setAcquisition(enabled, enableDacs, config); });
    });
    connect(page, &FpgaControlPage::waveformRequested, this, [dispatch, controller](int channel, bool enabled) {
        dispatch({{"op", "wms"}, {"channel", channel}, {"enabled", enabled}}, [controller, channel, enabled] { controller->setWaveform(channel, enabled); });
    });
    connect(page, &FpgaControlPage::dacRequested, this, [dispatch, controller](int channel, bool enabled) {
        dispatch({{"op", "dac"}, {"channel", channel}, {"enabled", enabled}}, [controller, channel, enabled] { controller->setDac(channel, enabled); });
    });
    connect(page, &FpgaControlPage::sensorEnableRequested, this, [this, dispatch, controller](quint16 source, bool enabled) {
        auto request=enabled?fpgaSensorConnectRequest(source):QJsonObject{};
        request["op"]="sensor";request["source"]=source;request["enabled"]=enabled;
        if(!VaporView::FpgaRemote::validateControl(request)) {
            handleHomeFpgaFailure(true);
            logFpgaDiagnostic(state_->is_english_?QStringLiteral("Invalid staged sensor settings; connection was not started.")
                :QStringLiteral("暂存的波特率或频率无效，未启动设备连接。"));
            updateFpgaPageBackend();return;
        }
        dispatch(request, [controller, request, source, enabled] {
            if(enabled)controller->connectSensor(request);else controller->setSensorEnabled(source,false);
        });
    });
    connect(page, &FpgaControlPage::rawRequested, this, [dispatch, controller](bool enabled) {
        dispatch({{"op", "raw"}, {"enabled", enabled}}, [controller, enabled] { controller->setRawEnabled(enabled); });
    });
    connect(page, &FpgaControlPage::setTemperatureRequested, this, [dispatch, controller](double celsius) {
        dispatch({{"op", "temperature"}, {"celsius", celsius}}, [controller, celsius] { controller->setTemperature(celsius); });
    });
    connect(controller,&Controller::observationEpochReceived,this,[this](const QByteArray& bytes) {
        VaporView::Ppk::RawSatelliteEpoch epoch;
        if (!VaporView::Ppk::decodeEpoch(bytes, epoch)) return;
        state_->recording_service_->recordEpsilonObservationEpoch(epoch);
        state_->satellite_signals_.publish(VaporView::Ground::Navigation::SatelliteSignalFeed::Source::Fpga, epoch);
    },Qt::DirectConnection);
    connect(controller, &Controller::transportConnectionChanged, this, [this](bool connected) {
        if (!connected) state_->satellite_signals_.clear(VaporView::Ground::Navigation::SatelliteSignalFeed::Source::Fpga);
        const bool wasConnected = state_->fpga_connected_;
        state_->fpga_connected_ = connected;
        if (!isRemoteSkyMode()) state_->fpga_page_->setTransportConnected(connected);
        // connectDevice() closes even an unopened transport before opening USB.
        // Preserve the queued devices only during that initial home connection.
        const bool openingFromHome = !wasConnected && !state_->fpga_ready_
            && state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All;
        if (!connected && !openingFromHome)
        {
            state_->calibration_service_->noteConfiguration(false, {});
            state_->fpga_ready_ = false;
            invalidateFpgaMeasurements();
            if (wasConnected && !anyCollectorRunning() && !(state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected())) stopRecording(true);
        }
        updateConnectionStatus(anyLocalDeviceConnected());
    }, Qt::QueuedConnection);
    connect(controller, &Controller::connectionChanged, this, [this](bool ready, bool busy, const QString &detail, bool forwardingRtcm) {
        const bool wasReady = state_->fpga_ready_;
        const bool finishingRtcm = state_->fpga_forwarding_rtcm_ && !busy;
        state_->fpga_ready_ = ready; state_->fpga_busy_ = busy;
        state_->fpga_forwarding_rtcm_ = forwardingRtcm;
        // Track transport busy for serialization, but neither edge of a background frame
        // owns the page's operation lock or the pending home action.
        if (wasReady && ready && (forwardingRtcm || finishingRtcm)) {
            if (finishingRtcm) connectNextHomeFpgaDevice();
            return;
        }
        if (!isRemoteSkyMode()) {
            if (ready && busy && state_->fpga_home_action_device_!=VaporView::SkyDeviceId::All) state_->fpga_home_action_started_ = true;
            if (!busy && state_->fpga_home_action_started_) {
                state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
                state_->fpga_home_action_started_=false;
                finishHomeFpgaRawStart();
            }
        }
        if (!isRemoteSkyMode()) state_->fpga_page_->setConnectionState(ready, state_->fpgaUiBusy(), detail);
        if (wasReady && !ready)
        {
            invalidateFpgaMeasurements();
            if (!anyCollectorRunning() && !(state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected())) stopRecording(true);
        }
        connectNextHomeFpgaDevice();
        if (wasReady != ready || !ready) {
            updateConnectionStatus(anyLocalDeviceConnected());
        } else {
            // An operation on an already connected FPGA only changes action availability.
            updateHomeDeviceStatusCapsules();
            updateTemperatureTitleButtonsState();
            updateRecordingActionStates();
            // A fast register read can finish before a deferred refresh sees the busy edge.
            if (busy) syncFpgaDeviceConfigUi();
            else scheduleFpgaDeviceConfigUi();
        }
    }, Qt::QueuedConnection);
    connect(controller,&Controller::epsilonConfigurationPaused,this,[this](bool paused) {
        state_->fpga_epsilon_config_paused_=paused;
    });
    connect(controller,&Controller::utcPairingProgress,this,[this,page](int matches,qint64 residual,const QJsonObject& clock) {
        if (!isRemoteSkyMode()) page->setUtcPairingProgress(matches,residual,clock);
    });
    connect(controller,&Controller::managementUpdated,this,[this,page](const QJsonObject& state){if(!isRemoteSkyMode())page->setManagementState(state);});
    connect(controller,&Controller::capabilitiesUpdated,this,[this,page](quint32 bits){state_->fpga_extensions_=bits;if(!isRemoteSkyMode()&&!isUiTestMode())page->setExtensions(bits);});
    connect(controller, &Controller::hardwareValuesChanged, this, [this, page, noteLocalSettings](const QMap<quint32, quint32>& values) {
        if (state_->fpga_registers_ == values) {
            // An unchanged snapshot can arrive before the delayed animation timer.
            if (!isRemoteSkyMode() && !state_->home_device_action_spinner_until_ms_.isEmpty())
                updateHomeDeviceStatusCapsules();
            return;
        }
        state_->fpga_registers_=values;
        if (!values.isEmpty()) noteLocalSettings();
        if (!isRemoteSkyMode()) {page->setHardwareValues(values);updateHomeDeviceStatusCapsules();scheduleFpgaDeviceConfigUi();}
    }, Qt::QueuedConnection);
    connect(controller,&Controller::sensorConfigurationApplied,this,[this,page](quint16 source,const QMap<quint32,quint32>& values) {
        if(isRemoteSkyMode() || isUiTestMode())return;
        confirmFpgaSensorDraft(source,values);
        if(source==0x46) {
            state_->fpga_config_.ai8.pollIntervalMs=values.value(0x662c);
            auto desired=page->configuration();desired.ai8.pollIntervalMs=values.value(0x662c);page->setConfiguration(desired);
        }
        syncFpgaDeviceConfigUi();
    },Qt::QueuedConnection);
    connect(controller, &Controller::operationFailed, this, [this](bool transportReady) {
        // The RTCM completion reports the failure. Keep unrelated queued work if still ready.
        if (transportReady && state_->fpga_forwarding_rtcm_) return;
        if (!isRemoteSkyMode()) handleHomeFpgaFailure(transportReady);
    }, Qt::QueuedConnection);
    const auto publishFpgaLog = [this](const VaporView::LogRecord &record) {
        if (!VaporView::LogService::withCurrentInstance([&](auto &service) { service.publish(record); }))
            enqueueUiLogRecord(record);
    };
    connect(controller, &Controller::logRecordGenerated, this, publishFpgaLog, Qt::QueuedConnection);
    connect(page, &FpgaControlPage::simulationLogRecord, this, publishFpgaLog);
    connect(controller,&Controller::waveformUpdated,this,&MainWindow::receiveFpgaWaveform,Qt::QueuedConnection);
    connect(controller, &Controller::replayFinished, this, [this](bool ok, const QString &detail) {
        state_->fpga_replaying_ = false;
        logFpgaDiagnostic(detail, ok ? VaporView::LogLevel::Info : VaporView::LogLevel::Error);
        state_->fpga_page_->setConnectionState(false,false,state_->is_english_ ? QStringLiteral("Offline replay finished") : QStringLiteral("离线回放完成"));
        updateConnectionStatus(anyLocalDeviceConnected());
    }, Qt::QueuedConnection);
    connect(controller,&Controller::measurementUpdated,this,&MainWindow::receiveFpgaMeasurements,Qt::QueuedConnection);
    connect(controller,&Controller::temperaturePortsChanged,this,[this](const QJsonObject& ports) {
        if (state_->local_tec103_ports_ == ports) return;
        state_->local_tec103_ports_=ports;
        updateHomeDeviceStatusCapsules();
    },Qt::QueuedConnection);
    connect(controller,&Controller::temperatureConnectionChanged,this,[this](bool connected,const QString& detail,bool identifying) {
        state_->fpga_tec103_identifying_=identifying;
        state_->fpga_tec103_connected_=connected;
        if(isRemoteSkyMode())return;
        state_->fpga_page_->setTemperatureConnectionState(connected,detail,identifying);
        if(!connected) {
            state_->current_temperature_controller_=VaporView::TemperatureControllerData{};
            state_->fpga_rd105_ui_dirty_=true;
        }
        updateHomeDeviceStatusCapsules();syncFpgaDeviceConfigUi();
    },Qt::QueuedConnection);
    connect(controller,&Controller::temperatureDataUpdated,this,[this](const VaporView::TemperatureControllerData& data) {
        if(isRemoteSkyMode() || isUiTestMode())return;
        noteFlightTec(data);
        const auto previous=state_->current_temperature_controller_.timestamp;
        const double seconds=std::chrono::duration<double>(data.timestamp-previous).count();
        state_->current_temperature_controller_=data;
        if(data.valid)state_->fpga_sources_.insert(0x4a);else state_->fpga_sources_.remove(0x4a);
        state_->fpga_rd105_ui_dirty_=true;
        state_->fpga_sensor_rates_[0x4a]=data.valid && previous!=std::chrono::steady_clock::time_point{} && seconds>0?1.0/seconds:0.0;
    },Qt::QueuedConnection);
    auto *calibration=state_->calibration_service_.get();
    const auto calibrationSensor=[calibration](const VaporView::FpgaSensor::Reading& r,bool remote,quint64 sourceHostUs) {
        const bool detailed=calibration->recordingSensorDetails(remote);
        if(!detailed && r.source!=0x40 && r.source!=0x41)return;
        const auto host=VaporView::Session::harmonicReceptionTimeUs();
        QJsonObject sample{{"source",r.source}};
        if(detailed){
            sample=QJsonDocument::fromJson(VaporView::FpgaRemote::encodeSensor(r,remote?sourceHostUs:host)).object();
            sample["validity"]=sample.take("valid");
            if(!r.rawPayload.isEmpty())sample["raw_base64"]=QString::fromLatin1(r.rawPayload.toBase64());
        } else if(remote && sourceHostUs)sample["host_timestamp_us"]=QString::number(sourceHostUs);
        sample["host_received_utc_us"]=QString::number(host);
        sample["sensor_sample_utc"]=QJsonValue(QJsonValue::Null);
        sample["alignment"]="host_receipt_uncertain";
        const bool valid=r.validity.structure && r.validity.crc && r.validity.deviceOnline && r.validity.measurement;
        sample["valid"]=valid;
        sample["fpga_tick"]=QString::number(r.timestamp);
        if(r.pressurePa && valid)sample["pressure_pa"]=*r.pressurePa;
        if(r.temperatureC && valid)sample["temperature_c"]=*r.temperatureC;
        if(valid && r.humidityPct)sample["humidity_percent"]=*r.humidityPct;
        const QString source=r.source==0x40 ? QStringLiteral("PTB210") : r.source==0x41 ? QStringLiteral("HC2A") : QStringLiteral("fpga_%1").arg(r.source);
        calibration->noteSensor((remote ? QStringLiteral("remote_") : QString())+source,sample);
    };
    connect(controller,&Controller::measurementUpdated,calibration,[calibrationSensor](const auto& m){calibrationSensor(m.reading,false,0);},Qt::DirectConnection);

    // These APIs enqueue under the recording service's lock, independent of GUI delivery.
    auto *recorder = state_->recording_service_.get();
    connect(controller,&Controller::temperatureDataUpdated,controller,[recorder](const VaporView::TemperatureControllerData& data) {
        recorder->recordTemperatureControllerStatus(VaporView::Ground::Session::GroundRecordingService::currentTimestampUs(),data);
    },Qt::DirectConnection);
    connect(calibration, &VaporView::Ground::Calibration::CalibrationService::localRecordingRaw, controller, &Controller::requestRecordingRaw, Qt::QueuedConnection);
    connect(controller, &Controller::adcCycleReady, this, [recorder, calibration](quint64 t, const auto& stream) {
        recorder->recordFpgaAdc(t, stream);
        calibration->recordAdc(t, stream);
    }, Qt::DirectConnection);
    auto *peakBus = state_->calibration_peak_bus_.get();
    const auto appendTrend = [this](quint16 source, quint32 cycle, quint64 tick, quint64 hostUs, double peak, double raw, quint64 windowKey) {
        if (windowKey != VaporView::FpgaWave::settingsFor(source & 1).revision) return;
        if (!state_->session_replay_ && state_->tcp_wave_panel_)
            state_->tcp_wave_panel_->setFpgaSecondHarmonicPeak(source, cycle, tick, peak, false, raw, qint64(hostUs / 1000), true);
    };
    connect(peakBus, &VaporView::Ground::Calibration::RealtimePeakBus::cycleTrendReady, this, appendTrend, Qt::QueuedConnection);
    connect(page, &FpgaControlPage::simulationCycleTrendReady, this, appendTrend, Qt::QueuedConnection);
    connect(controller,&Controller::harmonicCycleReady,peakBus,[peakBus](quint64 t,const auto& s){peakBus->publish(t,s);},Qt::DirectConnection);
    connect(controller,&Controller::transportConnectionChanged,peakBus,[peakBus](bool connected){if(!connected)peakBus->setDevice(false,{});},Qt::DirectConnection);
    connect(controller,&Controller::snapshot,peakBus,[peakBus,calibration](quint64,const QJsonObject& o){
        if(o.value("event")=="connected") {
            const bool virtualTcp = o.value("backend").toString() == QString::fromLatin1(FpgaVirtualTcpBackend);
            peakBus->setDevice(true, virtualTcp ? "fpga_virtual_tcp" : "fpga_usb");
            if (o["backend"] == "simulator" || o["simulation"].toBool() || o["locator"] == "simulation://fpga" ||
                o["usb"].toObject()["mode"] == "simulation") calibration->ensureSimulationFile();
        }
        else if(VaporView::Session::startsFpgaSegment(o))peakBus->boundary();
    },Qt::DirectConnection);
    connect(controller,&Controller::harmonicCycleReady,this,[recorder](quint64 t,const auto& s){recorder->recordFpgaHarmonics(t,s);},Qt::DirectConnection);
    connect(controller,&Controller::snapshot,this,[recorder](quint64 t,const QJsonObject &o){recorder->recordFpgaSnapshot(t,o);},Qt::DirectConnection);
    const auto config = state_->fpga_config_;
    QMetaObject::invokeMethod(controller,[controller,config]{controller->setConfiguration(config);},Qt::QueuedConnection);
    if (state_->virtual_fpga_port_) {
        QMetaObject::invokeMethod(controller, [controller] {
            controller->connectDevice({}, QString::fromLatin1(FpgaVirtualTcpBackend),
                                      Controller::ConnectMode::PreserveRunningModules);
        }, Qt::QueuedConnection);
    }

    using Remote = VaporView::Ground::Devices::RemoteSkyController;
    auto *remote = state_->remote_sky_controller_.get();
    connect(calibration,&VaporView::Ground::Calibration::CalibrationService::remoteWaveControl,remote,
        [remote](const QJsonObject& command){remote->sendFpgaControl(command);},Qt::QueuedConnection);
    connect(remote, &Remote::fpgaStatusUpdated, this, &MainWindow::receiveRemoteFpgaStatus);
    connect(remote, &Remote::epsilonObservationEpochReceived, this, [this](const QByteArray& bytes) {
        if (!isRemoteSkyMode() || state_->session_replay_) return;
        VaporView::Ppk::RawSatelliteEpoch epoch;
        if (VaporView::Ppk::decodeEpoch(bytes, epoch))
            state_->satellite_signals_.publish(VaporView::Ground::Navigation::SatelliteSignalFeed::Source::Remote, epoch);
    });
    connect(remote, &Remote::linkOpenChanged, peakBus, [peakBus](bool open){if(!open)peakBus->setDevice(false,{});});
    connect(remote->telemetryService(),&VaporView::GroundTelemetryService::fpgaCycleFeatureUpdated,peakBus,
        [peakBus](quint64 t,const auto& stream){const QString transport="remote_fpga";peakBus->publish(t,stream,transport);},Qt::DirectConnection);
    connect(remote->telemetryService(),&VaporView::GroundTelemetryService::fpgaSensorUpdated,calibration,
        [calibrationSensor](const auto& r,quint64 sourceHostUs){calibrationSensor(r,true,sourceHostUs);},Qt::DirectConnection);
    connect(remote,&Remote::internalEnvironmentUpdated,this,[this](const VaporView::FpgaSensor::Reading& reading) {
        if(isRemoteSkyMode()&&!isFpgaRelayPath()&&state_->remote_sky_controller_->isOpen())updateInternalEnvironment(reading);
    });
    connect(remote, &Remote::fpgaSensorUpdated, this, [this, page](const VaporView::FpgaSensor::Reading& reading) {
        if (state_->session_replay_ || !isRemoteSkyMode() || !state_->remote_sky_controller_->isOpen()) return;
        if (reading.ai8Channel && *reading.ai8Channel > VaporView::Ground::kAi8DisplayChannels) return;
        if (isFpgaRelayPath() && !state_->fpga_session_.remoteStatus.value("simulation").toBool()) {
            syncExternalSensorRoute();
            applyExternalFpgaReading(reading);
        }
        if (state_->fpga_session_.remoteStatus.value("ready").toBool()
            && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime < std::chrono::seconds(4))
        {
            if (reading.validity.structure && reading.validity.crc) {
                if (reading.validity.deviceOnline) state_->home_online_fpga_sensors_.insert(reading.source);
                else if (reading.source != 0x46) state_->home_online_fpga_sensors_.remove(reading.source);
            }
            page->updateSensor(reading);
            updateInternalEnvironment(reading);
        }
    });
    connect(remote, &Remote::fpgaWaveformUpdated, this, [this, page](const VaporView::FpgaWave::CompletedStream& stream) {
        if (isRemoteSkyMode() && state_->remote_sky_controller_->isOpen()
            && state_->fpga_session_.remoteStatus.value("ready").toBool()
            && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime < std::chrono::seconds(4))
            page->updateWaveform(stream);
    });
    connect(remote, &Remote::deviceOperationResponseReceived, this, [this, page](const VaporView::DeviceOperationResponse& response) {
        if (response.device_id != VaporView::SkyDeviceId::Fpga
            || response.operation != VaporView::DeviceOperation::FpgaControl
            || !state_->fpga_session_.matches(response.request_id, *state_->remote_sky_controller_)) return;
        const auto connectDevice = state_->fpga_home_connect_device_;
        const auto request=state_->fpga_session_.remoteControl;
        state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
        state_->fpga_session_.finishRemote();
        const int source = request.value("source").toInt();
        const bool discovery = state_->fpga_session_.operation == "discover";
        QJsonObject status;
        const bool statusParsed = VaporView::FpgaRemote::parseStatus(response.payload, status);
        if (response.error_code != VaporView::CommandErrorCode::Ok) {
            // Only a confirmed home sensor failure on a ready board can leave other devices queued.
            if (request.value("op") == "sensor" && request.value("enabled").toBool()
                && state_->fpga_home_action_device_ != VaporView::SkyDeviceId::All
                && homeFpgaSensorSource(state_->fpga_home_action_device_) == source) {
                handleHomeFpgaFailure(statusParsed && status.value("ready").toBool());
            } else if (!(request.value("op") == "sensor" && (source == 0x48 || source == 0x49))) {
                cancelFpgaActions();
            }
            if (request.value("op") == "connect") state_->fpga_home_connect_queue_.clear();
            state_->fpga_home_raw_start_pending_ = false;
        }
        if (statusParsed) {
            receiveRemoteFpgaStatus(status);
            if(response.error_code==VaporView::CommandErrorCode::Ok && request.value("op")=="sensor"
                && request.value("enabled").toBool() && isRemoteSkyMode())
                confirmFpgaSensorDraft(quint16(request.value("source").toInt()),homeFpgaRegisters());
            if (discovery && isRemoteSkyMode() && page->usbDiscoveryGeneration() == state_->fpga_session_.discoveryGeneration)
                page->setUsbDiscoveryResult(status.contains("usb_discovery") ? status.value("usb_discovery").toObject()
                    : QJsonObject{{"devices",QJsonArray{}},{"error",response.error_message.isEmpty()?QStringLiteral("SkyCore did not return USB discovery; update SkyCore."):response.error_message}});
        } else if (discovery && isRemoteSkyMode() && page->usbDiscoveryGeneration() == state_->fpga_session_.discoveryGeneration) {
            page->setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",QStringLiteral("Invalid Sky USB discovery response")}});
        }
        page->finishMotorOperation(request,statusParsed && response.error_code==VaporView::CommandErrorCode::Ok);
        if(state_->fpga_instrument_reply_) {
            auto reply=std::move(state_->fpga_instrument_reply_);
            auto result=status.value("operation_result").toObject();
            if(!statusParsed || response.error_code!=VaporView::CommandErrorCode::Ok) {result["ok"]=false;result["detail"]=response.error_message;}
            reply(result);
        }
        logFpgaDiagnostic(response.error_code == VaporView::CommandErrorCode::Ok
            ? (discovery ? (state_->is_english_ ? QStringLiteral("Sky USB discovery completed.") : QStringLiteral("天空端 USB 枚举完成。"))
                : (state_->is_english_ ? QStringLiteral("Sky FPGA operation confirmed by final readback.") : QStringLiteral("天空端 FPGA 操作已由最终读回确认。")))
            : (state_->is_english_ ? QStringLiteral("Sky FPGA operation failed: ") : QStringLiteral("天空端 FPGA 操作失败：")) + response.error_message,
            response.error_code == VaporView::CommandErrorCode::Ok ? VaporView::LogLevel::Info : VaporView::LogLevel::Error);
        updateFpgaPageBackend();
        if (connectDevice != VaporView::SkyDeviceId::All && statusParsed && response.error_code == VaporView::CommandErrorCode::Ok
            && state_->fpga_session_.remoteStatus.value("ready").toBool() && isRemoteSkyMode() && isFpgaRelayPath())
            setHomeFpgaDeviceEnabled(connectDevice, true);
        finishHomeFpgaRawStart();
        connectNextHomeFpgaDevice();
    });
    connect(remote, &Remote::deviceOperationRejected, this, [this, page](quint32 requestId, const VaporView::CommandAck& ack) {
        if (!state_->fpga_session_.matches(requestId, *state_->remote_sky_controller_)) return;
        page->finishMotorOperation(state_->fpga_session_.remoteControl,false);
        cancelFpgaActions();
        state_->fpga_session_.finishRemote();
        if(state_->fpga_instrument_reply_) {auto reply=std::move(state_->fpga_instrument_reply_);reply({{"ok",false},{"detail",VaporView::commandErrorCodeText(ack.error_code,state_->is_english_)}});}
        state_->fpga_home_raw_start_pending_ = false;
        state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
        if (state_->fpga_session_.operation == "discover" && isRemoteSkyMode() && page->usbDiscoveryGeneration() == state_->fpga_session_.discoveryGeneration)
            page->setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",VaporView::commandErrorCodeText(ack.error_code,state_->is_english_)}});
        logFpgaDiagnostic((state_->is_english_ ? QStringLiteral("Sky rejected FPGA command: ") : QStringLiteral("天空端拒绝 FPGA 命令：")) + VaporView::commandErrorCodeText(ack.error_code, state_->is_english_));
        if (state_->fpga_session_.remoteControl.value("op") == "connect") state_->fpga_home_connect_queue_.clear();
        updateFpgaPageBackend();
        connectNextHomeFpgaDevice();
    });
    connect(remote, &Remote::deviceOperationTimedOut, this, [this, page](quint32 requestId) {
        if (!state_->fpga_session_.matches(requestId, *state_->remote_sky_controller_)) return;
        page->finishMotorOperation(state_->fpga_session_.remoteControl,false);
        cancelFpgaActions();
        state_->fpga_session_.finishRemote();
        if(state_->fpga_instrument_reply_) {auto reply=std::move(state_->fpga_instrument_reply_);reply({{"ok",false},{"detail",QStringLiteral("天空端 FPGA 事务超时，结果未知。")}});}
        state_->fpga_home_raw_start_pending_ = false;
        state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
        state_->fpga_home_connect_queue_.clear();
        if (state_->fpga_session_.operation == "discover" && isRemoteSkyMode() && page->usbDiscoveryGeneration() == state_->fpga_session_.discoveryGeneration)
            page->setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",QStringLiteral("Sky USB discovery timed out")}});
        logFpgaDiagnostic(state_->fpga_session_.operation == "discover"
            ? (state_->is_english_ ? QStringLiteral("Sky USB discovery timed out.") : QStringLiteral("天空端 USB 枚举超时。"))
            : (state_->is_english_ ? QStringLiteral("FPGA command timed out; execution is unknown. Read status before issuing another write; no automatic retry.")
                : QStringLiteral("FPGA 命令超时，执行结果未知。再次写入前请读取状态；系统不会自动重发。")));
        updateFpgaPageBackend();
    });
    connect(remote, &Remote::linkOpenChanged, this, [this,page](bool open) {
        if (!open) {
            state_->satellite_signals_.clear(VaporView::Ground::Navigation::SatelliteSignalFeed::Source::Remote);
            if(state_->fpga_session_.requestId)page->finishMotorOperation(state_->fpga_session_.remoteControl,false);
            cancelFpgaActions();
            if(state_->fpga_instrument_reply_) {auto reply=std::move(state_->fpga_instrument_reply_);reply({{"ok",false},{"detail",QStringLiteral("天空端链路已断开，结果未知。")}});}
            state_->fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
            state_->fpga_home_raw_start_pending_ = false;
            state_->fpga_session_.resetRemote();
            if (isRemoteSkyMode()) clearExternalSensorReadings();
        }
        if (isRemoteSkyMode()) updateFpgaPageBackend();
    });
    auto *freshnessTimer = new QTimer(this);
    freshnessTimer->setInterval(1000);
    connect(freshnessTimer, &QTimer::timeout, this, [this] { if (isRemoteSkyMode()) updateFpgaPageBackend(); });
    freshnessTimer->start();
    updateFpgaPageBackend();
}

void MainWindow::sendRemoteFpgaControl(const QJsonObject& request)
{
    using Submission = VaporView::Ground::Devices::FpgaControlSession::Submission;
    auto *remote = state_->remote_sky_controller_.get();
    const auto op = request.value("op").toString();
    QString error;
    const auto result = remote ? state_->fpga_session_.submitRemote(
        *remote, request, state_->fpga_page_->usbDiscoveryGeneration(), &error) : Submission::NotConnected;
    if (result == Submission::NotConnected) {
        if (op == "discover") state_->fpga_page_->setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",QStringLiteral("Connect to SkyCore first")}});
        logFpgaDiagnostic(state_->is_english_ ? QStringLiteral("Connect to SkyCore through the radio TCP link first.")
            : QStringLiteral("请先通过数传 TCP 链路连接 SkyCore。"));
    } else if (result == Submission::Busy) {
        if (op == "discover") state_->fpga_page_->setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",QStringLiteral("Sky FPGA operation in progress; refresh devices when it completes")}});
    } else if (result == Submission::NotReady) {
        logFpgaDiagnostic(state_->is_english_ ? QStringLiteral("Fresh Sky FPGA ready status is required before writing.")
            : QStringLiteral("写入前必须收到新鲜且就绪的天空端 FPGA 状态。"));
    } else if (result == Submission::Invalid) {
        logFpgaDiagnostic(error);
    }
    if(result!=Submission::Accepted)state_->fpga_page_->finishMotorOperation(request,false);
    // Lock parameter drafts as soon as a write is submitted; the periodic
    // editor refresh is coalesced and must not leave them editable in flight.
    if (result == Submission::Accepted) syncFpgaDeviceConfigUi();
    updateFpgaPageBackend();
}

void MainWindow::receiveRemoteFpgaStatus(const QJsonObject& status)
{
    state_->calibration_service_->noteConfiguration(true, status.value("ready").toBool()
        ? QJsonObject{{"registers", status["registers"]}, {"configuration", status["configuration"]}} : QJsonObject{});
    if (isRemoteSkyMode()) {
        state_->calibration_peak_bus_->setDevice(status.value("ready").toBool(), "remote_fpga");
        if (status["simulation"].toBool() || status["locator"] == "simulation://fpga" ||
            status["usb"].toObject()["mode"] == "simulation") state_->calibration_service_->ensureSimulationFile();
    }
    const auto previousStatus = state_->fpga_session_.remoteStatus;
    if (isRemoteSkyMode() && isFpgaRelayPath() &&
        (!state_->fpga_session_.remoteReady() || !status.value("ready").toBool() ||
         previousStatus.value("simulation").toBool() != status.value("simulation").toBool()))
        state_->home_online_fpga_sensors_.clear();
    if (isRemoteSkyMode() && isFpgaRelayPath() &&
        ((previousStatus.value("ready").toBool() && !status.value("ready").toBool()) ||
         previousStatus.value("simulation").toBool() != status.value("simulation").toBool())) {
        clearFlightMeasurements();
        clearExternalSensorReadings();
    }
    const auto configuration = status.value("configuration").toObject();
    const bool configurationChanged = configuration != state_->fpga_session_.remoteStatus.value("configuration").toObject();
    state_->fpga_session_.updateRemoteStatus(status);
    if (isRemoteSkyMode() && status.value("ready").toBool()) {
        state_->fpga_page_->setUtcPairingProgress(status.value("pps_matches").toInt(),status.value("pps_residual_us").toInt(),
            status.value("utc_clock").toObject());
    }
    if(isRemoteSkyMode() && (previousStatus.value("tec103_connected")!=status.value("tec103_connected")
        || previousStatus.value("tec103_detail")!=status.value("tec103_detail"))) {
        state_->fpga_page_->setTemperatureConnectionState(status.value("tec103_connected").toBool(),status.value("tec103_detail").toString(),status.value("tec103_identifying").toBool());
        syncFpgaDeviceConfigUi();
    }
    if (configurationChanged && !state_->remote_config_session_.applying) {
        state_->fpga_session_.remoteConfig = FpgaControlConfig::fromJson(configuration);
        state_->remote_config_session_.desired.fpga.configuration.ai8.pollIntervalMs=state_->fpga_session_.remoteConfig.ai8.pollIntervalMs;
        if (isRemoteSkyMode()) state_->fpga_page_->setConfiguration(state_->fpga_session_.remoteConfig);
    }
    if (isRemoteSkyMode()) {
        if (previousStatus.value("registers") != status.value("registers")) {
            state_->fpga_page_->setHardwareValues(state_->fpga_session_.remoteRegisterValues());
            scheduleFpgaDeviceConfigUi();
        }
        if (previousStatus.value("extensions") != status.value("extensions")) state_->fpga_page_->setExtensions(quint32(status.value("extensions").toDouble()));
        if (previousStatus.value("management") != status.value("management")) state_->fpga_page_->setManagementState(status.value("management").toObject());
        updateFpgaPageBackend();
        if (previousStatus.value("recording_statistics") != status.value("recording_statistics")
            || previousStatus.value("archived_records") != status.value("archived_records"))
            updateRecordingStatusLabel();
    }
    maybeConnectRemoteDevices();
}

void MainWindow::receiveFpgaWaveform(const VaporView::FpgaWave::CompletedStream &stream)
{
    if((isRemoteSkyMode()&&!isUiTestMode())||(isUiTestMode()&&!isFpgaRelayPath()))return;
    if(stream.complete)state_->fpga_wave_times_[stream.source]=std::chrono::steady_clock::now();
    else state_->fpga_wave_times_.remove(stream.source);
    if(!isUiTestMode())state_->fpga_page_->updateWaveform(stream);
}

// Only the external instruments own these caches. Internal BMP390/SHT45 readings
// have a separate consumer, even when their payload contains the same quantities.
void MainWindow::applyExternalFpgaReading(const VaporView::FpgaSensor::Reading& r)
{
    using VaporView::FpgaSensor::SensorKind;
    const bool valid = r.validity.structure && r.validity.crc && r.validity.deviceOnline && r.validity.measurement;
    const auto now = std::chrono::steady_clock::now();
    auto& fields=state_->flight_measurements_.fields;
    if (r.kind==SensorKind::Ptb210 && r.pressurePa) fields[FlightMeasurements::Pressure].add(r.hostSampleUs,valid ? *r.pressurePa/100. : qQNaN());
    if (r.kind==SensorKind::Hc2a) {
        if(r.temperatureC) fields[FlightMeasurements::Temperature].add(r.hostSampleUs,valid ? *r.temperatureC : qQNaN());
        if(r.humidityPct) fields[FlightMeasurements::Humidity].add(r.hostSampleUs,valid ? *r.humidityPct : qQNaN());
    }
    if(r.kind==SensorKind::Sdfm300 && r.distanceMm) fields[FlightMeasurements::Distance].add(r.hostSampleUs,valid ? *r.distanceMm/1000. : qQNaN());
    if (r.source == 0x40 && r.kind == SensorKind::Ptb210) {
        if (valid && r.pressurePa && std::isfinite(*r.pressurePa)) {
            state_->current_ptb_ = {};
            state_->current_ptb_.pressure_hpa = *r.pressurePa / 100.;
            state_->current_ptb_.timestamp = now;
            state_->current_ptb_.valid = state_->ptb_from_raw_fpga_ = true;
        } else if (state_->ptb_from_raw_fpga_) state_->current_ptb_ = {};
    } else if (r.source == 0x41 && r.kind == SensorKind::Hc2a) {
        if (valid && r.temperatureC && r.humidityPct && std::isfinite(*r.temperatureC) && std::isfinite(*r.humidityPct)) {
            state_->current_hc2a_ = {};
            state_->current_hc2a_.temperature = *r.temperatureC;
            state_->current_hc2a_.humidity = *r.humidityPct;
            state_->current_hc2a_.timestamp = now;
            state_->current_hc2a_.valid = state_->hc2a_from_raw_fpga_ = true;
        } else if (state_->hc2a_from_raw_fpga_) state_->current_hc2a_ = {};
    } else if (r.source == 0x45 && r.kind == SensorKind::Sdfm300) {
        if (valid && r.distanceMm) {
            state_->current_lidar_ = {};
            state_->current_lidar_.distance_m = *r.distanceMm / 1000.;
            state_->current_lidar_.timestamp = now;
            state_->current_lidar_.valid = state_->lidar_from_raw_fpga_ = true;
        } else if (state_->lidar_from_raw_fpga_) state_->current_lidar_ = {};
    }
}

void MainWindow::receiveFpgaMeasurements(const VaporView::FpgaSensor::AdaptedMeasurements &m)
{
    if (state_->session_replay_ || (isRemoteSkyMode()&&!isUiTestMode()) || (isUiTestMode()&&!isFpgaRelayPath())) return;
    syncExternalSensorRoute();
    const auto &r = m.reading;
    const bool hiddenChannel = (m.ai8 && m.ai8->channel > VaporView::Ground::kAi8DisplayChannels) ||
        (r.ai8Channel && *r.ai8Channel > VaporView::Ground::kAi8DisplayChannels);
    // A hidden channel packet can carry the only aggregate for the entire scan.
    const bool visibleMeasurement = m.ai8Live && VaporView::Ground::hasVisibleAi8Measurement(*m.ai8Live);
    if (hiddenChannel && (!m.ai8Live || (!visibleMeasurement && !VaporView::Ground::hasVisibleAi8State(*m.ai8Live))))
        return;
    const bool visibleStatus = m.ai8Live && m.ai8Live->mainStatusValid &&
        (r.schema != 3 || visibleMeasurement || VaporView::Ground::hasVisibleAi8State(*m.ai8Live));
    if (r.source == 0x46 && m.ai8Live) {
        if (visibleStatus || visibleMeasurement) state_->home_online_fpga_sensors_.insert(r.source);
        else state_->home_online_fpga_sensors_.remove(r.source);
    } else if (r.source != 0x46 && r.validity.structure && r.validity.crc) {
        if (r.validity.deviceOnline) state_->home_online_fpga_sensors_.insert(r.source);
        else state_->home_online_fpga_sensors_.remove(r.source);
    }
    if (!hiddenChannel) {
        state_->fpga_sensor_rates_[r.source] = m.sampleRateHz;
        if (!isUiTestMode()) state_->fpga_page_->updateSensor(r);
    }
    const bool valid = r.validity.structure && r.validity.crc && r.validity.deviceOnline && r.validity.measurement;
    // A scan publishes the aggregate once, followed by individual channel updates.
    if (r.kind != VaporView::FpgaSensor::SensorKind::Ai8 || m.ai8Live) {
        const bool ai8Healthy = m.ai8Live && (visibleMeasurement ||
            (visibleStatus && !(m.ai8Live->mainStatusRaw & 0x100)));
        const bool deviceValid = m.ai8Live ? ai8Healthy : valid;
        if (deviceValid) state_->fpga_sources_.insert(r.source); else state_->fpga_sources_.remove(r.source);
    }
    const auto now = std::chrono::steady_clock::now();
    state_->fpga_sensor_times_[r.source] = now;
    updateInternalEnvironment(r);
    if (isFpgaRelayPath()) applyExternalFpgaReading(r);
    if (r.kind == VaporView::FpgaSensor::SensorKind::Epsilon || r.kind == VaporView::FpgaSensor::SensorKind::Bt982)
    {
        state_->fpga_display_position_ = m.epsilonDisplayPosition;
        if (m.epsilon)
        {
            state_->current_epsilon_ = *m.epsilon;
            state_->current_epsilon_.timestamp = now;
            state_->fpga_epsilon_status_fresh_ = m.epsilonStatusFresh;
            const auto previousPositionTime=state_->fpga_position_time_;
            state_->fpga_position_valid_=m.epsilonPositionTime.has_value();
            state_->fpga_velocity_valid_=m.epsilonVelocityTime.has_value();
            state_->fpga_position_time_=m.epsilonPositionTime.value_or(std::chrono::steady_clock::time_point{});
            state_->fpga_velocity_time_=m.epsilonVelocityTime.value_or(std::chrono::steady_clock::time_point{});
            // Packet-specific attitude/position flags must not invalidate the
            // accumulated device snapshot when status, time or IMU packets arrive.
            state_->current_epsilon_.valid = m.epsilon->valid && (valid || r.kind==VaporView::FpgaSensor::SensorKind::Bt982);
            if (!m.epsilonStatusFresh) state_->current_epsilon_.filter_status_bits &= ~quint16(0xf);
            if (!state_->fpga_position_valid_) { state_->current_epsilon_.latitude_deg=std::numeric_limits<double>::quiet_NaN(); state_->current_epsilon_.longitude_deg=std::numeric_limits<double>::quiet_NaN(); state_->current_epsilon_.height_m=std::numeric_limits<double>::quiet_NaN(); }
            if (!state_->fpga_velocity_valid_) state_->current_epsilon_.vel_n_mps=state_->current_epsilon_.vel_e_mps=state_->current_epsilon_.vel_d_mps=std::numeric_limits<double>::quiet_NaN();
            if (state_->fpga_position_valid_ && state_->fpga_position_time_!=previousPositionTime) {
                if(state_->current_epsilon_.gnss_fix_code>0) noteFlightAltitude(r.hostSampleUs,state_->current_epsilon_.height_m);
#ifdef VAPORVIEW_HAS_OSGEARTH
                maybeForwardMap3DSample(state_->current_epsilon_, r.hostSampleUs);
#endif
            }
        }
        else if (!valid) state_->current_epsilon_ = VaporView::EpsilonData{};
    }
    else if (r.kind == VaporView::FpgaSensor::SensorKind::Ai8)
    {
        if (m.ai8Live)
        {
            state_->fpga_ai8_live_ = *m.ai8Live;
            state_->fpga_ai8_live_.valid = visibleMeasurement;
            state_->fpga_ai8_live_.mainStatusValid = visibleStatus;
            if (state_->ai8_device_session_ && !isUiTestMode())
                state_->ai8_device_session_->observeControlStates(state_->fpga_ai8_live_);
            state_->fpga_ai8_ui_dirty_ = true;
        }
    }
    // TEC103 values arrive through the GPIO protocol, independently of legacy 6A telemetry.
    {
        const std::lock_guard<std::mutex> lock(state_->fpga_snapshot_mutex_);
        auto &snapshot = state_->fpga_recording_snapshot_;
        snapshot = VaporView::Ground::Session::GroundSensorSnapshot{};
        if (state_->fpga_ready_)
        {
            snapshot.epsilon=state_->current_epsilon_; snapshot.ptb=state_->current_ptb_;
            snapshot.hc2a=state_->current_hc2a_; snapshot.lidar=state_->current_lidar_;
            snapshot.hasEpsilon=state_->fpga_sources_.contains(0x42) && snapshot.epsilon.valid;
            snapshot.hasPtb=state_->fpga_sources_.contains(0x40) && snapshot.ptb.valid;
            snapshot.hasHc2a=state_->fpga_sources_.contains(0x41) && snapshot.hc2a.valid;
            snapshot.hasLidar=state_->fpga_sources_.contains(0x45) && snapshot.lidar.valid;
        }
    }
    // Keep every measurement in the model/recording snapshot. The 100 ms display
    // timer presents the newest values; packet bursts must not refresh whole pages.
}

void MainWindow::refreshFpgaTemperaturePanels()
{
    if (!isFpgaRelayPath())
    {
        state_->fpga_ai8_ui_dirty_ = state_->fpga_rd105_ui_dirty_ = false;
        return;
    }
    if (std::exchange(state_->fpga_ai8_ui_dirty_, false))
    {
        if (state_->ai8_temperature_controller_panel_)
            state_->ai8_temperature_controller_panel_->applyLiveData(state_->fpga_ai8_live_);
        if (state_->ai8_temperature_overview_panel_)
            state_->ai8_temperature_overview_panel_->applyLiveData(state_->fpga_ai8_live_);
    }
    if (std::exchange(state_->fpga_rd105_ui_dirty_, false) && state_->device_panel_coordinator_)
        state_->device_panel_coordinator_->updateTemperatureData(state_->current_temperature_controller_);
}

void MainWindow::updateFpgaPageBackend()
{
    if (!state_->fpga_page_) return;
    if (state_->session_replay_) return;
    // Keep the action/readback contract immediate; only the full editor refresh is deferred.
    for (auto device : {VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb,
             VaporView::SkyDeviceId::Hc2a, VaporView::SkyDeviceId::Lidar,
             VaporView::SkyDeviceId::TemperatureController, VaporView::SkyDeviceId::Ai8TemperatureController,
             VaporView::SkyDeviceId::WaveTcp, VaporView::SkyDeviceId::Bmp390, VaporView::SkyDeviceId::Sht45})
        updateDeviceConfigRemoteActionButton(device);
    scheduleFpgaDeviceConfigUi();
    if (isUiTestMode() && state_->ui_test_model_)
    {
        const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_;
        const auto scenario = state_->ui_test_model_->scenario();
        const bool stalled = scenario == VaporView::Ground::Devices::UiTestScenario::DataStalled;
        state_->fpga_page_->setUiTestState(
            true, stalled,
            scenario == VaporView::Ground::Devices::UiTestScenario::PartialFailure, elapsed,
            VaporView::SensorTransportPath::FpgaRelay);
        return;
    }
    state_->fpga_page_->setUsbDiscoveryHost(isRemoteSkyMode(), !isRemoteSkyMode()
        || (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()));
    state_->fpga_page_->setSensorTransportPath(currentSensorTransportPath());
    if (!isRemoteSkyMode()) {
        state_->fpga_page_->setTransportConnected(state_->fpga_connected_);
        const QString routeDetail = currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay
            ? (state_->is_english_ ? QStringLiteral("Sensors -> FPGA relay -> VaporView · ")
                                   : QStringLiteral("传感器 -> FPGA 中转 -> VaporView · "))
            : (state_->is_english_ ? QStringLiteral("FPGA control page · direct sensors · ")
                                   : QStringLiteral("FPGA 控制页 · 传感器直连 · "));
        const QString localTransport = state_->virtual_fpga_port_
            ? QStringLiteral("127.0.0.1:%1").arg(state_->virtual_fpga_port_)
            : (state_->is_english_ ? QStringLiteral("Local USB (bench mode)") : QStringLiteral("本机 USB（调试模式）"));
        state_->fpga_page_->setConnectionState(state_->fpga_ready_, state_->fpgaUiBusy(), routeDetail + localTransport);
        return;
    }
    const bool link = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
    const bool fresh = link && !state_->fpga_session_.remoteStatus.isEmpty()
        && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime < std::chrono::seconds(4);
    const auto& status = state_->fpga_session_.remoteStatus;
    const QString routeDetail = currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay
        ? (state_->is_english_ ? QStringLiteral("Sensors -> FPGA relay -> SkyCore · ")
                               : QStringLiteral("传感器 -> FPGA 中转 -> SkyCore · "))
        : (state_->is_english_ ? QStringLiteral("SkyCore direct sensors · ")
                               : QStringLiteral("SkyCore 直连传感器 · "));
    const QString detail = fresh ? routeDetail + status.value("detail").toString()
        : state_->is_english_ ? QStringLiteral("Connect the radio TCP link; enable fpga.enabled in Sky config. Link closure leaves Sky acquisition running.")
                             : QStringLiteral("请连接数传 TCP 链路，并在天空配置启用 fpga.enabled。远程模拟须在天空端启动 --fpga-simulate-data；本地模拟器选项不切换天空端。数传断开不停止天空端采集。");
    state_->fpga_page_->setTransportConnected(fresh && status.value("connected").toBool());
    const bool commandBusy = state_->remote_config_session_.applying || state_->fpga_session_.requestId
        || !state_->fpga_home_connect_queue_.isEmpty() || !state_->fpga_pending_home_actions_.isEmpty()
        || instrumentBusy(*state_) || (fresh && status.value("busy").toBool());
    state_->fpga_page_->setConnectionState(fresh && status.value("ready").toBool(), commandBusy, detail);
    if (auto *pressure = state_->fpga_page_->findChild<QComboBox *>(QStringLiteral("fpgaPressureSource")))
        pressure->setEnabled(link && !state_->remote_config_session_.applying && !state_->fpga_session_.requestId);
    if (!state_->fpga_session_.requestId) state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
    updateHomeDeviceStatusCapsules();updateTemperatureTitleButtonsState();
}

void MainWindow::shutdownFpgaWorker()
{
    cancelFpgaActions();
    state_->fpga_session_.shutdown(!isRemoteSkyMode());
}

void MainWindow::invalidateFpgaMeasurements()
{
    cancelFpgaActions();
    state_->fpga_home_raw_start_pending_ = false;
    state_->fpga_sensor_rates_.clear();state_->fpga_wave_times_.clear();
    state_->fpga_sensor_times_.clear();
    state_->home_online_fpga_sensors_.clear();
    state_->home_device_data_state_.clear();
    { const std::lock_guard<std::mutex> lock(state_->fpga_snapshot_mutex_); state_->fpga_recording_snapshot_ = VaporView::Ground::Session::GroundSensorSnapshot{}; }
    state_->fpga_epsilon_config_paused_=false;
    state_->fpga_epsilon_status_fresh_=false;
    state_->fpga_display_position_.reset();
    state_->fpga_position_valid_=false;
    state_->fpga_velocity_valid_=false;
    if (state_->fpga_sources_.contains(0x42)) state_->current_epsilon_ = VaporView::EpsilonData{};
    if (!isRemoteSkyMode() && isFpgaRelayPath()) clearExternalSensorReadings();
    state_->internal_environment_.clear();state_->internal_environment_times_.clear();
    if (state_->fpga_sources_.contains(0x4a)) {
        state_->current_temperature_controller_=VaporView::TemperatureControllerData{};
        state_->fpga_rd105_ui_dirty_ = true;
    }
    if (state_->fpga_sources_.contains(0x46))
    {
        state_->fpga_ai8_live_ = VaporView::Ai8TemperatureControllerProtocol::LiveData{};
        state_->fpga_ai8_live_.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
        state_->fpga_ai8_ui_dirty_ = true;
    }
    state_->fpga_sources_.clear();
    onRefreshTimer();
}

void MainWindow::updateInternalEnvironment(const VaporView::FpgaSensor::Reading &reading)
{
    if ((reading.source == 0x43 && reading.kind == VaporView::FpgaSensor::SensorKind::Bmp390)
        || (reading.source == 0x44 && reading.kind == VaporView::FpgaSensor::SensorKind::Sht45)) {
        refreshInternalEnvironment();
        state_->internal_environment_[reading.source] = reading;
        state_->internal_environment_times_[reading.source] = std::chrono::steady_clock::now();
        refreshInternalEnvironment();
    }
}

void MainWindow::refreshInternalEnvironment()
{
    if (!state_->internal_environment_row_) return;
    const int context=(isRemoteSkyMode()?1:0)+(isUiTestMode()?2:0)+(isFpgaRelayPath()?0:4);
    if (context!=state_->internal_environment_context_) {
        state_->internal_environment_.clear();state_->internal_environment_times_.clear();
        state_->internal_environment_context_=context;
    }
    const auto registers = homeFpgaRegisters();
    const auto enabled=[&](quint16 source) {
        if(isFpgaRelayPath())return !registers.isEmpty()&&(registers.value(0x6004+(source-0x40)*0x100)&1)!=0;
        const auto id=source==0x43?VaporView::SkyDeviceId::Bmp390:VaporView::SkyDeviceId::Sht45;
        return homeDeviceActionState(id)==VaporView::DeviceState::Connected;
    };
    if(isUiTestMode()&&!state_->session_replay_&&!isFpgaRelayPath()&&state_->ui_test_model_->scenario()!=VaporView::Ground::Devices::UiTestScenario::DataStalled) {
        const double phase=(QDateTime::currentMSecsSinceEpoch()-state_->ui_test_started_ms_)/1000.0;
        for(quint16 source:{0x43,0x44})if(enabled(source)) {
            VaporView::FpgaSensor::Reading sample;sample.source=source;
            sample.kind=source==0x43?VaporView::FpgaSensor::SensorKind::Bmp390:VaporView::FpgaSensor::SensorKind::Sht45;
            sample.validity={true,true,true,true};
            if(source==0x43)sample.pressurePa=101500+20*std::sin(phase);
            else{sample.temperatureC=24+std::sin(phase);sample.humidityPct=45+std::sin(phase);}
            state_->internal_environment_[source]=sample;state_->internal_environment_times_[source]=std::chrono::steady_clock::now();
        }
    }
    for(quint16 source:{0x43,0x44})if(!enabled(source)) {
        state_->internal_environment_.remove(source);state_->internal_environment_times_.remove(source);
    }
    const auto value = [&](quint16 source, std::optional<double> VaporView::FpgaSensor::Reading::*field, double scale) {
        const auto reading = state_->internal_environment_.value(source);
        const quint32 base = 0x6000 + (source - 0x40) * 0x100;
        const auto age = std::chrono::steady_clock::now() - state_->internal_environment_times_.value(source);
        const auto expiry = std::chrono::milliseconds(isFpgaRelayPath()
            ?qMax<quint64>(4000,quint64(registers.value(base+0x14,1000))*3):4000);
        const auto number = reading.*field;
        if (!enabled(source) || age >= expiry || !reading.validity.structure
            || !reading.validity.crc || !reading.validity.deviceOnline || !reading.validity.measurement
            || !number || !std::isfinite(*number)) return QStringLiteral("—");
        return VaporView::Ground::Widgets::environmentValueText(*number * scale, 2);
    };
    const auto pressure = value(0x43,&VaporView::FpgaSensor::Reading::pressurePa,0.01);
    const auto temperature = value(0x44,&VaporView::FpgaSensor::Reading::temperatureC,1);
    const auto humidity = value(0x44,&VaporView::FpgaSensor::Reading::humidityPct,1);
    const QStringList names = state_->is_english_
        ? QStringList{QStringLiteral("Int. pressure"), QStringLiteral("Int. temp."), QStringLiteral("Int. RH")}
        : QStringList{QStringLiteral("内部气压"), QStringLiteral("内部温度"), QStringLiteral("内部湿度")};
    const QStringList values{pressure + QStringLiteral(" hPa"), temperature + QStringLiteral(" °C"), humidity + QStringLiteral(" %RH")};
    for (int index = 0; index < 3; ++index)
    {
        state_->internal_environment_names_[index]->setText(names.at(index));
        state_->internal_environment_values_[index]->setText(values.at(index));
    }
    state_->internal_environment_row_->setToolTip(state_->is_english_
        ? QStringLiteral("BMP390 pressure; SHT45 temperature/humidity. Environmental PTB210/HC2A data and session fields are separate.")
        : QStringLiteral("BMP390 内部气压；SHT45 内部温湿度。环境数据及 session 字段继续使用 PTB210/HC2A。"));
}
