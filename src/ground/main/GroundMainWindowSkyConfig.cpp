#include "ground/main/GroundMainWindowImplementation.h"
#include "ground/widgets/SerialPortComboSupport.h"
#include "BaudRateComboSupport.h"

#include <QJsonArray>
#include <QScrollBar>
#include <QTextCursor>
#include <utility>

namespace
{

constexpr int kRemoteConfigResultTimeoutMs = 30000;

QString selectText(bool english)
{
    return english ? QStringLiteral("-- Select --") : QStringLiteral("未选择");
}

QString numberText(double value)
{
    return qAbs(value - qRound64(value)) < 0.000001
        ? QString::number(static_cast<qint64>(qRound64(value)))
        : QString::number(value, 'f', 1);
}

VaporView::SkyConfig unloadedSkyConfig()
{
    VaporView::SkyConfig config = VaporView::SkyConfig::defaults();
    config.epsilon.enabled = false;
    config.epsilon.port.clear();
    config.ptb.enabled = false;
    config.ptb.port.clear();
    config.hc2a.enabled = false;
    config.hc2a.port.clear();
    config.lidar.enabled = false;
    config.lidar.port.clear();
    config.temperature_controller.enabled = false;
    config.temperature_controller.port.clear();
    config.tec103_remote.enabled = false;
    config.tec103_remote.port.clear();
    config.ai8_temperature_controller.enabled = false;
    config.ai8_temperature_controller.port.clear();
    return config;
}

bool validManualRemotePortText(const QString& text, bool english)
{
    const QString trimmed = text.trimmed();
    return !trimmed.isEmpty() &&
           !trimmed.startsWith(QStringLiteral("--")) &&
           trimmed != QStringLiteral("手动添加") &&
           trimmed != QStringLiteral("Add Port") &&
           trimmed != selectText(english);
}

void setJsonEditorTextPreservingViewport(QPlainTextEdit *editor, const QString& text)
{
    if (!editor || editor->toPlainText() == text)
    {
        return;
    }

    QScrollBar *verticalScrollBar = editor->verticalScrollBar();
    QScrollBar *horizontalScrollBar = editor->horizontalScrollBar();
    const int oldVerticalValue = verticalScrollBar ? verticalScrollBar->value() : 0;
    const int oldVerticalMaximum = verticalScrollBar ? verticalScrollBar->maximum() : 0;
    const int oldHorizontalValue = horizontalScrollBar ? horizontalScrollBar->value() : 0;
    const int oldHorizontalMaximum = horizontalScrollBar ? horizontalScrollBar->maximum() : 0;
    const bool wasAtVerticalEnd = oldVerticalMaximum > 0 && oldVerticalValue >= oldVerticalMaximum;
    const bool wasAtHorizontalEnd = oldHorizontalMaximum > 0 && oldHorizontalValue >= oldHorizontalMaximum;
    const QTextCursor oldCursor = editor->textCursor();

    const QSignalBlocker blocker(editor);
    editor->setPlainText(text);

    const int maxCursorPosition = std::max(0, editor->document()->characterCount() - 1);
    const int anchor = std::clamp(oldCursor.anchor(), 0, maxCursorPosition);
    const int position = std::clamp(oldCursor.position(), 0, maxCursorPosition);
    QTextCursor restoredCursor = editor->textCursor();
    restoredCursor.setPosition(anchor);
    restoredCursor.setPosition(position, QTextCursor::KeepAnchor);
    editor->setTextCursor(restoredCursor);

    if (verticalScrollBar)
    {
        const int value = wasAtVerticalEnd
            ? verticalScrollBar->maximum()
            : std::min(oldVerticalValue, verticalScrollBar->maximum());
        verticalScrollBar->setValue(std::max(0, value));
    }
    if (horizontalScrollBar)
    {
        const int value = wasAtHorizontalEnd
            ? horizontalScrollBar->maximum()
            : std::min(oldHorizontalValue, horizontalScrollBar->maximum());
        horizontalScrollBar->setValue(std::max(0, value));
    }
}

} // namespace

QString MainWindow::remoteSkySerialPortManualOptionText() const
{
    return state_->is_english_ ? QStringLiteral("Add Port") : QStringLiteral("手动添加");
}

bool MainWindow::isRemoteSkySerialPortManualOption(const QComboBox *combo, int index) const
{
    return combo &&
           index >= 0 &&
           index < combo->count() &&
           combo->itemData(index).toString() == QString::fromLatin1(kLocalSerialPortManualOptionData);
}

QString MainWindow::remoteSkySerialPortItemValue(const QComboBox *combo, int index) const
{
    if (!combo || index < 0 || index >= combo->count())
    {
        return QString();
    }
    const QString itemData = combo->itemData(index).toString().trimmed();
    if (!itemData.isEmpty() && itemData != QString::fromLatin1(kLocalSerialPortManualOptionData))
    {
        return itemData;
    }
    const QString text = combo->itemText(index).trimmed();
    return validManualRemotePortText(text, state_->is_english_) ? text : QString();
}

QString MainWindow::remoteSkySerialPortComboValue(const QComboBox *combo) const
{
    if (!combo || combo->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        return QString();
    }
    return remoteSkySerialPortItemValue(combo, combo->currentIndex());
}

void MainWindow::installRemoteSkySerialPortComboBehavior(QComboBox *combo)
{
    if (!combo)
    {
        return;
    }
    combo->setProperty(kRemoteSkySerialPortComboProperty, true);
    combo->setProperty(kLocalSerialPortComboProperty, false);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setEditable(false);
    VaporView::installSerialPortPopupDelegate(combo);
    if (combo->property(kRemoteSkySerialPortManualHandlerProperty).toBool())
    {
        return;
    }
    combo->setProperty(kRemoteSkySerialPortManualHandlerProperty, true);
    const auto beginManualEntryIfSelected = [this, combo](int index) {
        if (combo->property(kRemoteSkySerialPortManualEntryProperty).toBool() &&
            !isRemoteSkySerialPortManualOption(combo, index))
        {
            if (QLineEdit *edit = combo->lineEdit())
            {
                edit->setProperty(kRemoteSkySerialPortManualEntryProperty, false);
                edit->removeEventFilter(this);
            }
            combo->setProperty(kRemoteSkySerialPortManualEntryProperty, false);
            combo->setEditable(false);
        }
        if (isRemoteSkySerialPortManualOption(combo, index))
        {
            beginManualRemoteSkySerialPortEntry(combo);
            return;
        }
        combo->setProperty(kRemoteSkySerialPortManualPreviousTextProperty,
                           remoteSkySerialPortItemValue(combo, index));
    };
    connect(combo,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            beginManualEntryIfSelected);
    connect(combo,
            QOverload<int>::of(&QComboBox::activated),
            this,
            beginManualEntryIfSelected);
}

void MainWindow::refreshRemoteSkySerialPortComboOptions(QComboBox *combo, const QString& preferredText)
{
    if (!combo)
    {
        return;
    }
    if (combo->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        finishManualRemoteSkySerialPortEntry(combo, true);
    }
    installRemoteSkySerialPortComboBehavior(combo);
    const QString selectedValue = preferredText.isNull()
        ? remoteSkySerialPortComboValue(combo).trimmed()
        : preferredText.trimmed();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->setEditable(false);
    combo->addItem(selectText(state_->is_english_), QString());
    if (validManualRemotePortText(selectedValue, state_->is_english_))
    {
        combo->addItem(selectedValue, selectedValue);
    }
    combo->addItem(remoteSkySerialPortManualOptionText(), QString::fromLatin1(kLocalSerialPortManualOptionData));
    const int selectedIndex = selectedValue.isEmpty() ? 0 : combo->findData(selectedValue);
    combo->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
    combo->setProperty(kRemoteSkySerialPortManualPreviousTextProperty, selectedValue);
}

void MainWindow::setRemoteSkySerialPortComboText(QComboBox *combo, const QString& text)
{
    if (!combo)
    {
        return;
    }
    installRemoteSkySerialPortComboBehavior(combo);
    const QString trimmed = text.trimmed();
    const QSignalBlocker blocker(combo);
    int index = trimmed.isEmpty() ? 0 : combo->findData(trimmed);
    if (index < 0 && validManualRemotePortText(trimmed, state_->is_english_))
    {
        const int manualIndex = combo->findData(QString::fromLatin1(kLocalSerialPortManualOptionData));
        index = manualIndex >= 0 ? manualIndex : combo->count();
        combo->insertItem(index, trimmed, trimmed);
    }
    combo->setCurrentIndex(index >= 0 ? index : 0);
    combo->setProperty(kRemoteSkySerialPortManualPreviousTextProperty,
                       index >= 0 ? trimmed : QString());
}

