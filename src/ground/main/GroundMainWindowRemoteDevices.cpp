#include "H300ConfigPanel.h"
#include "HomeRadioLinkCard.h"
#include "ground/widgets/DeviceActionButton.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "ground/devices/DeviceRatePolicy.h"
#include "BaudRateComboSupport.h"

#include <QStyle>

#include <algorithm>

namespace
{

constexpr const char *kEnvStatusIconValidProperty = "_vv_env_status_icon_valid";
constexpr const char *kEnvStatusIconEnglishProperty = "_vv_env_status_icon_english";
constexpr const char *kEnvStatusIconDarkProperty = "_vv_env_status_icon_dark";
constexpr const char *kRemoteActionBaseKeyProperty = "_vv_remote_action_base_key";
constexpr const char *kRemoteActionIconKeyProperty = "_vv_remote_action_icon_key";

bool setDynamicPropertyIfChanged(QObject *object, const char *name, const QVariant& value)
{
    if (!object || object->property(name) == value)
    {
        return false;
    }
    object->setProperty(name, value);
    return true;
}

void setButtonTextIfChanged(QAbstractButton *button, const QString& text)
{
    if (button && button->text() != text)
    {
        button->setText(text);
    }
}

void setWidgetToolTipIfChanged(QWidget *widget, const QString& text)
{
    if (widget && widget->toolTip() != text)
    {
        widget->setToolTip(text);
    }
}

void setAccessibleNameIfChanged(QWidget *widget, const QString& text)
{
    if (widget && widget->accessibleName() != text)
    {
        widget->setAccessibleName(text);
    }
}

void setButtonStatusTipIfChanged(QWidget *widget, const QString& text)
{
    if (widget && widget->statusTip() != text)
    {
        widget->setStatusTip(text);
    }
}

template <typename IconFactory>
void setButtonIconForKey(QToolButton *button, const QString& key, IconFactory iconFactory)
{
    if (!button || button->property(kRemoteActionIconKeyProperty).toString() == key)
    {
        return;
    }
    button->setProperty(kRemoteActionIconKeyProperty, key);
    button->setIcon(iconFactory());
}

void repolishIfNeeded(QWidget *widget, bool needed)
{
    if (!widget || !needed)
    {
        return;
    }
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

QString remoteSummaryRecordingStateText(quint8 state, bool english)
{
    switch (state)
    {
    case 1:
        return english ? QStringLiteral("Recording") : QStringLiteral("记录中");
    case 2:
        return english ? QStringLiteral("Paused") : QStringLiteral("已暂停");
    default:
        return english ? QStringLiteral("Idle") : QStringLiteral("未记录");
    }
}

QString remoteSummaryBytesText(quint64 bytes)
{
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4)
    {
        value /= 1024.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', unit == 0 ? 0 : 1).arg(units[unit]);
}

QString compactAvailabilityText(bool hasData, bool english)
{
    return hasData
        ? (english ? QStringLiteral("Yes") : QStringLiteral("有"))
        : (english ? QStringLiteral("No") : QStringLiteral("无"));
}

QString compactAvailabilityWidthText(bool english)
{
    return english ? QStringLiteral("Yes") : QStringLiteral("有");
}

QString summaryItemValueText(const VaporView::Ground::Main::RemoteTelemetrySummarySections::Item& item,
                             bool compactAvailabilityValues,
                             bool english)
{
    if (compactAvailabilityValues && item.compactAvailabilityValue)
    {
        return compactAvailabilityText(item.hasData, english);
    }
    return item.value;
}

QString summaryItemWidthText(const VaporView::Ground::Main::RemoteTelemetrySummarySections::Item& item,
                             bool compactAvailabilityValues,
                             bool english)
{
    if (compactAvailabilityValues && item.compactAvailabilityValue)
    {
        return compactAvailabilityWidthText(english);
    }
    return item.valueWidthText.isEmpty() ? item.value : item.valueWidthText;
}

void setTelemetryAvailability(QWidget *widget, bool available)
{
    if (!widget || widget->property("telemetryAvailable").toBool() == available)
    {
        return;
    }
    widget->setProperty("telemetryAvailable", available);
    if (QStyle *style = widget->style())
    {
        style->unpolish(widget);
        style->polish(widget);
    }
    widget->update();
}

bool updateSummarySectionValues(QVBoxLayout *sectionLayout,
                                const QList<VaporView::Ground::Main::RemoteTelemetrySummarySections::Item>& items,
                                bool compactAvailabilityValues,
                                bool english,
                                bool *dataWidthsChanged = nullptr)
{
    auto *section = sectionLayout ? qobject_cast<QWidget *>(sectionLayout->parent()) : nullptr;
    if (!section)
    {
        return false;
    }

    QList<QFrame *> pills =
        section->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
    // Hidden pages have no reliable layout coordinates. Keep the model order
    // even when the home pills have been moved between rows during reflow.
    std::sort(pills.begin(), pills.end(), [](QFrame *left, QFrame *right) {
        return left->property("summaryItemIndex").toInt() < right->property("summaryItemIndex").toInt();
    });
    if (pills.size() != items.size())
    {
        return false;
    }

    for (int index = 0; index < items.size(); ++index)
    {
        const auto& item = items.at(index);
        QFrame *pill = pills.at(index);
        auto *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
        auto *valueLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
        if (!nameLabel || !valueLabel || nameLabel->text() != item.label
            || nameLabel->fontMetrics().horizontalAdvance(item.label) > nameLabel->minimumWidth())
        {
            return false;
        }

        const QString valueText = summaryItemValueText(item, compactAvailabilityValues, english);
        const bool fixedFrequencyWidth = item.valueWidthText.endsWith(QStringLiteral(" Hz"));
        const bool compactWidth = !pill->property("deviceConfigLink").toBool() && !fixedFrequencyWidth;
        const QString widthText = (compactWidth || compactAvailabilityValues) ? valueText : summaryItemWidthText(item, compactAvailabilityValues, english);
        const int requiredValueWidth = std::max(valueLabel->fontMetrics().horizontalAdvance(valueText),
                                               valueLabel->fontMetrics().horizontalAdvance(widthText));
        const int availableValueWidth = std::max(
            valueLabel->width(),
            std::max(valueLabel->minimumWidth(), valueLabel->sizeHint().width()));
        if (dataWidthsChanged && requiredValueWidth > valueLabel->minimumWidth())
        {
            // A longer status (e.g. CRC 0 -> 127) only changes the data column width.
            // Keep the existing pills and reflow once after updating the whole section.
            const int padding = valueLabel->property("summaryWidthPadding").toInt();
            const int growth = requiredValueWidth + padding - valueLabel->minimumWidth();
            valueLabel->setFixedWidth(requiredValueWidth + padding);
            pill->setProperty("summaryNaturalWidth", pill->property("summaryNaturalWidth").toInt() + growth);
            *dataWidthsChanged = true;
        }
        else if (!compactWidth && !fixedFrequencyWidth && requiredValueWidth > availableValueWidth + 1)
        {
            return false;
        }

        if (valueLabel->text() != valueText)
        {
            const int widthPadding = valueLabel->property("summaryWidthPadding").toInt();
            valueLabel->setText(valueText);
            if (compactWidth)
            {
                valueLabel->setFixedWidth(requiredValueWidth + widthPadding);
                if (QLayout *layout = pill->layout())
                {
                    const QMargins margins = layout->contentsMargins();
                    pill->setFixedWidth(margins.left() + nameLabel->minimumWidth()
                                          + layout->spacing() + valueLabel->minimumWidth()
                                          + margins.right());
                    layout->invalidate();
                    pill->updateGeometry();
                }
            }
        }
        setTelemetryAvailability(nameLabel, item.hasData);
        setTelemetryAvailability(valueLabel, item.hasData);
        if (valueLabel->property("telemetryError").toBool() != item.error) {
            valueLabel->setProperty("telemetryError", item.error);
            valueLabel->style()->unpolish(valueLabel);
            valueLabel->style()->polish(valueLabel);
            valueLabel->update();
        }
        nameLabel->setToolTip(item.tooltip);
        valueLabel->setToolTip(item.tooltip);
    }
    return true;
}

// Both home rate lists place waveform features and telemetry status after basic telemetry.
constexpr int kHomeWaveformFeatureRateIndex = 1;

void reflowHomeDeviceSummary(QVBoxLayout *sectionLayout, int sectionWidth, int rowHeight, int spacing,
                             int borderAllowance, int pairedRateIndex = -1)
{
    auto *section = sectionLayout ? qobject_cast<QWidget *>(sectionLayout->parent()) : nullptr;
    // Newly rebuilt rows may not be visible yet, but still need their first reflow.
    if (!section || sectionLayout->count() == 0)
    {
        return;
    }
    QList<QWidget *> lines;
    QList<QFrame *> pills;
    QList<QList<QFrame *>> currentRows;
    for (int i = 0; i < sectionLayout->count(); ++i)
    {
        QWidget *line = sectionLayout->itemAt(i)->widget();
        if (!line)
        {
            continue;
        }
        lines << line;
        currentRows.append(QList<QFrame *>{});
        for (int j = 0; j < line->layout()->count(); ++j)
        {
            if (auto *pill = qobject_cast<QFrame *>(line->layout()->itemAt(j)->widget());
                pill && pill->objectName() == QStringLiteral("homeTelemetrySummaryPill"))
            {
                pills << pill;
                currentRows.last() << pill;
            }
        }
    }
    if (lines.isEmpty() || pills.isEmpty())
    {
        return;
    }
    auto *title = lines.first()->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryTitleLabel"));
    const QMargins margins = sectionLayout->contentsMargins();
    const int frameWidth = section->width() - section->contentsRect().width();
    const int available = sectionWidth - frameWidth - margins.left() - margins.right();
    QList<QList<QFrame *>> rows{{}};
    int used = title ? title->width() : 0;
    const auto pillWidth = [](const QFrame *pill) {
        return qBound(pill->minimumWidth(), pill->sizeHint().width(), pill->maximumWidth());
    };
    for (int i = 0; i < pills.size(); ++i)
    {
        QFrame *pill = pills.at(i);
        const int width = pillWidth(pill);
        int requiredWidth = width;
        if (i == pairedRateIndex && i + 1 < pills.size())
        {
            const int pairWidth = width + spacing + pillWidth(pills.at(i + 1));
            if (pairWidth <= available)
                requiredWidth = pairWidth;
        }
        if (used > 0 && used + spacing + requiredWidth > available)
        {
            rows.append(QList<QFrame *>{});
            used = 0;
        }
        used += (used > 0 ? spacing : 0) + width;
        rows.last() << pill;
    }
    if (currentRows != rows)
    {
        for (QWidget *line : lines)
        {
            while (QLayoutItem *item = line->layout()->takeAt(0))
            {
                delete item;
            }
        }
        while (lines.size() < rows.size())
        {
            auto *line = new QWidget(section);
            line->setFixedHeight(rowHeight);
            auto *layout = new QHBoxLayout(line);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(spacing);
            sectionLayout->addWidget(line, 1, Qt::AlignTop);
            lines << line;
        }
        if (title)
        {
            static_cast<QHBoxLayout *>(lines.first()->layout())->addWidget(title, 0, Qt::AlignVCenter);
        }
        for (int i = 0; i < rows.size(); ++i)
        {
            auto *layout = static_cast<QHBoxLayout *>(lines.at(i)->layout());
            for (QFrame *pill : rows.at(i))
            {
                layout->addWidget(pill, 0, Qt::AlignVCenter);
                pill->show();
            }
            layout->addStretch(1);
        }
        while (lines.size() > rows.size())
        {
            delete lines.takeLast();
        }
    }
    // Row contents must not pin the section to a previous, wider arrangement.
    for (QWidget *line : lines)
    {
        line->setFixedHeight(rowHeight);
        line->layout()->setSpacing(spacing);
        line->setMinimumWidth(0);
        line->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        line->show();
    }
    section->setFixedHeight(margins.top() + margins.bottom() + rows.size() * rowHeight +
        (rows.size() - 1) * sectionLayout->spacing() + borderAllowance);
    sectionLayout->activate();
}

QString rd105OutcomeName(VaporView::Ground::Devices::Rd105OperationOutcome outcome)
{
    using Outcome = VaporView::Ground::Devices::Rd105OperationOutcome;
    switch (outcome)
    {
    case Outcome::Success: return QStringLiteral("success");
    case Outcome::Failed: return QStringLiteral("failed");
    case Outcome::Timeout: return QStringLiteral("timeout");
    case Outcome::Disconnected: return QStringLiteral("disconnected");
    case Outcome::Unsupported: return QStringLiteral("unsupported");
    }
    return QStringLiteral("unknown");
}

QString rd105ExecutionPath(VaporView::Ground::Devices::Rd105Backend backend)
{
    return backend == VaporView::Ground::Devices::Rd105Backend::Remote
        ? QStringLiteral("remote_sky")
        : QStringLiteral("local");
}

} // namespace

bool MainWindow::isRemoteSkyMode() const
{
    return state_->remote_sky_mode_;
}

bool MainWindow::isRemoteSkyTcpMode() const
{
    return state_->remote_sky_link_config_.transport ==
        VaporView::TelemetryTransportType::Tcp;
}

void MainWindow::requestSourceModeSelection(bool remoteSelected)
{
    if (state_->virtual_fpga_port_) return;
    if (!state_->data_source_mode_combo_)
    {
        return;
    }

    const int targetIndex = remoteSelected ? 1 : 0;
    if (state_->data_source_mode_combo_->currentIndex() == targetIndex)
    {
        updateSourceModeUi();
        return;
    }
    // Keep the capsule readable while locked, and reject requests before animating.
    if (!isUiTestMode() && (state_->is_connected_ || state_->connection_attempt_in_progress_ ||
        state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_))
    {
        const bool connected = state_->is_connected_ || state_->fpga_connected_;
        QMessageBox::information(this,
            state_->is_english_ ? QStringLiteral("Switch Data Source") : QStringLiteral("切换数据源"),
            connected
                ? (state_->is_english_
                    ? QStringLiteral("A device is connected. Disconnect before switching Local/Remote mode.")
                    : QStringLiteral("当前设备已连接。请先断开连接，再切换本地/远程模式。"))
                : (state_->is_english_
                    ? QStringLiteral("A connection, operation or replay is in progress. Wait for it to finish or stop replay before switching Local/Remote mode.")
                    : QStringLiteral("当前正在连接、操作或回放。请等待操作完成或停止回放后，再切换本地/远程模式。")));
        return;
    }
    if (state_->source_mode_switch_)
    {
        state_->source_mode_switch_->setSwitchChecked(remoteSelected, true);
    }
    state_->data_source_mode_combo_->setCurrentIndex(targetIndex);
}

void MainWindow::onDataSourceModeChanged(int index)
{
    if (state_->virtual_fpga_port_) return;
    if (index == 1 && (state_->fpga_connected_ || state_->fpga_busy_ || state_->fpga_replaying_))
    {
        const QSignalBlocker blocker(state_->data_source_mode_combo_);
        state_->data_source_mode_combo_->setCurrentIndex(0);
        logFpgaDiagnostic(state_->is_english_ ? QStringLiteral("Disconnect FPGA before switching to Remote Sky.") : QStringLiteral("切换天空端模式前请先断开 FPGA。"));
        updateSourceModeUi();
        return;
    }
    const bool wasRemoteSkyMode = state_->remote_sky_mode_;
    if (!wasRemoteSkyMode && index == 1)
    {
        updateLocalDeviceConfigFromUi();
    }

    // Switching targets updates the shared serial card in several stages (local
    // values, remote values, row visibility, and enabled states). Keep the page
    // from painting those intermediate layouts; otherwise the card briefly
    // disappears while the sky-link row is being inserted below the device rows.
    QWidget *deviceConfigPage = state_->device_config_.page;
    QScrollArea *deviceConfigScrollArea = deviceConfigPage
        ? deviceConfigPage->findChild<QScrollArea *>(QStringLiteral("mainCardsScrollArea"))
        : nullptr;
    const bool pageUpdatesEnabled = deviceConfigPage && deviceConfigPage->updatesEnabled();
    const bool scrollUpdatesEnabled = deviceConfigScrollArea && deviceConfigScrollArea->updatesEnabled();
    const bool viewportUpdatesEnabled = deviceConfigScrollArea && deviceConfigScrollArea->viewport()->updatesEnabled();
    if (pageUpdatesEnabled)
    {
        deviceConfigPage->setUpdatesEnabled(false);
    }
    if (scrollUpdatesEnabled)
    {
        deviceConfigScrollArea->setUpdatesEnabled(false);
    }
    if (viewportUpdatesEnabled)
    {
        deviceConfigScrollArea->viewport()->setUpdatesEnabled(false);
    }
    QWidget *serialCard = state_->device_config_.serial_card;
    QWidget *remoteSkyConfigCard = state_->device_config_.remote_sky_config_card;
    QWidget *motionCard = state_->device_config_.motion_card;
    QWidget *deviceConfigContent = deviceConfigScrollArea
        ? deviceConfigScrollArea->widget()
        : nullptr;
    const bool serialCardHeightLocked = serialCard && serialCard->isVisible();
    const bool serialCardUpdatesEnabled = serialCard && serialCard->updatesEnabled();
    const bool remoteSkyConfigCardUpdatesEnabled =
        remoteSkyConfigCard && remoteSkyConfigCard->updatesEnabled();
    const int serialCardCurrentHeight = serialCardHeightLocked ? serialCard->height() : 0;
    const int serialCardMinimumHeight = serialCardHeightLocked
        ? serialCard->minimumHeight()
        : 0;
    const int serialCardMaximumHeight = serialCardHeightLocked
        ? serialCard->maximumHeight()
        : QWIDGETSIZE_MAX;
    if (serialCardUpdatesEnabled && serialCard)
    {
        serialCard->setUpdatesEnabled(false);
    }
    if (remoteSkyConfigCardUpdatesEnabled && remoteSkyConfigCard)
    {
        // Its old geometry still points at the five-row local card. Keep it
        // from painting over the AI-8288 row until the content layout catches up.
        remoteSkyConfigCard->setUpdatesEnabled(false);
    }
    if (serialCardHeightLocked)
    {
        // The parent content layout can otherwise overwrite the card geometry
        // with its pre-switch size before the newly visible row is measured.
        serialCard->setFixedHeight(serialCardCurrentHeight);
    }
    QList<QLayout *> deviceConfigLayouts = {
        serialCard ? serialCard->layout() : nullptr,
        deviceConfigContent ? deviceConfigContent->layout() : nullptr,
        deviceConfigPage ? deviceConfigPage->layout() : nullptr};
    for (QWidget *root : {serialCard})
    {
        if (!root)
        {
            continue;
        }
        for (QLayout *layout : root->findChildren<QLayout *>())
        {
            if (!deviceConfigLayouts.contains(layout))
            {
                deviceConfigLayouts.append(layout);
            }
        }
    }
    QList<QLayout *> disabledDeviceConfigLayouts;
    for (QLayout *layout : deviceConfigLayouts)
    {
        if (layout && layout->isEnabled())
        {
            layout->setEnabled(false);
            disabledDeviceConfigLayouts.append(layout);
        }
    }
    const auto restoreDeviceConfigUpdates = qScopeGuard(
        [deviceConfigPage, deviceConfigScrollArea, pageUpdatesEnabled, scrollUpdatesEnabled,
         viewportUpdatesEnabled, disabledDeviceConfigLayouts, serialCard,
         serialCardHeightLocked, serialCardMinimumHeight, serialCardMaximumHeight,
         serialCardUpdatesEnabled, remoteSkyConfigCard, remoteSkyConfigCardUpdatesEnabled,
         deviceConfigContent, motionCard]() {
            for (QLayout *layout : disabledDeviceConfigLayouts)
            {
                layout->setEnabled(true);
                layout->invalidate();
                layout->activate();
            }
            if (serialCardHeightLocked && serialCard)
            {
                serialCard->setMinimumHeight(serialCardMinimumHeight);
                serialCard->setMaximumHeight(serialCardMaximumHeight);
                if (QLayout *layout = serialCard->layout())
                {
                    layout->invalidate();
                    layout->activate();
                }
            }
            // Flush the layout requests generated by the visibility changes while
            // painting is still blocked. Otherwise Qt can apply an intermediate
            // compact card geometry on the first event-loop turn after the switch.
            if (serialCard)
            {
                QCoreApplication::sendPostedEvents(serialCard, QEvent::LayoutRequest);
            }
            if (deviceConfigContent)
            {
                QCoreApplication::sendPostedEvents(deviceConfigContent, QEvent::LayoutRequest);
            }
            if (deviceConfigPage)
            {
                QCoreApplication::sendPostedEvents(deviceConfigPage, QEvent::LayoutRequest);
            }
            if (deviceConfigScrollArea)
            {
                QCoreApplication::sendPostedEvents(deviceConfigScrollArea, QEvent::LayoutRequest);
            }
            if (serialCardHeightLocked && serialCard)
            {
                const int targetHeight = std::max(serialCard->sizeHint().height(),
                                                  serialCard->minimumSizeHint().height());
                serialCard->setFixedHeight(targetHeight);
            }
            if (deviceConfigContent)
            {
                if (QLayout *layout = deviceConfigContent->layout())
                {
                    // Reposition the newly visible remote card after the final
                    // serial-card height is known, while painting is still blocked.
                    layout->invalidate();
                    layout->setGeometry(deviceConfigContent->rect());
                    layout->activate();
                }
            }
            if (remoteSkyConfigCard && remoteSkyConfigCard->isVisible() &&
                serialCard && deviceConfigContent)
            {
                // A fixed-height serial card can change after the content
                // layout's cached item geometry was calculated. Align the
                // remote card explicitly before either card is repainted.
                const int spacing = deviceConfigContent->layout()
                    ? deviceConfigContent->layout()->spacing()
                    : 0;
                QPoint remotePosition = remoteSkyConfigCard->pos();
                const int bottom = motionCard && motionCard->isVisible()
                    ? std::max(serialCard->geometry().bottom(), motionCard->geometry().bottom())
                    : serialCard->geometry().bottom();
                remotePosition.setY(bottom + 1 + std::max(0, spacing));
                remoteSkyConfigCard->move(remotePosition);
            }
            if (remoteSkyConfigCardUpdatesEnabled && remoteSkyConfigCard)
            {
                remoteSkyConfigCard->setUpdatesEnabled(true);
                remoteSkyConfigCard->update();
            }
            if (serialCardUpdatesEnabled && serialCard)
            {
                serialCard->setUpdatesEnabled(true);
                serialCard->update();
            }
            if (viewportUpdatesEnabled && deviceConfigScrollArea)
            {
                deviceConfigScrollArea->viewport()->setUpdatesEnabled(true);
                deviceConfigScrollArea->viewport()->update();
            }
            if (scrollUpdatesEnabled && deviceConfigScrollArea)
            {
                deviceConfigScrollArea->setUpdatesEnabled(true);
                deviceConfigScrollArea->update();
            }
            if (pageUpdatesEnabled && deviceConfigPage)
            {
                deviceConfigPage->setUpdatesEnabled(true);
                deviceConfigPage->update();
            }
        });

    state_->remote_sky_mode_ = index == 1;
    if (state_->ai8_device_session_)
    {
        const auto backend = state_->remote_sky_mode_
            ? VaporView::Ground::Devices::Ai8Backend::Remote
            : VaporView::Ground::Devices::Ai8Backend::Local;
        if (state_->ai8_temperature_controller_panel_ && state_->ai8_device_session_->backend() != backend)
        {
            state_->ai8_temperature_controller_panel_->discardPendingWrites();
        }
        state_->ai8_device_session_->setBackend(backend);
        if (state_->ai8_temperature_controller_panel_)
        {
            const auto page = state_->ai8_temperature_controller_panel_->currentPageData();
            state_->ai8_device_session_->activatePage(page.page, page.selection);
        }
    }
    if (state_->epsilon_device_session_)
    {
        state_->epsilon_device_session_->setBackend(
            state_->remote_sky_mode_
                ? VaporView::Ground::Devices::EpsilonBackend::Remote
                : VaporView::Ground::Devices::EpsilonBackend::Local);
    }
    if (state_->rd105_device_session_)
    {
        state_->rd105_device_session_->setBackend(
            state_->remote_sky_mode_
                ? VaporView::Ground::Devices::Rd105Backend::Remote
                : VaporView::Ground::Devices::Rd105Backend::Local);
    }
    clearRemoteSkyDataUi();
    syncDeviceConfigEpsilonPanelFromSettings();
    if (state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setRemoteSkyMode(state_->remote_sky_mode_);
    }
    if (state_->remote_sky_mode_)
    {
        syncDeviceConfigPageForCurrentTarget();
    }
    else
    {
        refreshDeviceConfigUiFromLocalModel();
    }
    saveRememberedInputState();
    updateDeviceConfigTexts();
    updateSourceModeUi();
    // The RTK page keeps one embedded dialog instance alive across source
    // switches.  Refresh its transport endpoint here as well, otherwise a
    // dialog that was opened in Remote mode keeps the Remote Sky sink (and its
    // disabled output combo) after switching back to Local.
    syncRtkConfigPageState();
    requestRemoteSkyConfigIfAvailable(false);
    if (state_->fpga_page_) {
        state_->fpga_page_->setTransportConnected(false);
        state_->fpga_page_->setConfiguration(isRemoteSkyMode() ? state_->fpga_session_.remoteConfig : state_->fpga_config_);
        updateFpgaPageBackend();
    }
    updateRecordingStatusLabel();
}

void MainWindow::updateSourceModeUi()
{
    const bool remote = isRemoteSkyMode();
    const bool localInputsEnabled = !remote && (isUiTestMode() || !state_->is_connected_) &&
        !state_->connection_attempt_in_progress_ && !state_->port_detection_in_progress_ && !state_->epsilon_reconfigure_in_progress_;
    const QList<QWidget*> localWidgets = {state_->device_config_.epsilon_port_combo, state_->device_config_.epsilon_baud_combo,
                                          state_->device_config_.ptb_port_combo, state_->device_config_.ptb_baud_combo,
                                          state_->device_config_.hc2a_port_combo, state_->device_config_.hc2a_baud_combo,
                                          state_->device_config_.lidar_port_combo, state_->device_config_.lidar_baud_combo,
                                          state_->device_config_.temperature_port_combo, state_->device_config_.temperature_baud_combo,
                                          state_->device_config_.epsilon_packet_rates_btn,
                                          state_->device_config_.ptb_rate_combo, state_->device_config_.hc2a_rate_combo,
                                          state_->device_config_.lidar_rate_combo, state_->device_config_.temperature_rate_combo,
                                          state_->device_config_.ai8_temperature_rate_combo,
                                          state_->device_config_.ptb_source_combo,
                                          state_->device_config_.hc2a_source_combo};
    for (QWidget *widget : localWidgets)
    {
        if (widget)
        {
            widget->setEnabled(localInputsEnabled);
        }
    }
    if (state_->device_config_.auto_detect_ports_btn)
    {
        const bool remoteDetectionAvailable = remote && (isUiTestMode() ||
            (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()));
        state_->device_config_.auto_detect_ports_btn->setEnabled(remote
            ? remoteDetectionAvailable
            : (isUiTestMode() || !state_->is_connected_) && !state_->connection_attempt_in_progress_);
    }
    if (state_->source_mode_switch_)
    {
        state_->source_mode_switch_->setSwitchChecked(remote, state_->source_mode_switch_->switchChecked() != remote);
    }
    const bool remoteActionsAvailable = remote && (isUiTestMode() ||
        (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen()));
    setRemoteDeviceButtonsEnabled(remoteActionsAvailable);
    updateTemperatureControllerTitleText();
    updateTemperatureTitleButtonsState();
    updateRemoteTelemetrySummaryLabel();
    updateHomeDeviceStatusCapsules();
    updateConfigCardHeightForSourceMode();
    updateDeviceConfigState();
}

int MainWindow::scaledConfiguredHeight(QWidget *widget, int baseHeight) const
{
    if (widget && widget->property(kBaseMinHeightProperty).isValid())
    {
        return scalePixels(baseHeight);
    }
    return baseHeight;
}

int MainWindow::homeDeviceOverviewContentMinimumWidth() const
{
    if (!state_->config_group_)
    {
        return 0;
    }

    QWidget *homeDevices =
        state_->config_group_->findChild<QWidget *>(QStringLiteral("homeOverviewDeviceGrid"));
    if (!homeDevices)
    {
        return 0;
    }

    const QMargins cardMargins = state_->config_group_->layout()
        ? state_->config_group_->layout()->contentsMargins()
        : QMargins();
    QWidget *body = state_->config_group_->findChild<QWidget *>(QStringLiteral("homeOverviewDeviceBody"));
    const QMargins bodyMargins = body && body->layout()
        ? body->layout()->contentsMargins()
        : QMargins(scalePixels(kHomeOverviewBodyPadding),
                   scalePixels(kHomeOverviewBodyPadding),
                   scalePixels(kHomeOverviewBodyPadding),
                   scalePixels(kConfigHomeBodyBottomPadding));
    const int deviceControlsWidth = std::max(
        homeDevices->minimumWidth(),
        std::max(homeDevices->minimumSizeHint().width(), homeDevices->sizeHint().width()));
    return deviceControlsWidth +
           cardMargins.left() +
           cardMargins.right() +
           bodyMargins.left() +
           bodyMargins.right();
}

void MainWindow::updateHomeDeviceOverviewMinimumWidth()
{
    if (!state_->config_group_)
    {
        return;
    }

    if (QWidget *homeDevices =
            state_->config_group_->findChild<QWidget *>(QStringLiteral("homeOverviewDeviceGrid")))
    {
        homeDevices->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        const QList<QWidget *> columns =
            homeDevices->findChildren<QWidget *>(QStringLiteral("homeDeviceColumn"),
                                                  Qt::FindDirectChildrenOnly);
        for (QWidget *column : columns)
        {
            if (QLayout *columnLayout = column->layout())
            {
                columnLayout->setSizeConstraint(QLayout::SetFixedSize);
                columnLayout->invalidate();
                columnLayout->activate();
            }
        }
        if (QLayout *deviceLayout = homeDevices->layout())
        {
            deviceLayout->setSizeConstraint(QLayout::SetFixedSize);
            deviceLayout->invalidate();
            deviceLayout->activate();
        }
        if (state_->data_telemetry_summary_card_)
        {
            state_->data_telemetry_summary_card_->setFixedWidth(homeDevices->minimumWidth());
        }
    }

    const int contentMinimumWidth = homeDeviceOverviewContentMinimumWidth();
    state_->config_group_->setMinimumWidth(contentMinimumWidth);

    if (!state_->home_overview_splitter_ || !state_->home_temperature_overview_column_)
    {
        return;
    }

    if (state_->temperature_overview_group_)
    {
        QLayout *layout = state_->temperature_overview_group_->layout();
        layout->invalidate();
        const int minimumWidth = std::max(kHomeOverviewTemperatureMinWidth,
                                          layout->totalMinimumSize().width());
        state_->temperature_overview_group_->setMinimumWidth(minimumWidth);
        int columnMinimumWidth = minimumWidth;
        if (state_->ai8_temperature_overview_group_)
        {
            QLayout *ai8Layout = state_->ai8_temperature_overview_group_->layout();
            ai8Layout->invalidate();
            const int ai8MinimumWidth = std::max(kHomeOverviewTemperatureMinWidth,
                                                ai8Layout->totalMinimumSize().width());
            state_->ai8_temperature_overview_group_->setMinimumWidth(ai8MinimumWidth);
            columnMinimumWidth = std::max(columnMinimumWidth, ai8MinimumWidth);
        }
        state_->home_temperature_overview_column_->setMinimumWidth(columnMinimumWidth);
    }

    QSplitter *overviewSplitter = state_->home_overview_splitter_;
    const bool darkTheme = qApp && qApp->property(kAppDarkThemeProperty).toBool();
    const QVariant previousTheme = overviewSplitter->property(kHomeOverviewDeviceThemeProperty);
    // A theme repolish can briefly report smaller label size hints. Keep an
    // auto-managed card at its current width during that transition; language
    // changes still follow the normal minimum-width convergence below.
    const bool themeChanged = previousTheme.isValid() && previousTheme.toBool() != darkTheme;
    overviewSplitter->setProperty(kHomeOverviewDeviceThemeProperty, darkTheme);
    // Three-column overview sizes are proportional to all three content minima.
    if (overviewSplitter->orientation() == Qt::Vertical || overviewSplitter->indexOf(state_->env_group_) >= 0)
        return;

    auto rememberAutoMinimumWidth = [this, contentMinimumWidth]() {
        state_->home_overview_splitter_->setProperty(
            kHomeOverviewDeviceAutoMinimumWidthProperty,
            contentMinimumWidth);
    };
    auto setAutoManagedSizes = [this](int leftWidth, int rightWidth) {
        state_->home_overview_splitter_->setProperty(
            kHomeOverviewDeviceProgrammaticResizeProperty,
            true);
        state_->home_overview_splitter_->setSizes({leftWidth, rightWidth});
        state_->home_overview_splitter_->setProperty(
            kHomeOverviewDeviceProgrammaticResizeProperty,
            false);
        state_->home_overview_splitter_->setProperty(
            kHomeOverviewDeviceAutoManagedWidthProperty,
            true);
    };

    const QList<int> sizes = state_->home_overview_splitter_->sizes();
    if (sizes.size() < 2)
    {
        rememberAutoMinimumWidth();
        return;
    }

    const int availableWidth = std::max(0,
                                        std::max(state_->home_overview_splitter_->width(),
                                                 sizes.at(0) + sizes.at(1) + state_->home_overview_splitter_->handleWidth()) -
                                            state_->home_overview_splitter_->handleWidth());
    const int rightMinimumWidth = state_->home_temperature_overview_column_->minimumWidth();
    if (availableWidth < contentMinimumWidth + rightMinimumWidth)
    {
        rememberAutoMinimumWidth();
        return;
    }

    bool hadPreviousAutoMinimum = false;
    const int previousAutoMinimumWidth = state_->home_overview_splitter_
                                             ->property(kHomeOverviewDeviceAutoMinimumWidthProperty)
                                             .toInt(&hadPreviousAutoMinimum);
    const bool autoManagedWidth = state_->home_overview_splitter_
                                      ->property(kHomeOverviewDeviceAutoManagedWidthProperty)
                                      .toBool();
    const bool belowCurrentMinimum = sizes.at(0) < contentMinimumWidth;
    const bool autoMinimumShrank =
        !themeChanged &&
        autoManagedWidth &&
        hadPreviousAutoMinimum &&
        previousAutoMinimumWidth > contentMinimumWidth;
    const bool followsPreviousAutoMinimum =
        autoMinimumShrank &&
        previousAutoMinimumWidth > contentMinimumWidth &&
        std::abs(sizes.at(0) - previousAutoMinimumWidth) <= 1;
    const bool shouldFollowAutoMinimum =
        !themeChanged &&
        autoMinimumShrank &&
        sizes.at(0) >= contentMinimumWidth;
    if (!belowCurrentMinimum && !followsPreviousAutoMinimum && !shouldFollowAutoMinimum)
    {
        rememberAutoMinimumWidth();
        return;
    }

    setAutoManagedSizes(contentMinimumWidth,
                        std::max(rightMinimumWidth, availableWidth - contentMinimumWidth));
    rememberAutoMinimumWidth();
}

void MainWindow::updateConfigCardHeightForSourceMode()
{
    if (state_->updating_overview_height_ || !state_->config_group_)
    {
        return;
    }

    QScopedValueRollback guard(state_->updating_overview_height_, true);
    int minimumHeight = scaledConfiguredHeight(state_->config_group_, kConfigCardMinHeight);
    if (state_->data_telemetry_summary_card_)
    {
        updateHomeDeviceOverviewMinimumWidth();
        const int summaryWidth = std::max(state_->data_telemetry_summary_card_->width(),
                                          state_->data_telemetry_summary_card_->minimumWidth());
        auto *radio = state_->data_telemetry_summary_card_->findChild<QFrame *>("homeRadioLinkCard");
        const int gap = scalePixels(4);
        state_->data_telemetry_summary_card_->layout()->setSpacing(gap);
        int leftMinimum = 0;
        for (auto *sectionLayout : {state_->data_telemetry_summary_layout_, state_->data_telemetry_link_summary_layout_}) {
            if (!sectionLayout) continue;
            auto *section = sectionLayout->parentWidget();
            const auto margins = sectionLayout->contentsMargins();
            for (auto *pill : section->findChildren<QFrame *>("homeTelemetrySummaryPill"))
                leftMinimum = std::max(leftMinimum, pill->minimumWidth() + margins.left() +
                    margins.right() + section->width() - section->contentsRect().width());
        }
        const int radioWidth = radio ? std::max(radio->minimumSizeHint().width(),
            std::min({summaryWidth * 3 / 10, scalePixels(62), summaryWidth - gap - leftMinimum})) : 0;
        if (radio) radio->setFixedWidth(radioWidth);
        const int leftWidth = summaryWidth - radioWidth - gap;
        reflowHomeDeviceSummary(state_->data_telemetry_summary_layout_, leftWidth,
                                scalePixels(28), scalePixels(2), scalePixels(2), kHomeWaveformFeatureRateIndex);
        reflowHomeDeviceSummary(state_->data_telemetry_link_summary_layout_, leftWidth,
                                scalePixels(28), scalePixels(2), scalePixels(2));
        if (QLayout *summaryLayout = state_->data_telemetry_summary_card_->layout())
        {
            summaryLayout->invalidate();
            summaryLayout->activate();
        }
        int summaryHeight = std::max(state_->data_telemetry_summary_card_->sizeHint().height(),
                                     state_->data_telemetry_summary_card_->minimumSizeHint().height());
        summaryHeight = std::max(summaryHeight + scalePixels(kHomeTelemetrySummaryHeightPadding),
                                 scalePixels(kMainPageInputHeight));
        state_->data_telemetry_summary_card_->setMinimumHeight(summaryHeight);
        state_->data_telemetry_summary_card_->setMaximumHeight(summaryHeight);
        // Include the styled capsule heights, the wrapped rate rows and all card margins.
        QLayout *cardLayout = state_->config_group_->layout();
        cardLayout->invalidate();
        minimumHeight = std::max(minimumHeight, cardLayout->totalSizeHint().height());
    }

    if (state_->temperature_overview_panel_ && state_->temperature_overview_inline_title_lbl_)
    {
        auto *status = state_->temperature_overview_panel_->titleStatusWidget();
        auto *title = state_->temperature_overview_inline_title_lbl_->parentWidget();
        auto *bar = title->parentWidget();
        auto *titleLayout = qobject_cast<QBoxLayout *>(bar->layout());
        const QMargins margins = titleLayout->contentsMargins();
        const int inlineWidth = std::max(title->minimumWidth(), title->sizeHint().width()) +
            std::max(status->minimumWidth(), status->sizeHint().width()) +
            titleLayout->spacing() + margins.left() + margins.right();
        titleLayout->setDirection(bar->contentsRect().width() < inlineWidth
            ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        titleLayout->activate();
        state_->temperature_overview_group_->layout()->activate();
    }

    const auto naturalCardHeight = [](QWidget *card) {
        return card ? std::max(card->minimumSizeHint().height(), card->sizeHint().height()) : 0;
    };
    const int naturalLaserHeight = naturalCardHeight(state_->temperature_overview_group_);
    const int naturalAi8Height = naturalCardHeight(state_->ai8_temperature_overview_group_);
    const int overviewGap = naturalLaserHeight > 0 && naturalAi8Height > 0
        ? std::max(0, state_->home_temperature_overview_column_->layout()->spacing()) : 0;
    // Match the complete temperature stack (including its gap) to the environment card.
    const int overviewColumnMinimumHeight = std::max({minimumHeight,
        naturalLaserHeight + overviewGap + naturalAi8Height, naturalCardHeight(state_->env_group_)});
    const int laserOverviewHeight = naturalLaserHeight;
    const int ai8OverviewHeight = overviewColumnMinimumHeight - overviewGap - laserOverviewHeight;
    minimumHeight = overviewColumnMinimumHeight;
    state_->config_group_->setProperty(kMainCardMinimumHeightProperty, minimumHeight);
    state_->config_group_->setMinimumHeight(minimumHeight);
    if (state_->env_group_)
    {
        const bool besideMotion = state_->sensor_card_splitter_ &&
            state_->sensor_card_splitter_->indexOf(state_->env_group_) >= 0 &&
            state_->sensor_card_splitter_->orientation() == Qt::Horizontal;
        state_->env_group_->setMinimumHeight(minimumHeight);
        state_->env_group_->setMaximumHeight(besideMotion ? QWIDGETSIZE_MAX : minimumHeight);
    }
    if (state_->home_overview_splitter_)
    {
        const int contentMinimumHeight = minimumHeight;
        state_->home_overview_splitter_->setProperty(kMainCardMinimumHeightProperty,
                                                     contentMinimumHeight);
        const int targetHeight = contentMinimumHeight;
        if (state_->config_group_->minimumHeight() != minimumHeight ||
            state_->config_group_->maximumHeight() != targetHeight)
        {
            state_->config_group_->setMinimumHeight(minimumHeight);
            state_->config_group_->setMaximumHeight(targetHeight);
        }
        if (state_->home_temperature_overview_column_ &&
            (state_->home_temperature_overview_column_->minimumHeight() != overviewColumnMinimumHeight ||
             state_->home_temperature_overview_column_->maximumHeight() != targetHeight))
        {
            state_->home_temperature_overview_column_->setMinimumHeight(overviewColumnMinimumHeight);
            state_->home_temperature_overview_column_->setMaximumHeight(targetHeight);
        }
        if (state_->temperature_overview_group_ &&
            (state_->temperature_overview_group_->minimumHeight() != laserOverviewHeight ||
             state_->temperature_overview_group_->maximumHeight() != laserOverviewHeight))
        {
            state_->temperature_overview_group_->setFixedHeight(laserOverviewHeight);
        }
        if (state_->ai8_temperature_overview_group_ &&
            (state_->ai8_temperature_overview_group_->minimumHeight() != ai8OverviewHeight ||
             state_->ai8_temperature_overview_group_->maximumHeight() != targetHeight - overviewGap - laserOverviewHeight))
        {
            state_->ai8_temperature_overview_group_->setMinimumHeight(ai8OverviewHeight);
            state_->ai8_temperature_overview_group_->setMaximumHeight(targetHeight - overviewGap - laserOverviewHeight);
        }
        const int splitterHeight = state_->home_overview_splitter_->orientation() == Qt::Vertical
            ? targetHeight + overviewColumnMinimumHeight + state_->home_overview_splitter_->handleWidth()
            : targetHeight;
        if (state_->home_overview_splitter_->minimumHeight() != splitterHeight ||
            state_->home_overview_splitter_->maximumHeight() != splitterHeight)
        {
            state_->home_overview_splitter_->setFixedHeight(splitterHeight);
        }
        return;
    }
    if (state_->config_group_->height() < minimumHeight)
    {
        state_->config_group_->setFixedHeight(minimumHeight);
    }
}

void MainWindow::clearRemoteSkyDataUi()
{
    state_->fpga_position_valid_ = false;
    state_->fpga_position_time_ = {};
    state_->fpga_display_position_.reset();
    state_->current_remote_epsilon_validity_flags_ = 0;
    state_->remote_sky_controller_->reset();
    state_->remote_sky_serial_ports_.clear();
    if (isRemoteSkyMode()) syncRtkConfigPageState();
    if (state_->ai8_device_session_)
    {
        state_->ai8_device_session_->setRemoteAvailable(false);
    }
    if (state_->epsilon_device_session_)
    {
        state_->epsilon_device_session_->setRemoteAvailable(false);
    }
    if (state_->rd105_device_session_)
    {
        state_->rd105_device_session_->setRemoteAvailable(false);
    }
    state_->remote_sky_online_ = false;
    state_->remote_wave_stream_requested_ = false;
    state_->remote_wave_stream_enable_pending_ = false;
    state_->remote_wave_stream_auto_start_ = true;
    clearPendingRemoteWaveTcpConnection();
    state_->remote_status_ = VaporView::TelemetryStatus();
    state_->remote_recording_state_ = 0;
    state_->home_device_data_state_.clear();

    state_->current_epsilon_ = VaporView::EpsilonData();
    state_->current_gnss_ = VaporView::GnssData();
    state_->current_imu_ = VaporView::ImuData();
    state_->current_ptb_ = VaporView::PtbData();
    state_->current_hc2a_ = VaporView::Hc2aData();
    state_->current_lidar_ = VaporView::LidarData();
    state_->current_temperature_controller_ = VaporView::TemperatureControllerData();

    state_->current_ptb_.error_message = remoteNoDataText(state_->is_english_).toStdString();
    state_->current_hc2a_.error_message = remoteNoDataText(state_->is_english_).toStdString();
    state_->current_lidar_.error_message = remoteNoDataText(state_->is_english_).toStdString();
    if (state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setRemoteWaveTcpState(VaporView::DeviceState::Disconnected);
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
        state_->device_panel_coordinator_->clearRates();
        state_->device_panel_coordinator_->updateAllData(
            state_->current_epsilon_, state_->current_gnss_, 0,
            state_->current_imu_, 0, state_->current_ptb_, state_->current_hc2a_,
            state_->current_lidar_, state_->current_temperature_controller_);
    }
    updateEnvironmentStatusIcons(false, false, false);
    updateSourceModeUi();
    updateHomeDeviceStatusCapsules();
    updateRecordingStatusLabel();
}

void MainWindow::markRemoteSkyLinkClosed()
{
#ifdef VAPORVIEW_HAS_OSGEARTH
    // Finalize the tail with the samples already received before releasing this link's clock.
    flushFlightPositions(std::numeric_limits<quint64>::max());
#endif
    state_->sent_preview_calibration_.clear();
    clearFlightMeasurements();
    state_->remote_connect_devices_pending_ = false;
    state_->fpga_home_connect_queue_.clear();
    state_->remote_sky_controller_->markLinkClosed();
    state_->fpga_position_valid_ = false;
    state_->fpga_position_time_ = {};
    state_->fpga_display_position_.reset();
    state_->remote_serial_detection_pending_ = false;
    state_->port_detection_in_progress_ = false;
    state_->remote_serial_detection_seq_ = 0;
    state_->remote_serial_detection_cancel_seq_ = 0;
    state_->remote_sky_online_ = false;
    state_->remote_wave_stream_requested_ = false;
    state_->remote_wave_stream_enable_pending_ = false;
    clearPendingRemoteWaveTcpConnection();
    finishRemoteSkyConfigRead();
    state_->remote_config_session_.applying = false;
    state_->remote_config_session_.saving = false;
    state_->remote_config_session_.applyGeneration = 0;
    state_->remote_config_session_.earlyApplyResult.reset();
    state_->remote_config_session_.applyReadbackTarget.reset();
    state_->remote_sky_serial_ports_.clear();
    state_->remote_config_apply_completion_ = {};
    syncRtkConfigPageState();
    if (state_->remote_config_session_.loaded)
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Telemetry link closed. Showing last loaded Remote Sky config.")
            : QStringLiteral("天地数传已断开，当前显示上次读取到的天空端配置。"));
    }
    else
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Telemetry link closed. Remote Sky config is not loaded.")
            : QStringLiteral("天地数传已断开，尚未读取天空端配置。"));
    }
    if (state_->ai8_device_session_)
    {
        state_->ai8_device_session_->setRemoteAvailable(false);
    }
    if (state_->epsilon_device_session_)
    {
        state_->epsilon_device_session_->setRemoteAvailable(false);
    }
    if (state_->rd105_device_session_)
    {
        state_->rd105_device_session_->setRemoteAvailable(false);
    }
    state_->remote_recording_state_ = 0;
    state_->remote_status_.recording_state = 0;
    if (state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setRemoteWaveTcpState(VaporView::DeviceState::Disconnected);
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
    refreshRemoteSkyDataUi();
    updateSourceModeUi();
    updateHomeDeviceStatusCapsules();
    updateRecordingStatusLabel();
}

