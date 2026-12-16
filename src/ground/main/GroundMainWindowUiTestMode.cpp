#include "ground/main/GroundMainWindowImplementation.h"

#include "ground/main/UiTestReplayWindow.h"
#include <QSignalBlocker>
#include <QStatusBar>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QUuid>

using UiTestScenario = VaporView::Ground::Devices::UiTestScenario;

namespace
{

QVariantMap comboItemState(const QComboBox *combo, int index)
{
    QVariantMap state;
    state.insert(QStringLiteral("text"), combo->itemText(index));
    state.insert(QStringLiteral("icon"), combo->itemIcon(index));
    const QModelIndex modelIndex = combo->model()->index(index, combo->modelColumn(), combo->rootModelIndex());
    const QMap<int, QVariant> itemData = combo->model()->itemData(modelIndex);
    QVariantMap roles;
    for (auto it = itemData.cbegin(); it != itemData.cend(); ++it)
    {
        roles.insert(QString::number(it.key()), it.value());
    }
    state.insert(QStringLiteral("roles"), roles);
    state.insert(QStringLiteral("flags"), static_cast<int>(combo->model()->flags(modelIndex)));
    return state;
}

} // namespace

void MainWindow::captureUiTestWidgetState()
{
    state_->ui_test_widget_states_.clear();
    state_->ui_test_existing_top_levels_.clear();
    QList<QWidget *> roots = QApplication::topLevelWidgets();
    if (!roots.contains(this))
    {
        roots.push_back(this);
    }
    for (QWidget *root : roots) state_->ui_test_existing_top_levels_.push_back(root);

    QSet<QWidget *> captured;
    for (QWidget *root : roots)
    {
        if (!root)
        {
            continue;
        }
        QVariantMap windowState;
        windowState.insert(QStringLiteral("kind"), QStringLiteral("window"));
        windowState.insert(QStringLiteral("geometry"), root->saveGeometry());
        windowState.insert(QStringLiteral("visible"), root->isVisible());
        state_->ui_test_widget_states_.push_back({root, windowState});

        const QList<QWidget *> widgets = root->findChildren<QWidget *>();
        for (QWidget *widget : widgets)
        {
            if (!widget || captured.contains(widget))
            {
                continue;
            }
            QVariantMap value;
            if (auto *combo = qobject_cast<QComboBox *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("combo"));
                value.insert(QStringLiteral("index"), combo->currentIndex());
                value.insert(QStringLiteral("text"), combo->currentText());
                QVariantList items;
                for (int index = 0; index < combo->count(); ++index)
                {
                    items.push_back(comboItemState(combo, index));
                }
                value.insert(QStringLiteral("items"), items);
            }
            else if (auto *edit = qobject_cast<QLineEdit *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("line-edit"));
                value.insert(QStringLiteral("text"), edit->text());
            }
            else if (auto *dateTime = qobject_cast<QDateTimeEdit *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("date-time"));
                value.insert(QStringLiteral("value"), dateTime->dateTime());
            }
            else if (auto *spin = qobject_cast<QSpinBox *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("spin"));
                value.insert(QStringLiteral("value"), spin->value());
            }
            else if (auto *doubleSpin = qobject_cast<QDoubleSpinBox *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("double-spin"));
                value.insert(QStringLiteral("value"), doubleSpin->value());
            }
            else if (auto *button = qobject_cast<QAbstractButton *>(widget); button && button->isCheckable())
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("button"));
                value.insert(QStringLiteral("checked"), button->isChecked());
            }
            else if (auto *slider = qobject_cast<QAbstractSlider *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("slider"));
                value.insert(QStringLiteral("value"), slider->value());
            }
            else if (auto *splitter = qobject_cast<QSplitter *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("splitter"));
                QVariantList sizes;
                for (int size : splitter->sizes()) sizes.push_back(size);
                value.insert(QStringLiteral("sizes"), sizes);
            }
            else if (auto *stack = qobject_cast<QStackedWidget *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("stack"));
                value.insert(QStringLiteral("index"), stack->currentIndex());
            }
            else if (auto *tabs = qobject_cast<QTabWidget *>(widget))
            {
                value.insert(QStringLiteral("kind"), QStringLiteral("tabs"));
                value.insert(QStringLiteral("index"), tabs->currentIndex());
            }
            if (!value.isEmpty())
            {
                captured.insert(widget);
                state_->ui_test_widget_states_.push_back({widget, value});
            }
        }
    }
}