void MainWindow::beginManualRemoteSkySerialPortEntry(QComboBox *combo)
{
    if (!combo ||
        !combo->property(kRemoteSkySerialPortComboProperty).toBool() ||
        combo->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        return;
    }
    QString previous = combo->property(kRemoteSkySerialPortManualPreviousTextProperty).toString();
    if (previous.isEmpty())
    {
        previous = remoteSkySerialPortComboValue(combo);
    }
    combo->setProperty(kRemoteSkySerialPortManualPreviousTextProperty, previous);
    combo->setProperty(kRemoteSkySerialPortManualEntryProperty, true);
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    if (QLineEdit *edit = combo->lineEdit())
    {
        edit->setProperty(kRemoteSkySerialPortManualEntryProperty, true);
        edit->setPlaceholderText(state_->is_english_ ? QStringLiteral("Enter...") : QStringLiteral("输入串口..."));
        edit->installEventFilter(this);
        edit->clear();
        edit->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::finishManualRemoteSkySerialPortEntry(QComboBox *combo, bool accept)
{
    if (!combo || !combo->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        return;
    }
    const QString previous = combo->property(kRemoteSkySerialPortManualPreviousTextProperty).toString();
    const QString entered = combo->lineEdit() ? combo->lineEdit()->text().trimmed() : combo->currentText().trimmed();
    combo->setProperty(kRemoteSkySerialPortManualEntryProperty, false);
    combo->setEditable(false);
    if (QLineEdit *edit = combo->lineEdit())
    {
        edit->setProperty(kRemoteSkySerialPortManualEntryProperty, false);
        edit->removeEventFilter(this);
    }
    setRemoteSkySerialPortComboText(
        combo,
        (accept && validManualRemotePortText(entered, state_->is_english_)) ? entered : previous);
    markRemoteSkyConfigDirty();
}

bool MainWindow::handleRemoteSkySerialPortManualEntryEvent(QObject *watched, QEvent *event)
{
    auto *edit = qobject_cast<QLineEdit *>(watched);
    if (!edit || !edit->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        return false;
    }
    auto *combo = qobject_cast<QComboBox *>(edit->parentWidget());
    if (!combo || !combo->property(kRemoteSkySerialPortManualEntryProperty).toBool())
    {
        return false;
    }
    if (event->type() == QEvent::KeyPress)
    {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter)
        {
            finishManualRemoteSkySerialPortEntry(combo, true);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Escape)
        {
            finishManualRemoteSkySerialPortEntry(combo, false);
            return true;
        }
    }
    else if (event->type() == QEvent::FocusOut)
    {
        QTimer::singleShot(0, this, [this, combo]() {
            finishManualRemoteSkySerialPortEntry(combo, true);
        });
    }
    return false;
}

void MainWindow::refreshRemoteSkySerialPortManualOptionTexts()
{
    for (QComboBox *combo : {state_->device_config_.epsilon_port_combo,
                             state_->device_config_.ptb_port_combo,
                             state_->device_config_.hc2a_port_combo,
                             state_->device_config_.lidar_port_combo,
                             state_->device_config_.temperature_port_combo,
                             state_->device_config_.tec_remote_port_combo,
                             state_->device_config_.ai8_temperature_port_combo})
    {
        if (!combo || !combo->property(kRemoteSkySerialPortComboProperty).toBool())
        {
            continue;
        }
        const QSignalBlocker blocker(combo);
        if (combo->count() > 0 && combo->itemData(0).toString().isEmpty())
        {
            combo->setItemText(0, selectText(state_->is_english_));
        }
        const int manualIndex = combo->findData(QString::fromLatin1(kLocalSerialPortManualOptionData));
        if (manualIndex >= 0)
        {
            combo->setItemText(manualIndex, remoteSkySerialPortManualOptionText());
        }
        if (combo->property(kRemoteSkySerialPortManualEntryProperty).toBool() && combo->lineEdit())
        {
            combo->lineEdit()->setPlaceholderText(state_->is_english_ ? QStringLiteral("Enter...") : QStringLiteral("输入串口..."));
        }
    }
}

void MainWindow::syncDeviceConfigPageForCurrentTarget()
{
    if (isRemoteSkyMode())
    {
        enterRemoteSkyDeviceConfigMode();
    }
    else
    {
        enterLocalDeviceConfigMode();
    }
}

void MainWindow::enterLocalDeviceConfigMode()
{
    for (QComboBox *combo : {state_->device_config_.epsilon_port_combo,
                             state_->device_config_.ptb_port_combo,
                             state_->device_config_.hc2a_port_combo,
                             state_->device_config_.lidar_port_combo,
                             state_->device_config_.temperature_port_combo,
                             state_->device_config_.tec_remote_port_combo,
                             state_->device_config_.ai8_temperature_port_combo})
    {
        if (combo)
        {
            installLocalSerialPortComboBehavior(combo);
        }
    }
    loadLocalDeviceEnabledState();
}

void MainWindow::enterRemoteSkyDeviceConfigMode()
{
    for (QComboBox *combo : {state_->device_config_.epsilon_port_combo,
                             state_->device_config_.ptb_port_combo,
                             state_->device_config_.hc2a_port_combo,
                             state_->device_config_.lidar_port_combo,
                             state_->device_config_.temperature_port_combo,
                             state_->device_config_.tec_remote_port_combo,
                             state_->device_config_.ai8_temperature_port_combo})
    {
        if (combo)
        {
            installRemoteSkySerialPortComboBehavior(combo);
        }
    }
    VaporView::SkyConfig config = state_->remote_config_session_.loaded
        ? state_->remote_config_session_.desired
        : unloadedSkyConfig();
    if (!state_->remote_config_session_.loaded)
    {
        config.sensor_transport_path = currentSensorTransportPath();
        QSettings settings = VaporView::applicationConfigSettings();
        settings.beginGroup(QStringLiteral("MainWindow"));
        auto rememberedBaud = [&settings](const QString& source, const QString& legacyKey) {
            const auto remembered = VaporView::parseSerialBaudRate(
                VaporView::Ground::MainSupport::rememberedSensorBaud(settings, source, legacyKey));
            if (remembered)
            {
                return *remembered;
            }
            return VaporView::parseSerialBaudRate(
                VaporView::Ground::MainSupport::sensorDefaultBaud(source)).value_or(9600);
        };
        config.ptb.source = QStringLiteral("ptb210");
        config.ptb.baud_rate = rememberedBaud(
            config.ptb.source, QStringLiteral("serial/ptb_baud"));
        config.hc2a.source = QStringLiteral("hc2a");
        config.hc2a.baud_rate = rememberedBaud(
            config.hc2a.source, QStringLiteral("serial/hc2a_baud"));
    }
    setRemoteSkyConfigUi(config);
    updateRemoteSkyConfigControlsState();
}

void MainWindow::setRemoteSkyConfigUi(const VaporView::SkyConfig& config)
{
    if (!state_->device_config_.page)
    {
        return;
    }
    state_->remote_sky_config_updating_ui_ = true;
    const auto finish = qScopeGuard([this]() {
        state_->remote_sky_config_updating_ui_ = false;
    });

    if (state_->device_config_.sensor_transport_path_combo)
    {
        const QSignalBlocker blocker(state_->device_config_.sensor_transport_path_combo);
        const int index = state_->device_config_.sensor_transport_path_combo->findData(
            VaporView::sensorTransportPathToString(config.sensor_transport_path));
        state_->device_config_.sensor_transport_path_combo->setCurrentIndex(index >= 0 ? index : 0);
    }

    auto setSerial = [this](QCheckBox *enabled,
                            QComboBox *port,
                            QComboBox *baud,
                            QComboBox *rate,
                            bool isEnabled,
                            const QString& portText,
                            int baudRate,
                            double frequency) {
        if (enabled)
        {
            const QSignalBlocker blocker(enabled);
            enabled->setChecked(isEnabled);
        }
        if (port)
        {
            refreshRemoteSkySerialPortComboOptions(port, portText);
        }
        auto setComboText = [](QComboBox *combo, const QString& text) {
            if (!combo)
            {
                return;
            }
            const QSignalBlocker blocker(combo);
            combo->setEditable(true);
            if (combo->findText(text) < 0)
            {
                combo->addItem(text, text);
            }
            combo->setCurrentText(text);
        };
        VaporView::setSerialBaudRateComboText(baud, QString::number(baudRate));
        setComboText(rate, numberText(frequency));
    };

    auto setComboData = [](QComboBox *combo, const QString& sourceValue) {
        if (!combo)
        {
            return;
        }
        const QSignalBlocker blocker(combo);
        const int index = combo->findData(sourceValue);
        combo->setCurrentIndex(index >= 0 ? index : 0);
        combo->setProperty(kSensorBaudSourceProperty, combo->currentData().toString());
    };
    setComboData(state_->device_config_.ptb_source_combo,
                 config.ptb.source.isEmpty() ? QStringLiteral("ptb210") : config.ptb.source);
    setComboData(state_->device_config_.hc2a_source_combo,
                 config.hc2a.source.isEmpty() ? QStringLiteral("hc2a") : config.hc2a.source);

    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.ptb_baud_combo,
        VaporView::pressureSensorBaudCapabilities(config.ptb.source),
        QString::number(config.ptb.baud_rate));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.hc2a_baud_combo,
        VaporView::humiditySensorBaudCapabilities(config.hc2a.source),
        QString::number(config.hc2a.baud_rate));

    setSerial(state_->device_config_.epsilon_enabled_check,
              state_->device_config_.epsilon_port_combo,
              state_->device_config_.epsilon_baud_combo,
              nullptr,
              config.epsilon.enabled,
              config.epsilon.port,
              config.epsilon.baud_rate,
              0.0);
    setDeviceConfigEpsilonPacketRates(config.epsilon.packet_rates);
    setSerial(state_->device_config_.ptb_enabled_check,
              state_->device_config_.ptb_port_combo,
              state_->device_config_.ptb_baud_combo,
              state_->device_config_.ptb_rate_combo,
              config.ptb.enabled,
              config.ptb.port,
              config.ptb.baud_rate,
              config.ptb.frequency_hz);
    setSerial(state_->device_config_.hc2a_enabled_check,
              state_->device_config_.hc2a_port_combo,
              state_->device_config_.hc2a_baud_combo,
              state_->device_config_.hc2a_rate_combo,
              config.hc2a.enabled,
              config.hc2a.port,
              config.hc2a.baud_rate,
              config.hc2a.frequency_hz);
    setSerial(state_->device_config_.lidar_enabled_check,
              state_->device_config_.lidar_port_combo,
              state_->device_config_.lidar_baud_combo,
              state_->device_config_.lidar_rate_combo,
              config.lidar.enabled,
              config.lidar.port,
              config.lidar.baud_rate,
              config.lidar.frequency_hz);
    setSerial(state_->device_config_.temperature_enabled_check,
              state_->device_config_.temperature_port_combo,
              state_->device_config_.temperature_baud_combo,
              state_->device_config_.temperature_rate_combo,
              config.temperature_controller.enabled,
              config.temperature_controller.port,
              config.temperature_controller.baud_rate,
              config.temperature_controller.frequency_hz);
    setSerial(state_->device_config_.tec_remote_enabled_check,
              state_->device_config_.tec_remote_port_combo,
              state_->device_config_.tec_remote_baud_combo,
              state_->device_config_.tec_remote_rate_combo,
              config.tec103_remote.enabled,
              config.tec103_remote.port,
              config.tec103_remote.baud_rate,
              config.tec103_remote.frequency_hz);
    setSerial(state_->device_config_.ai8_temperature_enabled_check,
              state_->device_config_.ai8_temperature_port_combo,
              state_->device_config_.ai8_temperature_baud_combo,
              state_->device_config_.ai8_temperature_rate_combo,
              config.ai8_temperature_controller.enabled,
              config.ai8_temperature_controller.port,
              config.ai8_temperature_controller.baud_rate,
              config.ai8_temperature_controller.frequency_hz);
    const QList<QPair<QSpinBox *, int>> intSpins = {
        {state_->device_config_.adcPreview.ratio, config.telemetry.adc_preview.downsample_ratio},
        {state_->device_config_.dliaPreview.ratio, config.telemetry.dlia_preview.downsample_ratio},
        {state_->device_config_.remote_sky_wave_downsample_spin, config.wave_tcp.downsample_ratio}
    };
    for (const auto& item : intSpins)
    {
        if (item.first)
        {
            const QSignalBlocker blocker(item.first);
            item.first->setValue(item.second);
        }
    }
    if (state_->device_config_.tcp_wave_enabled_check)
    {
        const QSignalBlocker blocker(state_->device_config_.tcp_wave_enabled_check);
        state_->device_config_.tcp_wave_enabled_check->setChecked(config.wave_tcp.enabled);
    }
    if (state_->device_config_.tcp_wave_host_edit)
        state_->device_config_.tcp_wave_host_edit->setText(config.wave_tcp.host);
    if (state_->device_config_.tcp_wave_port_spin)
        state_->device_config_.tcp_wave_port_spin->setValue(config.wave_tcp.port);
    if (isRemoteSkyMode() && state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setConnectionEndpoint(config.wave_tcp.host,
                                                       config.wave_tcp.port);
    }
    const QList<QPair<QDoubleSpinBox *, double>> doubleSpins = {
        {state_->device_config_.adcPreview.rate, config.telemetry.adc_preview.rate_hz},
        {state_->device_config_.dliaPreview.rate, config.telemetry.dlia_preview.rate_hz},
        {state_->device_config_.remote_sky_telemetry_basic_spin, config.telemetry.basic_rate_hz},
        {state_->device_config_.remote_sky_telemetry_feature_spin, config.telemetry.feature_rate_hz},
        {state_->device_config_.remote_sky_telemetry_waveform_spin, config.telemetry.waveform_rate_hz},
        {state_->device_config_.remote_sky_telemetry_heartbeat_spin, config.telemetry.heartbeat_rate_hz},
        {state_->device_config_.remote_sky_telemetry_status_spin, config.telemetry.status_rate_hz}
    };
    for (const auto& item : doubleSpins)
    {
        if (item.first)
        {
            const QSignalBlocker blocker(item.first);
            item.first->setValue(item.second);
        }
    }
    syncDeviceConfigNumericColumnFonts();
    for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
        const auto &row=it.value();const auto &bridge=it.key()==0x43?config.bmp390:config.sht45;
        setSerial(qobject_cast<QCheckBox*>(row[5]),qobject_cast<QComboBox*>(row[1]),qobject_cast<QComboBox*>(row[2]),
            qobject_cast<QComboBox*>(row[4]),bridge.enabled,bridge.port,bridge.baud_rate,bridge.frequency_hz);
    }
    if (state_->remote_sky_config_raw_mode_)
    {
        if (state_->device_config_.remote_sky_raw_json_edit)
        {
            setJsonEditorTextPreservingViewport(
                state_->device_config_.remote_sky_raw_json_edit,
                QJsonDocument(config.toJson()).toJson(QJsonDocument::Indented));
        }
    }
    QString validationError;
    remoteSkyConfigFromDeviceConfigUi(&validationError);
    setRemoteSkyConfigJsonValidation(validationError.isEmpty(), validationError);
    updateDeviceConfigState();
}