void MainWindow::maybeConnectRemoteDevices()
{
    auto *remote = state_->remote_sky_controller_.get();
    if (!state_->remote_connect_devices_pending_ || !isRemoteSkyMode() || isUiTestMode()
        || !remote || !remote->isOpen() || !state_->remote_sky_online_
        || !state_->remote_config_session_.loaded || state_->remote_config_session_.pending()
        || state_->remote_config_session_.loadedGeneration != remote->linkGeneration()) return;
    // The FPGA status identifies simulated channels; do not build a partial queue before it arrives.
    if (isFpgaRelayPath() && state_->fpga_session_.remoteStatus.isEmpty()) return;
    state_->remote_connect_devices_pending_ = false;
    state_->remote_wave_stream_auto_start_ = true;
    if (isFpgaRelayPath()) {
        using VaporView::SkyDeviceId;
        state_->fpga_home_connect_queue_ = {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a,
            SkyDeviceId::Lidar, SkyDeviceId::Ai8TemperatureController, SkyDeviceId::Bmp390,
            SkyDeviceId::Sht45, SkyDeviceId::Tec103InSitu, SkyDeviceId::Tec103Remote, SkyDeviceId::WaveTcp};
        connectNextHomeFpgaDevice();
    } else {
        remote->sendCommand(VaporView::CommandId::ConnectAllDevices);
    }
}