void MainWindow::restoreUiTestWidgetState()
{
    for (QWidget *window : QApplication::topLevelWidgets())
    {
        const bool existed = std::any_of(
            state_->ui_test_existing_top_levels_.cbegin(),
            state_->ui_test_existing_top_levels_.cend(),
            [window](const QPointer<QWidget>& saved) { return saved.data() == window; });
        if (window && window != this && !existed)
        {
            window->close();
        }
    }

    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
    blockers.reserve(static_cast<std::size_t>(state_->ui_test_widget_states_.size()));
    for (const auto& entry : state_->ui_test_widget_states_)
    {
        if (entry.widget)
        {
            blockers.push_back(std::make_unique<QSignalBlocker>(entry.widget.data()));
        }
    }

    for (const auto& entry : state_->ui_test_widget_states_)
    {
        QWidget *widget = entry.widget.data();
        if (!widget)
        {
            continue;
        }
        const QString kind = entry.state.value(QStringLiteral("kind")).toString();
        if (kind == QStringLiteral("window"))
        {
            widget->restoreGeometry(entry.state.value(QStringLiteral("geometry")).toByteArray());
            widget->setVisible(entry.state.value(QStringLiteral("visible")).toBool());
        }
        else if (auto *combo = qobject_cast<QComboBox *>(widget); kind == QStringLiteral("combo") && combo)
        {
            combo->clear();
            const QVariantList items = entry.state.value(QStringLiteral("items")).toList();
            for (const QVariant& itemValue : items)
            {
                const QVariantMap item = itemValue.toMap();
                const QVariantMap roles = item.value(QStringLiteral("roles")).toMap();
                combo->addItem(item.value(QStringLiteral("icon")).value<QIcon>(),
                               item.value(QStringLiteral("text")).toString());
                const int index = combo->count() - 1;
                for (auto it = roles.cbegin(); it != roles.cend(); ++it)
                {
                    combo->setItemData(index, it.value(), it.key().toInt());
                }
                if (auto *model = qobject_cast<QStandardItemModel *>(combo->model()))
                {
                    if (QStandardItem *standardItem = model->item(index))
                    {
                        standardItem->setFlags(static_cast<Qt::ItemFlags>(item.value(QStringLiteral("flags")).toInt()));
                    }
                }
            }
            const int index = entry.state.value(QStringLiteral("index")).toInt();
            combo->setCurrentIndex(index >= -1 && index < combo->count() ? index : -1);
            if (combo->isEditable()) combo->setEditText(entry.state.value(QStringLiteral("text")).toString());
        }
        else if (auto *edit = qobject_cast<QLineEdit *>(widget); kind == QStringLiteral("line-edit") && edit)
        {
            edit->setText(entry.state.value(QStringLiteral("text")).toString());
        }
        else if (auto *dateTime = qobject_cast<QDateTimeEdit *>(widget); kind == QStringLiteral("date-time") && dateTime)
        {
            dateTime->setDateTime(entry.state.value(QStringLiteral("value")).toDateTime());
        }
        else if (auto *spin = qobject_cast<QSpinBox *>(widget); kind == QStringLiteral("spin") && spin)
        {
            spin->setValue(entry.state.value(QStringLiteral("value")).toInt());
        }
        else if (auto *doubleSpin = qobject_cast<QDoubleSpinBox *>(widget); kind == QStringLiteral("double-spin") && doubleSpin)
        {
            doubleSpin->setValue(entry.state.value(QStringLiteral("value")).toDouble());
        }
        else if (auto *button = qobject_cast<QAbstractButton *>(widget); kind == QStringLiteral("button") && button)
        {
            button->setChecked(entry.state.value(QStringLiteral("checked")).toBool());
        }
        else if (auto *slider = qobject_cast<QAbstractSlider *>(widget); kind == QStringLiteral("slider") && slider)
        {
            slider->setValue(entry.state.value(QStringLiteral("value")).toInt());
        }
        else if (auto *splitter = qobject_cast<QSplitter *>(widget); kind == QStringLiteral("splitter") && splitter)
        {
            QList<int> sizes;
            for (const QVariant& size : entry.state.value(QStringLiteral("sizes")).toList()) sizes.push_back(size.toInt());
            splitter->setSizes(sizes);
        }
        else if (auto *stack = qobject_cast<QStackedWidget *>(widget); kind == QStringLiteral("stack") && stack)
        {
            stack->setCurrentIndex(entry.state.value(QStringLiteral("index")).toInt());
        }
        else if (auto *tabs = qobject_cast<QTabWidget *>(widget); kind == QStringLiteral("tabs") && tabs)
        {
            tabs->setCurrentIndex(entry.state.value(QStringLiteral("index")).toInt());
        }
    }
    state_->ui_test_existing_top_levels_.clear();
    state_->ui_test_widget_states_.clear();
}

bool MainWindow::isUiTestMode() const
{
    return state_->ui_test_mode_enabled_;
}