VaporView::SkyConfig MainWindow::remoteSkyConfigFromDeviceConfigUi(QString *errorMessage) const
{
    if (state_->remote_sky_config_raw_mode_ &&
        state_->device_config_.remote_sky_raw_json_edit)
    {
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(
            state_->device_config_.remote_sky_raw_json_edit->toPlainText().toUtf8(),
            &parseError);
        VaporView::SkyConfig config;
        if (parseError.error != QJsonParseError::NoError)
        {
            if (errorMessage)
            {
                *errorMessage = state_->is_english_
                    ? QStringLiteral("JSON parse error at offset %1: %2").arg(parseError.offset).arg(parseError.errorString())
                    : QStringLiteral("JSON 解析错误，位置 %1：%2").arg(parseError.offset).arg(parseError.errorString());
            }
            return state_->remote_config_session_.desired;
        }
        if (!document.isObject())
        {
            if (errorMessage)
            {
                *errorMessage = state_->is_english_
                    ? QStringLiteral("Sky config JSON root must be an object.")
                    : QStringLiteral("天空端配置 JSON 根节点必须是对象。");
            }
            return state_->remote_config_session_.desired;
        }
        if (!VaporView::SkyConfig::fromJson(document.object(), config, errorMessage))
        {
            return state_->remote_config_session_.desired;
        }
        return config;
    }

    VaporView::SkyConfig config = state_->remote_config_session_.loaded
        ? state_->remote_config_session_.desired
        : VaporView::SkyConfig::defaults();
    if (state_->device_config_.sensor_transport_path_combo)
    {
        VaporView::SensorTransportPath path = config.sensor_transport_path;
        if (VaporView::parseSensorTransportPath(
                state_->device_config_.sensor_transport_path_combo->currentData().toString(),
                path))
        {
            config.sensor_transport_path = path;
        }
    }
    auto readSerial = [this, errorMessage](const QString& deviceName,
                                           QCheckBox *enabled,
                                           QComboBox *port,
                                           QComboBox *baud,
                                           QComboBox *rate,
                                           VaporView::SerialDeviceConfig& target) {
        target.enabled = enabled ? enabled->isChecked() : target.enabled;
        target.port = remoteSkySerialPortComboValue(port);
        if (baud)
        {
            const auto baudRate = VaporView::serialBaudRateComboValue(baud);
            if (!baudRate)
            {
                if (errorMessage)
                {
                    *errorMessage = state_->is_english_
                        ? QStringLiteral("%1 baud rate must be a positive integer.").arg(deviceName)
                        : QStringLiteral("%1 波特率必须为正整数。").arg(deviceName);
                }
                return false;
            }
            target.baud_rate = *baudRate;
        }
        target.frequency_hz = rate ? rate->currentText().trimmed().toDouble() : target.frequency_hz;
        return true;
    };
    if (!isFpgaRelayPath()) {
        config.epsilon.enabled = state_->device_config_.epsilon_enabled_check
            ? state_->device_config_.epsilon_enabled_check->isChecked()
            : config.epsilon.enabled;
        config.epsilon.port = remoteSkySerialPortComboValue(state_->device_config_.epsilon_port_combo);
        if (state_->device_config_.epsilon_baud_combo)
        {
            const auto baudRate = VaporView::serialBaudRateComboValue(
                state_->device_config_.epsilon_baud_combo);
            if (!baudRate)
            {
                if (errorMessage)
                {
                    *errorMessage = state_->is_english_
                        ? QStringLiteral("EPSILON baud rate must be a positive integer.")
                        : QStringLiteral("EPSILON 波特率必须为正整数。");
                }
                return config;
            }
            config.epsilon.baud_rate = *baudRate;
        }
        config.epsilon.packet_rates = deviceConfigEpsilonPacketRates();
        if (!readSerial(QStringLiteral("PTB"),
                        state_->device_config_.ptb_enabled_check,
                        state_->device_config_.ptb_port_combo,
                        state_->device_config_.ptb_baud_combo,
                        state_->device_config_.ptb_rate_combo,
                        config.ptb) ||
            !readSerial(QStringLiteral("HC2A"),
                        state_->device_config_.hc2a_enabled_check,
                        state_->device_config_.hc2a_port_combo,
                        state_->device_config_.hc2a_baud_combo,
                        state_->device_config_.hc2a_rate_combo,
                        config.hc2a))
        {
            return config;
        }
        config.ptb.source = QStringLiteral("ptb210");
        config.hc2a.source = QStringLiteral("hc2a");
        for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
            const auto &row=it.value();auto &bridge=it.key()==0x43?config.bmp390:config.sht45;
            if(!readSerial(it.key()==0x43?QStringLiteral("BMP390"):QStringLiteral("SHT45"),
                qobject_cast<QCheckBox*>(row[5]),qobject_cast<QComboBox*>(row[1]),qobject_cast<QComboBox*>(row[2]),qobject_cast<QComboBox*>(row[4]),bridge))return config;
        }
        if (!readSerial(QStringLiteral("Lidar"),
                        state_->device_config_.lidar_enabled_check,
                        state_->device_config_.lidar_port_combo,
                        state_->device_config_.lidar_baud_combo,
                        state_->device_config_.lidar_rate_combo,
                        config.lidar))
        {
            return config;
        }
        VaporView::SerialDeviceConfig temperatureSerial;
        temperatureSerial.enabled = config.temperature_controller.enabled;
        temperatureSerial.port = config.temperature_controller.port;
        temperatureSerial.baud_rate = config.temperature_controller.baud_rate;
        temperatureSerial.frequency_hz = config.temperature_controller.frequency_hz;
        if (!readSerial(QStringLiteral("TEC103"),
                        state_->device_config_.temperature_enabled_check,
                        state_->device_config_.temperature_port_combo,
                        state_->device_config_.temperature_baud_combo,
                        state_->device_config_.temperature_rate_combo,
                        temperatureSerial))
        {
            return config;
        }
        config.temperature_controller.enabled = temperatureSerial.enabled;
        config.temperature_controller.port = temperatureSerial.port;
        config.temperature_controller.baud_rate = temperatureSerial.baud_rate;
        config.temperature_controller.frequency_hz = temperatureSerial.frequency_hz;
        VaporView::SerialDeviceConfig tecRemoteSerial;
        tecRemoteSerial.enabled = config.tec103_remote.enabled;
        tecRemoteSerial.port = config.tec103_remote.port;
        tecRemoteSerial.baud_rate = config.tec103_remote.baud_rate;
        tecRemoteSerial.frequency_hz = config.tec103_remote.frequency_hz;
        if (!readSerial(QStringLiteral("遥测 TEC103"),
                        state_->device_config_.tec_remote_enabled_check,
                        state_->device_config_.tec_remote_port_combo,
                        state_->device_config_.tec_remote_baud_combo,
                        state_->device_config_.tec_remote_rate_combo,
                        tecRemoteSerial))
        {
            return config;
        }
        config.tec103_remote.enabled = tecRemoteSerial.enabled;
        config.tec103_remote.port = tecRemoteSerial.port;
        config.tec103_remote.baud_rate = tecRemoteSerial.baud_rate;
        config.tec103_remote.frequency_hz = tecRemoteSerial.frequency_hz;
        VaporView::SerialDeviceConfig ai8TemperatureSerial;
        ai8TemperatureSerial.enabled = config.ai8_temperature_controller.enabled;
        ai8TemperatureSerial.port = config.ai8_temperature_controller.port;
        ai8TemperatureSerial.baud_rate = config.ai8_temperature_controller.baud_rate;
        ai8TemperatureSerial.frequency_hz = config.ai8_temperature_controller.frequency_hz;
        if (!readSerial(QStringLiteral("AI-8288"),
                        state_->device_config_.ai8_temperature_enabled_check,
                        state_->device_config_.ai8_temperature_port_combo,
                        state_->device_config_.ai8_temperature_baud_combo,
                        state_->device_config_.ai8_temperature_rate_combo,
                        ai8TemperatureSerial))
        {
            return config;
        }
        config.ai8_temperature_controller.enabled = ai8TemperatureSerial.enabled;
        config.ai8_temperature_controller.port = ai8TemperatureSerial.port;
        config.ai8_temperature_controller.baud_rate = ai8TemperatureSerial.baud_rate;
        config.ai8_temperature_controller.frequency_hz = ai8TemperatureSerial.frequency_hz;
        if (state_->ai8_temperature_controller_panel_)
        {
            config.ai8_temperature_controller.slave_address =
                state_->ai8_temperature_controller_panel_->currentPageData().global.address;
        }
    }
    if (state_->device_config_.tcp_wave_enabled_check) config.wave_tcp.enabled = state_->device_config_.tcp_wave_enabled_check->isChecked();
    if (state_->device_config_.tcp_wave_host_edit) config.wave_tcp.host = state_->device_config_.tcp_wave_host_edit->text().trimmed();
    if (state_->device_config_.tcp_wave_port_spin) config.wave_tcp.port = state_->device_config_.tcp_wave_port_spin->value();
    if (state_->device_config_.remote_sky_wave_downsample_spin) config.wave_tcp.downsample_ratio = state_->device_config_.remote_sky_wave_downsample_spin->value();
    if (state_->device_config_.adcPreview.ratio) config.telemetry.adc_preview = {
        state_->device_config_.adcPreview.ratio->value(), state_->device_config_.adcPreview.rate->value()};
    if (state_->device_config_.dliaPreview.ratio) config.telemetry.dlia_preview = {
        state_->device_config_.dliaPreview.ratio->value(), state_->device_config_.dliaPreview.rate->value()};
    if (state_->device_config_.remote_sky_telemetry_basic_spin) config.telemetry.basic_rate_hz = state_->device_config_.remote_sky_telemetry_basic_spin->value();
    if (state_->device_config_.remote_sky_telemetry_feature_spin) config.telemetry.feature_rate_hz = state_->device_config_.remote_sky_telemetry_feature_spin->value();
    if (state_->device_config_.remote_sky_telemetry_waveform_spin) config.telemetry.waveform_rate_hz = state_->device_config_.remote_sky_telemetry_waveform_spin->value();
    if (state_->device_config_.remote_sky_telemetry_heartbeat_spin) config.telemetry.heartbeat_rate_hz = state_->device_config_.remote_sky_telemetry_heartbeat_spin->value();
    if (state_->device_config_.remote_sky_telemetry_status_spin) config.telemetry.status_rate_hz = state_->device_config_.remote_sky_telemetry_status_spin->value();
    if (!config.validate(errorMessage))
    {
        return state_->remote_config_session_.desired;
    }
    return config;
}