bool MainWindow::remoteDeviceDataValid(VaporView::SkyDeviceId device, qint64 timeout_ms) const
{
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        return false;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (!state_->remote_sky_controller_->statusFresh(nowMs))
    {
        return false;
    }
    const auto deviceState = isFpgaRelayPath() ? homeFpgaDeviceState(device)
        : state_->remote_sky_controller_->deviceState(device);
    if (deviceState != VaporView::DeviceState::Connected)
    {
        return false;
    }
    if (device == VaporView::SkyDeviceId::Bmp390 || device == VaporView::SkyDeviceId::Sht45) {
        const auto source = device == VaporView::SkyDeviceId::Bmp390 ? 0x43 : 0x44;
        const quint32 polling = homeFpgaRegisters().value(0x6000 + (source - 0x40) * 0x100 + 0x14, 1000);
        timeout_ms = isFpgaRelayPath() ? qMax<qint64>(4000, quint64(polling) * 3) : 4000;
    }
    return state_->remote_sky_controller_->deviceDataFresh(device, nowMs, timeout_ms);
}

QString MainWindow::remoteDeviceInvalidText(VaporView::SkyDeviceId device, qint64 timeout_ms) const
{
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        return remoteDisconnectedText(state_->is_english_);
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (state_->remote_sky_controller_->lastStatusMs() <= 0)
    {
        return remoteNoDataText(state_->is_english_);
    }
    if (!state_->remote_sky_controller_->statusFresh(nowMs))
    {
        return remoteStaleText(state_->is_english_);
    }
    if (isFpgaRelayPath() && std::chrono::steady_clock::now() - state_->fpga_session_.statusTime >= std::chrono::seconds(4))
        return remoteStaleText(state_->is_english_);
    const auto deviceState = isFpgaRelayPath() ? homeFpgaDeviceState(device)
        : state_->remote_sky_controller_->deviceState(device);
    if (deviceState == VaporView::DeviceState::Disabled)
        return state_->is_english_ ? QStringLiteral("Not enabled") : QStringLiteral("未启用");
    if (deviceState == VaporView::DeviceState::Error)
        return state_->is_english_ ? QStringLiteral("Error") : QStringLiteral("异常");
    if (deviceState != VaporView::DeviceState::Connected)
    {
        if (isFpgaRelayPath() && !homeFpgaRegisters().isEmpty())
            return state_->is_english_ ? QStringLiteral("Not enabled") : QStringLiteral("未启用");
        return remoteDisconnectedText(state_->is_english_);
    }
    const qint64 lastDataMs = state_->remote_sky_controller_->lastDeviceDataMs(device);
    if (lastDataMs <= 0)
    {
        return remoteNoDataText(state_->is_english_);
    }
    if (device == VaporView::SkyDeviceId::Bmp390 || device == VaporView::SkyDeviceId::Sht45) {
        const auto source = device == VaporView::SkyDeviceId::Bmp390 ? 0x43 : 0x44;
        const quint32 polling = homeFpgaRegisters().value(0x6000 + (source - 0x40) * 0x100 + 0x14, 1000);
        timeout_ms = isFpgaRelayPath() ? qMax<qint64>(4000, quint64(polling) * 3) : 4000;
    }
    if (!state_->remote_sky_controller_->deviceDataFresh(device, nowMs, timeout_ms))
    {
        return remoteStaleText(state_->is_english_);
    }
    return remoteNoDataText(state_->is_english_);
}

double MainWindow::remotePacketRate(VaporView::MsgType type) const
{
    return state_->remote_sky_controller_->packetRate(type);
}

double MainWindow::remoteWaveformPacketRate(quint16 channelId) const
{
    return state_->remote_sky_controller_->waveformPacketRate(channelId);
}

MainWindow::RemoteTelemetrySummarySections MainWindow::remoteTelemetrySummarySections() const
{
    const bool uiTestMode = isUiTestMode() && !state_->session_replay_ && state_->ui_test_model_;
    const bool localFpga = isFpgaRelayPath() && (uiTestMode || !isRemoteSkyMode());
    VaporView::Ground::Devices::UiTestSnapshot uiTestSnapshot;
    if (uiTestMode)
    {
        const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_;
        uiTestSnapshot = state_->ui_test_model_->snapshot(elapsed);
    }
    const bool connected = uiTestMode ? !uiTestSnapshot.dataStalled && (!localFpga || state_->fpga_sim_ready_)
        : (!localFpga && state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen());

    auto hasDeviceData = [this, connected, localFpga](VaporView::SkyDeviceId device, qint64 timeoutMs) {
        if(localFpga) {
            if(homeFpgaDeviceState(device)!=VaporView::DeviceState::Connected)return false;
            if(device==VaporView::SkyDeviceId::WaveTcp) {
                const auto now=std::chrono::steady_clock::now();
                for(const auto& time:state_->fpga_wave_times_)if(now-time<std::chrono::milliseconds(timeoutMs))return true;
                return false;
            }
            return state_->fpga_sources_.contains(homeFpgaSensorSource(device));
        }
        if (!isRemoteSkyMode())
        {
            if (!homeDeviceConnected(device)) return false;
            return localDeviceDataFresh(device, timeoutMs);
        }
        return connected && remoteDeviceDataValid(device, timeoutMs);
    };
    auto hasUiTestDeviceData = [this, &uiTestSnapshot](VaporView::SkyDeviceId device) {
        switch (device)
        {
        case VaporView::SkyDeviceId::Epsilon:
            return uiTestSnapshot.epsilon.valid;
        case VaporView::SkyDeviceId::Ptb:
            return uiTestSnapshot.ptb.valid;
        case VaporView::SkyDeviceId::Hc2a:
            return uiTestSnapshot.hc2a.valid;
        case VaporView::SkyDeviceId::Lidar:
            return uiTestSnapshot.lidar.valid;
        case VaporView::SkyDeviceId::TemperatureController:
            return uiTestSnapshot.temperature.valid;
        case VaporView::SkyDeviceId::Ai8TemperatureController:
            return uiTestSnapshot.ai8Temperature.valid;
        case VaporView::SkyDeviceId::Bmp390:
        case VaporView::SkyDeviceId::Sht45:
            return state_->internal_environment_.value(device == VaporView::SkyDeviceId::Bmp390 ? 0x43 : 0x44).validity.measurement;
        case VaporView::SkyDeviceId::WaveTcp:
            return state_->ui_test_model_->deviceState(VaporView::SkyDeviceId::WaveTcp) ==
                       VaporView::DeviceState::Connected &&
                   !uiTestSnapshot.rawWaveform.isEmpty();
        case VaporView::SkyDeviceId::All:
            return false;
        }
        return false;
    };

    auto hasText = [this](bool hasData) {
        return hasData
            ? (state_->is_english_ ? QStringLiteral("data") : QStringLiteral("有数据"))
            : (state_->is_english_ ? QStringLiteral("none") : QStringLiteral("无数据"));
    };

    auto packetRate = [this, uiTestMode, localFpga, &uiTestSnapshot](VaporView::MsgType type) {
        if(localFpga)return 0.0;
        if (!uiTestMode)
        {
            return remotePacketRate(type);
        }
        switch (type)
        {
        case VaporView::MsgType::TelemetryBasic:
            return uiTestSnapshot.epsilonRateHz;
        case VaporView::MsgType::WaveformFeature:
            return uiTestSnapshot.waveformFeatureRateHz;
        case VaporView::MsgType::TelemetryStatus:
            return uiTestSnapshot.telemetryStatusRateHz;
        default:
            return 0.0;
        }
    };
    auto waveformRate = [this, uiTestMode, localFpga, &uiTestSnapshot](quint16 channelId) {
        if(localFpga)return 0.0;
        if (!uiTestMode)
        {
            return remoteWaveformPacketRate(channelId);
        }
        return channelId == 1
            ? uiTestSnapshot.rawWaveformRateHz
            : uiTestSnapshot.harmonicWaveformRateHz;
    };

    const double waveCaptureRateHz = uiTestMode
        ? uiTestSnapshot.waveCaptureRateHz
        : static_cast<double>(state_->remote_status_.wave_tcp_actual_rate_hz);
    const QString actualWaveRate = formatFrequencyText(
        connected ? waveCaptureRateHz : 0.0);
    const double rxBps = connected
        ? (uiTestMode ? uiTestSnapshot.receiveBitsPerSecond : state_->remote_sky_controller_->receiveBitsPerSecond())
        : 0.0;
    const double txBps = connected
        ? (uiTestMode ? uiTestSnapshot.transmitBitsPerSecond : state_->remote_sky_controller_->transmitBitsPerSecond())
        : 0.0;
    const bool linkRateAvailable = connected;
    const bool statusFresh = connected && (uiTestMode ||
        (state_->remote_sky_controller_ &&
         state_->remote_sky_controller_->statusFresh(QDateTime::currentMSecsSinceEpoch())));
    const quint8 recordingState = uiTestMode ? 0 : state_->remote_status_.recording_state;
    const quint64 reportedDiskFreeBytes = uiTestMode
        ? static_cast<quint64>(128) * 1024ULL * 1024ULL * 1024ULL
        : state_->remote_status_.disk_free_bytes;
    const quint64 diskFreeBytes = reportedDiskFreeBytes > (100ULL << 40) ? 0 : reportedDiskFreeBytes;
    const quint32 crcErrorCount = uiTestMode ? 0U : state_->remote_status_.crc_error_count;
    const QString unavailableText = QStringLiteral("--");

    auto makeItem = [](const QString& label,
                       const QString& value,
                       bool hasData,
                       const QString& valueWidthText = QString(),
                       bool compactAvailabilityValue = false) {
        RemoteTelemetrySummarySections::Item item;
        item.label = label;
        item.value = value;
        item.valueWidthText = valueWidthText;
        item.hasData = hasData;
        item.compactAvailabilityValue = compactAvailabilityValue;
        return item;
    };

    QList<RemoteTelemetrySummarySections::Item> rateRows;
    QList<RemoteTelemetrySummarySections::Item> linkRows;
    QList<RemoteTelemetrySummarySections::Item> linkStatusRows;
    QList<RemoteTelemetrySummarySections::Item> deviceRows;
    const QString frequencyWidthText = QStringLiteral("100.0 Hz");
    const QString bitRateWidthText = uiTestMode
        ? QStringLiteral("999.9 Mbps")
        : QStringLiteral("999.9 kbps");
    auto appendPacketRate = [&](VaporView::MsgType type, const QString& label) {
        const double rate = packetRate(type);
        rateRows << makeItem(label, formatFrequencyText(rate), connected && rate > 0.0, frequencyWidthText);
    };
    auto appendWaveformRate = [&](quint16 channelId, const QString& label) {
        const double rate = waveformRate(channelId);
        rateRows << makeItem(label, formatFrequencyText(rate), connected && rate > 0.0, frequencyWidthText);
    };
    auto appendDevice = [&](VaporView::SkyDeviceId device, qint64 timeoutMs, const QString& label) {
        const bool hasData = uiTestMode && !localFpga ? hasUiTestDeviceData(device) : hasDeviceData(device, timeoutMs);
        const bool remoteFpga = isRemoteSkyMode() && isFpgaRelayPath() && !isUiTestMode();
        const QString availability = !hasData && remoteFpga
            ? remoteDeviceInvalidText(device, timeoutMs) : hasText(hasData);
        const QString widthText = !remoteFpga ? QString()
            : (state_->is_english_ ? QStringLiteral("Data available") : QStringLiteral("未连接"));
        deviceRows << makeItem(label, availability, hasData,
            widthText, true);
    };
    if (state_->is_english_)
    {
        appendPacketRate(VaporView::MsgType::TelemetryBasic, QStringLiteral("Basic"));
        appendPacketRate(VaporView::MsgType::WaveformFeature, QStringLiteral("Feature"));
        appendPacketRate(VaporView::MsgType::TelemetryStatus, QStringLiteral("Status"));
        appendWaveformRate(1, QStringLiteral("Wave raw"));
        appendWaveformRate(4, QStringLiteral("Wave harm."));
        rateRows << makeItem(isFpgaRelayPath() ? QStringLiteral("FPGA cycles") : QStringLiteral("Wave capture"), actualWaveRate, connected && waveCaptureRateHz > 0.0, frequencyWidthText);
        linkRows << makeItem(QStringLiteral("Sky->Ground"), formatBitRate(rxBps), linkRateAvailable, bitRateWidthText);
        linkRows << makeItem(QStringLiteral("Ground->Sky"), formatBitRate(txBps), linkRateAvailable, bitRateWidthText);
        linkRows << makeItem(QStringLiteral("Total"), formatBitRate(rxBps + txBps), linkRateAvailable, bitRateWidthText);
        linkStatusRows << makeItem(QStringLiteral("Free Disk"),
                                   statusFresh && diskFreeBytes > 0 ? remoteSummaryBytesText(diskFreeBytes) : unavailableText,
                                   statusFresh && diskFreeBytes > 0,
                                   QStringLiteral("1023.9 GB"));
        linkStatusRows << makeItem(QStringLiteral("Record"),
                                   statusFresh ? remoteSummaryRecordingStateText(recordingState, true) : unavailableText,
                                   statusFresh,
                                   QStringLiteral("Recording"));
        linkStatusRows << makeItem(QStringLiteral("CRC"),
                                   statusFresh ? QString::number(crcErrorCount) : unavailableText,
                                   statusFresh && crcErrorCount == 0,
                                   QStringLiteral("999999"));
        appendDevice(VaporView::SkyDeviceId::Epsilon, 2000, QStringLiteral("EPSILON"));
        appendDevice(VaporView::SkyDeviceId::Ptb, 3000, QStringLiteral("PTB"));
        appendDevice(VaporView::SkyDeviceId::Hc2a, 3000, QStringLiteral("HC2A"));
        appendDevice(VaporView::SkyDeviceId::Lidar, 2000, QStringLiteral("SDFM300"));
        appendDevice(VaporView::SkyDeviceId::WaveTcp, 3000, QStringLiteral("Wave"));
    }
    else
    {
        appendPacketRate(VaporView::MsgType::TelemetryBasic, QStringLiteral("基础"));
        appendPacketRate(VaporView::MsgType::WaveformFeature, QStringLiteral("特征值"));
        appendPacketRate(VaporView::MsgType::TelemetryStatus, QStringLiteral("状态"));
        appendWaveformRate(1, QStringLiteral("原始波形"));
        appendWaveformRate(4, QStringLiteral("谐波波形"));
        rateRows << makeItem(QStringLiteral("波形采集"), actualWaveRate, connected && waveCaptureRateHz > 0.0, frequencyWidthText);
        linkRows << makeItem(QStringLiteral("天→地"), formatBitRate(rxBps), linkRateAvailable, bitRateWidthText);
        linkRows << makeItem(QStringLiteral("地→天"), formatBitRate(txBps), linkRateAvailable, bitRateWidthText);
        linkRows << makeItem(QStringLiteral("合"), formatBitRate(rxBps + txBps), linkRateAvailable, bitRateWidthText);
        linkStatusRows << makeItem(QStringLiteral("空闲磁盘"),
                                   statusFresh && diskFreeBytes > 0 ? remoteSummaryBytesText(diskFreeBytes) : unavailableText,
                                   statusFresh && diskFreeBytes > 0,
                                   QStringLiteral("1023.9 GB"));
        linkStatusRows << makeItem(QStringLiteral("记录"),
                                   statusFresh ? remoteSummaryRecordingStateText(recordingState, false) : unavailableText,
                                   statusFresh,
                                   QStringLiteral("记录中"));
        linkStatusRows << makeItem(QStringLiteral("CRC"),
                                   statusFresh ? QString::number(crcErrorCount) : unavailableText,
                                   statusFresh && crcErrorCount == 0,
                                   QStringLiteral("999999"));
        appendDevice(VaporView::SkyDeviceId::Epsilon, 2000, QStringLiteral("EPSILON"));
        appendDevice(VaporView::SkyDeviceId::Ptb, 3000, QStringLiteral("PTB"));
        appendDevice(VaporView::SkyDeviceId::Hc2a, 3000, QStringLiteral("HC2A"));
        appendDevice(VaporView::SkyDeviceId::Lidar, 2000, QStringLiteral("SDFM300"));
        appendDevice(VaporView::SkyDeviceId::WaveTcp, 3000, QStringLiteral("波形"));
    }

    if (isFpgaRelayPath()) {
        rateRows.clear();
        const bool fpgaStatusFresh = connected && (uiTestMode ||
            std::chrono::steady_clock::now() - state_->fpga_session_.statusTime < std::chrono::seconds(4));
        const auto packet = [&](VaporView::MsgType type) {
            if (!connected) return -1.0;
            if (uiTestMode) return uiTestSnapshot.telemetryStatusRateHz;
            return state_->remote_sky_controller_->packetRate(type, true);
        };
        const auto preview = [&](quint16 channel) {
            if (!connected) return -1.0;
            if (uiTestMode) return homeFpgaDeviceState(VaporView::SkyDeviceId::WaveTcp) == VaporView::DeviceState::Connected
                ? uiTestSnapshot.telemetryStatusRateHz : 0.0;
            return state_->remote_sky_controller_->waveformPacketRate(channel, true);
        };
        const auto featureRate = [&](quint16 source) {
            if (!connected) return -1.0;
            if (uiTestMode) return preview(1);
            return state_->remote_sky_controller_->cycleFeatureRate(source);
        };
        const double dlia0 = featureRate(0x30);
        const double dlia1 = featureRate(0x31);
        const auto cycles = state_->fpga_session_.remoteStatus.value("acquisition_cycles").toObject();
        const double cycleWindow = cycles.value("window_ms").toDouble();
        bool cycleCountValid = false;
        const auto cycleCount = cycles.value("count").toString().toULongLong(&cycleCountValid);
        const double cycleRate = cycleCountValid && cycleWindow > 0 && cycles.value("scope") == "dlia0+dlia1"
            ? cycleCount * 1000.0 / cycleWindow : -1.0;
        const double rates[] = {packet(VaporView::MsgType::TelemetryBasic),
            packet(VaporView::MsgType::TelemetryStatus), preview(1), preview(4),
            std::max(dlia0, dlia1), uiTestMode ? preview(1) : cycleRate};
        const QStringList labels = state_->is_english_
            ? QStringList{QStringLiteral("Basic telemetry"), QStringLiteral("Telemetry status"), QStringLiteral("H1/H2 preview"), QStringLiteral("Normalized H2 preview"), QStringLiteral("Waveform features"), QStringLiteral("Acquisition cycles")}
            : QStringList{QStringLiteral("基础遥测"), QStringLiteral("遥测状态"), QStringLiteral("原始波形预览（H1/H2）"), QStringLiteral("归一化二次谐波预览"), QStringLiteral("波形特征值"), QStringLiteral("采集周期频率")};
        const QStringList explanations = {QStringLiteral("地面端每秒收到的基础遥测消息数，包含导航、环境等设备信息。它不是各传感器的采样频率。"),
            QStringLiteral("地面端每秒收到的天空端状态消息数，用于更新设备连接、记录及系统状态。它不表示波形采集频率。"),
            QStringLiteral("FPGA 输出的 H1/H2 波形预览。为节省远程带宽，预览可抽稀；此处显示地面端每秒收到的完整预览数，不是 ADC 采样率，也不代表传输了全部原始点。"),
            QStringLiteral("由同周期 H1/H2 计算得到的归一化二次谐波形状，为 H2/mean(H1)；仅 IQ 格式使用幅值比。显示每秒有效预览更新次数，横轴为周期内采样位置，不是逐周期峰值趋势。"),
            QStringLiteral("完整周期特征包含归一化二次谐波峰值。左侧为 DLIA0（1368 nm 原位），右侧为 DLIA1（816 nm 遥测），分别统计最近 5 秒实收频率。日常监测默认合计 10 Hz，双路持续采集时各约 5 Hz。定标采集期间逐周期上传。"),
            QStringLiteral("天空端每秒实际收到的完整有效 FPGA 波形周期数。它不同于预览接收频率、特征消息接收频率和 ADC 点采样率；不能用配置目标频率或地面接收包数代替。")};
        for (int i = 0; i < 6; ++i) {
            const bool available = connected && (i < 2 || fpgaStatusFresh) && rates[i] >= 0.0;
            const QString value = i == 4
                ? QStringLiteral("%1 + %2 Hz").arg(available ? std::max(0.0, dlia0) : 0.0)
                                               .arg(available ? std::max(0.0, dlia1) : 0.0)
                : formatFrequencyText(available ? rates[i] : 0.0);
            const QString widthText = i == 4 ? QStringLiteral("100.0 + 100.0 Hz") : frequencyWidthText;
            auto item = makeItem(labels[i], value, available, widthText);
            item.tooltip = explanations[i];
            if (i < 4) item.tooltip += QStringLiteral(" 以最近 5 秒收到的事件数除以 5 秒统计；超过 5 秒无事件显示 0.0 Hz。");
            if (i >= 2 && i <= 3)
                item.tooltip += QStringLiteral(" 统计口径：DLIA0（1368 nm 原位）与 DLIA1（816 nm 遥测）两路合计，不是单通道频率。预览未收到或过期时请检查采集和预览上传状态。");
            if (i == 5)
                item.tooltip += QStringLiteral(" 天空端在预览抽稀前统计实际收到的完整有效 DLIA0/1 周期，以周期数除以实际统计时间窗；双通道合计，不使用目标频率或地面特征接收率。旧天空端未提供该统计时显示 0.0 Hz。");
            rateRows << item;
        }
    }

    if (isFpgaRelayPath()) appendDevice(VaporView::SkyDeviceId::TemperatureController, 3000, QStringLiteral("TEC103"));
    else for (const auto device : {VaporView::SkyDeviceId::Tec103InSitu, VaporView::SkyDeviceId::Tec103Remote})
        appendDevice(device, 3000, homeDeviceDisplayName(device, state_->is_english_));
    appendDevice(VaporView::SkyDeviceId::Ai8TemperatureController, 3000, QStringLiteral("AI-8288"));
    appendDevice(VaporView::SkyDeviceId::Bmp390, 3000, QStringLiteral("BMP390"));
    appendDevice(VaporView::SkyDeviceId::Sht45, 3000, QStringLiteral("SHT45"));
    RemoteTelemetrySummarySections sections;
    sections.rateItems = rateRows;
    sections.linkItems = linkRows;
    sections.linkStatusItems = linkStatusRows;
    sections.deviceItems = deviceRows;
    return sections;
}