bool MainWindow::canEnterUiTestMode(QString *reason) const
{
    const bool busy = state_->is_connected_ ||
        (state_->motion_page_ && (state_->motion_page_->session()->state().connected || state_->motion_page_->session()->state().busy)) ||
        state_->connection_attempt_in_progress_ ||
        state_->port_detection_in_progress_ ||
        state_->epsilon_reconfigure_in_progress_ ||
        anyCollectorRunning() ||
        (state_->tcp_wave_panel_ &&
         (state_->tcp_wave_panel_->isConnected() || state_->tcp_wave_panel_->isConnecting())) ||
        (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()) ||
        (state_->recording_service_ && state_->recording_service_->isSessionOpen()) ||
        (state_->recording_schedule_controller_ && state_->recording_schedule_controller_->isActive()) ||
        state_->rtk_service_running_ ||
        (state_->rtk_config_dialog_ && state_->rtk_config_dialog_->hasActiveExternalOperation());
    if (busy && reason)
    {
        *reason = state_->is_english_
            ? QStringLiteral("Disconnect devices and stop recording, RTK, detection, and background tasks before entering UI Test Mode.")
            : QStringLiteral("进入界面测试模式前，请断开全部设备并停止记录、RTK、自动识别和后台任务。");
    }
    return !busy;
}

void MainWindow::setRemoteSimulationEnabled(QAction *action, bool enabled)
{
    auto *running = action->findChild<QProcess *>("remoteSimulationProcess");
    if (!enabled) {
        if (running) {
            action->setEnabled(false);
            // Closing the private control connection requests an orderly SkyCore shutdown.
            delete running->findChild<QLocalServer *>();
        }
        return;
    }

    const auto report = [this, action](const QString& message) {
        const QSignalBlocker blocker(action);
        action->setChecked(false);
        logFpgaDiagnostic(message);
        statusBar()->showMessage(message, 8000);
    };
    if (isUiTestMode()) setUiTestModeEnabled(false);
    if (state_->virtual_fpga_port_ || !canEnterUiTestMode(nullptr) || state_->fpga_busy_ ||
        state_->fpga_connected_ || state_->fpga_replaying_) {
        report(state_->is_english_ ? tr("Disconnect active devices and stop recording before starting remote simulation.")
                                   : QStringLiteral("请先断开已连接的设备并停止记录，再开启远程模拟。"));
        return;
    }
    auto *process = new QProcess(action);
    process->setObjectName("remoteSimulationProcess");
    auto *control = new QLocalServer(process);
    control->setSocketOptions(QLocalServer::UserAccessOption);
    if (!control->listen("VaporView-sim-" + QUuid::createUuid().toString(QUuid::WithoutBraces))) {
        report(control->errorString());
        delete process;
        return;
    }
    const int port = state_->remote_sky_link_config_.tcpPort;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("VAPORVIEW_SIMULATION_OWNER", control->serverName());
    process->setProcessEnvironment(env);
    QString program = QCoreApplication::applicationDirPath() + "/VaporViewSkyCore";
    QStringList args{"--fpga-simulate-data", "--telemetry-transport", "tcp", "--telemetry-host",
                     "127.0.0.1", "--telemetry-tcp-port", QString::number(port), "--no-ipc"};
#ifdef Q_OS_WIN
    program += ".exe";
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *launch) {
        launch->flags = (launch->flags & ~CREATE_NO_WINDOW) | CREATE_NEW_CONSOLE;
        launch->startupInfo->dwFlags &= ~(STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW);
    });
#else
    args.prepend(program);
    args.prepend("-e");
    program = "xterm";
#endif
    auto *deadline = new QTimer(process);
    deadline->setSingleShot(true);
    connect(deadline, &QTimer::timeout, process, [process, report, this] {
        report(state_->is_english_ ? tr("SkyCore startup timed out.") : QStringLiteral("SkyCore 启动超时。"));
        process->kill();
    });
    connect(control, &QLocalServer::newConnection, this, [this, action, control, deadline, port] {
        auto *owner = control->nextPendingConnection();
        if (!owner || !action->isChecked()) return;
        owner->setParent(control);
        control->close();
        deadline->stop();
        requestSourceModeSelection(true);
        if (!isRemoteSkyMode() || isUiTestMode() || !canEnterUiTestMode(nullptr)) {
            action->setChecked(false);
            return;
        }
        state_->remote_sky_link_config_.transport = VaporView::TelemetryTransportType::Tcp;
        state_->remote_sky_link_config_.tcpHost = QStringLiteral("127.0.0.1");
        state_->remote_sky_link_config_.tcpPort = port;
        refreshDeviceConfigUiFromRemoteSkyLinkModel();
        saveRememberedInputState();
        openRemoteSkyLink();
        state_->remote_connect_devices_pending_ = state_->connection_attempt_in_progress_;
    });
    connect(process, &QProcess::errorOccurred, this, [process, action, report](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        report(process->errorString());
        action->setEnabled(true);
        process->deleteLater();
    });
    connect(process, &QProcess::finished, this, [this, action, process, report](int code) {
        if (code && action->isChecked())
            report((state_->is_english_ ? tr("SkyCore exited with code %1. Check the telemetry port.")
                                        : QStringLiteral("SkyCore 已退出（代码 %1），请检查数传端口。")).arg(code));
        const QSignalBlocker blocker(action);
        action->setChecked(false);
        action->setEnabled(true);
        process->deleteLater();
    });
    deadline->start(15000);
    process->start(program, args);
}

