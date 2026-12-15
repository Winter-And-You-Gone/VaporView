#include "HomeMotionPanel.h"
#include "EmFwc3Session.h"
#include "MotionControlPage.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/SingleLevelPopupMenu.h"

#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <array>

namespace VaporView::Ground::Motion
{
HomeMotionPanel::HomeMotionPanel(MotionControlPage *motionPage, QComboBox *channelCombo, QComboBox *portCombo,
                                 QLabel *connectionLabel, QWidget *parent)
    : QWidget(parent), session_(motionPage->session()), motion_page_(motionPage), connection_(connectionLabel),
      channel_combo_(channelCombo), port_combo_(portCombo)
{
    setObjectName(QStringLiteral("homeMotionPanel"));
    setProperty("styleSheetManagedHeight", true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 4, 8, 6);
    layout->setSpacing(4);
    // The grid can wrap, so its current one-row width must not constrain the card.
    layout->setSizeConstraint(QLayout::SetNoConstraint);

    fields_ = new QGridLayout;
    auto *fields = fields_;
    fields->setHorizontalSpacing(6);
    fields->setVerticalSpacing(4);
    position_label_ = new QLabel(this);
    fields->addWidget(position_label_, 0, 0);
    position_ = new QLabel(this);
    position_->setObjectName(QStringLiteral("homeMotionPosition"));
    fields->addWidget(position_, 0, 1);
    target_label_ = new QLabel(this);
    fields->addWidget(target_label_, 0, 2);
    target_ = new QDoubleSpinBox(this);
    target_->setObjectName(QStringLiteral("homeMotionTarget"));
    target_->setRange(-1000000, 1000000); target_->setDecimals(3);
    target_->setSuffix(QStringLiteral("°")); target_->setKeyboardTracking(false);
    fields->addWidget(target_, 0, 3);
    go_ = new QPushButton(this); go_->setObjectName(QStringLiteral("homeMotionGo"));
    fields->addWidget(go_, 0, 4);
    stop_ = new QPushButton(this);
    stop_->setObjectName(QStringLiteral("homeMotionStopAll"));
    home_ = new QPushButton(this); home_->setObjectName(QStringLiteral("homeMotionHome"));
    configure_ = new QPushButton(this);
    configure_->setObjectName(QStringLiteral("homeMotionConfigure"));
    fields->addWidget(home_, 0, 5);
    fields->addWidget(stop_, 0, 6);
    fields->addWidget(configure_, 0, 7);
    fields->setColumnStretch(8, 1);
    layout->addLayout(fields);

    connect(stop_, &QPushButton::clicked, this, [this] {
        if (session_->isUiTestMode() || !VaporView::settingsWritesSuspended())
            session_->execute(EmFwc3Session::Command::StopAll);
    });
    connect(configure_, &QPushButton::clicked, this, &HomeMotionPanel::openConfigurationRequested);
    auto *port = static_cast<SingleLevelPopupComboBox *>(port_combo_);
    connect(port->popupMenu(), &SingleLevelPopupMenu::comboPopupRequested, motion_page_, &MotionControlPage::refreshPorts);
    connect(port->popupMenu(), &QMenu::aboutToHide, this, &HomeMotionPanel::refreshPorts, Qt::QueuedConnection);
    connect(port_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        motion_page_->setPortName(port_combo_->itemData(index).toString());
    });
    connect(motion_page_, &MotionControlPage::portChanged, this, &HomeMotionPanel::refreshPorts);
    connect(motion_page_, &MotionControlPage::portsChanged, this, &HomeMotionPanel::refreshPorts);
    connect(home_, &QPushButton::clicked, this, [this] { motion_page_->homeChannel(channel_combo_->currentIndex()); });
    connect(session_, &EmFwc3Session::stateChanged, this, [this] { refresh(); });
    connect(channel_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { refreshParameters(); refresh(); });
    connect(motion_page_, &MotionControlPage::channelParametersChanged, this, [this](int channel) {
        if (channel == channel_combo_->currentIndex()) refreshParameters();
    });
    connect(target_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        const int channel = channel_combo_->currentIndex();
        if (channel >= 0 && channel < 3) motion_page_->setTargetAngle(channel, value);
    });
    connect(go_, &QPushButton::clicked, this, [this] {
        const int channel = channel_combo_->currentIndex();
        target_->interpretText();
        if (channel >= 0 && channel < 3) motion_page_->moveToTarget(channel);
    });
    refreshParameters();
    refreshPorts();
    setLanguage(false);
}