void MainWindow::reflowDeviceTelemetryData()
{
    auto *card = state_->device_config_.data_telemetry_summary_card;
    auto *panel = state_->device_config_.h300Panel;
    if (!card || !panel || state_->updating_device_summary_) return;
    QScopedValueRollback guard(state_->updating_device_summary_, true);
    auto *container = card->findChild<QWidget *>(QStringLiteral("homeTelemetrySummaryContainer"));
    auto *columnsLayout = panel->parentWidget()->layout();
    if (!container || !columnsLayout) return;
    const QMargins bodyMargins = container->layout()->contentsMargins();
    const int otherWidth = bodyMargins.left() + bodyMargins.right();
    auto *scrollArea = state_->device_config_.page->findChild<QScrollArea *>(QStringLiteral("mainCardsScrollArea"));
    const auto margins = scrollArea->widget()->layout()->contentsMargins();
    const int availableWidth = scrollArea->viewport()->width() - margins.left() - margins.right();
    const int cardPadding = card->layout()->contentsMargins().left() + card->layout()->contentsMargins().right()
        + 2 * card->frameWidth();
    const int bodyWidth = availableWidth - cardPadding - otherWidth - columnsLayout->spacing();
    auto *rate = state_->device_config_.data_telemetry_rate_summary_layout->parentWidget();
    auto *link = state_->device_config_.data_telemetry_link_summary_layout->parentWidget();
    auto *topRow = qobject_cast<QBoxLayout *>(rate->parentWidget()->layout());
    const int rateWidth = rate->property("twoColumnWidth").toInt();
    const int rowWidth = rateWidth + topRow->spacing() + link->minimumWidth();
    const int headerWidth = card->layout()->itemAt(0)->minimumSize().width() - otherWidth;
    const int panelWidth = std::max(panel->minimumSizeHint().width(),
                                    std::min(scalePixels(390), bodyWidth - std::max(rowWidth, headerWidth)));
    panel->setFixedWidth(panelWidth);
    const int leftWidth = bodyWidth - panelWidth;
    topRow->setDirection(rowWidth <= leftWidth ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    reflowDeviceTelemetrySection(state_->device_config_.data_telemetry_rate_summary_layout, leftWidth, true);
    reflowDeviceTelemetrySection(state_->device_config_.data_telemetry_device_summary_layout, leftWidth, false);
    VaporView::activateLayoutChain(rate);
    VaporView::activateLayoutChain(state_->device_config_.data_telemetry_device_summary_layout->parentWidget());
}

void MainWindow::reflowDeviceTelemetrySection(QVBoxLayout *sectionLayout, int leftWidth, bool rates)
{
    auto *section = sectionLayout ? qobject_cast<QWidget *>(sectionLayout->parent()) : nullptr;
    auto *body = sectionLayout && sectionLayout->count() ? sectionLayout->itemAt(0)->widget() : nullptr;
    auto *bodyLayout = body ? qobject_cast<QHBoxLayout *>(body->layout()) : nullptr;
    auto *lineParent = bodyLayout && bodyLayout->count() > 1 ? bodyLayout->itemAt(1)->widget() : nullptr;
    auto *linesLayout = lineParent ? qobject_cast<QVBoxLayout *>(lineParent->layout()) : nullptr;
    if (!linesLayout) return;
    QList<QFrame *> pills = lineParent->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
    if (pills.isEmpty()) return;
    std::sort(pills.begin(), pills.end(), [](QFrame *a, QFrame *b) {
        return a->property("summaryItemIndex").toInt() < b->property("summaryItemIndex").toInt();
    });
    auto widthsForColumns = [&](int columns) {
        QVector<int> widths(columns, 0);
        for (int i = 0; i < pills.size(); ++i)
            widths[i % columns] = std::max(widths[i % columns], pills[i]->property("summaryNaturalWidth").toInt());
        return widths;
    };
    auto totalWidth = [](const QVector<int>& widths) {
        int total = 0; for (int width : widths) total += width; return total;
    };
    const int spacing = scalePixels(2);
    const QMargins lineMargins = linesLayout->contentsMargins();
    const int overhead = bodyLayout->itemAt(0)->widget()->minimumWidth() + bodyLayout->spacing() +
        lineMargins.left() + lineMargins.right() + scalePixels(2);
    const auto sectionWidth = [&](int columns) {
        return overhead + totalWidth(widthsForColumns(columns)) + (columns - 1) * spacing;
    };
    const int columns = rates ? (sectionWidth(2) <= leftWidth ? 2 : 1)
                              : sectionWidth(6) <= leftWidth ? 6 : sectionWidth(4) <= leftWidth ? 4
                              : sectionWidth(3) <= leftWidth ? 3 : 2;
    const auto columnWidths = widthsForColumns(columns);
    const int pillsWidth = totalWidth(columnWidths);
    for (int i = 0; i < pills.size(); ++i) pills[i]->setFixedWidth(columnWidths[i % columns]);
    section->setFixedWidth(overhead + pillsWidth + (columns - 1) * spacing);
    const int rowHeight = scalePixels(26);
    const int rows = (pills.size() + columns - 1) / columns;
    const int contentHeight = scalePixels(4) + rows * rowHeight + (rows - 1) * scalePixels(2);
    if (section->property("dataColumns").toInt() == columns &&
        section->property("dataPillWidth").toInt() == pillsWidth &&
        body->height() == contentHeight && section->height() == contentHeight + scalePixels(2)) return;

    for (QFrame *pill : pills) pill->setParent(lineParent);
    while (QLayoutItem *item = linesLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (int begin = 0; begin < pills.size(); begin += columns) {
        auto *line = new QWidget(lineParent);
        line->setProperty("deviceTelemetryDynamicMetrics", true);
        line->setFixedHeight(rowHeight);
        auto *row = new QHBoxLayout(line);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(spacing);
        for (int i = begin; i < std::min(begin + columns, int(pills.size())); ++i)
            row->addWidget(pills.at(i), 0, Qt::AlignVCenter);
        row->addStretch();
        line->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        linesLayout->addWidget(line, 1, Qt::AlignTop);
        line->show();
        for (int i = begin; i < std::min(begin + columns, int(pills.size())); ++i) pills.at(i)->show();
    }
    section->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    section->setProperty("deviceTelemetryDynamicMetrics", true);
    body->setProperty("deviceTelemetryDynamicMetrics", true);
    body->setFixedHeight(contentHeight);
    section->setFixedHeight(contentHeight + scalePixels(2));
    section->setProperty("dataColumns", columns);
    section->setProperty("dataPillWidth", pillsWidth);
    sectionLayout->invalidate();
    sectionLayout->activate();
    bodyLayout->activate();
    linesLayout->activate();
    for (int i = 0; i < linesLayout->count(); ++i) {
        if (QWidget *line = linesLayout->itemAt(i)->widget()) line->layout()->activate();
    }
    section->updateGeometry();
}

void MainWindow::updateRemoteTelemetrySummaryLabel()
{
    if (state_->data_telemetry_summary_card_) {
        auto *radio = static_cast<HomeRadioLinkCard *>(state_->data_telemetry_summary_card_->findChild<QFrame *>("homeRadioLinkCard"));
        if (radio && state_->device_config_.h300Panel) {
            state_->device_config_.h300Panel->bind(radio->monitor(), state_->is_english_, state_->dark_theme_enabled_);
        }
        if (radio) radio->refresh(isUiTestMode(),
                                 state_->is_english_, state_->remote_sky_link_config_.tcpHost);
    }
    if (!state_->data_telemetry_summary_card_ && !state_->device_config_.data_telemetry_summary_card)
    {
        return;
    }
    renderRemoteTelemetrySummary(remoteTelemetrySummarySections());
}

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
void MainWindow::testRenderTelemetryRates(const QString& down, const QString& up, const QString& features)
{
    auto sections = remoteTelemetrySummarySections();
    sections.linkItems[0].value = down;
    sections.linkItems[1].value = up;
    sections.rateItems[isFpgaRelayPath() ? 4 : kHomeWaveformFeatureRateIndex].value = features;
    renderRemoteTelemetrySummary(sections);
}
#endif

void MainWindow::renderRemoteTelemetrySummary(const RemoteTelemetrySummarySections& sections)
{
    RemoteTelemetrySummarySections homeSections = sections;
    if (isFpgaRelayPath() && homeSections.rateItems.size() == 6)
        homeSections.rateItems.move(4, kHomeWaveformFeatureRateIndex);
    const QStringList rateLabels = state_->is_english_
        ? QStringList{QStringLiteral("Basic telemetry"), QStringLiteral("Waveform features"),
            QStringLiteral("Telemetry status"), QStringLiteral("Raw waveform"),
            QStringLiteral("Harmonic waveform"), QStringLiteral("Waveform capture")}
        : QStringList{QStringLiteral("基础遥测"), QStringLiteral("波形特征值"),
            QStringLiteral("遥测状态"), QStringLiteral("原始波形"),
            QStringLiteral("谐波波形"), QStringLiteral("波形采集")};
    const QStringList linkLabels = state_->is_english_
        ? QStringList{QStringLiteral("Sky->Ground"), QStringLiteral("Ground->Sky"), QStringLiteral("Total")}
        : QStringList{QStringLiteral("天→地"), QStringLiteral("地→天"), QStringLiteral("合计")};
    if (!isFpgaRelayPath())
        for (int i = 0; i < homeSections.rateItems.size(); ++i)
            homeSections.rateItems[i].label = rateLabels.at(i);
    for (int i = 0; i < homeSections.linkItems.size(); ++i)
        homeSections.linkItems[i].label = linkLabels.at(i);
    const auto updateSourcePill = [this](QFrame *pill) {
        if (!pill)
        {
            return;
        }

        auto *nameLabel = pill->findChild<QLabel *>(
            QStringLiteral("telemetrySummarySourcePillNameLabel"));
        auto *valueLabel = pill->findChild<QLabel *>(
            QStringLiteral("telemetrySummarySourcePillValueLabel"));
        if (!nameLabel || !valueLabel)
        {
            return;
        }

        const QString sourceName = state_->is_english_ ? QStringLiteral("Source") : QStringLiteral("数据源");
        QString sourceValue = state_->is_english_ ? QStringLiteral("Local") : QStringLiteral("本地");
        if (isRemoteSkyMode())
        {
            const QString endpoint = isRemoteSkyTcpMode()
                ? state_->remote_sky_link_config_.tcpHost.trimmed()
                : state_->remote_sky_link_config_.serialPort.trimmed();
            const QString remotePrefix = state_->is_english_ ? QStringLiteral("Remote") : QStringLiteral("远程");
            sourceValue = QStringLiteral("%1 %2").arg(
                remotePrefix,
                endpoint.isEmpty() ? QStringLiteral("--") : endpoint);
        }

        if (nameLabel->text() != sourceName)
        {
            nameLabel->setText(sourceName);
        }
        if (valueLabel->text() != sourceValue)
        {
            valueLabel->setText(sourceValue);
        }
        const QString accessibleText = QStringLiteral("%1: %2").arg(sourceName, sourceValue);
        setAccessibleNameIfChanged(pill, accessibleText);
        setWidgetToolTipIfChanged(pill, accessibleText);
    };
    updateSourcePill(state_->data_telemetry_summary_source_pill_);
    updateSourcePill(state_->device_config_.data_telemetry_summary_source_pill);
    QStringList summaryStructureTokens{
        QString::number(state_->font_scale_percent_),
        state_->is_english_ ? QStringLiteral("en") : QStringLiteral("zh"),
        !VaporView::appStyleSheet().isEmpty() ? QStringLiteral("styled") : QStringLiteral("unstyled")};
    const auto appendSummaryStructureTokens = [&summaryStructureTokens](
                                                  const QList<RemoteTelemetrySummarySections::Item>& items) {
        summaryStructureTokens << QString::number(items.size());
        for (const RemoteTelemetrySummarySections::Item& item : items)
        {
            summaryStructureTokens << item.label
                                   << (item.compactAvailabilityValue ? QStringLiteral("compact") : QStringLiteral("value"));
        }
    };
    appendSummaryStructureTokens(sections.rateItems);
    appendSummaryStructureTokens(sections.linkItems);
    appendSummaryStructureTokens(sections.linkStatusItems);
    appendSummaryStructureTokens(sections.deviceItems);
    const QString summaryStructureKey = summaryStructureTokens.join(QChar(0x1f));
    constexpr auto kSummaryStructureKeyProperty = "vaporViewTelemetrySummaryStructureKey";

    if (state_->data_telemetry_summary_card_)
    {
        state_->data_telemetry_summary_card_->setVisible(true);
    }
    if (state_->device_config_.data_telemetry_summary_card)
    {
        state_->device_config_.data_telemetry_summary_card->setVisible(true);
    }
    auto deviceConfigRateItems = sections.rateItems;
    auto deviceConfigLinkItems = sections.linkItems;
    auto deviceConfigStatusItems = sections.linkStatusItems;
    auto deviceConfigDeviceItems = sections.deviceItems;
    if (isUiTestMode()) {
        // Cycle representative values without changing actual connection states.
        const qint64 seconds = qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_) / 1000;
        const int phase = int((seconds / 6) % 3); // normal, error, unavailable
        const double variation = double(seconds % 6);
        for (int i = 0; i < deviceConfigRateItems.size(); ++i) {
            auto& item = deviceConfigRateItems[i];
            item.value = phase == 2 ? QStringLiteral("-- Hz")
                : formatFrequencyText(phase == 1 ? 0.0 : 88.8 + i * 2.2 + variation);
            item.hasData = phase == 0;
            item.error = phase == 1;
        }
        const double rx = 234500000.0 + variation * 1200000.0;
        const double tx = 123400000.0 + variation * 800000.0;
        const double linkRates[] = {rx, tx, rx + tx};
        for (int i = 0; i < deviceConfigLinkItems.size() && i < 3; ++i) {
            auto& item = deviceConfigLinkItems[i];
            item.value = phase == 2 ? QStringLiteral("--") : formatBitRate(phase == 1 ? 0.0 : linkRates[i]);
            item.hasData = phase == 0;
            item.error = phase == 1;
        }
        const QStringList statusValues = phase == 2
            ? QStringList{QStringLiteral("--"), QStringLiteral("--"), QStringLiteral("--")}
            : phase == 1
                ? QStringList{QStringLiteral("0.5 GB"), state_->is_english_ ? QStringLiteral("Error") : QStringLiteral("异常"), QStringLiteral("127")}
                : QStringList{QStringLiteral("%1 GB").arg(128.0 - variation * 0.1, 0, 'f', 1),
                    state_->is_english_ ? QStringLiteral("Recording") : QStringLiteral("记录中"), QStringLiteral("0")};
        for (int i = 0; i < deviceConfigStatusItems.size() && i < statusValues.size(); ++i) {
            deviceConfigStatusItems[i].value = statusValues[i];
            deviceConfigStatusItems[i].hasData = phase == 0;
            deviceConfigStatusItems[i].error = phase == 1;
        }
        for (int i = 0; i < deviceConfigDeviceItems.size(); ++i) {
            auto& item = deviceConfigDeviceItems[i];
            const int devicePhase = (phase + i) % 3;
            item.value = state_->is_english_
                ? (devicePhase == 0 ? QStringLiteral("Yes") : devicePhase == 1 ? QStringLiteral("Error") : QStringLiteral("No"))
                : (devicePhase == 0 ? QStringLiteral("有") : devicePhase == 1 ? QStringLiteral("异常") : QStringLiteral("无"));
            item.valueWidthText = state_->is_english_ ? QStringLiteral("Error") : QStringLiteral("异常");
            item.compactAvailabilityValue = false;
            item.hasData = devicePhase == 0;
            item.error = devicePhase == 1;
        }
    }
    if (isRemoteSkyMode() && isFpgaRelayPath() && !isUiTestMode()) {
        for (auto& item : deviceConfigRateItems) {
            item.valueWidthText = QStringLiteral("999.9 Hz");
            if (!item.hasData) {
                item.tooltip += QStringLiteral("\n") + item.value;
                item.value = QStringLiteral("— Hz");
            }
        }
    }
    // The device card renders row pairs: telemetry on the left, waveform acquisition on the right.
    if (deviceConfigRateItems.size() == 6) {
        if (!isFpgaRelayPath())
            deviceConfigRateItems.move(1, 4); // Direct mode supplies the feature rate second.
        deviceConfigRateItems.swapItemsAt(1, 2);
    }
    appendSummaryStructureTokens(deviceConfigRateItems);
    summaryStructureTokens << (isUiTestMode() ? QStringLiteral("preview") : QStringLiteral("live"));
    const QString deviceConfigSummaryStructureKey = summaryStructureTokens.join(QChar(0x1f));
    QList<RemoteTelemetrySummarySections::Item> deviceConfigDataItems = deviceConfigStatusItems;
    for (const RemoteTelemetrySummarySections::Item& item : deviceConfigDeviceItems)
    {
        auto compactItem = item;
        deviceConfigDataItems << compactItem;
    }

    bool homeSummaryNeedsRender = false;
    if (state_->data_telemetry_summary_card_)
    {
        homeSummaryNeedsRender =
            state_->data_telemetry_summary_card_->property(kSummaryStructureKeyProperty).toString() != summaryStructureKey || !(
            updateSummarySectionValues(state_->data_telemetry_summary_layout_,
                                       homeSections.rateItems,
                                       false,
                                       state_->is_english_) &&
            updateSummarySectionValues(state_->data_telemetry_link_summary_layout_,
                                       homeSections.linkItems,
                                       false,
                                       state_->is_english_));
    }

    bool deviceConfigSummaryNeedsRender = false;
    if (state_->device_config_.data_telemetry_summary_card)
    {
        bool dataWidthsChanged = false;
        deviceConfigSummaryNeedsRender =
            state_->device_config_.data_telemetry_summary_card->property(kSummaryStructureKeyProperty).toString() != deviceConfigSummaryStructureKey || !(
            updateSummarySectionValues(state_->device_config_.data_telemetry_rate_summary_layout,
                                       deviceConfigRateItems,
                                       false,
                                       state_->is_english_) &&
            updateSummarySectionValues(state_->device_config_.data_telemetry_link_summary_layout,
                                       deviceConfigLinkItems,
                                       false,
                                       state_->is_english_) &&
            updateSummarySectionValues(state_->device_config_.data_telemetry_device_summary_layout,
                                       deviceConfigDataItems,
                                       true,
                                       state_->is_english_,
                                       &dataWidthsChanged));
        if (!deviceConfigSummaryNeedsRender && dataWidthsChanged)
            reflowDeviceTelemetryData();
    }

    if (!homeSummaryNeedsRender && !deviceConfigSummaryNeedsRender)
    {
        if (state_->home_overview_splitter_)
        {
            updateConfigCardHeightForSourceMode();
        }
        return;
    }
    auto clearLayout = [](QLayout *layout) {
        if (!layout)
        {
            return;
        }
        while (QLayoutItem *item = layout->takeAt(0))
        {
            if (QWidget *widget = item->widget())
            {
                delete widget;
            }
            else if (QLayout *childLayout = item->layout())
            {
                while (QLayoutItem *childItem = childLayout->takeAt(0))
                {
                    if (QWidget *childWidget = childItem->widget())
                    {
                        delete childWidget;
                    }
                    delete childItem;
                }
                delete childLayout;
            }
            delete item;
        }
    };
    auto renderSummarySection = [this, &clearLayout](QWidget *summaryParent,
                                                     QVBoxLayout *sectionLayout,
                                                     const QString& title,
                                                     const QList<RemoteTelemetrySummarySections::Item>& items,
                                                     int firstLineItemCount,
                                                     int followingLineItemCount = -1,
                                                     bool useSideTitle = false,
                                                     bool compactAvailabilityValues = false) {
        if (!summaryParent || !sectionLayout)
        {
            return;
        }
        clearLayout(sectionLayout);
        if (QWidget *section = qobject_cast<QWidget *>(sectionLayout->parent()))
        {
            section->setMinimumWidth(0);
        }

        auto addItemLabel = [this, useSideTitle, compactAvailabilityValues](QHBoxLayout *lineLayout,
                                                                            QWidget *lineWidget,
                                                                            const RemoteTelemetrySummarySections::Item& item) {
            auto *pill = new QFrame(lineWidget);
            pill->setObjectName(QStringLiteral("homeTelemetrySummaryPill"));
            pill->setProperty("deviceConfigLink", useSideTitle);
            pill->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            pill->setMinimumHeight(scalePixels(useSideTitle ? 26 : 28));
            auto *pillLayout = new QHBoxLayout(pill);
            const int horizontalPadding = scalePixels(useSideTitle ? 2 : 5);
            pillLayout->setContentsMargins(horizontalPadding, scalePixels(1), horizontalPadding, scalePixels(1));
            pillLayout->setSpacing(scalePixels(useSideTitle ? 1 : 4));

            auto *nameLabel = new QLabel(item.label, pill);
            nameLabel->setObjectName(QStringLiteral("homeTelemetrySummaryNameLabel"));
            nameLabel->setToolTip(item.tooltip);
            nameLabel->setProperty("deviceConfigLink", useSideTitle);
            nameLabel->setProperty("telemetryAvailable", item.hasData);
            nameLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            nameLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            nameLabel->setTextFormat(Qt::PlainText);
            nameLabel->ensurePolished();
            const int nameWidth =
                std::max(nameLabel->sizeHint().width(),
                         nameLabel->fontMetrics().horizontalAdvance(item.label)) +
                scalePixels(useSideTitle ? 2 : 2);
            nameLabel->setFixedWidth(nameWidth);
            nameLabel->setMinimumHeight(nameLabel->fontMetrics().height() + scalePixels(2));
            pillLayout->addWidget(nameLabel, 0, Qt::AlignVCenter);

            const QString valueText = summaryItemValueText(item, compactAvailabilityValues, state_->is_english_);
            auto *valueLabel = new QLabel(valueText, pill);
            valueLabel->setObjectName(QStringLiteral("homeTelemetrySummaryValueLabel"));
            valueLabel->setToolTip(item.tooltip);
            valueLabel->setProperty("deviceConfigLink", useSideTitle);
            valueLabel->setProperty("telemetryAvailable", item.hasData);
            valueLabel->setProperty("telemetryError", item.error);
            valueLabel->setFont(numericFontFrom(valueLabel->font()));
            valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            valueLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            valueLabel->setTextFormat(Qt::PlainText);
            valueLabel->ensurePolished();
            valueLabel->setMinimumHeight(valueLabel->fontMetrics().height() + scalePixels(2));
            const bool fixedFrequencyWidth = item.valueWidthText.endsWith(QStringLiteral(" Hz"));
            const QString widthValue = ((useSideTitle && !compactAvailabilityValues) || fixedFrequencyWidth)
                ? summaryItemWidthText(item, compactAvailabilityValues, state_->is_english_)
                : valueText;
            const int polishedValueWidth =
                std::max(valueLabel->sizeHint().width(),
                         std::max(valueLabel->fontMetrics().horizontalAdvance(widthValue),
                                  valueLabel->fontMetrics().horizontalAdvance(valueText))) +
                scalePixels(useSideTitle ? 2 : 2);
            const int valueWidth = fixedFrequencyWidth
                ? valueLabel->fontMetrics().horizontalAdvance(widthValue) + scalePixels(2)
                : polishedValueWidth;
            valueLabel->setFixedWidth(valueWidth);
            valueLabel->setProperty("summaryWidthPadding", scalePixels(2));
            if (useSideTitle) {
                pillLayout->setSpacing(0);
                pillLayout->addSpacing(compactAvailabilityValues ? scalePixels(3) : nameLabel->fontMetrics().horizontalAdvance(QStringLiteral("汉")));
                pillLayout->addStretch(1);
            }
            pillLayout->addWidget(valueLabel, 0, Qt::AlignVCenter);
            pill->setProperty("summaryNaturalWidth", pillLayout->sizeHint().width() + scalePixels(2));
            if (!useSideTitle)
            {
                const int pillWidth = pillLayout->contentsMargins().left() +
                                      nameLabel->minimumWidth() +
                                      pillLayout->spacing() +
                                      valueLabel->minimumWidth() +
                                      pillLayout->contentsMargins().right();
                pill->setFixedWidth(pillWidth);
            }

            lineLayout->addWidget(pill, 0, Qt::AlignVCenter);
            return pill;
        };

        auto *lineParent = summaryParent;
        QVBoxLayout *linesLayout = sectionLayout;
        if (useSideTitle)
        {
            auto verticalTitleText = [](const QString& source) {
                if (source.contains(QLatin1Char(' ')))
                {
                    return source.split(QLatin1Char(' '), Qt::SkipEmptyParts).join(QLatin1Char('\n'));
                }

                QStringList characters;
                characters.reserve(source.size());
                for (const QChar ch : source)
                {
                    if (!ch.isSpace())
                    {
                        characters << QString(ch);
                    }
                }
                return characters.join(QLatin1Char('\n'));
            };

            auto *sectionBody = new QWidget(summaryParent);
            auto *sectionBodyLayout = new QHBoxLayout(sectionBody);
            sectionBodyLayout->setContentsMargins(0, 0, 0, 0);
            sectionBodyLayout->setSpacing(8);

            auto *titlePane = new QFrame(sectionBody);
            titlePane->setObjectName(QStringLiteral("deviceTelemetrySectionTitlePane"));
            titlePane->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
            titlePane->setMinimumWidth(kEpsilonSideTitleWidth);
            titlePane->setMaximumWidth(kEpsilonSideTitleWidth);
            auto *titlePaneLayout = new QVBoxLayout(titlePane);
            titlePaneLayout->setContentsMargins(4, 4, 4, 4);
            titlePaneLayout->setSpacing(0);

            auto *titleLabel = new QLabel(titlePane);
            titleLabel->setObjectName(QStringLiteral("deviceTelemetrySectionTitleLabel"));
            titleLabel->setProperty("plainTitle", title);
            titleLabel->setText(verticalTitleText(title));
            titleLabel->setAlignment(Qt::AlignCenter);
            titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            titlePaneLayout->addWidget(titleLabel, 1, Qt::AlignCenter);
            sectionBodyLayout->addWidget(titlePane, 0);

            lineParent = new QWidget(sectionBody);
            auto *contentLayout = new QVBoxLayout(lineParent);
            contentLayout->setContentsMargins(0, 2, 4, 2);
            contentLayout->setSpacing(2);
            linesLayout = contentLayout;
            sectionBodyLayout->addWidget(lineParent, 1);
            sectionLayout->addWidget(sectionBody, 0, Qt::AlignTop);
        }

        int renderedLineCount = 0;
        struct RenderedSummaryLine
        {
            QWidget *line = nullptr;
            QHBoxLayout *layout = nullptr;
            QVector<QFrame *> pills;
        };
        QVector<RenderedSummaryLine> renderedLines;
        auto addLine = [&](int begin, int end, bool includeTitle) {
            ++renderedLineCount;
            auto *line = new QWidget(lineParent);
            line->setFixedHeight(scalePixels(useSideTitle ? 26 : 28));
            auto *lineLayout = new QHBoxLayout(line);
            lineLayout->setContentsMargins(0, 0, 0, 0);
            lineLayout->setSpacing(scalePixels(useSideTitle ? 2 : 2));
            QVector<QFrame *> linePills;

            if (!useSideTitle && includeTitle && !title.isEmpty())
            {
                auto *titleLabel = new QLabel(line);
                titleLabel->setObjectName(QStringLiteral("homeTelemetrySummaryTitleLabel"));
                titleLabel->setProperty("skyTelemetryTitle", true);
                titleLabel->setText(title);
                titleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
                titleLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
                titleLabel->ensurePolished();
                titleLabel->setFixedWidth(titleLabel->fontMetrics().horizontalAdvance(titleLabel->text()) + scalePixels(8));
                lineLayout->addWidget(titleLabel, 0, Qt::AlignVCenter);
            }

            for (int i = begin; i < end; ++i)
            {
                auto *pill = addItemLabel(lineLayout, line, items.at(i));
                pill->setProperty("summaryItemIndex", i);
                linePills << pill;
            }

            lineLayout->addStretch(1);
            renderedLines.push_back({line, lineLayout, linePills});
            line->setSizePolicy(useSideTitle ? QSizePolicy::Expanding : QSizePolicy::Ignored, QSizePolicy::Fixed);
            linesLayout->addWidget(line, 1, Qt::AlignTop);
        };

        const int itemCount = static_cast<int>(items.size());
        const int firstLineCount = (firstLineItemCount < 0 || firstLineItemCount >= itemCount)
            ? itemCount
            : firstLineItemCount;
        addLine(0, firstLineCount, true);

        if (firstLineCount < itemCount)
        {
            const int remainingLineCount = followingLineItemCount > 0
                ? followingLineItemCount
                : itemCount - firstLineCount;
            for (int begin = firstLineCount; begin < itemCount; begin += remainingLineCount)
            {
                addLine(begin, std::min(begin + remainingLineCount, itemCount), false);
            }
        }

        if (useSideTitle)
        {
            QVector<int> columnWidths;
            for (const auto& line : renderedLines) {
                columnWidths.resize(std::max(columnWidths.size(), line.pills.size()));
                for (int i = 0; i < line.pills.size(); ++i)
                    columnWidths[i] = std::max(columnWidths[i], line.pills[i]->property("summaryNaturalWidth").toInt());
            }
            for (const auto& line : renderedLines)
                for (int i = 0; i < line.pills.size(); ++i) line.pills[i]->setFixedWidth(columnWidths[i]);

            for (RenderedSummaryLine& renderedLine : renderedLines)
            {
                renderedLine.layout->invalidate();
                renderedLine.layout->activate();
                const QMargins lineMargins = renderedLine.layout->contentsMargins();
                int lineMinimumWidth = lineMargins.left() + lineMargins.right();
                int lineWidgetCount = 0;
                for (int i = 0; i < renderedLine.layout->count(); ++i)
                {
                    QWidget *widget = renderedLine.layout->itemAt(i)
                        ? renderedLine.layout->itemAt(i)->widget()
                        : nullptr;
                    if (!widget)
                    {
                        continue;
                    }
                    if (lineWidgetCount > 0)
                    {
                        lineMinimumWidth += renderedLine.layout->spacing();
                    }
                    lineMinimumWidth += std::max(
                        widget->minimumWidth(),
                        std::max(widget->minimumSizeHint().width(), widget->sizeHint().width()));
                    ++lineWidgetCount;
                }
                renderedLine.line->setMinimumWidth(lineMinimumWidth);
            }
        }

        sectionLayout->invalidate();
        sectionLayout->activate();
        if (QWidget *section = qobject_cast<QWidget *>(sectionLayout->parent()))
        {
            const int rowHeight = scalePixels(useSideTitle ? 26 : 28);
            const int rowSpacing = scalePixels(2);
            const int rowMargins = useSideTitle
                ? scalePixels(4)
                : sectionLayout->contentsMargins().top() + sectionLayout->contentsMargins().bottom();
            const int borderAllowance = scalePixels(2);
            const int sectionHeight = rowMargins +
                                      (renderedLineCount * rowHeight) +
                                      (std::max(0, renderedLineCount - 1) * rowSpacing) +
                                      borderAllowance;
            if (useSideTitle)
            {
                // Rebuilt rows may still be waiting for Qt's queued show event.
                // Their explicit widths already include both aligned pill columns.
                int rowWidth = 0;
                for (const auto &line : renderedLines)
                    rowWidth = std::max(rowWidth, line.line->minimumWidth());
                const auto *bodyLayout = lineParent->parentWidget()->layout();
                const QMargins margins = sectionLayout->contentsMargins() + bodyLayout->contentsMargins()
                                       + linesLayout->contentsMargins() + section->contentsMargins();
                // These widths already use polished fonts at the current scale. Do not scale them again on theme changes.
                section->setProperty("deviceTelemetryDynamicMetrics", true);
                for (const auto &line : renderedLines) {
                    line.line->setProperty("deviceTelemetryDynamicMetrics", true);
                    for (auto *pill : line.pills) {
                        pill->setProperty("deviceTelemetryDynamicMetrics", true);
                        for (auto *label : pill->findChildren<QLabel *>())
                            label->setProperty("deviceTelemetryDynamicMetrics", true);
                    }
                }
                section->setMinimumWidth(margins.left() + kEpsilonSideTitleWidth + bodyLayout->spacing()
                                         + rowWidth + margins.right());
            }
            section->setFixedHeight(sectionHeight);
            section->adjustSize();
            section->updateGeometry();
        }
    };
    if (homeSummaryNeedsRender && state_->data_telemetry_summary_card_)
    {
        renderSummarySection(state_->data_telemetry_summary_card_,
                             state_->data_telemetry_summary_layout_,
                             state_->is_english_ ? QStringLiteral("Sky-ground data stream rates") : QStringLiteral("天地数据流频率"),
                             homeSections.rateItems,
                             2,
                             2);
        renderSummarySection(state_->data_telemetry_summary_card_,
                             state_->data_telemetry_link_summary_layout_,
                             state_->is_english_ ? QStringLiteral("Link rate") : QStringLiteral("链路速率"),
                             homeSections.linkItems,
                             3,
                             3);
        if (QLayout *summaryLayout = state_->data_telemetry_summary_card_->layout())
        {
            summaryLayout->invalidate();
            summaryLayout->activate();
        }
        state_->data_telemetry_summary_card_->updateGeometry();
        updateHomeDeviceOverviewMinimumWidth();
        state_->data_telemetry_summary_card_->setProperty(kSummaryStructureKeyProperty, summaryStructureKey);
    }
    if (deviceConfigSummaryNeedsRender && state_->device_config_.data_telemetry_summary_card)
    {
        state_->device_config_.data_telemetry_rate_summary_layout->parentWidget()->setMaximumWidth(QWIDGETSIZE_MAX);
        if (QWidget *dataSection = qobject_cast<QWidget *>(state_->device_config_.data_telemetry_device_summary_layout->parent())) {
            dataSection->setProperty("dataColumns", 0);
            dataSection->setMaximumWidth(QWIDGETSIZE_MAX);
        }
        renderSummarySection(state_->device_config_.data_telemetry_summary_card,
                             state_->device_config_.data_telemetry_rate_summary_layout,
                             state_->is_english_ ? QStringLiteral("Data stream rates") : QStringLiteral("数据频率"),
                             deviceConfigRateItems,
                             2,
                             2,
                             true);
        renderSummarySection(state_->device_config_.data_telemetry_summary_card,
                             state_->device_config_.data_telemetry_link_summary_layout,
                             state_->is_english_ ? QStringLiteral("Link rate") : QStringLiteral("链路速率"),
                             deviceConfigLinkItems,
                             1,
                             1,
                             true);
        renderSummarySection(state_->device_config_.data_telemetry_summary_card,
                             state_->device_config_.data_telemetry_device_summary_layout,
                             state_->is_english_ ? QStringLiteral("Data") : QStringLiteral("数据"),
                             deviceConfigDataItems,
                             6,
                             6,
                             true,
                             true);
        auto *rateSection = state_->device_config_.data_telemetry_rate_summary_layout->parentWidget();
        rateSection->setProperty("twoColumnWidth", rateSection->minimumWidth());
        rateSection->setProperty("dataColumns", 0);
        auto *topRow = rateSection->parentWidget();
        topRow->layout()->invalidate();
        topRow->layout()->activate();
        topRow->updateGeometry();
        topRow->parentWidget()->layout()->invalidate();
        topRow->parentWidget()->layout()->activate();
        if (QLayout *summaryLayout = state_->device_config_.data_telemetry_summary_card->layout())
        {
            summaryLayout->invalidate();
            summaryLayout->activate();
        }
        state_->device_config_.data_telemetry_summary_card->updateGeometry();
        state_->device_config_.data_telemetry_summary_card->setProperty(kSummaryStructureKeyProperty, deviceConfigSummaryStructureKey);
        reflowDeviceTelemetryData();
    }
    if (state_->home_overview_splitter_)
    {
        updateConfigCardHeightForSourceMode();
    }
}

void MainWindow::setDeviceConfigEpsilonPacketRates(const std::map<uint8_t, int>& packetRates)
{
    if (!state_->epsilon_config_panel_)
    {
        return;
    }
    state_->epsilon_config_panel_->setPacketRates(packetRates);
}

std::map<uint8_t, int> MainWindow::deviceConfigEpsilonPacketRates() const
{
    std::map<uint8_t, int> packetRates = defaultEpsilonPacketRates();
    if (!state_->epsilon_config_panel_)
    {
        return packetRates;
    }
    for (const auto& entry : state_->epsilon_config_panel_->packetRates())
    {
        packetRates[entry.first] = entry.second;
    }
    return packetRates;
}

std::map<uint8_t, int> MainWindow::legacyRemoteEpsilonPacketRates() const
{
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    settings.beginGroup(QStringLiteral("RemoteEpsilonPacketProfile"));
    return loadCustomEpsilonPacketRates(settings);
}

void MainWindow::syncDeviceConfigEpsilonPanelFromSettings()
{
    if (!state_->epsilon_config_panel_)
    {
        return;
    }

    if (isRemoteSkyMode())
    {
        setDeviceConfigEpsilonPacketRates(
            state_->remote_config_session_.loaded
                ? state_->remote_config_session_.desired.epsilon.packet_rates
                : legacyRemoteEpsilonPacketRates());
    }
    else
    {
        QSettings settings = VaporView::applicationConfigSettings();
        settings.beginGroup(QStringLiteral("MainWindow"));
        setDeviceConfigEpsilonPacketRates(loadCustomEpsilonPacketRates(settings));
    }
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    state_->epsilon_config_panel_->setRtcmDevicePortIndex(
        isRemoteSkyMode()
            ? state_->remote_config_session_.desired.epsilon_rtcm.device_port_index
            : settings.value(QStringLiteral("epsilon_rtcm_device_port_index"), 2).toInt());
}

void MainWindow::saveDeviceConfigEpsilonPacketRates(bool applyAfterSave)
{
    if (!state_->epsilon_config_panel_ ||
        state_->connection_attempt_in_progress_ ||
        state_->port_detection_in_progress_ ||
        state_->epsilon_reconfigure_in_progress_)
    {
        return;
    }

    const std::map<uint8_t, int> defaultRates = defaultEpsilonPacketRates();
    const std::map<uint8_t, int> savedPacketRates = deviceConfigEpsilonPacketRates();
    const auto fpgaBaud = isFpgaRelayPath() ? homeFpgaRegisters().value(0x6210) : 0;
    const QString epsilonBaudText = fpgaBaud ? QString::number(fpgaBaud) : isRemoteSkyMode()
        ? QString::number(state_->remote_config_session_.desired.epsilon.baud_rate > 0
              ? state_->remote_config_session_.desired.epsilon.baud_rate
              : 921600)
        : state_->local_device_config_.epsilon.baudText;
    if (!validateEpsilonPacketBandwidth(savedPacketRates, epsilonBaudText, true) ||
        !confirmEpsilonPpkOutput(savedPacketRates))
    {
        return;
    }

    const QString packetRateSummary = epsilonPacketRatesSummary(savedPacketRates);
    if (isRemoteSkyMode())
    {
        auto& session = state_->remote_config_session_;
        if (isFpgaRelayPath() && session.pending()) return;
        const bool previousDirty = session.dirty;
        state_->remote_config_session_.desired.epsilon.packet_rates = savedPacketRates;
        setDeviceConfigEpsilonPacketRates(savedPacketRates);
        refreshRemoteSkyConfigRawFromVisual();
        if (!state_->remote_config_session_.loaded)
        {
            QSettings legacySettings = VaporView::applicationConfigSettings();
            legacySettings.beginGroup(QStringLiteral("MainWindow"));
            legacySettings.beginGroup(QStringLiteral("RemoteEpsilonPacketProfile"));
            for (const EpsilonPacketConfigOption& option : epsilonPacketConfigOptions())
            {
                const auto it = savedPacketRates.find(option.packet_id);
                VaporView::setPersistentSetting(
                    legacySettings,
                    epsilonPacketRateSettingsKey(option.packet_id),
                    it != savedPacketRates.end() ? it->second : defaultRates.at(option.packet_id));
            }
            setRemoteSkyConfigStatus(state_->is_english_
                ? QStringLiteral("EPSILON packet profile is saved locally and will migrate after the Sky config is read.")
                : QStringLiteral("EPSILON 包频率已暂存本地，读取天空端配置后将迁移到 SkyConfig。"));
            updateRemoteSkyConfigControlsState();
            return;
        }

        state_->remote_config_session_.dirty = true;
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("epsilon_packet_profile_saved"),
                         savedPacketRates == defaultRates
                             ? QStringLiteral("已更新天空端 EPSILON 推荐默认包频率配置。")
                             : QStringLiteral("已更新天空端 EPSILON 包频率配置。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("packet_rate_profile"), savedPacketRates == defaultRates
                              ? QStringLiteral("recommended_default")
                              : QStringLiteral("custom")},
                          {QStringLiteral("packet_rate_summary"), packetRateSummary},
                          {QStringLiteral("execution_path"), QStringLiteral("remote_sky_config")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});

        const bool remoteLinkReady = state_->remote_sky_controller_ &&
            state_->remote_sky_controller_->isOpen();
        if (applyAfterSave && !scheduledRecordingSessionOpen() && remoteLinkReady && isFpgaRelayPath() && !isUiTestMode())
        {
            // SetSkyConfig stores the desired rates only. The receiver requires a
            // separate verified mailbox transaction, even for an unchanged profile.
            const auto generation = state_->remote_sky_controller_->linkGeneration();
            if (session.loadedGeneration != generation ||
                session.baseline.sensor_transport_path != VaporView::SensorTransportPath::FpgaRelay)
            {
                setRemoteSkyConfigStatus(state_->is_english_ ? QStringLiteral("Refresh the Sky configuration before applying EPSILON rates.")
                    : QStringLiteral("请先刷新天空端配置，再应用 EPSILON 包频率。"), true);
                return;
            }
            const auto draft = session.desired;
            auto config = session.baseline;
            if (config.epsilon.packet_rates == savedPacketRates)
            {
                session.dirty = previousDirty;
                onReconfigureEpsilonClicked();
                return;
            }
            config.epsilon.packet_rates = savedPacketRates;
            if (!beginRemoteSkyConfigApply(config))
            {
                session.desired = draft;
                setRemoteSkyConfigStatus(state_->is_english_ ? QStringLiteral("EPSILON rates were not sent.")
                    : QStringLiteral("未发送 EPSILON 包频率配置。"), true);
                return;
            }
            state_->remote_config_apply_completion_ = [this, generation, draft, previousDirty](const QString& error) {
                auto& current = state_->remote_config_session_;
                if (!isRemoteSkyMode() || !isFpgaRelayPath() || !state_->remote_sky_controller_ ||
                    generation != state_->remote_sky_controller_->linkGeneration()) return;
                current.desired = draft;
                current.dirty = previousDirty || !error.isEmpty();
                setRemoteSkyConfigUi(current.desired);
                if (error.isEmpty() && current.loadedGeneration == generation &&
                    current.baseline.epsilon.packet_rates == draft.epsilon.packet_rates)
                    onReconfigureEpsilonClicked();
            };
        }
        else if (applyAfterSave && !state_->recording_service_->isActive() && remoteLinkReady && !isFpgaRelayPath())
        {
            publishGroundLog(VaporView::LogLevel::Info,
                             QStringLiteral("configuration.apply"),
                             QStringLiteral("epsilon_packet_profile_apply_requested"),
                             QStringLiteral("正在通过 SkyConfig 应用天空端 EPSILON 包频率配置。"),
                             {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                              {QStringLiteral("port"), state_->remote_config_session_.desired.epsilon.port},
                              {QStringLiteral("packet_rate_summary"), packetRateSummary},
                              {QStringLiteral("execution_path"), QStringLiteral("remote_sky_config")},
                              {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
            onRemoteSkyConfigApplyClicked();
        }
        else
        {
            setRemoteSkyConfigStatus(state_->is_english_
                ? QStringLiteral("EPSILON packet profile updated; press Apply to send it to Sky.")
                : QStringLiteral("EPSILON 包频率已更新，请点击应用发送到天空端。"));
            updateRemoteSkyConfigControlsState();
        }
        return;
    }

    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    for (const EpsilonPacketConfigOption& option : epsilonPacketConfigOptions())
    {
        const auto it = savedPacketRates.find(option.packet_id);
        VaporView::setPersistentSetting(settings, epsilonPacketRateSettingsKey(option.packet_id),
                          it != savedPacketRates.end() ? it->second : defaultRates.at(option.packet_id));
    }

    VaporView::removePersistentSetting(settings, QStringLiteral("epsilon_last_config_signature"));
    VaporView::removePersistentSetting(settings, QStringLiteral("epsilon_last_config_apply_version"));
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("configuration.apply"),
                     QStringLiteral("epsilon_packet_profile_saved"),
                     savedPacketRates == defaultRates
                         ? QStringLiteral("已保存 EPSILON 推荐默认包频率配置。")
                         : QStringLiteral("已保存 EPSILON 包频率配置。"),
                     {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                      {QStringLiteral("packet_rate_profile"), savedPacketRates == defaultRates
                          ? QStringLiteral("recommended_default")
                          : QStringLiteral("custom")},
                      {QStringLiteral("packet_rate_summary"), packetRateSummary},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});

    const QString selectText = state_->is_english_ ? "-- Select --" : "未选择";
    const QString epsilonPort = state_->local_device_config_.epsilon.port;
    const bool targetReadyForApply = isFpgaRelayPath()
        ? state_->epsilon_device_session_ && state_->epsilon_device_session_->operationsAvailable()
        : !epsilonPort.isEmpty() && epsilonPort != selectText;
    if (applyAfterSave &&
        !state_->recording_service_->isActive() &&
        targetReadyForApply)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("epsilon_packet_profile_apply_requested"),
                         QStringLiteral("正在应用刚保存的 EPSILON 包频率配置。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("port"), isRemoteSkyMode() ? state_->remote_config_session_.desired.epsilon.port : epsilonPort},
                          {QStringLiteral("packet_rate_summary"), packetRateSummary},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        onReconfigureEpsilonClicked();
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("epsilon_packet_profile_saved_deferred"),
                         isFpgaRelayPath() ? QStringLiteral("已保存软件配置。请在非采集期间连接 EPSILON 并应用已保存配置。")
                                           : QStringLiteral("EPSILON 包频率配置已保存，将在下次连接或重配时生效。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("packet_rate_summary"), packetRateSummary},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::updateEnvironmentStatusIcons(bool lidarValid, bool ptbValid, bool hc2aValid)
{
    auto updateIcon = [this](QLabel *label, bool valid, const QString& zhName, const QString& enName) {
        if (!label)
        {
            return;
        }
        const bool dark = state_->dark_theme_enabled_;
        if (label->property(kEnvStatusIconValidProperty).isValid() &&
            label->property(kEnvStatusIconValidProperty).toBool() == valid &&
            label->property(kEnvStatusIconEnglishProperty).toBool() == state_->is_english_ &&
            label->property(kEnvStatusIconDarkProperty).toBool() == dark)
        {
            return;
        }
        label->setProperty(kEnvStatusIconValidProperty, valid);
        label->setProperty(kEnvStatusIconEnglishProperty, state_->is_english_);
        label->setProperty(kEnvStatusIconDarkProperty, dark);
        const QIcon icon = createLucideIcon(valid ? QStringLiteral("check") : QStringLiteral("circle-x"),
                                            valid ? toolbarColor(AppThemeColor::ToolbarGreen) : toolbarColor(AppThemeColor::ToolbarRed));
        label->setPixmap(icon.pixmap(QSize(kEnvStatusIconSize, kEnvStatusIconSize)));
        const QString name = state_->is_english_ ? enName : zhName;
        const QString state = valid
            ? (state_->is_english_ ? QStringLiteral("valid") : QStringLiteral("有效"))
            : (state_->is_english_ ? QStringLiteral("no data") : QStringLiteral("无数据"));
        label->setToolTip(state_->is_english_
            ? QStringLiteral("%1: %2").arg(name, state)
            : QStringLiteral("%1：%2").arg(name, state));
    };

    updateIcon(state_->env_lidar_status_icon_, lidarValid, QStringLiteral("SDFM300"), QStringLiteral("SDFM300"));
    updateIcon(state_->env_ptb_status_icon_, ptbValid, QStringLiteral("PTB"), QStringLiteral("PTB"));
    updateIcon(state_->env_hc2a_status_icon_, hc2aValid, QStringLiteral("HC2A"), QStringLiteral("HC2A"));
}

void MainWindow::refreshRemoteSkyDataUi()
{
    VaporView::EpsilonData epsilon = state_->current_epsilon_;
    VaporView::PtbData ptb = state_->current_ptb_;
    VaporView::Hc2aData hc2a = state_->current_hc2a_;
    VaporView::LidarData lidar = state_->current_lidar_;

    const bool epsilonValid = remoteDeviceDataValid(VaporView::SkyDeviceId::Epsilon, 2000);
    const bool ptbValid = remoteDeviceDataValid(VaporView::SkyDeviceId::Ptb, 3000);
    const bool hc2aValid = remoteDeviceDataValid(VaporView::SkyDeviceId::Hc2a, 3000);
    const bool lidarValid = remoteDeviceDataValid(VaporView::SkyDeviceId::Lidar, 2000);

    epsilon.valid = epsilonValid;
    ptb.valid = ptbValid;
    hc2a.valid = hc2aValid;
    lidar.valid = lidarValid;
    if (!ptbValid) ptb.error_message = remoteDeviceInvalidText(VaporView::SkyDeviceId::Ptb, 3000).toStdString();
    if (!hc2aValid) hc2a.error_message = remoteDeviceInvalidText(VaporView::SkyDeviceId::Hc2a, 3000).toStdString();
    if (!lidarValid) lidar.error_message = remoteDeviceInvalidText(VaporView::SkyDeviceId::Lidar, 2000).toStdString();

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double basicRate = state_->remote_sky_controller_->statusFresh(nowMs)
        ? state_->remote_status_.telemetry_basic_rate_hz
        : 0.0;
    if (state_->device_panel_coordinator_)
    {
        DevicePanelRates panelRates;
        panelRates.epsilonHz = epsilonValid ? basicRate : 0.0;
        panelRates.ptbHz = ptbValid ? basicRate : 0.0;
        panelRates.hc2aHz = hc2aValid ? basicRate : 0.0;
        panelRates.lidarHz = lidarValid ? basicRate : 0.0;
        panelRates.temperatureHz = remoteDeviceDataValid(
            isFpgaRelayPath() ? VaporView::SkyDeviceId::TemperatureController : selectedTemperatureDevice(), 3000)
            ? state_->remote_status_.status_rate_hz
            : 0.0;
        if (currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay)
        {
            panelRates.epsilonHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Epsilon);
            panelRates.ptbHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Ptb);
            panelRates.hc2aHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Hc2a);
            panelRates.lidarHz = homeFpgaSensorRate(VaporView::SkyDeviceId::Lidar);
        }
        state_->device_panel_coordinator_->updateEnvironmentData(
            epsilon, ptb, hc2a, lidar,
            isFpgaRelayPath() && state_->fpga_display_position_ ? &*state_->fpga_display_position_ : nullptr);
        state_->device_panel_coordinator_->updateTemperatureData(state_->current_temperature_controller_);
        state_->device_panel_coordinator_->updateRates(panelRates);
    }
    if (state_->epsilon_config_panel_)
    {
        state_->epsilon_config_panel_->setLivePacketRates(epsilon);
    }
    updateEnvironmentStatusIcons(lidarValid, ptbValid, hc2aValid);
    updateRemoteTelemetrySummaryLabel();
    updateHomeDeviceStatusCapsules();
}

void MainWindow::requestRemoteWaveTcpConnection(bool connectRequested, const QString& host, int port)
{
    const bool endpointProvided = !host.isNull() || port > 0;
    const QString endpointHost = host.trimmed();
    const bool endpointValid = !endpointHost.isEmpty() && port >= 1 && port <= 65535;
    if (!connectRequested)
    {
        clearPendingRemoteWaveTcpConnection();
    }
    else if (endpointProvided && !endpointValid)
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Enter a TCP wave host and a port from 1 to 65535.")
            : QStringLiteral("请输入 TCP 波形主机和 1 到 65535 之间的端口。"),
            true);
        return;
    }
    else if (state_->remote_config_session_.applying)
    {
        setRemoteSkyConfigStatus(state_->is_english_
            ? QStringLiteral("Remote Sky config is already applying; TCP wave connection was not started.")
            : QStringLiteral("天空端配置正在应用，暂未发起 TCP 波形连接。"),
            true);
        return;
    }

    if (connectRequested && endpointValid)
    {
        const auto& session = state_->remote_config_session_;
        if (!isUiTestMode() &&
            (!session.loaded || !state_->remote_sky_controller_ ||
             session.loadedGeneration != state_->remote_sky_controller_->linkGeneration()))
        {
            if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
            {
                setRemoteSkyConfigStatus(state_->is_english_
                    ? QStringLiteral("Telemetry link is disconnected; TCP wave endpoint was not sent.")
                    : QStringLiteral("天地数传已断开，未发送 TCP 波形地址。"),
                    true);
                return;
            }
            state_->remote_wave_connect_after_config_read_ = true;
            state_->remote_wave_pending_host_ = endpointHost;
            state_->remote_wave_pending_port_ = port;
            requestRemoteSkyConfigIfAvailable(true);
            if (!state_->remote_config_session_.reading)
            {
                clearPendingRemoteWaveTcpConnection();
                return;
            }
            setRemoteSkyConfigStatus(state_->is_english_
                ? QStringLiteral("Reading Remote Sky config before applying the TCP wave endpoint...")
                : QStringLiteral("正在读取天空端配置，然后应用 TCP 波形地址..."));
            return;
        }

        VaporView::SkyConfig config = state_->remote_config_session_.loaded
            ? state_->remote_config_session_.desired
            : VaporView::SkyConfig::defaults();
        const auto& appliedEndpoint = session.baseline.wave_tcp;
        const bool endpointChanged =
            appliedEndpoint.host.trimmed() != endpointHost ||
            appliedEndpoint.port != port ||
            !appliedEndpoint.enabled;
        if (endpointChanged)
        {
            config.wave_tcp.enabled = true;
            config.wave_tcp.host = endpointHost;
            config.wave_tcp.port = port;
            QString error;
            if (!config.validate(&error))
            {
                setRemoteSkyConfigStatus(error, true);
                return;
            }
            state_->remote_config_session_.desired = config;
            state_->remote_config_session_.dirty = true;
            setRemoteSkyConfigUi(config);
            if (isUiTestMode())
            {
                state_->remote_config_session_.baseline = config;
                state_->remote_config_session_.loaded = true;
                state_->remote_config_session_.dirty = false;
            }
            else
            {
                if (!beginRemoteSkyConfigApply(config, true))
                {
                    clearPendingRemoteWaveTcpConnection();
                    setRemoteSkyConfigStatus(state_->is_english_
                        ? QStringLiteral("TCP wave endpoint was not sent.")
                        : QStringLiteral("未发送 TCP 波形地址。"),
                        true);
                }
                return;
            }
        }
    }

    if (isUiTestMode())
    {
        state_->ui_test_model_->setDeviceState(
            VaporView::SkyDeviceId::WaveTcp,
            connectRequested ? VaporView::DeviceState::Connected : VaporView::DeviceState::Disconnected);
        if (state_->tcp_wave_panel_)
        {
            state_->tcp_wave_panel_->setRemoteWaveTcpState(
                connectRequested ? VaporView::DeviceState::Connected : VaporView::DeviceState::Disconnected);
        }
        publishUiTestEvent(connectRequested
                               ? QStringLiteral("ui_test_remote_wave_connection_enabled")
                               : QStringLiteral("ui_test_remote_wave_connection_disabled"),
                           connectRequested
                               ? (state_->is_english_ ? QStringLiteral("Simulated Sky waveform connection enabled")
                                                      : QStringLiteral("模拟天空端波形连接已开启"))
                               : (state_->is_english_ ? QStringLiteral("Simulated Sky waveform connection disabled")
                                                      : QStringLiteral("模拟天空端波形连接已关闭")),
                           {{QStringLiteral("device_id"), VaporView::skyDeviceIdName(VaporView::SkyDeviceId::WaveTcp)},
                            {QStringLiteral("requested_connected"), connectRequested}});
        updateConnectionStatus(false);
        return;
    }
    state_->remote_wave_stream_requested_ = false;
    state_->remote_wave_stream_auto_start_ = connectRequested;
    if (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen())
    {
        if (connectRequested)
        {
            state_->remote_wave_stream_enable_pending_ = true;
            state_->remote_sky_controller_->sendCommand(VaporView::CommandId::EnableWaveformStreaming);
        }
        else
        {
            state_->remote_wave_stream_enable_pending_ = false;
            state_->remote_sky_controller_->sendCommand(VaporView::CommandId::DisableWaveformStreaming);
        }
    }
    if (!connectRequested && state_->tcp_wave_panel_)
    {
        if (state_->remote_sky_controller_)
        {
            state_->remote_sky_controller_->setDeviceState(VaporView::SkyDeviceId::WaveTcp,
                                                    VaporView::DeviceState::Disconnected);
            state_->remote_sky_controller_->clearDeviceData(VaporView::SkyDeviceId::WaveTcp);
        }
        state_->tcp_wave_panel_->setRemoteWaveTcpState(VaporView::DeviceState::Disconnected);
        updateRemoteTelemetrySummaryLabel();
    }
    sendRemoteDeviceCommand(connectRequested ? VaporView::CommandId::ConnectDevice : VaporView::CommandId::DisconnectDevice,
                            VaporView::SkyDeviceId::WaveTcp);
    updateHomeDeviceStatusCapsules();
}