void MainWindow::onUiTestModeTriggered(bool enabled)
{
    setUiTestModeEnabled(enabled);
}

void MainWindow::onUiTestScenarioTriggered(QAction *action)
{
    if (!action || !isUiTestMode())
    {
        return;
    }
    setUiTestScenario(static_cast<UiTestScenario>(action->data().toInt()));
}

void MainWindow::setUiTestModeEnabled(bool enabled)
{
    if (state_->virtual_fpga_port_) return;
    if (!enabled) {
        state_->fpga_home_connect_queue_.clear();
        state_->fpga_home_action_device_=VaporView::SkyDeviceId::All;
        state_->fpga_home_action_started_=false;
        state_->fpga_home_raw_start_pending_=false;
    }
    if (enabled == state_->ui_test_mode_enabled_)
    {
        updateUiTestModeUi();
        return;
    }

    if (enabled)
    {
        QString reason;
        if (!canEnterUiTestMode(&reason))
        {
            if (state_->ui_test_mode_action_)
            {
                const QSignalBlocker blocker(state_->ui_test_mode_action_);
                state_->ui_test_mode_action_->setChecked(false);
            }
            QMessageBox::information(
                this,
                state_->is_english_ ? QStringLiteral("UI Test Mode") : QStringLiteral("界面测试模式"),
                reason);
            return;
        }

        VaporView::setSettingsWritesSuspended(true);
        state_->ui_test_saved_page_index_ = state_->main_page_stack_
            ? state_->main_page_stack_->currentIndex() : 0;
        state_->ui_test_saved_sidebar_width_ = currentAppSidebarWidth();
        state_->ui_test_saved_font_scale_percent_ = state_->font_scale_percent_;
        state_->ui_test_saved_dark_theme_enabled_ = state_->dark_theme_enabled_;
        state_->ui_test_saved_local_sensor_transport_path_ =
            state_->local_device_config_.sensorTransportPath;
        state_->ui_test_saved_remote_sensor_transport_path_ =
            state_->remote_config_session_.desired.sensor_transport_path;
        state_->ui_test_saved_recording_directory_ = state_->recording_directory_;
        state_->ui_test_session_viewer_existed_ = state_->session_viewer_window_ != nullptr;
#ifdef VAPORVIEW_HAS_OSGEARTH
        state_->ui_test_map3d_window_existed_ =
            state_->map3d_controller_ && state_->map3d_controller_->window() != nullptr;
#endif
        captureUiTestWidgetState();
        state_->ui_test_started_ms_ = QDateTime::currentMSecsSinceEpoch();
        state_->ui_test_connection_in_progress_ = false;
        resetUiTestRecording();
        startOrResumeUiTestRecording();
        state_->ui_test_model_->reset(0);
        state_->local_device_config_.sensorTransportPath =
            VaporView::SensorTransportPath::FpgaRelay;
        state_->remote_config_session_.desired.sensor_transport_path =
            VaporView::SensorTransportPath::FpgaRelay;
        if (state_->device_config_.sensor_transport_path_combo)
        {
            const QSignalBlocker blocker(state_->device_config_.sensor_transport_path_combo);
            const int index = state_->device_config_.sensor_transport_path_combo->findData(
                VaporView::sensorTransportPathToString(VaporView::SensorTransportPath::FpgaRelay));
            state_->device_config_.sensor_transport_path_combo->setCurrentIndex(index >= 0 ? index : 1);
        }
        state_->ui_test_mode_enabled_ = true;
        if (state_->motion_page_) state_->motion_page_->setUiTestMode(true);
        configureGatewayRuntime();
        state_->gateway_action_->setEnabled(false);
        state_->ui_test_epsilon_operation_pending_ = false;
        if (state_->tcp_wave_panel_)
        {
            state_->tcp_wave_panel_->setUiTestMode(true);
        }
        if (state_->rtk_config_dialog_)
        {
            state_->rtk_config_dialog_->setUiTestMode(true);
        }
        if (state_->session_viewer_window_)
        {
            state_->session_viewer_window_->setUiTestMode(true);
        }
#ifdef VAPORVIEW_HAS_OSGEARTH
        if (state_->map3d_controller_)
        {
            state_->map3d_controller_->setUiTestMode(true);
        }
#endif

        const QStringList testPorts{
            QStringLiteral("UI-TEST-EPSILON"),
            QStringLiteral("UI-TEST-GNSS"),
            QStringLiteral("UI-TEST-IMU"),
            QStringLiteral("UI-TEST-PTB"),
            QStringLiteral("UI-TEST-HC2A"),
            QStringLiteral("UI-TEST-LIDAR"),
            QStringLiteral("UI-TEST-TEC103"),
            QStringLiteral("UI-TEST-SKY"),
            QStringLiteral("UI-TEST-AI8")
        };
        const QList<QComboBox *> portCombos{
            state_->device_config_.epsilon_port_combo,
            state_->gnss_port_combo_, state_->imu_port_combo_,
            state_->device_config_.ptb_port_combo,
            state_->device_config_.hc2a_port_combo,
            state_->device_config_.lidar_port_combo,
            state_->device_config_.temperature_port_combo,
            state_->device_config_.sky_telemetry_port_combo
        };
        for (int index = 0; index < portCombos.size(); ++index)
        {
            if (portCombos[index])
            {
                refreshLocalSerialPortComboOptions(portCombos[index], testPorts, testPorts[index]);
                setLocalSerialPortComboText(portCombos[index], testPorts[index]);
            }
        }
        refreshLocalSerialPortComboOptions(
            state_->device_config_.ai8_temperature_port_combo,
            testPorts,
            QStringLiteral("UI-TEST-AI8"));
        applyComboText(state_->device_config_.ai8_temperature_baud_combo,
                       QStringLiteral("19200"));
        applyComboText(state_->device_config_.ai8_temperature_rate_combo,
                       QStringLiteral("5"));
        refreshAi8TemperatureTitlePortOptions(testPorts, QStringLiteral("UI-TEST-AI8"));
        updateLocalDeviceConfigFromUi();
        // When test mode is entered while the Device Configuration page is
        // already visible, load the in-memory Remote Sky fixture immediately.
        // Otherwise the remote field-state guard still sees an unloaded
        // SkyConfig until the user changes pages and the page-sync callback
        // happens to run.
        if (isRemoteSkyMode())
        {
            requestRemoteSkyConfigIfAvailable(false);
        }
        updateUiTestModeUi();
        updateConnectionStatus(false);
        applyUiTestSnapshot();
        openUiTestSourceWindow();
        publishUiTestEvent(QStringLiteral("ui_test_mode_enabled"),
                           state_->is_english_
                               ? QStringLiteral("UI Test Mode enabled; device, recording, and settings operations are simulated in memory. RTK mountpoint detection and Test Connection may access the NTRIP network with sandbox settings.")
                               : QStringLiteral("界面测试模式已开启；设备、记录和设置操作仅在内存中模拟；RTK“检测挂载点”和“测试连接”可使用沙箱配置访问 NTRIP 网络。"));
        return;
    }

    if (state_->session_replay_) {
        state_->device_panel_coordinator_->clearTemperatureHistory();
        state_->ai8_temperature_controller_panel_->clearTemperatureHistory();
    }
    delete state_->ui_test_source_window_;
    state_->ui_test_source_window_ = nullptr;
    state_->session_replay_ = false;
    if (state_->recording_schedule_controller_ && state_->recording_schedule_controller_->isActive())
    {
        state_->recording_schedule_controller_->cancel();
    }
    if (state_->epsilon_reconfigure_in_progress_)
    {
        stopEpsilonReconfigureProgress();
        state_->epsilon_reconfigure_in_progress_ = false;
    }
    state_->ui_test_connection_in_progress_ = false;
    resetUiTestRecording();
    if (state_->motion_page_) state_->motion_page_->setUiTestMode(false);
    state_->home_motion_action_spinner_until_ms_ = 0;
    state_->ui_test_mode_enabled_ = false;
    configureGatewayRuntime();
    state_->gateway_action_->setEnabled(true);
    state_->ui_test_epsilon_operation_pending_ = false;
    if (state_->epsilon_config_panel_) state_->epsilon_config_panel_->invalidateSettings();
    ++state_->ui_test_epsilon_operation_generation_;
    state_->ui_test_model_->reset();
    if (state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setUiTestMode(false);
    }
    if (state_->rtk_config_dialog_)
    {
        state_->rtk_config_dialog_->setUiTestMode(false);
    }
    if (state_->session_viewer_window_ && !state_->ui_test_session_viewer_existed_)
    {
        state_->session_viewer_window_->close();
        delete state_->session_viewer_window_;
        state_->session_viewer_window_ = nullptr;
    }
    else if (state_->session_viewer_window_)
    {
        state_->session_viewer_window_->setUiTestMode(false);
    }
#ifdef VAPORVIEW_HAS_OSGEARTH
    if (state_->map3d_controller_)
    {
        state_->map3d_controller_->setUiTestMode(false);
        if (!state_->ui_test_map3d_window_existed_)
        {
            state_->map3d_controller_->close();
        }
    }
#endif

    loadRememberedInputState();
    state_->local_device_config_.sensorTransportPath =
        state_->ui_test_saved_local_sensor_transport_path_;
    state_->remote_config_session_.desired.sensor_transport_path =
        state_->ui_test_saved_remote_sensor_transport_path_;
    refreshDeviceConfigUiFromLocalModel();
    if (isRemoteSkyMode())
    {
        setRemoteSkyConfigUi(state_->remote_config_session_.desired);
    }
    state_->recording_directory_ = state_->ui_test_saved_recording_directory_;
    if (state_->font_scale_percent_ != state_->ui_test_saved_font_scale_percent_)
    {
        setFontScale(state_->ui_test_saved_font_scale_percent_);
    }
    if (state_->dark_theme_enabled_ != state_->ui_test_saved_dark_theme_enabled_)
    {
        state_->dark_theme_enabled_ = state_->ui_test_saved_dark_theme_enabled_;
        if (qApp)
        {
            qApp->setProperty(kAppDarkThemeProperty, state_->dark_theme_enabled_);
        }
        applyStyleConfiguration();
    }
    setAppSidebarWidth(state_->ui_test_saved_sidebar_width_);
    if (state_->main_page_stack_)
    {
        const QSignalBlocker blocker(state_->main_page_stack_);
        state_->main_page_stack_->setCurrentIndex(state_->ui_test_saved_page_index_);
    }
    restoreUiTestWidgetState();
    updateSidebarNavIcons();
    state_->current_epsilon_ = VaporView::EpsilonData();
    state_->current_gnss_ = VaporView::GnssData();
    state_->current_imu_ = VaporView::ImuData();
    state_->current_ptb_ = VaporView::PtbData();
    state_->current_hc2a_ = VaporView::Hc2aData();
    state_->current_lidar_ = VaporView::LidarData();
    state_->current_temperature_controller_ = VaporView::TemperatureControllerData();
    state_->fpga_ai8_ui_dirty_ = state_->fpga_rd105_ui_dirty_ = false;
    if (state_->fpga_page_)
    {
        state_->fpga_page_->setUiTestState(false);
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
    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateAllData(
            state_->current_epsilon_, state_->current_gnss_, 0,
            state_->current_imu_, 0, state_->current_ptb_, state_->current_hc2a_,
            state_->current_lidar_, state_->current_temperature_controller_);
        state_->device_panel_coordinator_->clearRates();
    }
    updateUiTestModeUi();
    updateConnectionStatus(false);
    VaporView::setSettingsWritesSuspended(false);
    publishUiTestEvent(QStringLiteral("ui_test_mode_disabled"),
                       state_->is_english_ ? QStringLiteral("UI Test Mode disabled")
                                           : QStringLiteral("界面测试模式已关闭"));
}