void MainWindow::refreshRemoteSkyConfigRawFromVisual()
{
    if (!state_->device_config_.remote_sky_raw_json_edit)
    {
        return;
    }
    QString error;
    const VaporView::SkyConfig config = state_->remote_sky_config_raw_mode_
        ? state_->remote_config_session_.desired
        : remoteSkyConfigFromDeviceConfigUi(&error);
    setJsonEditorTextPreservingViewport(
        state_->device_config_.remote_sky_raw_json_edit,
        QJsonDocument(config.toJson()).toJson(QJsonDocument::Indented));
    QString validationError;
    remoteSkyConfigFromDeviceConfigUi(&validationError);
    setRemoteSkyConfigJsonValidation(validationError.isEmpty(), validationError);
}

bool MainWindow::applyRemoteSkyConfigRawToVisual(QString *errorMessage)
{
    const bool wasRaw = state_->remote_sky_config_raw_mode_;
    state_->remote_sky_config_raw_mode_ = true;
    const VaporView::SkyConfig config = remoteSkyConfigFromDeviceConfigUi(errorMessage);
    state_->remote_sky_config_raw_mode_ = wasRaw;
    if (errorMessage && !errorMessage->isEmpty())
    {
        return false;
    }
    state_->remote_config_session_.desired = config;
    setRemoteSkyConfigUi(config);
    return true;
}