void MainWindow::clearPendingRemoteWaveTcpConnection()
{
    state_->remote_wave_connect_after_config_read_ = false;
    state_->remote_wave_connect_after_config_apply_ = false;
    state_->remote_wave_pending_host_.clear();
    state_->remote_wave_pending_port_ = 0;
}

void MainWindow::setRemoteDeviceButtonsEnabled(bool enabled)
{
    for (QToolButton *button : {state_->device_config_.epsilon_remote_action_btn,
                                state_->device_config_.ptb_remote_action_btn,
                                state_->device_config_.hc2a_remote_action_btn,
                                state_->device_config_.lidar_remote_action_btn,
                                state_->device_config_.temperature_remote_action_btn,
                                state_->device_config_.tec_remote_remote_action_btn,
                                state_->device_config_.ai8_temperature_remote_action_btn,
                                state_->device_config_.tcp_wave_remote_action_btn})
    {
        if (button)
        {
            button->setEnabled(enabled);
        }
    }
    for (QWidget *widget : {state_->device_config_.epsilon_remote_buttons_widget,
                            state_->device_config_.ptb_remote_buttons_widget,
                            state_->device_config_.hc2a_remote_buttons_widget,
                            state_->device_config_.lidar_remote_buttons_widget,
                            state_->device_config_.temperature_remote_buttons_widget,
                            state_->device_config_.tec_remote_remote_buttons_widget,
                            state_->device_config_.ai8_temperature_remote_buttons_widget,
                            state_->device_config_.tcp_wave_remote_buttons_widget})
    {
        if (widget)
        {
            widget->setVisible(true);
        }
    }
}