void MainWindow::setUiTestScenario(UiTestScenario scenario)
{
    if (!isUiTestMode())
    {
        return;
    }
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_;
    state_->ui_test_model_->setScenario(scenario, elapsed);
    state_->ui_test_epsilon_operation_pending_ = false;
    ++state_->ui_test_epsilon_operation_generation_;
    state_->epsilon_settings_target_.clear();
    updateUiTestModeUi();
    const QString name = scenario == UiTestScenario::Normal
        ? (state_->is_english_ ? QStringLiteral("Normal operation") : QStringLiteral("正常运行"))
        : scenario == UiTestScenario::PartialFailure
            ? (state_->is_english_ ? QStringLiteral("Partial device failure") : QStringLiteral("部分设备异常"))
            : (state_->is_english_ ? QStringLiteral("Data stalled") : QStringLiteral("数据停更"));
    const QString scenarioCode = scenario == UiTestScenario::Normal
        ? QStringLiteral("normal")
        : scenario == UiTestScenario::PartialFailure
            ? QStringLiteral("partial_failure")
            : QStringLiteral("data_stalled");
    publishUiTestEvent(QStringLiteral("ui_test_scenario_selected"),
                       (state_->is_english_ ? QStringLiteral("Scenario: %1") : QStringLiteral("场景：%1")).arg(name),
                       {{QStringLiteral("scenario"), scenarioCode}});
    applyUiTestSnapshot();
}