void MainWindow::setRemoteSkyConfigJsonValidation(bool valid, const QString& errorMessage)
{
    auto *editor = dynamic_cast<VaporView::Ground::Widgets::JsonConfigEditor *>(
        state_->device_config_.remote_sky_raw_json_edit);
    if (!editor)
    {
        return;
    }
    const QString statusText = valid
        ? (state_->is_english_ ? QStringLiteral("Valid JSON") : QStringLiteral("格式正确"))
        : (state_->is_english_ ? QStringLiteral("Invalid JSON") : QStringLiteral("格式错误"));
    editor->setValidationStatus(valid, statusText, errorMessage);
}

void MainWindow::markRemoteSkyConfigDirty(bool syncRawJsonFromVisual)
{
    if (!isRemoteSkyMode() || state_->remote_sky_config_updating_ui_ || !state_->remote_config_session_.loaded)
    {
        return;
    }
    QString validationError;
    if (syncRawJsonFromVisual)
    {
        const bool wasRaw = state_->remote_sky_config_raw_mode_;
        state_->remote_sky_config_raw_mode_ = false;
        QString error;
        const VaporView::SkyConfig config = remoteSkyConfigFromDeviceConfigUi(&error);
        state_->remote_sky_config_raw_mode_ = wasRaw;
        if (error.isEmpty())
        {
            state_->remote_config_session_.desired = config;
            refreshRemoteSkyConfigRawFromVisual();
        }
    }
    else
    {
        const VaporView::SkyConfig config = remoteSkyConfigFromDeviceConfigUi(&validationError);
        setRemoteSkyConfigJsonValidation(validationError.isEmpty(), validationError);
        if (validationError.isEmpty())
        {
            state_->remote_config_session_.desired = config;
        }
    }
    state_->remote_config_session_.dirty = true;
    if (!validationError.isEmpty())
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("JSON format error: %1").arg(validationError)
            : QStringLiteral("JSON 格式错误：%1").arg(validationError),
            true);
    }
    else
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Remote Sky config has unapplied edits.")
            : QStringLiteral("天空端配置有未应用改动。"));
    }
    updateRemoteSkyConfigControlsState();
}

void MainWindow::setRemoteSkyConfigStatus(const QString& text, bool error)
{
    state_->remote_sky_config_status_text_ = text;
    state_->remote_sky_config_status_error_ = error;
    if (!state_->device_config_.remote_sky_config_status_lbl)
    {
        return;
    }
    state_->device_config_.remote_sky_config_status_lbl->setText(text);
    state_->device_config_.remote_sky_config_status_lbl->setToolTip(text);
    const bool linkOpen = isUiTestMode() ||
        (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen());
    QString status = QStringLiteral("normal");
    if (error)
    {
        status = QStringLiteral("error");
    }
    else if (state_->remote_config_session_.reading ||
             state_->remote_config_session_.applying ||
             state_->remote_config_session_.saving)
    {
        status = QStringLiteral("pending");
    }
    else if (isRemoteSkyMode() && !linkOpen)
    {
        status = QStringLiteral("disabled");
    }
    else if (state_->remote_config_session_.dirty)
    {
        status = QStringLiteral("dirty");
    }
    else if (state_->remote_config_session_.loaded)
    {
        status = QStringLiteral("success");
    }
    state_->device_config_.remote_sky_config_status_lbl->setProperty(
        "status",
        status);
    state_->device_config_.remote_sky_config_status_lbl->style()->unpolish(
        state_->device_config_.remote_sky_config_status_lbl);
    state_->device_config_.remote_sky_config_status_lbl->style()->polish(
        state_->device_config_.remote_sky_config_status_lbl);
}