void MainWindow::updateTemperatureControllerTitleText()
{
    if (state_->temperature_overview_inline_title_lbl_)
        state_->temperature_overview_inline_title_lbl_->setText(state_->is_english_
            ? QStringLiteral("TEC103 Laser Temperature") : QStringLiteral("TEC103 激光温控"));
    else if (state_->temperature_overview_inline_title_lbl_)
        state_->temperature_overview_inline_title_lbl_->setText(state_->is_english_
            ? QStringLiteral("Laser Driver Temperature Overview") : QStringLiteral("激光驱动温控概览"));
    if (!state_->temperature_controller_inline_title_lbl_)
    {
        return;
    }

    const bool remote = selectedTemperatureDevice() == VaporView::SkyDeviceId::Tec103Remote;
    auto *source = remote ? state_->device_config_.tec_remote_port_combo : state_->device_config_.temperature_port_combo;
    const QString portText = isRemoteSkyMode() ? localSerialPortComboValue(source)
        : (remote ? state_->local_device_config_.tecRemote : state_->local_device_config_.temperatureController).port;
    const bool hasPort = !portText.isEmpty() && !portText.startsWith(QStringLiteral("--"));
    const QString base = state_->is_english_ ? QStringLiteral("TEC103 Laser Temperature") : QStringLiteral("TEC103 激光温控");
    const QString portDisplay = hasPort
        ? portText
        : (state_->is_english_ ? QStringLiteral("No serial port") : QStringLiteral("未选择串口"));
    state_->temperature_controller_inline_title_lbl_->setText(
        state_->temperature_title_port_combo_ ? QStringLiteral("%1 ·").arg(base) : base);
    state_->temperature_controller_inline_title_lbl_->setToolTip(QString());

    if (!state_->temperature_title_port_combo_)
    {
        return;
    }

    if (isFpgaRelayPath()) {
        auto *combo = state_->temperature_title_port_combo_;
        const QSignalBlocker blocker(combo);
        combo->clear();
        combo->addItem(QStringLiteral("FPGA"), QString());
        combo->setEnabled(false);
        combo->ensurePolished();
        combo->setFixedWidth(std::clamp(
            combo->fontMetrics().horizontalAdvance(combo->currentText()) + scalePixels(kSerialPortWideChromeWidth),
            scalePixels(kTemperatureTitlePortMinimumWidth), scalePixels(kTemperatureTitlePortMaximumWidth)));
        combo->setToolTip(state_->is_english_ ? QStringLiteral("TEC103 connected via FPGA relay") : QStringLiteral("TEC103 通过 FPGA 中转连接"));
        combo->setAccessibleName(combo->toolTip());
        return;
    }
    QStringList availablePorts;
    if (source)
    {
        for (int index = 0; index < source->count(); ++index)
        {
            const QString candidate = localSerialPortItemValue(source, index);
            if (!candidate.isEmpty() && !availablePorts.contains(candidate))
            {
                availablePorts.append(candidate);
            }
        }
    }
    if (hasPort && !availablePorts.contains(portText))
    {
        availablePorts.append(portText);
    }

    const QSignalBlocker blocker(state_->temperature_title_port_combo_);
    state_->temperature_title_port_combo_->clear();
    if (!hasPort)
    {
        state_->temperature_title_port_combo_->addItem(portDisplay, QString());
    }
    for (const QString& port : availablePorts)
    {
        state_->temperature_title_port_combo_->addItem(port, port);
    }
    const int selectedIndex = hasPort
        ? state_->temperature_title_port_combo_->findData(portText)
        : 0;
    state_->temperature_title_port_combo_->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
    state_->temperature_title_port_combo_->setEnabled(
        source && source->isEnabled() && !availablePorts.isEmpty());
    state_->temperature_title_port_combo_->ensurePolished();
    const int titlePortWidth = std::clamp(
        state_->temperature_title_port_combo_->fontMetrics().horizontalAdvance(portDisplay) +
            scalePixels(kTemperatureTitlePortChromeWidth),
        scalePixels(kTemperatureTitlePortMinimumWidth),
        scalePixels(kTemperatureTitlePortMaximumWidth));
    state_->temperature_title_port_combo_->setFixedWidth(titlePortWidth);
    const QString portToolTip = state_->is_english_
        ? QStringLiteral("TEC103 serial port: %1. Click to choose another port.").arg(portDisplay)
        : QStringLiteral("当前 TEC103 串口：%1。点击可选择其他串口。").arg(portDisplay);
    state_->temperature_title_port_combo_->setToolTip(portToolTip);
    state_->temperature_title_port_combo_->setAccessibleName(portToolTip);
    state_->temperature_title_port_combo_->updateGeometry();
}

void MainWindow::updateAi8TemperatureTitleStatus()
{
    if (!state_->ai8_temperature_title_status_lbl_)
    {
        return;
    }

    const QString text = state_->ai8_temperature_controller_panel_
        ? state_->ai8_temperature_controller_panel_->currentOutputStatusText()
        : (state_->is_english_ ? QStringLiteral("Output: --") : QStringLiteral("输出：--"));
    state_->ai8_temperature_title_status_lbl_->setText(text);
    const QString toolTip = state_->is_english_
        ? QStringLiteral("Current AI-8 output state for the selected channel")
        : QStringLiteral("当前选中 AI-8 通道的输出状态");
    state_->ai8_temperature_title_status_lbl_->setToolTip(toolTip);
    state_->ai8_temperature_title_status_lbl_->setAccessibleName(toolTip);
}

VaporView::SkyDeviceId MainWindow::selectedTemperatureDevice() const
{
    using VaporView::SkyDeviceId;
    return state_->temperature_controller_panel_ && state_->temperature_controller_panel_->remoteTec103Selected()
        ? SkyDeviceId::Tec103Remote : SkyDeviceId::Tec103InSitu;
}