void MainWindow::updateUiTestModeUi()
{
    if (state_->ui_test_mode_action_)
    {
        const QSignalBlocker blocker(state_->ui_test_mode_action_);
        state_->ui_test_mode_action_->setChecked(state_->ui_test_mode_enabled_);
    }
    if (QMenu *scenarioMenu = findChild<QMenu *>(QStringLiteral("uiTestScenarioMenu")))
    {
        scenarioMenu->setEnabled(state_->ui_test_mode_enabled_ && !state_->session_replay_);
    }
    const UiTestScenario scenario = state_->ui_test_model_->scenario();
    for (QAction *action : {state_->ui_test_normal_action_,
                            state_->ui_test_partial_failure_action_,
                            state_->ui_test_stalled_action_})
    {
        if (action)
        {
            const QSignalBlocker blocker(action);
            action->setChecked(action->data().toInt() == static_cast<int>(scenario));
        }
    }
    if (state_->ui_test_mode_badge_)
    {
        state_->ui_test_mode_badge_->setVisible(state_->ui_test_mode_enabled_);
    }
    discardTitleApplicationMenuPanel();
    updateCustomTitleBarTexts();
}

bool MainWindow::runUiTestEpsilonOperation(const QString& operation, std::function<QString()> completion, int delayMs)
{
    if (!isUiTestMode() || isFpgaRelayPath()) return false;
    auto *panel = state_->epsilon_config_panel_;
    if (!panel) return true;
    if (state_->ui_test_epsilon_operation_pending_ ||
        state_->ui_test_model_->deviceState(VaporView::SkyDeviceId::Epsilon) != VaporView::DeviceState::Connected ||
        state_->ui_test_model_->scenario() == UiTestScenario::DataStalled)
    {
        panel->setSettingsError(state_->is_english_
            ? QStringLiteral("UI test: simulated device unavailable or busy.")
            : QStringLiteral("界面测试：模拟设备未连接、数据停更或正在操作。"));
        return true;
    }
    state_->ui_test_epsilon_operation_pending_ = true;
    panel->setSettingsOperationPending(true);
    panel->setSettingsStatus(state_->is_english_
        ? QStringLiteral("UI test: simulating a device operation…")
        : QStringLiteral("界面测试：正在模拟设备操作…"));
    updateDeviceConfigState();
    const auto generation = ++state_->ui_test_epsilon_operation_generation_;
    QTimer::singleShot(delayMs, this, [this, generation, operation, completion]() {
        if (!isUiTestMode() || generation != state_->ui_test_epsilon_operation_generation_ ||
            !state_->ui_test_epsilon_operation_pending_) return;
        state_->ui_test_epsilon_operation_pending_ = false;
        const QString error = completion();
        state_->epsilon_config_panel_->setSettingsOperationPending(false);
        updateDeviceConfigState();
        const QString message = error.isEmpty()
            ? (state_->is_english_ ? QStringLiteral("UI test: simulated operation completed in memory only.")
                                  : QStringLiteral("界面测试：模拟操作已完成，仅更新内存。"))
            : QStringLiteral("UI test: %1").arg(error);
        if (error.isEmpty()) state_->epsilon_config_panel_->setSettingsStatus(message);
        else state_->epsilon_config_panel_->setSettingsError(message);
        publishUiTestEvent(QStringLiteral("ui_test_epsilon_settings_operation_completed"), message,
            {{QStringLiteral("operation"), operation}, {QStringLiteral("success"), error.isEmpty()}});
    });
    return true;
}