void MainWindow::updateRemoteSkyConfigControlsState()
{
    const bool remote = isRemoteSkyMode();
    const bool linkOpen = isUiTestMode() ||
        (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen());
    const bool hasConfig = remote && state_->remote_config_session_.loaded;
    const bool pending = state_->remote_config_session_.reading ||
                         state_->remote_config_session_.applying ||
                         state_->remote_config_session_.saving;
    const bool fieldsEnabled = hasConfig && linkOpen && !pending;
    const bool localInputsEnabled = !remote && (isUiTestMode() || !state_->is_connected_) &&
        !state_->connection_attempt_in_progress_ && !state_->port_detection_in_progress_ &&
        !state_->epsilon_reconfigure_in_progress_;
    const QList<QWidget *> targetWidgets = {
        state_->device_config_.epsilon_port_combo,
        state_->device_config_.epsilon_baud_combo,
        state_->device_config_.ptb_port_combo,
        state_->device_config_.ptb_baud_combo,
        state_->device_config_.ptb_rate_combo,
        state_->device_config_.ptb_source_combo,
        state_->device_config_.hc2a_port_combo,
        state_->device_config_.hc2a_baud_combo,
        state_->device_config_.hc2a_rate_combo,
        state_->device_config_.hc2a_source_combo,
        state_->device_config_.lidar_port_combo,
        state_->device_config_.lidar_baud_combo,
        state_->device_config_.lidar_rate_combo,
        state_->device_config_.temperature_port_combo,
        state_->device_config_.temperature_baud_combo,
        state_->device_config_.temperature_rate_combo,
        state_->device_config_.tec_remote_port_combo,
        state_->device_config_.tec_remote_baud_combo,
        state_->device_config_.tec_remote_rate_combo,
        state_->device_config_.ai8_temperature_port_combo,
        state_->device_config_.ai8_temperature_baud_combo,
        state_->device_config_.ai8_temperature_rate_combo,
    };
    if (remote)
    {
        if (auto *path = state_->device_config_.sensor_transport_path_combo)
            path->setEnabled(state_->developer_options_action_->isChecked() && !pending &&
                             (!linkOpen || isUiTestMode() || hasConfig));
        for (QWidget *widget : targetWidgets)
        {
            if (widget)
            {
                widget->setEnabled(fieldsEnabled);
            }
        }
    }
    if (isFpgaRelayPath()) {
        for (QComboBox *port : {state_->device_config_.epsilon_port_combo,
                               state_->device_config_.ptb_port_combo,
                               state_->device_config_.hc2a_port_combo,
                               state_->device_config_.lidar_port_combo,
                               state_->device_config_.temperature_port_combo,
                               state_->device_config_.tec_remote_port_combo,
                               state_->device_config_.ai8_temperature_port_combo})
            if (port) port->setEnabled(false);
    }
    if (state_->device_config_.epsilon_rate_combo)
    {
        state_->device_config_.epsilon_rate_combo->setEnabled(false);
    }

    for (QCheckBox *check : {state_->device_config_.epsilon_enabled_check,
                             state_->device_config_.ptb_enabled_check,
                             state_->device_config_.hc2a_enabled_check,
                             state_->device_config_.lidar_enabled_check,
                             state_->device_config_.temperature_enabled_check,
                             state_->device_config_.tec_remote_enabled_check,
                             state_->device_config_.ai8_temperature_enabled_check,
                             state_->device_config_.tcp_wave_enabled_check})
    {
        if (check)
        {
            // Direct TEC103 inputs are gated per device in updateDeviceConfigState().
            if (!remote && !isFpgaRelayPath() &&
                (check == state_->device_config_.temperature_enabled_check ||
                 check == state_->device_config_.tec_remote_enabled_check))
                continue;
            check->setEnabled(remote ? fieldsEnabled : localInputsEnabled);
        }
    }

    for (QWidget *widget : {static_cast<QWidget *>(state_->device_config_.tcp_wave_enabled_check),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_wave_downsample_spin),
                            static_cast<QWidget *>(state_->device_config_.adcPreview.ratio),
                            static_cast<QWidget *>(state_->device_config_.adcPreview.rate),
                            static_cast<QWidget *>(state_->device_config_.dliaPreview.ratio),
                            static_cast<QWidget *>(state_->device_config_.dliaPreview.rate),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_telemetry_basic_spin),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_telemetry_feature_spin),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_telemetry_waveform_spin),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_telemetry_heartbeat_spin),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_telemetry_status_spin),
                            static_cast<QWidget *>(state_->device_config_.remote_sky_raw_json_edit)})
    {
        if (widget)
        {
            widget->setEnabled(remote && fieldsEnabled);
        }
    }
    if (state_->device_config_.remote_sky_read_btn)
    {
        state_->device_config_.remote_sky_read_btn->setEnabled(remote && linkOpen && !pending);
    }
    if (state_->device_config_.remote_sky_apply_btn)
    {
        state_->device_config_.remote_sky_apply_btn->setEnabled(remote && linkOpen && hasConfig && state_->remote_config_session_.dirty && !pending);
    }
    if (state_->device_config_.remote_sky_save_btn)
    {
        state_->device_config_.remote_sky_save_btn->setEnabled(remote && linkOpen && hasConfig && !pending);
    }
    const bool localTcpWaveEndpointEditable =
        !state_->tcp_wave_panel_ || state_->tcp_wave_panel_->endpointEditable();
    const bool tcpWaveEndpointEnabled = !isFpgaRelayPath() && (remote
        ? fieldsEnabled
        : localInputsEnabled && localTcpWaveEndpointEditable);
    if (state_->device_config_.tcp_wave_host_edit)
    {
        state_->device_config_.tcp_wave_host_edit->setEnabled(tcpWaveEndpointEnabled);
    }
    if (state_->device_config_.tcp_wave_port_spin)
    {
        state_->device_config_.tcp_wave_port_spin->setEnabled(tcpWaveEndpointEnabled);
    }
    if (state_->device_config_.remote_sky_config_status_lbl &&
        state_->remote_sky_config_status_text_.isEmpty())
    {
        setRemoteSkyConfigStatus(linkOpen
            ? (state_->is_english_
                ? QStringLiteral("Sky config is not loaded. Use Refresh to read it.")
                : QStringLiteral("尚未读取天空端配置，请使用“刷新”读取。"))
            : (state_->is_english_
                ? QStringLiteral("Connect the sky-ground telemetry link before refreshing Sky config.")
                : QStringLiteral("请先连接天地数传链路，再读取天空端配置。")),
            false);
    }
    syncFpgaDeviceConfigUi();
}

void MainWindow::requestRemoteSkyConfigIfAvailable(bool force)
{
    if (!isRemoteSkyMode())
    {
        return;
    }
    if (isUiTestMode())
    {
        VaporView::SkyConfig config = VaporView::SkyConfig::defaults();
        config.sensor_transport_path = VaporView::SensorTransportPath::FpgaRelay;
        config.epsilon.port = QStringLiteral("UI-TEST-EPSILON");
        config.ptb.port = QStringLiteral("UI-TEST-PTB");
        config.hc2a.port = QStringLiteral("UI-TEST-HC2A");
        config.lidar.port = QStringLiteral("UI-TEST-LIDAR");
        config.temperature_controller.enabled = true;
        config.temperature_controller.port = QStringLiteral("UI-TEST-TEC103");
        config.tec103_remote.enabled = true;
        config.tec103_remote.port = QStringLiteral("UI-TEST-遥测 TEC103");
        config.ai8_temperature_controller.enabled = true;
        config.ai8_temperature_controller.port = QStringLiteral("UI-TEST-AI8");
        state_->remote_sky_serial_ports_ = {QStringLiteral("SKY-COM1"), QStringLiteral("SKY-COM2")};
        if (state_->remote_config_session_.loaded) config.epsilon_rtcm = state_->remote_config_session_.baseline.epsilon_rtcm;
        state_->remote_config_session_.desired = config;
        state_->remote_config_session_.baseline = config;
        state_->remote_config_session_.loaded = true;
        state_->remote_config_session_.loadedGeneration = 0;
        state_->remote_config_session_.dirty = false;
        finishRemoteSkyConfigRead();
        setRemoteSkyConfigUi(config);
        syncRtkConfigPageState();
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("[UI Test] Fixed Remote Sky config loaded in memory.")
            : QStringLiteral("[界面测试] 已在内存中载入固定天空端配置。"));
        updateRemoteSkyConfigControlsState();
        return;
    }
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        finishRemoteSkyConfigRead();
        setRemoteSkyConfigStatus(state_->remote_config_session_.loaded
            ? (state_->is_english_
                ? QStringLiteral("Telemetry link is disconnected. Showing last loaded Remote Sky config.")
                : QStringLiteral("天地数传已断开，当前显示上次读取到的天空端配置。"))
            : (state_->is_english_
                ? QStringLiteral("Connect the sky-ground telemetry link before refreshing Sky config.")
                : QStringLiteral("请先连接天地数传链路，再读取天空端配置。")),
            false);
        updateRemoteSkyConfigControlsState();
        return;
    }

    const quint64 linkGeneration = state_->remote_sky_controller_->linkGeneration();
    const bool pending = state_->remote_config_session_.reading ||
                         state_->remote_config_session_.applying ||
                         state_->remote_config_session_.saving;
    if (pending)
    {
        updateRemoteSkyConfigControlsState();
        return;
    }
    if (!force &&
        state_->remote_config_session_.loaded &&
        state_->remote_config_session_.loadedGeneration == linkGeneration)
    {
        updateRemoteSkyConfigControlsState();
        return;
    }
    auto& session = state_->remote_config_session_;
    session.loadedGeneration = 0;
    const auto sequence = session.beginRead(*state_->remote_sky_controller_);
    if (!sequence)
    {
        invalidateRemoteSkyConfigRead(state_->is_english_
            ? QStringLiteral("Remote Sky config read was not sent.")
            : QStringLiteral("未发送天空端配置读取命令。"));
        return;
    }
    setRemoteSkyConfigStatus(state_->is_english_
        ? QStringLiteral("Reading Remote Sky config...")
        : QStringLiteral("正在读取天空端配置..."));
    auto* timer = new QTimer(this);
    state_->remote_config_read_timer_ = timer;
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, sequence, generation = session.readGeneration] {
        if (generation == state_->remote_config_session_.readGeneration)
            failRemoteSkyConfigRead(sequence);
    });
    timer->start(kRemoteConfigResultTimeoutMs);
    updateRemoteSkyConfigControlsState();
}

void MainWindow::finishRemoteSkyConfigRead()
{
    auto& session = state_->remote_config_session_;
    session.reading = false;
    session.readSequence = 0;
    session.readGeneration = 0;
    session.readCorrelationId.clear();
    session.readAcknowledged = session.readContextExpected = false;
    if (auto* timer = std::exchange(state_->remote_config_read_timer_, nullptr))
    {
        timer->stop();
        timer->deleteLater();
    }
}

void MainWindow::failRemoteSkyConfigRead(quint16 sequence, const QString& error)
{
    auto& session = state_->remote_config_session_;
    if (!session.reading || sequence != session.readSequence ||
        !session.currentRead(state_->remote_sky_controller_.get())) return;
    if (error.isEmpty()) session.ambiguousReadResultGeneration = session.readGeneration;
    invalidateRemoteSkyConfigRead(error.isEmpty()
        ? (state_->is_english_ ? QStringLiteral("Remote Sky config read timed out.")
                               : QStringLiteral("读取天空端配置超时。"))
        : error);
}