void MainWindow::updateTemperatureTitleButtonsState()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto updateTitleButton = [this, nowMs](QToolButton *button,
                                           VaporView::SkyDeviceId device) {
        if (!button)
        {
            return;
        }

        const VaporView::DeviceState deviceState = homeDeviceActionState(device);
        const bool connected = deviceState == VaporView::DeviceState::Connected;
        const bool spinnerActive = deviceState == VaporView::DeviceState::Connecting ||
            deviceState == VaporView::DeviceState::Reconnecting ||
            homeDeviceActionSpinnerActive(device, nowMs);
        const VaporView::CommandId command = connected
            ? VaporView::CommandId::DisconnectDevice
            : VaporView::CommandId::ConnectDevice;
        const bool localActionIdle = !state_->connection_attempt_in_progress_ &&
            !state_->port_detection_in_progress_ && !state_->epsilon_reconfigure_in_progress_;
        const bool remoteMode = isRemoteSkyMode();
        const bool linkOpen = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();

        bool enabled = false;
        if (deviceState != VaporView::DeviceState::Disabled && !spinnerActive)
        {
            if (isFpgaRelayPath() || isUiTestMode())
            {
                enabled = true;
            }
            else if (remoteMode)
            {
                enabled = linkOpen;
            }
            else if (device == VaporView::SkyDeviceId::Tec103Remote || device == VaporView::SkyDeviceId::Tec103InSitu)
            {
                enabled = !connected
                    ? homeDevicePortSelected(device) && !connected && localActionIdle
                    : connected && localActionIdle;
            }
            else
            {
                enabled = !connected
                    ? homeDevicePortSelected(device) && !connected &&
                        state_->connect_btn_ && state_->connect_btn_->isEnabled()
                    : connected && state_->disconnect_btn_ && state_->disconnect_btn_->isEnabled();
            }
        }

        if (spinnerActive)
        {
            button->setProperty(kRemoteActionIconKeyProperty, QStringLiteral("spinner"));
            setDeviceActionAnimationFrame(button, createRotatedLucideIcon(
                QStringLiteral("refresh-cw"),
                toolbarColor(AppThemeColor::ToolbarGreen),
                homeDeviceActionSpinnerDegrees(device, nowMs)));
        }
        else
        {
            const QColor iconColor = deviceState == VaporView::DeviceState::Disabled
                ? toolbarColor(AppThemeColor::ToolbarDisabled) : deviceConfigRemoteIconColor(command);
            const QString iconName = deviceConfigRemoteIconName(command);
            setButtonIconForKey(button,
                                QStringLiteral("%1|%2").arg(iconName, iconColor.name(QColor::HexArgb)),
                                [iconName, iconColor]() {
                                    return createLucideIcon(iconName, iconColor);
                                });
        }
        button->setEnabled(enabled);
        setButtonTextIfChanged(button, QString());
        bool styleChanged = false;
        styleChanged |= setDynamicPropertyIfChanged(button, "connected", connected);
        styleChanged |= setDynamicPropertyIfChanged(button, "state", spinnerActive
            ? QStringLiteral("connecting")
            : deviceState == VaporView::DeviceState::Disabled
                ? QStringLiteral("disabled")
                : connected
                    ? QStringLiteral("connected")
                    : QStringLiteral("disconnected"));
        styleChanged |= setDynamicPropertyIfChanged(button,
                                                    "temperatureTitleCommand",
                                                    deviceConfigRemoteActionKey(command));

        const QString deviceName = homeDeviceDisplayName(device, state_->is_english_);
        const QString actionText = spinnerActive
            ? (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中"))
            : deviceConfigRemoteActionText(command, state_->is_english_);
        const QString modeHint = remoteMode
            ? (state_->is_english_ ? QStringLiteral("remote Sky device") : QStringLiteral("天空端设备"))
            : (state_->is_english_ ? QStringLiteral("local serial device") : QStringLiteral("本地串口设备"));
        const QString tooltip = state_->is_english_
            ? QStringLiteral("%1 %2 (%3)").arg(actionText, deviceName, modeHint)
            : QStringLiteral("%1%2（%3）").arg(actionText, deviceName, modeHint);
        setWidgetToolTipIfChanged(button, tooltip);
        setAccessibleNameIfChanged(button, tooltip);
        setButtonStatusTipIfChanged(button, QString());
        repolishIfNeeded(button, styleChanged);
    };

    updateTitleButton(state_->temperature_title_action_btn_, selectedTemperatureDevice());
    if (!isFpgaRelayPath()) {
        if (auto *read = findChild<QToolButton*>(QStringLiteral("temperatureFpgaReadParameters"))) {
            read->show();
            read->setToolTip(state_->is_english_ ? QStringLiteral("Read TC1 parameters") : QStringLiteral("读取 TC1 参数"));
            read->setEnabled(homeDeviceConnected(selectedTemperatureDevice()) &&
                (isUiTestMode() || (state_->rd105_device_session_ &&
                    state_->rd105_device_session_->operationsAvailable(selectedTemperatureDevice()))));
        }
    }
    updateTitleButton(state_->ai8_temperature_title_action_btn_,
                      VaporView::SkyDeviceId::Ai8TemperatureController);
}

void MainWindow::handleTemperatureTitleButton(VaporView::CommandId command)
{
    if (isRemoteSkyMode())
    {
        sendRemoteDeviceCommand(command, selectedTemperatureDevice());
        return;
    }

    switch (command)
    {
    case VaporView::CommandId::ConnectDevice:
        connectLocalTemperatureController(selectedTemperatureDevice());
        break;
    case VaporView::CommandId::DisconnectDevice:
        disconnectLocalTemperatureController(selectedTemperatureDevice());
        break;
    case VaporView::CommandId::ReconnectDevice:
        reconnectLocalTemperatureController();
        break;
    default:
        break;
    }
}

#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
void MainWindow::testSetLocalTemperatureCommandObserver(std::function<void(VaporView::CommandId)> observer)
{
    state_->local_temperature_command_test_observer_ = std::move(observer);
}
#endif

void MainWindow::connectLocalTemperatureController(VaporView::SkyDeviceId device)
{
#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    if (state_->local_temperature_command_test_observer_)
    {
        state_->local_temperature_command_test_observer_(VaporView::CommandId::ConnectDevice);
        return;
    }
#endif

    if (isRemoteSkyMode() || state_->connection_attempt_in_progress_ ||
        state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_ ||
        homeDeviceConnected(device))
    {
        return;
    }

    updateLocalDeviceConfigFromUi();
    const bool remote = device == VaporView::SkyDeviceId::Tec103Remote;
    const auto& config = remote ? state_->local_device_config_.tecRemote : state_->local_device_config_.temperatureController;
    const QString port = config.port;
    const QString selectText = state_->is_english_ ? QStringLiteral("-- Select --") : QStringLiteral("未选择");
    if (port.isEmpty() || port == selectText || port.startsWith(QStringLiteral("--")))
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.connection"),
                         QStringLiteral("temperature_controller_connection_rejected_missing_port"),
                         QStringLiteral("请先选择本地 TEC103 串口。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                          {QStringLiteral("reason_code"), QStringLiteral("MISSING_ENDPOINT")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("rd105:connect:missing_port")}});
        updateTemperatureTitleButtonsState();
        return;
    }

    const QString baudText = config.baudText;
    const auto baud = VaporView::parseSerialBaudRate(baudText);
    if (!baud)
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.connection"),
                         QStringLiteral("temperature_controller_connection_rejected_invalid_baud"),
                         QStringLiteral("TEC103 波特率无效。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                          {QStringLiteral("reason_code"), QStringLiteral("CONFIG_INVALID")},
                          {QStringLiteral("baud_text"), baudText},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("rd105:connect:invalid_baud")}});
        return;
    }

    const bool english = state_->is_english_;
    const QString rateText = remote ? state_->local_device_config_.tecRemoteRateText : state_->local_device_config_.temperatureRateText;
    const bool useDefaultRate = isRateUnspecified(rateText);
    const int rate = effectiveRateOrDefault(rateText,
                                            kDefaultTemperatureSampleRateHz,
                                            kMaxTemperatureSampleRateHz);
    const int slaveAddress = rememberedTemperatureSlaveAddress(remote);
    if (!remote) state_->temperature_sample_rate_ = rate;
    state_->connection_attempt_in_progress_ = true;
    state_->cancel_connection_requested_.store(false);
    state_->current_temperature_controller_.updateTec103(remote, {});
    startHomeDeviceActionSpinner(device);
    updateConnectionStatus(anyCollectorRunning());
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.connection"),
                     QStringLiteral("temperature_controller_connection_started"),
                     QStringLiteral("正在连接本地 TEC103 温控器。"),
                     {{QStringLiteral("device"), QStringLiteral("TEC103")},
                      {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                      {QStringLiteral("port"), port},
                      {QStringLiteral("baud"), *baud},
                      {QStringLiteral("sample_rate_hz"), rate},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});

    VaporView::Ground::Devices::LocalTemperatureConnectionRequest request;
    request.remote = remote;
    request.english = english;
    request.port = port;
    request.baudText = baudText;
    request.baudRate = *baud;
    request.sampleRateHz = rate;
    request.slaveAddress = slaveAddress;
    request.usesDefaultRate = useDefaultRate;
    const bool started = state_->local_connection_controller_->connectTemperatureAsync(
        std::move(request),
        [this](bool connected, const QString& resultText) {
            QMetaObject::invokeMethod(this, [this, connected, resultText]() {
                QVariantMap fields{{QStringLiteral("device"), QStringLiteral("TEC103")},
                                   {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                                   {QStringLiteral("ui_visibility"),
                                    connected ? QStringLiteral("details") : QStringLiteral("attention")}};
                if (!resultText.isEmpty())
                {
                    fields.insert(connected ? QStringLiteral("details") : QStringLiteral("system_error"),
                                  resultText);
                }
                if (!connected)
                {
                    fields.insert(QStringLiteral("error_code"), QStringLiteral("SERIAL_OPEN_FAILED"));
                    fields.insert(QStringLiteral("ui_dedupe_key"), QStringLiteral("rd105:connect:failed"));
                }
                if (connected)
                {
                    publishGroundLog(VaporView::LogLevel::Info,
                                     QStringLiteral("device.connection"),
                                     QStringLiteral("temperature_controller_connected"),
                                     QStringLiteral("本地 TEC103 温控器已连接。"),
                                     fields);
                }
                else
                {
                    publishGroundLog(VaporView::LogLevel::Error,
                                     QStringLiteral("device.connection"),
                                     QStringLiteral("temperature_controller_connection_failed"),
                                     QStringLiteral("本地 TEC103 温控器连接失败。"),
                                     fields);
                }
                state_->connection_attempt_in_progress_ = false;
                state_->cancel_connection_requested_.store(false);
                onTemperatureControllerDataReady();
                updateConnectionStatus(anyCollectorRunning());
                updateTemperatureTitleButtonsState();
            }, Qt::QueuedConnection);
        });
    if (!started)
    {
        state_->connection_attempt_in_progress_ = false;
        updateTemperatureTitleButtonsState();
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.connection"),
                         QStringLiteral("temperature_controller_connection_rejected_busy"),
                         QStringLiteral("另一个本地连接操作正在进行中。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                          {QStringLiteral("reason_code"), QStringLiteral("INVALID_STATE")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("rd105:connect:busy")}});
    }
}

void MainWindow::disconnectLocalTemperatureController(VaporView::SkyDeviceId device)
{
#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    if (state_->local_temperature_command_test_observer_)
    {
        state_->local_temperature_command_test_observer_(VaporView::CommandId::DisconnectDevice);
        return;
    }
#endif

    if (isRemoteSkyMode() || state_->connection_attempt_in_progress_)
    {
        return;
    }

    if (state_->local_connection_controller_->disconnectTemperatureController(device == VaporView::SkyDeviceId::Tec103Remote))
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.connection"),
                         QStringLiteral("temperature_controller_disconnected"),
                         QStringLiteral("本地 TEC103 温控器已断开。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("device_id"), QStringLiteral("temperature_controller")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    onTemperatureControllerDataReady();
    updateConnectionStatus(anyCollectorRunning());
    updateTemperatureTitleButtonsState();
}

void MainWindow::reconnectLocalTemperatureController()
{
#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    if (state_->local_temperature_command_test_observer_)
    {
        state_->local_temperature_command_test_observer_(VaporView::CommandId::ReconnectDevice);
        return;
    }
#endif

    if (isRemoteSkyMode() || state_->connection_attempt_in_progress_ ||
        state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_)
    {
        return;
    }

    const auto device = selectedTemperatureDevice();
    disconnectLocalTemperatureController(device);
    QTimer::singleShot(0, this, [this, device]() { connectLocalTemperatureController(device); });
}

void MainWindow::sendRemoteDeviceCommand(VaporView::CommandId command, VaporView::SkyDeviceId device)
{
    if (isUiTestMode())
    {
        const bool connected = command != VaporView::CommandId::DisconnectDevice;
        state_->ui_test_model_->setDeviceState(
            device, connected ? VaporView::DeviceState::Connected : VaporView::DeviceState::Disconnected);
        publishUiTestEvent(QStringLiteral("ui_test_device_command_applied"),
                           QString(state_->is_english_ ? "Simulated device command: %1 / %2"
                                                       : "模拟设备命令：%1 / %2")
                               .arg(VaporView::commandIdName(command),
                                    VaporView::deviceStateName(state_->ui_test_model_->deviceState(device))),
                           {{QStringLiteral("device_id"), VaporView::skyDeviceIdName(device)},
                            {QStringLiteral("command"), VaporView::commandIdName(command)},
                            {QStringLiteral("connected"), connected}});
        updateConnectionStatus(false);
        return;
    }
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.command"),
                         QStringLiteral("remote_device_command_rejected_dependency_unavailable"),
                         QStringLiteral("天空端数传链路未连接，无法下发设备命令。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("DEPENDENCY_UNAVAILABLE")},
                          {QStringLiteral("dependency"), QStringLiteral("remote_sky_telemetry")},
                          {QStringLiteral("device_id"), VaporView::skyDeviceIdName(device)},
                          {QStringLiteral("command"), VaporView::commandIdName(command)},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("remote_device_command:not_connected")}});
        return;
    }
    state_->remote_sky_controller_->sendDeviceCommand(command, device);
}

void MainWindow::sendRemotePeakSearchRange(quint32 startIndex, quint32 endIndex)
{
    if (isUiTestMode())
    {
        if (state_->tcp_wave_panel_)
        {
            state_->tcp_wave_panel_->applyRemotePeakSearchRange(startIndex, endIndex);
        }
        publishUiTestEvent(QStringLiteral("ui_test_peak_search_range_applied"),
                           QString(state_->is_english_ ? "Peak search range applied in memory: [%1, %2)"
                                                       : "峰值搜索区间已在内存中应用：[%1, %2)")
                               .arg(startIndex).arg(endIndex),
                           {{QStringLiteral("start_index"), startIndex},
                            {QStringLiteral("end_index"), endIndex}});
        return;
    }
    if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("telemetry.command"),
                         QStringLiteral("peak_search_range_rejected_dependency_unavailable"),
                         QStringLiteral("天空端数传链路未连接，无法下发峰值搜索区间。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("DEPENDENCY_UNAVAILABLE")},
                          {QStringLiteral("dependency"), QStringLiteral("remote_sky_telemetry")},
                          {QStringLiteral("range_start_index"), startIndex},
                          {QStringLiteral("range_end_index"), endIndex},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("peak_search:not_connected")}});
        if (state_->tcp_wave_panel_)
        {
            state_->tcp_wave_panel_->rejectRemotePeakSearchRange(state_->is_english_ ? QStringLiteral("link is not connected") : QStringLiteral("数传链路未连接"));
        }
        return;
    }
    const quint16 seq = state_->remote_sky_controller_->sendPeakSearchRangeCommand(startIndex, endIndex);
    VaporView::PeakSearchRange range;
    range.start_index = startIndex;
    range.end_index = endIndex;
    state_->remote_peak_search_commands_.insert(seq, range);
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("telemetry.command"),
                     QStringLiteral("peak_search_range_sent"),
                     QStringLiteral("峰值搜索区间已下发到天空端。"),
                     {{QStringLiteral("range_start_index"), startIndex},
                      {QStringLiteral("range_end_index"), endIndex},
                      {QStringLiteral("command_seq"), seq},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
}

void MainWindow::onRd105SessionAvailabilityChanged(bool available, const QString& reason)
{
    Q_UNUSED(available);
    Q_UNUSED(reason);
    updateTemperatureTitleButtonsState();
}

void MainWindow::onRd105SessionOperationStarted(
    quint64 requestId,
    VaporView::CommandId command,
    VaporView::TemperatureControllerCommand payload)
{
    const quint8 channel = payload.channel == 0 ? 1 : payload.channel;
    if (state_->temperature_controller_panel_)
    {
        state_->temperature_controller_panel_->markCommandPending(command, payload);
        state_->temperature_controller_panel_->setCommandStatus(
            temperatureCommandStatusText(command, channel, true));
    }
    QVariantMap fields = temperatureCommandLogFields(command, payload, channel);
    fields.insert(QStringLiteral("device"), homeDeviceDisplayName(channel == 2 ? VaporView::SkyDeviceId::Tec103Remote : VaporView::SkyDeviceId::Tec103InSitu, state_->is_english_));
    if(isFpgaRelayPath()) {fields.insert(QStringLiteral("uart_bridge"),channel==2?QStringLiteral("LC1"):QStringLiteral("LC0"));fields.insert(QStringLiteral("instrument_channel"),1);}
    fields.insert(QStringLiteral("execution_path"),
                  rd105ExecutionPath(state_->rd105_device_session_
                      ? state_->rd105_device_session_->backend()
                      : VaporView::Ground::Devices::Rd105Backend::Local));
    fields.insert(QStringLiteral("request_id"), requestId);
    fields.insert(QStringLiteral("ui_visibility"), QStringLiteral("details"));
    publishTemperatureCommandLog(VaporView::LogLevel::Info,
                                 QStringLiteral("temperature_command_sent"),
                                 QStringLiteral("激光温控命令已提交。"),
                                 fields);
    restoreTemperatureCommandUi(command, channel);
}

void MainWindow::onRd105SessionOperationFinished(
    const VaporView::Ground::Devices::Rd105SessionResult& result)
{
    if (isFpgaRelayPath()) {
        QTimer::singleShot(0, this, [this] {
            processFpgaActions();
            connectNextHomeFpgaDevice();
        });
    }
    const quint8 channel = result.payload.channel == 0 ? 1 : result.payload.channel;
    QString detail = result.message;
    if (detail.isEmpty() && !result.success())
    {
        if (result.outcome == VaporView::Ground::Devices::Rd105OperationOutcome::Timeout)
        {
            detail = state_->is_english_ ? QStringLiteral("ACK timed out")
                                         : QStringLiteral("ACK 超时");
        }
        else if (result.error_code != VaporView::CommandErrorCode::Ok)
        {
            detail = VaporView::commandErrorCodeText(result.error_code, state_->is_english_);
        }
        else
        {
            detail = state_->is_english_ ? QStringLiteral("write/read-back confirmation failed")
                                         : QStringLiteral("写入或读回确认失败");
        }
    }

    if (result.backend == VaporView::Ground::Devices::Rd105Backend::Local || isFpgaRelayPath())
    {
        if (isFpgaRelayPath() && result.has_latest_data && result.command!=VaporView::CommandId::QueryDeviceStatus) {
            const auto index=qBound(1,int(result.payload.channel),2)-1;
            auto& current=state_->current_temperature_controller_.channels[size_t(index)];
            const auto& incoming=result.latest_data.channels[size_t(index)];
            current.target_temperature_c=incoming.target_temperature_c;
            current.measured_temperature_c=incoming.measured_temperature_c;
            current.output_percent=incoming.output_percent;
            current.output_current_a=incoming.output_current_a;
            current.output_enabled=incoming.output_enabled;
            current.output_mode=incoming.output_mode;
            current.sensor_resistance_ohm=incoming.sensor_resistance_ohm;
            state_->current_temperature_controller_.timestamp=std::max(state_->current_temperature_controller_.timestamp,result.latest_data.timestamp);
        }
        else if (!isFpgaRelayPath() && result.has_latest_data) {
            const int index = result.payload.device_id == VaporView::SkyDeviceId::Tec103Remote;
            if (result.latest_data.timestamp >= state_->current_temperature_controller_.endpoints[index].timestamp)
                state_->current_temperature_controller_.updateTec103(index, result.latest_data);
        }
        else if (result.has_latest_data &&
            result.latest_data.timestamp >= state_->current_temperature_controller_.timestamp)
        {
            state_->current_temperature_controller_ = result.latest_data;
        }
        else if (result.has_latest_data && result.success() && isFpgaRelayPath()
                 && result.command == VaporView::CommandId::QueryDeviceStatus)
        {
            // A live sample can arrive while the full parameter read is queued back to the UI.
            auto readback = result.latest_data;
            const auto& live = state_->current_temperature_controller_;
            readback.timestamp = live.timestamp;readback.valid = live.valid;readback.error_code = live.error_code;
            for (size_t i = 0; i < readback.channels.size(); ++i) {
                readback.channels[i].target_temperature_c = live.channels[i].target_temperature_c;
                readback.channels[i].measured_temperature_c = live.channels[i].measured_temperature_c;
                readback.channels[i].output_percent = live.channels[i].output_percent;
                readback.channels[i].output_enabled = live.channels[i].output_enabled;
            }
            state_->current_temperature_controller_ = std::move(readback);
        }
        if (result.success())
        {
            const auto settingsUpdate =
                VaporView::Ground::Devices::applyConfirmedTemperatureCommand(
                    state_->current_temperature_controller_,
                    result.command,
                    result.payload);
            const bool remote = result.payload.device_id == VaporView::SkyDeviceId::Tec103Remote;
            if (!isFpgaRelayPath()) VaporView::Ground::Devices::persistTemperatureSerialSettings(settingsUpdate, remote);
            if (!isFpgaRelayPath() && settingsUpdate.baudRate)
            {
                const QString baudText = QString::number(*settingsUpdate.baudRate);
                (remote ? state_->local_device_config_.tecRemote : state_->local_device_config_.temperatureController).baudText = baudText;
                VaporView::setSerialBaudRateComboText(
                    remote ? state_->device_config_.tec_remote_baud_combo : state_->device_config_.temperature_baud_combo,
                    baudText);
            }
        }
        if (state_->device_panel_coordinator_)
        {
            state_->device_panel_coordinator_->updateTemperatureData(
                state_->current_temperature_controller_);
        }
    }
    else if (result.success() &&
             result.command == VaporView::CommandId::SetTemperatureDeviceAddress &&
             state_->remote_config_session_.loaded)
    {
        const bool remote = result.payload.device_id == VaporView::SkyDeviceId::Tec103Remote;
        auto& session = state_->remote_config_session_;
        (remote ? session.desired.tec103_remote : session.desired.temperature_controller).slave_address = result.payload.device_address;
        if (!session.dirty)
            (remote ? session.baseline.tec103_remote : session.baseline.temperature_controller).slave_address = result.payload.device_address;
    }

    QVariantMap fields = temperatureCommandLogFields(result.command, result.payload, channel);
    fields.insert(QStringLiteral("device"), homeDeviceDisplayName(channel == 2 ? VaporView::SkyDeviceId::Tec103Remote : VaporView::SkyDeviceId::Tec103InSitu, state_->is_english_));
    if(isFpgaRelayPath()) {fields.insert(QStringLiteral("uart_bridge"),channel==2?QStringLiteral("LC1"):QStringLiteral("LC0"));fields.insert(QStringLiteral("instrument_channel"),1);}
    fields.insert(QStringLiteral("execution_path"), rd105ExecutionPath(result.backend));
    fields.insert(QStringLiteral("request_id"), result.request_id);
    fields.insert(QStringLiteral("outcome"), rd105OutcomeName(result.outcome));
    fields.insert(QStringLiteral("command_error_code"),
                  commandErrorCodeIdentifier(result.error_code));

    if (result.success())
    {
        fields.insert(QStringLiteral("ui_visibility"), QStringLiteral("details"));
        publishTemperatureCommandLog(VaporView::LogLevel::Info,
                                     QStringLiteral("temperature_command_completed"),
                                     QStringLiteral("激光温控命令执行成功。"),
                                     fields);
    }
    else if (result.error_code == VaporView::CommandErrorCode::DeviceNotConnected ||
             result.outcome == VaporView::Ground::Devices::Rd105OperationOutcome::Disconnected)
    {
        fields.insert(QStringLiteral("reason_code"), QStringLiteral("DEVICE_NOT_CONNECTED"));
        fields.insert(QStringLiteral("ui_dedupe_key"),
                      temperatureCommandDedupeKey(
                          QStringLiteral("temperature_command_rejected_not_connected"),
                          result.command,
                          channel));
        publishTemperatureCommandLog(
            VaporView::LogLevel::Warning,
            QStringLiteral("temperature_command_rejected_not_connected"),
            result.backend == VaporView::Ground::Devices::Rd105Backend::Remote
                ? QStringLiteral("天空端 激光温控器不可用，无法下发温控命令。")
                : QStringLiteral("本地 激光温控器未连接，无法下发温控命令。"),
            fields);
    }
    else if (result.outcome == VaporView::Ground::Devices::Rd105OperationOutcome::Timeout)
    {
        fields.insert(QStringLiteral("error_code"), QStringLiteral("COMMAND_TIMEOUT"));
        fields.insert(QStringLiteral("ui_dedupe_key"),
                      temperatureCommandDedupeKey(
                          QStringLiteral("temperature_command_ack_timeout"),
                          result.command,
                          channel));
        publishTemperatureCommandLog(VaporView::LogLevel::Warning,
                                     QStringLiteral("temperature_command_ack_timeout"),
                                     QStringLiteral("激光温控命令 ACK 等待超时。"),
                                     fields);
    }
    else
    {
        fields.insert(QStringLiteral("error_code"),
                      result.error_code == VaporView::CommandErrorCode::ConfigApplyFailed
                          ? QStringLiteral("COMMAND_VERIFY_FAILED")
                          : commandErrorCodeIdentifier(result.error_code));
        fields.insert(QStringLiteral("ui_dedupe_key"),
                      temperatureCommandDedupeKey(
                          QStringLiteral("temperature_command_failed"),
                          result.command,
                          channel));
        publishTemperatureCommandLog(VaporView::LogLevel::Error,
                                     QStringLiteral("temperature_command_failed"),
                                     QStringLiteral("激光温控命令执行失败。"),
                                     fields);
    }

    if (state_->temperature_controller_panel_)
    {
        state_->temperature_controller_panel_->clearCommandPending(result.command, channel);
        state_->temperature_controller_panel_->setCommandStatus(
            temperatureCommandStatusText(result.command, channel, false, detail),
            !result.success());
    }
    restoreTemperatureCommandUi(result.command, channel);
}