void HomeMotionPanel::setLanguage(bool english)
{
    english_ = english;
    for (int i = 0; i < 3; ++i)
        channel_combo_->setItemText(i, english ? QStringLiteral("Channel %1").arg(i + 1) : QStringLiteral("通道 %1").arg(i + 1));
    stop_->setText(english ? QStringLiteral("Stop") : QStringLiteral("停止"));
    home_->setText(english ? QStringLiteral("Home") : QStringLiteral("回零"));
    port_combo_->setAccessibleName(english ? QStringLiteral("Motion COM port") : QStringLiteral("电机串口"));
    position_label_->setText(english ? QStringLiteral("Current angle") : QStringLiteral("当前角度"));
    target_label_->setText(english ? QStringLiteral("Target angle") : QStringLiteral("目标角度"));
    go_->setText(english ? QStringLiteral("Move") : QStringLiteral("定位"));
    configure_->setText(english ? QStringLiteral("Settings") : QStringLiteral("设备配置"));
    refreshPorts();
    updateControlsLayout();
}

QSize HomeMotionPanel::minimumSizeHint() const
{
    QSize hint = QWidget::minimumSizeHint();
    if (!fields_ || !configure_)
        return hint;

    const std::array<QWidget *, 8> controls{
        position_label_, position_, target_label_, target_, go_, home_, stop_, configure_};
    // The narrow layout aligns four fields above four actions.
    int width = std::max(0, fields_->horizontalSpacing()) * 3;
    for (int i = 0; i < 4; ++i)
        width += std::max(QWidgetItem(controls[i]).minimumSize().width(),
                          QWidgetItem(controls[i + 4]).minimumSize().width());
    const QMargins margins = layout()->contentsMargins();
    hint.setWidth(width + margins.left() + margins.right());
    return hint;
}

void HomeMotionPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateControlsLayout();
}

void HomeMotionPanel::updateControlsLayout()
{
    if (!fields_ || !configure_)
        return;

    const std::array<QWidget *, 8> controls{
        position_label_, position_, target_label_, target_, go_, home_, stop_, configure_};
    const QMargins margins = layout()->contentsMargins();
    int singleRowWidth = margins.left() + margins.right() + std::max(0, fields_->horizontalSpacing()) * 7;
    for (QWidget *control : controls)
        singleRowWidth += QWidgetItem(control).minimumSize().width();

    const bool wrap = width() < singleRowWidth;
    const bool wrappedChanged = wrap != controls_wrapped_;
    if (wrappedChanged)
    {
        controls_wrapped_ = wrap;
        for (QWidget *control : controls)
            fields_->removeWidget(control);
        fields_->setColumnStretch(4, wrap ? 1 : 0);
        fields_->setColumnStretch(8, wrap ? 0 : 1);
        for (int i = 0; i < static_cast<int>(controls.size()); ++i)
            fields_->addWidget(controls[i], wrap && i >= 4 ? 1 : 0, wrap ? i % 4 : i);
        fields_->invalidate();
        layout()->invalidate();
        updateGeometry();
    }
    // The layout leaves width unconstrained for wrapping, but both rows need their full minimum height.
    const int previousMinHeight = minimumHeight();
    const int nextMinHeight = layout()->minimumSize().height();
    if (nextMinHeight != previousMinHeight)
    {
        setMinimumHeight(nextMinHeight);
        updateGeometry();
    }
    if (wrappedChanged || nextMinHeight != previousMinHeight)
    {
        emit layoutHeightChanged();
    }
}