void MainWindow::applyUiTestSnapshot()
{
    if (!isUiTestMode() || state_->session_replay_ || !state_->ui_test_model_)
    {
        return;
    }
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_;
    if (state_->motion_page_) state_->motion_page_->session()->setUiTestScenario(
        state_->ui_test_model_->scenario() == UiTestScenario::PartialFailure,
        state_->ui_test_model_->scenario() == UiTestScenario::DataStalled);
    if(isFpgaRelayPath()) {
        const auto scenario=state_->ui_test_model_->scenario();
        state_->fpga_page_->setUiTestState(true,scenario==UiTestScenario::DataStalled,
            scenario==UiTestScenario::PartialFailure,elapsed,VaporView::SensorTransportPath::FpgaRelay);
        if(state_->device_panel_coordinator_) {
            state_->device_panel_coordinator_->updateEnvironmentData(state_->current_epsilon_,state_->current_ptb_,state_->current_hc2a_,state_->current_lidar_);
            DevicePanelRates rates;rates.epsilonHz=state_->fpga_sensor_rates_.value(0x42);rates.ptbHz=state_->fpga_sensor_rates_.value(0x40);
            rates.hc2aHz=state_->fpga_sensor_rates_.value(0x41);rates.lidarHz=state_->fpga_sensor_rates_.value(0x45);
            state_->device_panel_coordinator_->updateRates(rates);
        }
        if(state_->epsilon_config_panel_)state_->epsilon_config_panel_->setLivePacketRates(state_->current_epsilon_);
        updateEnvironmentStatusIcons(state_->current_lidar_.valid,state_->current_ptb_.valid,state_->current_hc2a_.valid);
        updateRemoteTelemetrySummaryLabel();updateHomeDeviceStatusCapsules();updateRecordingStatusLabel();
        return;
    }
    auto snapshot = state_->ui_test_model_->snapshot(elapsed);
    state_->current_epsilon_ = snapshot.epsilon;
    state_->current_gnss_ = snapshot.gnss;
    state_->current_imu_ = snapshot.imu;
    state_->current_ptb_ = snapshot.ptb;
    state_->current_hc2a_ = snapshot.hc2a;
    state_->current_lidar_ = snapshot.lidar;
    state_->current_temperature_controller_ = snapshot.temperature;
    if (state_->ai8_temperature_controller_panel_)
    {
        const QString detail = snapshot.ai8Temperature.valid
            ? QStringLiteral("UI-TEST-AI8 @ 19200")
            : snapshot.ai8Temperature.errorMessage;
        state_->ai8_temperature_controller_panel_->setBackendConnected(
            snapshot.ai8Temperature.valid, detail);
        state_->ai8_temperature_controller_panel_->applyLiveData(snapshot.ai8Temperature);
    }
    if (state_->ai8_temperature_overview_panel_)
    {
        state_->ai8_temperature_overview_panel_->applyLiveData(snapshot.ai8Temperature);
    }
    if (state_->device_panel_coordinator_)
    {
        state_->device_panel_coordinator_->updateAllData(
            snapshot.epsilon, snapshot.gnss, static_cast<quint64>(elapsed) * 1000,
            snapshot.imu, static_cast<quint64>(elapsed) * 1000,
            snapshot.ptb, snapshot.hc2a, snapshot.lidar, snapshot.temperature);
        DevicePanelRates rates;
        rates.epsilonHz = snapshot.epsilonRateHz;
        rates.gnssHz = snapshot.gnssRateHz;
        rates.imuHz = snapshot.imuRateHz;
        rates.ptbHz = snapshot.ptbRateHz;
        rates.hc2aHz = snapshot.hc2aRateHz;
        rates.lidarHz = snapshot.lidarRateHz;
        rates.temperatureHz = snapshot.temperatureRateHz;
        state_->device_panel_coordinator_->updateRates(rates);
    }
    if (state_->epsilon_config_panel_)
    {
        state_->epsilon_config_panel_->setLivePacketRates(snapshot.epsilon);
    }
    updateEnvironmentStatusIcons(snapshot.lidar.valid, snapshot.ptb.valid, snapshot.hc2a.valid);
    if (state_->tcp_wave_panel_ && !snapshot.rawWaveform.isEmpty())
    {
        const quint64 timestampUs = static_cast<quint64>(std::max<qint64>(1, elapsed)) * 1000;
        state_->tcp_wave_panel_->injectRemoteRawSignalFrame(timestampUs, snapshot.rawWaveform);
        state_->tcp_wave_panel_->injectRemoteSecondHarmonicFrame(timestampUs, snapshot.harmonicWaveform);
        state_->tcp_wave_panel_->injectRemoteWaveformFeature(snapshot.waveformFeature);
    }
    if (state_->fpga_page_)
    {
        const auto scenario = state_->ui_test_model_->scenario();
        state_->fpga_page_->setUiTestState(
            true, snapshot.dataStalled || scenario == UiTestScenario::DataStalled,
            scenario == UiTestScenario::PartialFailure, elapsed,
            VaporView::SensorTransportPath::FpgaRelay);
    }
#ifdef VAPORVIEW_HAS_OSGEARTH
    if (snapshot.epsilon.valid)
    {
        maybeForwardMap3DSample(snapshot.epsilon,
            VaporView::Ground::Session::GroundRecordingService::currentTimestampUs());
    }
#endif
    updateRemoteTelemetrySummaryLabel();
    updateHomeDeviceStatusCapsules();
    updateDeviceConfigState();
    updateRecordingStatusLabel();
}

void MainWindow::publishUiTestEvent(const QString& event,
                                    const QString& message,
                                    QVariantMap fields)
{
    fields.insert(QStringLiteral("execution_path"), QStringLiteral("ui_test"));
    if (!fields.contains(QStringLiteral("ui_visibility")))
    {
        fields.insert(QStringLiteral("ui_visibility"), QStringLiteral("details"));
    }
    fields.insert(QStringLiteral("ui_message"), message);
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("ui.test"),
                     event,
                     QStringLiteral("界面测试日志已更新。"),
                     fields);
}