void MainWindow::sendTemperatureCommand(
    VaporView::CommandId command,
    const VaporView::TemperatureControllerCommand& payload)
{
    if (isUiTestMode() && !isFpgaRelayPath())
    {
        state_->ui_test_model_->applyTemperatureCommand(command, payload);
        applyUiTestSnapshot();
        const quint8 channel = payload.channel == 0 ? 1 : payload.channel;
        if (state_->temperature_controller_panel_)
        {
            state_->temperature_controller_panel_->clearCommandPending(command, channel);
            state_->temperature_controller_panel_->setCommandStatus(
                temperatureCommandStatusText(command, channel, false));
        }
        publishUiTestEvent(QStringLiteral("ui_test_temperature_command_applied"),
                           QString(state_->is_english_
                                       ? "TEC103 command applied in memory: %1"
                                       : "TEC103 命令已在内存中应用：%1")
                               .arg(VaporView::commandIdName(command)),
                           {{QStringLiteral("device"), QStringLiteral("TEC103")},
                            {QStringLiteral("command"), VaporView::commandIdName(command)},
                            {QStringLiteral("channel"), channel}});
        restoreTemperatureCommandUi(command, channel);
        return;
    }

    if (state_->rd105_device_session_)
    {
        auto request = payload;
        if (!isFpgaRelayPath()) {
            if (isTemperatureCommonCommand(command))
                request.channel = selectedTemperatureDevice() == VaporView::SkyDeviceId::Tec103Remote ? 2 : 1;
            request.device_id = request.channel == 2 ? VaporView::SkyDeviceId::Tec103Remote : VaporView::SkyDeviceId::Tec103InSitu;
        }
        state_->rd105_device_session_->sendCommand(command, request);
        return;
    }

    VaporView::Ground::Devices::Rd105SessionResult result;
    result.command = command;
    result.payload = payload;
    result.backend = isRemoteSkyMode()
        ? VaporView::Ground::Devices::Rd105Backend::Remote
        : VaporView::Ground::Devices::Rd105Backend::Local;
    result.outcome = VaporView::Ground::Devices::Rd105OperationOutcome::Disconnected;
    result.error_code = VaporView::CommandErrorCode::DeviceNotConnected;
    result.message = state_->is_english_ ? QStringLiteral("TEC103 session is not initialized.")
                                         : QStringLiteral("TEC103 会话尚未初始化。");
    onRd105SessionOperationFinished(result);
}

void MainWindow::restoreTemperatureCommandUi(VaporView::CommandId command, quint8 channel)
{
    if (command != VaporView::CommandId::SetTemperatureOutputEnabled)
    {
        return;
    }

    const int channelIndex = static_cast<int>(channel == 0 ? 0 : channel - 1);
    if (channelIndex < 0 || channelIndex >= static_cast<int>(state_->current_temperature_controller_.channels.size()))
    {
        return;
    }

    const bool outputEnabled =
        state_->current_temperature_controller_.valid &&
        state_->current_temperature_controller_.channels[channelIndex].output_enabled;
    if (state_->temperature_controller_panel_)
    {
        state_->temperature_controller_panel_->setOutputEnabledControl(static_cast<quint8>(channelIndex + 1), outputEnabled);
    }
    if (state_->temperature_overview_panel_)
    {
        state_->temperature_overview_panel_->updateData(state_->current_temperature_controller_);
    }
}

bool MainWindow::isTemperatureCommand(VaporView::CommandId command) const
{
    return command == VaporView::CommandId::SetTemperatureTarget ||
           command == VaporView::CommandId::SetTemperatureOutputEnabled ||
           command == VaporView::CommandId::SetTemperatureOutputMode ||
           command == VaporView::CommandId::SetTemperatureMaxOutputPercent ||
           command == VaporView::CommandId::SetTemperaturePid ||
           command == VaporView::CommandId::SetTemperatureAutoPid ||
           command == VaporView::CommandId::SetTemperatureOvertempUpper ||
           command == VaporView::CommandId::SetTemperatureOvertempLower ||
           command == VaporView::CommandId::SetTemperatureSlope ||
           command == VaporView::CommandId::SetTemperatureStartupDelay ||
           command == VaporView::CommandId::SetTemperatureSensorConfig ||
           command == VaporView::CommandId::SetTemperatureControllerMode ||
           command == VaporView::CommandId::SetTemperatureDeviceAddress ||
           command == VaporView::CommandId::SetTemperatureRs485Baud ||
           command == VaporView::CommandId::SetTemperatureOvertempOutputMode ||
           command == VaporView::CommandId::RestoreTemperatureFactoryDefaults;
}

QString MainWindow::temperatureCommandStatusText(VaporView::CommandId command, quint8 channel, bool pending, const QString& detail) const
{
    QString action;
    switch (command)
    {
    case VaporView::CommandId::SetTemperatureTarget:
        action = state_->is_english_ ? QStringLiteral("target temperature") : QStringLiteral("目标温度");
        break;
    case VaporView::CommandId::SetTemperatureOutputEnabled:
        action = state_->is_english_ ? QStringLiteral("output enable") : QStringLiteral("输出使能");
        break;
    case VaporView::CommandId::SetTemperatureOutputMode:
        action = state_->is_english_ ? QStringLiteral("output mode") : QStringLiteral("输出模式");
        break;
    case VaporView::CommandId::SetTemperatureMaxOutputPercent:
        action = state_->is_english_ ? QStringLiteral("max output") : QStringLiteral("最大输出");
        break;
    case VaporView::CommandId::SetTemperaturePid:
        action = state_->is_english_ ? QStringLiteral("PID") : QStringLiteral("PID");
        break;
    case VaporView::CommandId::SetTemperatureAutoPid:
        action = state_->is_english_ ? QStringLiteral("auto PID") : QStringLiteral("自动 PID");
        break;
    case VaporView::CommandId::SetTemperatureOvertempUpper:
        action = state_->is_english_ ? QStringLiteral("high temperature alarm") : QStringLiteral("高温报警");
        break;
    case VaporView::CommandId::SetTemperatureOvertempLower:
        action = state_->is_english_ ? QStringLiteral("low temperature alarm") : QStringLiteral("低温报警");
        break;
    case VaporView::CommandId::SetTemperatureSlope:
        action = state_->is_english_ ? QStringLiteral("temperature rate") : QStringLiteral("温度变化速率");
        break;
    case VaporView::CommandId::SetTemperatureStartupDelay:
        action = state_->is_english_ ? QStringLiteral("startup output delay") : QStringLiteral("开机输出延时");
        break;
    case VaporView::CommandId::SetTemperatureSensorConfig:
        action = state_->is_english_ ? QStringLiteral("sensor config") : QStringLiteral("传感器配置");
        break;
    case VaporView::CommandId::SetTemperatureControllerMode:
        action = state_->is_english_ ? QStringLiteral("controller mode") : QStringLiteral("温控器模式");
        break;
    case VaporView::CommandId::SetTemperatureDeviceAddress:
        action = state_->is_english_ ? QStringLiteral("RS485 address") : QStringLiteral("485站号");
        break;
    case VaporView::CommandId::SetTemperatureRs485Baud:
        action = state_->is_english_ ? QStringLiteral("RS485 baud") : QStringLiteral("485波特率");
        break;
    case VaporView::CommandId::SetTemperatureOvertempOutputMode:
        action = state_->is_english_ ? QStringLiteral("over-temp output mode") : QStringLiteral("过温输出模式");
        break;
    case VaporView::CommandId::RestoreTemperatureFactoryDefaults:
        action = state_->is_english_ ? QStringLiteral("factory reset") : QStringLiteral("恢复出厂设置");
        break;
    default:
        action = VaporView::commandIdName(command);
        break;
    }
    if (isTemperatureCommonCommand(command))
    {
        if (pending)
        {
            return state_->is_english_
                ? QStringLiteral("%1 command sent; waiting for ACK and read-back confirmation...").arg(action)
                : QStringLiteral("%1命令已下发，等待 ACK 和读回确认...").arg(action);
        }
        if (detail.isEmpty())
        {
            return state_->is_english_
                ? QStringLiteral("%1 command confirmed.").arg(action)
                : QStringLiteral("%1命令已确认成功。").arg(action);
        }
        return state_->is_english_
            ? QStringLiteral("%1 command failed: %2").arg(action, detail)
            : QStringLiteral("%1命令失败：%2").arg(action, detail);
    }
    if (pending)
    {
        return state_->is_english_
            ? QStringLiteral("Channel %1 %2 command sent; waiting for ACK and read-back confirmation...").arg(channel).arg(action)
            : QStringLiteral("通道%1%2命令已下发，等待 ACK 和读回确认...").arg(channel).arg(action);
    }
    if (detail.isEmpty())
    {
        return state_->is_english_
            ? QStringLiteral("Channel %1 %2 command confirmed.").arg(channel).arg(action)
            : QStringLiteral("通道%1%2命令已确认成功。" ).arg(channel).arg(action);
    }
    return state_->is_english_
        ? QStringLiteral("Channel %1 %2 command failed: %3").arg(channel).arg(action, detail)
        : QStringLiteral("通道%1%2命令失败：%3").arg(channel).arg(action, detail);
}

void MainWindow::updateRemoteDeviceButtonText(VaporView::SkyDeviceId device, VaporView::DeviceState state)
{
    if (device == VaporView::SkyDeviceId::All)
    {
        return;
    }
    if (device == VaporView::SkyDeviceId::WaveTcp)
    {
        if (state_->tcp_wave_panel_)
        {
            state_->tcp_wave_panel_->setRemoteWaveTcpState(state_->remote_wave_stream_requested_ && state == VaporView::DeviceState::Connected
                ? VaporView::DeviceState::Connected
                : VaporView::DeviceState::Disconnected);
        }
        updateDeviceConfigRemoteActionButton(device);
        updateHomeDeviceStatusCapsules();
        return;
    }
    updateDeviceConfigRemoteActionButton(device);
    updateHomeDeviceStatusCapsules();
}

void MainWindow::updateDeviceConfigRemoteActionButton(VaporView::SkyDeviceId device)
{
    QToolButton *button = nullptr;
    switch (device)
    {
    case VaporView::SkyDeviceId::Epsilon:
        button = state_->device_config_.epsilon_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Ptb:
        button = state_->device_config_.ptb_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Hc2a:
        button = state_->device_config_.hc2a_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Lidar:
        button = state_->device_config_.lidar_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::TemperatureController:
    case VaporView::SkyDeviceId::Tec103InSitu:
        device = isFpgaRelayPath() ? VaporView::SkyDeviceId::TemperatureController : VaporView::SkyDeviceId::Tec103InSitu;
        button = state_->device_config_.temperature_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Tec103Remote:
        button = state_->device_config_.tec_remote_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Ai8TemperatureController:
        button = state_->device_config_.ai8_temperature_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::WaveTcp:
        button = state_->device_config_.tcp_wave_remote_action_btn;
        break;
    case VaporView::SkyDeviceId::Bmp390:
    case VaporView::SkyDeviceId::Sht45:
        if(state_->device_config_.internal_sensor_rows.contains(device==VaporView::SkyDeviceId::Bmp390?0x43:0x44))
            button=qobject_cast<QToolButton*>(state_->device_config_.internal_sensor_rows.value(device==VaporView::SkyDeviceId::Bmp390?0x43:0x44)[6]);
        break;
    case VaporView::SkyDeviceId::All:
        return;
    }
    if (!button)
    {
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const VaporView::DeviceState state = homeDeviceActionState(device);
    const bool connected = state == VaporView::DeviceState::Connected;
    const bool busy = state == VaporView::DeviceState::Connecting ||
        state == VaporView::DeviceState::Reconnecting ||
        homeDeviceActionSpinnerActive(device, nowMs);
    const VaporView::CommandId command = connected
        ? VaporView::CommandId::DisconnectDevice
        : VaporView::CommandId::ConnectDevice;
    const QString baseKey = QStringLiteral("%1|%2|%3|%4")
        .arg(static_cast<int>(command))
        .arg(static_cast<int>(device))
        .arg(state_->is_english_ ? 1 : 0)
        .arg(state_->dark_theme_enabled_ ? 1 : 0);
    const QString iconName = deviceConfigRemoteIconName(command);
    const QColor iconColor = deviceConfigRemoteIconColor(command);
    const QString baseIconKey = QStringLiteral("%1|%2").arg(iconName, iconColor.name(QColor::HexArgb));
    if (button->property(kRemoteActionBaseKeyProperty).toString() != baseKey)
    {
        applyDeviceConfigRemoteButtonPresentation(button, command, device, state_->is_english_, false);
        button->setProperty(kRemoteActionBaseKeyProperty, baseKey);
        button->setProperty(kRemoteActionIconKeyProperty, baseIconKey);
    }
    if (busy)
    {
        button->setProperty(kRemoteActionIconKeyProperty, QStringLiteral("spinner"));
        setDeviceActionAnimationFrame(button, createRotatedLucideIcon(QStringLiteral("refresh-cw"),
                                                toolbarColor(AppThemeColor::ToolbarGreen),
                                                homeDeviceActionSpinnerDegrees(device, nowMs)));
    }
    else
    {
        setButtonIconForKey(button, baseIconKey, [iconName, iconColor]() {
            return createLucideIcon(iconName, iconColor);
        });
    }
    const bool remoteMode = isRemoteSkyMode();
    const bool linkOpen = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
    const bool enabled = state == VaporView::DeviceState::Disabled || busy
        ? false
        : isFpgaRelayPath() || isUiTestMode()
            ? true
            : remoteMode
                ? linkOpen
                : localDeviceActionEnabled(device, connected);
    button->setEnabled(enabled);

    const QString actionText = busy
        ? (state_->home_device_disconnecting_.contains(device)
            ? (state_->is_english_ ? QStringLiteral("Disconnecting") : QStringLiteral("断开中"))
            : (state_->is_english_ ? QStringLiteral("Connecting") : QStringLiteral("连接中")))
        : connected
            ? (state_->is_english_ ? QStringLiteral("Disconnect") : QStringLiteral("断开"))
            : state == VaporView::DeviceState::Disabled && isFpgaRelayPath()
                ? homeFpgaUnavailableReason(device)
            : state == VaporView::DeviceState::Disabled
                ? (remoteMode
                    ? (state_->is_english_ ? QStringLiteral("Connect telemetry first") : QStringLiteral("请先连接数传"))
                    : device == VaporView::SkyDeviceId::WaveTcp
                        ? (state_->is_english_ ? QStringLiteral("Wave monitor unavailable") : QStringLiteral("波形监控不可用"))
                        : (state_->is_english_ ? QStringLiteral("Select port first") : QStringLiteral("请先选择串口")))
                : (state_->is_english_ ? QStringLiteral("Connect") : QStringLiteral("连接"));
    const QString deviceName = homeDeviceDisplayName(device, state_->is_english_);
    const QString modeHint = isFpgaRelayPath()
        ? (state_->is_english_ ? QStringLiteral("FPGA relay device") : QStringLiteral("FPGA 中转设备")) : device == VaporView::SkyDeviceId::WaveTcp
        ? (remoteMode
            ? (state_->is_english_ ? QStringLiteral("remote Sky waveform") : QStringLiteral("天空端波形"))
            : (state_->is_english_ ? QStringLiteral("local TCP waveform") : QStringLiteral("本地 TCP 波形")))
        : (remoteMode
            ? (state_->is_english_ ? QStringLiteral("remote Sky device") : QStringLiteral("天空端设备"))
            : (state_->is_english_ ? QStringLiteral("local serial device") : QStringLiteral("本地串口设备")));
    const QString tooltip = state_->is_english_
        ? QStringLiteral("%1 %2 (%3)").arg(actionText, deviceName, modeHint)
        : QStringLiteral("%1%2（%3）").arg(actionText, deviceName, modeHint);
    setWidgetToolTipIfChanged(button, tooltip);
    setAccessibleNameIfChanged(button, tooltip);
    bool styleChanged = false;
    styleChanged |= setDynamicPropertyIfChanged(button, "connected", connected);
    styleChanged |= setDynamicPropertyIfChanged(button, "state", busy
        ? QStringLiteral("connecting")
        : state == VaporView::DeviceState::Disabled
            ? QStringLiteral("disabled")
            : connected
                ? QStringLiteral("connected")
                : QStringLiteral("disconnected"));
    repolishIfNeeded(button, styleChanged);
}

void MainWindow::setImuFormatSelection(const QString& format)
{
    applyComboText(state_->imu_format_combo_, format);
}

void MainWindow::setImuBaudSelection(int baud)
{
    applyComboText(state_->imu_baud_combo_, QString::number(baud));
}

void MainWindow::setImuRateSelection(int rate)
{
    state_->imu_sample_rate_ = std::max(1, rate);
}

bool MainWindow::applyImuDeviceProfile(const QString& requestedFormat, int requestedBaud, int requestedRate)
{
    if (state_->connection_attempt_in_progress_ || state_->port_detection_in_progress_)
    {
        return false;
    }

    const QString selectText = state_->is_english_ ? "-- Select --" : "未选择";
    const QString port = state_->imu_port_combo_ ? state_->imu_port_combo_->currentText().trimmed() : QString();
    if (port.isEmpty() || port == selectText)
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("imu_profile_apply_rejected_missing_port"),
                         QStringLiteral("请先选择 IMU 串口。"),
                         {{QStringLiteral("device"), QStringLiteral("IMU")},
                          {QStringLiteral("reason_code"), QStringLiteral("MISSING_ENDPOINT")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("imu:profile_apply:missing_port")}});
        return false;
    }

    const auto currentBaud = VaporView::parseSerialBaudRate(
        state_->imu_baud_combo_ ? state_->imu_baud_combo_->currentText()
                                : QStringLiteral("921600"));
    const int effectiveCurrentBaud = currentBaud.value_or(921600);
    const QString currentFormat = state_->imu_format_combo_ ? state_->imu_format_combo_->currentText().trimmed().toUpper() : QStringLiteral("HI91");
    const int currentRate = state_->imu_sample_rate_ > 0 ? state_->imu_sample_rate_ : 200;

    const QString targetFormat = requestedFormat.isEmpty() ? currentFormat : requestedFormat.trimmed().toUpper();
    const int targetBaud = requestedBaud > 0 ? requestedBaud : effectiveCurrentBaud;
    const int targetRate = requestedRate > 0 ? requestedRate : currentRate;

    if (!VaporView::Ground::Devices::ImuConfigurationService::isSupported(
            targetFormat,
            targetRate))
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("imu_profile_apply_rejected_unsupported"),
                         QStringLiteral("IMU 输出格式或频率不受支持。"),
                         {{QStringLiteral("device"), QStringLiteral("IMU")},
                          {QStringLiteral("reason_code"), QStringLiteral("COMMAND_NOT_SUPPORTED")},
                          {QStringLiteral("output_format"), targetFormat},
                          {QStringLiteral("rate_hz"), targetRate},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("imu:profile_apply:unsupported")}});
        return false;
    }

    setImuFormatSelection(targetFormat);
    setImuBaudSelection(targetBaud);
    setImuRateSelection(targetRate);
    saveRememberedInputState();

    if (isUiTestMode())
    {
        publishUiTestEvent(QStringLiteral("ui_test_imu_profile_applied"),
                           QString(state_->is_english_ ? "IMU profile applied in memory: %1, %2 baud, %3 Hz"
                                                       : "IMU 配置已在内存中应用：%1，%2 波特，%3 Hz")
                               .arg(targetFormat).arg(targetBaud).arg(targetRate),
                           {{QStringLiteral("output_format"), targetFormat},
                            {QStringLiteral("baud"), targetBaud},
                            {QStringLiteral("rate_hz"), targetRate}});
        return true;
    }

    VaporView::Ground::Devices::ImuProfileRequest request;
    request.english = state_->is_english_;
    request.port = port;
    request.outputFormat = targetFormat;
    request.currentBaud = effectiveCurrentBaud;
    request.targetBaud = targetBaud;
    request.targetRateHz = targetRate;
    return state_->local_connection_controller_->applyImuProfile(request);
}