void MainWindow::invalidateRemoteSkyConfigRead(const QString& error)
{
    finishRemoteSkyConfigRead();
    auto& session = state_->remote_config_session_;
    session.loadedGeneration = 0;
    session.applyReadbackTarget.reset();
    if (auto done = std::exchange(state_->remote_config_apply_completion_, {})) done(error);
    state_->remote_connect_devices_pending_ = false;
    state_->remote_serial_detection_pending_ = false;
    clearPendingRemoteWaveTcpConnection();
    setRemoteSkyConfigStatus(error, true);
    updateRemoteSkyConfigControlsState();
    updateTelemetryLinkAction();
}

void MainWindow::onRemoteSkyConfigReadClicked()
{
    requestRemoteSkyConfigIfAvailable(true);
}

void MainWindow::onRemoteSkyConfigApplyClicked()
{
    if (state_->remote_config_session_.pending()) return;
    const auto reject = [this](const QString& error) {
        handleRemoteSkyConfigApplyResultReceived({{"success", false}, {"error", error}}, true);
    };
    if (state_->remote_sky_config_raw_mode_)
    {
        QString rawError;
        if (!applyRemoteSkyConfigRawToVisual(&rawError))
        {
            setRemoteSkyConfigStatus(rawError, true);
            return;
        }
    }
    QString error;
    const VaporView::SkyConfig config = remoteSkyConfigFromDeviceConfigUi(&error);
    if (!error.isEmpty() || !config.validate(&error))
    {
        reject(error);
        return;
    }
    state_->remote_config_session_.desired = config;
    if (isUiTestMode())
    {
        state_->remote_config_session_.baseline = config;
        state_->remote_config_session_.dirty = false;
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("[UI Test] Remote Sky config validated and applied in memory.")
            : QStringLiteral("[界面测试] 天空端配置已验证并在内存中应用。"));
        updateRemoteSkyConfigControlsState();
        return;
    }
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        reject(state_->is_english_
            ? QStringLiteral("Telemetry link is disconnected; Apply was not sent.")
            : QStringLiteral("天地数传已断开，未发送应用命令。"));
        return;
    }
    if (!beginRemoteSkyConfigApply(config))
    {
        reject(state_->is_english_
            ? QStringLiteral("Remote Sky config apply was not sent.")
            : QStringLiteral("未发送天空端配置应用命令。"));
    }
}

bool MainWindow::beginRemoteSkyConfigApply(const VaporView::SkyConfig& config, bool connectWave)
{
    auto& session = state_->remote_config_session_;
    if (!state_->remote_sky_controller_ || !session.beginApply(*state_->remote_sky_controller_, config))
        return false;

    state_->remote_wave_connect_after_config_apply_ = connectWave;
    setRemoteSkyConfigStatus(connectWave
        ? (state_->is_english_
            ? QStringLiteral("TCP wave endpoint sent; connecting after it is applied...")
            : QStringLiteral("TCP 波形地址已发送，应用成功后自动连接..."))
        : (state_->is_english_
            ? QStringLiteral("Remote Sky config sent; waiting for apply result...")
            : QStringLiteral("天空端配置已发送，等待应用结果...")));
    QTimer::singleShot(kRemoteConfigResultTimeoutMs, this, [this, sequence = session.applySequence, generation = session.applyGeneration] {
        const auto& current = state_->remote_config_session_;
        if (generation == current.applyGeneration && current.currentApply(state_->remote_sky_controller_.get()))
            handleRemoteSkyConfigApplyTimeout(sequence);
    });
    updateRemoteSkyConfigControlsState();
    updateFpgaPageBackend();
    updateTelemetryLinkAction();
    return true;
}

void MainWindow::onRemoteSkyConfigSaveClicked()
{
    if (isUiTestMode())
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("[UI Test] Simulated Remote Sky config save completed.")
            : QStringLiteral("[界面测试] 已模拟保存天空端配置。"));
        return;
    }
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Telemetry link is disconnected; Save was not sent.")
            : QStringLiteral("天地数传已断开，未发送保存命令。"),
            true);
        return;
    }
    state_->remote_config_session_.beginSave(*state_->remote_sky_controller_);
    setRemoteSkyConfigStatus(state_->is_english_
        ? QStringLiteral("Saving Remote Sky config on sky...")
        : QStringLiteral("正在保存天空端配置..."));
    updateRemoteSkyConfigControlsState();
}

void MainWindow::onRemoteSkyConfigReceived(const QJsonObject& object, quint16 commandSequence, const QString& correlationId)
{
    const auto& session = state_->remote_config_session_;
    if (!session.reading || !session.readAcknowledged ||
        !session.currentRead(state_->remote_sky_controller_.get())) return;
    if (correlationId.isEmpty())
    {
        if (session.readContextExpected || session.ambiguousReadResultGeneration == session.readGeneration) return;
    }
    else if (!session.readContextExpected || commandSequence != session.readSequence ||
             correlationId != session.readCorrelationId) return;
    handleRemoteSkyConfigReceived(object, false);
}

void MainWindow::handleRemoteSkyConfigReceived(const QJsonObject& object, bool bypassGenerationGuard)
{
    const auto generation = state_->remote_config_session_.readGeneration;
    VaporView::SkyConfig config;
    QString error;
    if (!VaporView::SkyConfig::fromJson(object, config, &error))
    {
        if (state_->device_config_.remote_sky_raw_json_edit)
        {
            setJsonEditorTextPreservingViewport(
                state_->device_config_.remote_sky_raw_json_edit,
                QJsonDocument(object).toJson(QJsonDocument::Indented));
            state_->device_config_.remote_sky_raw_json_edit->setVisible(true);
        }
        state_->remote_sky_config_raw_mode_ = true;
        setRemoteSkyConfigJsonValidation(false, error);
        invalidateRemoteSkyConfigRead(QStringLiteral("Invalid config from sky: %1").arg(error));
        return;
    }
    finishRemoteSkyConfigRead();
    const auto readbackTarget = std::exchange(state_->remote_config_session_.applyReadbackTarget, std::nullopt);
    const QJsonObject epsilonObject = object.value(QStringLiteral("epsilon")).toObject();
    const bool packetRatesProvided = epsilonObject.contains(QStringLiteral("packet_rates"));
    const bool migratedLegacyPacketRates = !packetRatesProvided;
    if (migratedLegacyPacketRates)
    {
        config.epsilon.packet_rates = legacyRemoteEpsilonPacketRates();
    }
    const bool readbackMatches = readbackTarget && config.toJson() == *readbackTarget;
    state_->remote_config_session_.acceptRead(config,
        bypassGenerationGuard || isUiTestMode() ? 0 : generation,
        migratedLegacyPacketRates);
    if (generation && state_->remote_sky_controller_)
        state_->remote_sky_controller_->telemetryService()->setRemoteSensorTransportPath(config.sensor_transport_path);
    state_->fpga_session_.remoteConfig = config.fpga.configuration;
    if (state_->fpga_page_) state_->fpga_page_->setConfiguration(state_->fpga_session_.remoteConfig);
    state_->remote_sky_serial_ports_.clear();
    for (const auto& item : object.value(QStringLiteral("available_serial_ports")).toArray()) {
        const auto port = item.toString().trimmed();
        if (!port.isEmpty() && !state_->remote_sky_serial_ports_.contains(port))
            state_->remote_sky_serial_ports_.append(port);
    }
    setRemoteSkyConfigUi(config);
    syncRtkConfigPageState();
    if (readbackTarget)
    {
        if (auto done = std::exchange(state_->remote_config_apply_completion_, {}))
            done(readbackMatches ? QString() : (state_->is_english_ ? QStringLiteral("Sky readback mismatch.") : QStringLiteral("天空端读回配置不一致。")));
        setRemoteSkyConfigStatus(readbackMatches
            ? (state_->is_english_ ? QStringLiteral("The configuration read from Sky matches the request.")
                                   : QStringLiteral("天空端读回的配置与请求一致。"))
            : (state_->is_english_ ? QStringLiteral("The configuration read from Sky differs from the request.")
                                   : QStringLiteral("天空端读回的配置与请求不同。")),
            !readbackMatches);
    }
    else setRemoteSkyConfigStatus(migratedLegacyPacketRates
        ? (state_->is_english_
            ? QStringLiteral("Remote Sky config read; legacy EPSILON packet profile is ready to migrate.")
            : QStringLiteral("已读取天空端配置；旧版 EPSILON 包频率已准备迁移。"))
        : (state_->is_english_
            ? QStringLiteral("Remote Sky config read from sky.")
            : QStringLiteral("已读取天空端配置。")));
    updateRemoteSkyConfigControlsState();
    if (state_->remote_serial_detection_pending_)
    {
        state_->remote_serial_detection_pending_ = false;
        startRemoteSerialPortDetection();
    }
    maybeConnectRemoteDevices();
    if (state_->remote_wave_connect_after_config_read_)
    {
        const QString pendingHost = state_->remote_wave_pending_host_;
        const int pendingPort = state_->remote_wave_pending_port_;
        state_->remote_wave_connect_after_config_read_ = false;
        state_->remote_wave_pending_host_.clear();
        state_->remote_wave_pending_port_ = 0;
        requestRemoteWaveTcpConnection(true, pendingHost, pendingPort);
    }
}