void HomeMotionPanel::refresh()
{
    const auto state = session_->state();
    connection_->setText(session_->isUiTestMode()
        ? (state.connected ? (english_ ? QStringLiteral("UI test · connected") : QStringLiteral("界面测试 · 模拟已连接"))
                           : (english_ ? QStringLiteral("UI test · disconnected") : QStringLiteral("界面测试 · 模拟未连接")))
        : state.busy
        ? (english_ ? QStringLiteral("Operation in progress…") : QStringLiteral("操作进行中…"))
        : state.connected ? (english_ ? QStringLiteral("Connected · local USB") : QStringLiteral("已连接 · 本机 USB 直连"))
                          : (english_ ? QStringLiteral("Disconnected") : QStringLiteral("未连接")));
    const int channel = channel_combo_->currentIndex();
    position_->setText(state.continuousMotion
        ? (english_ ? QStringLiteral("Reading paused") : QStringLiteral("读取已暂停"))
        : channel >= 0 && channel < 3 && state.connected && state.valid[channel]
        ? QString::number(state.positions[channel], 'f', 3) + QStringLiteral("°") : QStringLiteral("—"));
    stop_->setEnabled(state.connected);
    const bool editable = !state.connected && !state.busy;
    port_combo_->setEnabled(editable);
    for (auto *widget : {static_cast<QWidget *>(target_), static_cast<QWidget *>(go_), static_cast<QWidget *>(home_)})
        widget->setEnabled(state.connected && !state.busy && !state.continuousMotion && channel >= 0 && channel < 3);
}

void HomeMotionPanel::refreshPorts()
{
    if (static_cast<SingleLevelPopupComboBox *>(port_combo_)->popupMenu()->isVisible()) return;
    const QString selected = motion_page_->portName();
    QStringList names = motion_page_->portNames();
    const QString placeholder = names.isEmpty()
        ? (english_ ? QStringLiteral("No ports") : QStringLiteral("无可用串口"))
        : (english_ ? QStringLiteral("Select port") : QStringLiteral("未选择串口"));
    if (!selected.isEmpty() && !names.contains(selected)) names << selected;
    const QSignalBlocker blocker(port_combo_);
    port_combo_->setPlaceholderText(placeholder);
    if (names.isEmpty()) names << QString();
    QStringList current;
    for (int i = 0; i < port_combo_->count(); ++i) current << port_combo_->itemData(i).toString();
    if (current != names || (names.first().isEmpty() && port_combo_->itemText(0) != placeholder)) {
        port_combo_->clear();
        for (const auto& name : names) port_combo_->addItem(name.isEmpty() ? placeholder : name, name);
    }
    port_combo_->setCurrentIndex(names.indexOf(selected));
    refresh();
}

void HomeMotionPanel::refreshParameters()
{
    const int channel = channel_combo_->currentIndex();
    if (channel < 0 || channel >= 3) return;
    const QSignalBlocker targetBlocker(target_);
    target_->setValue(motion_page_->targetAngle(channel));
}

void HomeMotionPanel::setTheme(bool dark, int fontScalePercent)
{
    target_->setFixedWidth(qRound(116 * fontScalePercent / 100.0));
    setStyleSheet(applyAppThemeTokens(QStringLiteral(
        "QWidget#homeMotionPanel { background: transparent; }"
        "QWidget#homeMotionPanel QLabel { background: transparent; border: none; color: @vv-text; }"
        "QLabel#homeMotionPosition { font-size: %1px; font-weight: 600; }"
        "QPushButton#homeMotionStopAll:enabled { background-color: @vv-danger; color: @vv-text-inverse; }"
    ).arg(qRound(18 * fontScalePercent / 100.0)), dark));
    position_->ensurePolished();
    position_->setFixedWidth(std::max(position_->fontMetrics().horizontalAdvance(QStringLiteral("-1000000.000°")),
        position_->fontMetrics().horizontalAdvance(english_ ? QStringLiteral("Reading paused") : QStringLiteral("读取已暂停"))) + 4);
    updateControlsLayout();
}
}