void MainWindow::onRemoteSkyConfigApplyResultReceived(const QJsonObject& result, quint16 commandSequence, const QString& correlationId)
{
    auto& session = state_->remote_config_session_;
    if (!session.applying || !session.currentApply(state_->remote_sky_controller_.get())) return;
    if (commandSequence)
    {
        if (commandSequence != session.applySequence || correlationId != session.applyCorrelationId) return;
        if (!session.applyAcknowledged)
        {
            session.earlyApplyResult = result;
            return;
        }
    }
    else
    {
        if (!session.applyAcknowledged || session.applyContextExpected) return;
        if (session.ambiguousApplyResultGeneration == session.applyGeneration)
        {
            session.applyReadbackTarget = session.desired.toJson();
            session.timeout(VaporView::CommandId::SetSkyConfig, session.applySequence);
            readBackRemoteSkyConfigAfterApply();
            return;
        }
    }
    handleRemoteSkyConfigApplyResultReceived(result, false);
}

void MainWindow::handleRemoteSkyConfigApplyTimeout(quint16 sequence)
{
    if (!state_->remote_config_session_.timeout(VaporView::CommandId::SetSkyConfig, sequence)) return;
    if (auto done = std::exchange(state_->remote_config_apply_completion_, {}))
        done(state_->is_english_ ? QStringLiteral("Sky configuration timed out.") : QStringLiteral("天空端配置超时。"));
    state_->remote_config_session_.ambiguousApplyResultGeneration = state_->remote_config_session_.applyGeneration;
    setRemoteSkyConfigStatus(state_->is_english_
        ? QStringLiteral("Remote Sky config apply timed out.")
        : QStringLiteral("应用天空端配置超时。"),
        true);
    readBackRemoteSkyConfigAfterApply();
}

void MainWindow::readBackRemoteSkyConfigAfterApply()
{
    state_->remote_connect_devices_pending_ = false;
    clearPendingRemoteWaveTcpConnection();
    state_->remote_config_session_.loadedGeneration = 0;
    requestRemoteSkyConfigIfAvailable(true);
    if (!state_->remote_config_session_.reading) {
        state_->remote_config_session_.applyReadbackTarget.reset();
        if (auto done = std::exchange(state_->remote_config_apply_completion_, {}))
            done(state_->is_english_ ? QStringLiteral("Sky readback unavailable.") : QStringLiteral("无法读回天空端配置。"));
    }
    updateTelemetryLinkAction();
}

void MainWindow::handleRemoteSkyConfigApplyResultReceived(const QJsonObject& result, bool bypassGenerationGuard)
{
    if (!bypassGenerationGuard &&
        !isUiTestMode() &&
        !state_->remote_config_session_.currentApply(state_->remote_sky_controller_.get()))
    {
        state_->remote_config_session_.applying = false;
        state_->remote_connect_devices_pending_ = false;
        clearPendingRemoteWaveTcpConnection();
        updateRemoteSkyConfigControlsState();
        updateTelemetryLinkAction();
        return;
    }
    state_->remote_config_session_.applying = false;
    const bool success = result.value(QStringLiteral("success")).toBool(false);
    const QString error = result.value(QStringLiteral("error")).toString();
    const bool connectWaveAfterApply = state_->remote_wave_connect_after_config_apply_;
    state_->remote_wave_connect_after_config_apply_ = false;
    const bool pathChanged = state_->remote_config_session_.completeApply(success,
        bypassGenerationGuard || isUiTestMode() ? 0 : state_->remote_config_session_.applyGeneration);
    if (success)
    {
        if (!bypassGenerationGuard && !isUiTestMode())
            state_->remote_sky_controller_->telemetryService()->setRemoteSensorTransportPath(
                state_->remote_config_session_.baseline.sensor_transport_path);
        if (pathChanged) {
            state_->remote_connect_devices_pending_ = false;
            state_->fpga_session_.remoteStatus = {};
            state_->fpga_session_.statusTime = {};
            for (const auto device : {VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb, VaporView::SkyDeviceId::Hc2a,
                     VaporView::SkyDeviceId::Lidar, VaporView::SkyDeviceId::TemperatureController, VaporView::SkyDeviceId::Tec103InSitu,
                     VaporView::SkyDeviceId::Tec103Remote, VaporView::SkyDeviceId::Ai8TemperatureController,
                     VaporView::SkyDeviceId::WaveTcp}) {
                state_->remote_sky_controller_->clearDeviceData(device);
                state_->remote_sky_controller_->setDeviceState(device, VaporView::DeviceState::Disconnected);
            }
            state_->ai8_device_session_->setRemoteAvailable(false);
            state_->epsilon_device_session_->setRemoteAvailable(false);
            state_->rd105_device_session_->setRemoteAvailable(false);
            state_->ai8_temperature_controller_panel_->setBackendConnected(false);
            refreshRemoteSkyDataUi();
        }
        state_->fpga_session_.remoteConfig.pressureSource = state_->remote_config_session_.desired.fpga.configuration.pressureSource;
        if (state_->fpga_page_) state_->fpga_page_->setConfiguration(state_->fpga_session_.remoteConfig);
        setRemoteSkyConfigUi(state_->remote_config_session_.desired);
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Sky accepted the Remote Sky config.")
            : QStringLiteral("天空端已应用配置。"));
    }
    else
    {
        state_->remote_connect_devices_pending_ = false;
        clearPendingRemoteWaveTcpConnection();
        state_->remote_config_session_.desired.sensor_transport_path = state_->remote_config_session_.baseline.sensor_transport_path;
        state_->remote_config_session_.desired.fpga.configuration.pressureSource = state_->remote_config_session_.baseline.fpga.configuration.pressureSource;
        state_->fpga_session_.remoteConfig.pressureSource = state_->remote_config_session_.desired.fpga.configuration.pressureSource;
        if (state_->fpga_page_) state_->fpga_page_->setConfiguration(state_->fpga_session_.remoteConfig);
        setRemoteSkyConfigUi(state_->remote_config_session_.desired);
        state_->remote_config_session_.dirty = true;
        setRemoteSkyConfigStatus(error.isEmpty()
            ? (state_->is_english_ ? QStringLiteral("Sky failed to apply the config.") : QStringLiteral("天空端应用配置失败。"))
            : (state_->is_english_ ? QStringLiteral("Sky failed to apply the config: %1").arg(error)
                                  : QStringLiteral("天空端应用配置失败：%1").arg(error)),
            true);
    }
    if (state_->device_config_.remote_sky_config_status_lbl)
    {
        state_->device_config_.remote_sky_config_status_lbl->setToolTip(
            QJsonDocument(result).toJson(QJsonDocument::Indented));
    }
    updateRemoteSkyConfigControlsState();
    updateDeviceConfigTexts();
    updateDeviceConfigState();
    updateFpgaPageBackend();
    if (auto done = std::exchange(state_->remote_config_apply_completion_, {}))
        done(success ? QString() : (!error.isEmpty() ? error : (state_->is_english_
            ? QStringLiteral("Sky rejected the configuration.") : QStringLiteral("天空端拒绝配置。"))));
    syncRtkConfigPageState();
    if (success && connectWaveAfterApply)
    {
        requestRemoteWaveTcpConnection(true);
    }
    if (success) maybeConnectRemoteDevices();
    updateTelemetryLinkAction();
}

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
void MainWindow::testInjectRemoteSkyConfig(const QJsonObject& object)
{
    handleRemoteSkyConfigReceived(object, true);
}

void MainWindow::testInjectRemoteSkyApplyResult(const QJsonObject& result)
{
    handleRemoteSkyConfigApplyResultReceived(result, true);
}

QJsonObject MainWindow::testRemoteSkyConfigFromDeviceConfigUi(QString *errorMessage) const
{
    return remoteSkyConfigFromDeviceConfigUi(errorMessage).toJson();
}

QString MainWindow::testRemoteSkyConfigStatusText() const
{
    return state_->remote_sky_config_status_text_;
}
#endif
