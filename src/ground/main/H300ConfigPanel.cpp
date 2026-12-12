#include "H300ConfigPanel.h"
#include "RadioBars.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include <QBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>


H300ConfigPanel::H300ConfigPanel(QHBoxLayout *header, QWidget *parent) : QFrame(parent)
{
    setObjectName("h300ConfigPanel");
    setProperty("noFontScale", true);
    radioSignals_ = new QWidget(header->parentWidget());
    auto *signalWidget = radioSignals_;
    signalWidget->setObjectName("h300RadioSignals");
    signalWidget->setStyleSheet("QLabel { font-size: 11px; }");
    auto *signalLayout = new QHBoxLayout(signalWidget);
    signalLayout->setContentsMargins(0, 0, 0, 0);
    signalLayout->setSpacing(0);
    auto *h300Label = new QLabel("H300", signalWidget);
    signalLayout->addWidget(h300Label);
    signalLayout->addSpacing(4);
    for (int i = 0; i < 2; ++i) {
        if (i == 1) signalLayout->addSpacing(12);
        auto *roleLabel = new QLabel(i ? "STA" : "AP", signalWidget);
        signalLayout->addWidget(roleLabel);
        signalLayout->addSpacing(3);
        bars_[i] = new RadioBars(signalWidget);
        bars_[i]->count = 4;
        bars_[i]->setFixedSize(20, 14);
        signalLayout->addWidget(bars_[i]);
        signalLayout->addSpacing(4);
        readings_[i] = new QLabel("—", signalWidget);
        readings_[i]->setObjectName(i ? "h300StaRssi" : "h300ApRssi");
        signalLayout->addWidget(readings_[i]);
    }
    header->addWidget(radioSignals_, 0, Qt::AlignVCenter | Qt::AlignRight);
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(9, 8, 9, 8);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(2);
    for (int gap : {1, 3, 5}) grid->setRowStretch(gap, 1);
    auto *top = new QHBoxLayout;
    top->setSpacing(4);
    title_ = new QLabel(this);
    title_->setProperty("noFontScale", true);
    top->addWidget(title_);
    top->addStretch();
    auto *track = new QFrame(this);
    track->setObjectName("h300TargetTrack");
    auto *segments = new QHBoxLayout(track);
    segments->setContentsMargins(2, 2, 2, 2);
    segments->setSpacing(1);
    top->addWidget(track);
    for (int i = 0; i < 3; ++i) {
        auto *button = targets_[i] = new QPushButton(track);
        button->setObjectName("h300Target");
        button->setProperty("noFontScale", true);
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setChecked(i == 2);
        segments->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, i] {
            target_ = static_cast<Target>(i);
            refresh();
        });
    }
    grid->addLayout(top, 0, 0, 1, 2);
    for (int i = 0; i < 4; ++i) {
        labels_[i] = new QLabel(this);
        labels_[i]->setProperty("noFontScale", true);
        auto *combo = new VaporView::SingleLevelPopupComboBox(this);
        combo->setShowSelectionCheck(false);
        static const char *names[] = {"h300Bandwidth", "h300Power", "h300Mcs", "h300Ack"};
        combo->setObjectName(names[i]);
        fields_[i] = combo;
        auto *field = new QWidget(this);
        auto *fieldLayout = new QHBoxLayout(field);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        fieldLayout->setSpacing(3);
        fieldLayout->addWidget(labels_[i]);
        fieldLayout->addWidget(combo);
        grid->addWidget(field, i < 2 ? 2 : 4, i % 2);
        labels_[i]->setMinimumWidth(26);
        combo->setFixedWidth(76);
        combo->setProperty("noFontScale", true);
        combo->setPlaceholderText("—");
        connect(combo, &QComboBox::activated, this, [this] { dirty_ = true; showHint(); });
    }
    for (int v : {1, 2, 4, 8}) fields_[0]->addItem(QString("%1 MHz").arg(v), v);
    for (int v = 6; v <= 16; ++v) {
        fields_[1]->addItem(QString("%1 dBm").arg(*H300NetAt::outputPowerDbm(v)), v);
        fields_[1]->setItemData(v - 6, QString::number(v), Qt::ToolTipRole);
    }
    for (int v : {255, 0, 1, 2, 3, 4, 5, 6, 7, 10})
        fields_[2]->addItem(v == 255 ? "Auto" : QString("MCS %1").arg(v), v);
    for (int v : {0, 50, 80, 100, 120, 150}) fields_[3]->addItem(QString("%1 μs").arg(v), v);
    auto *actions = new QHBoxLayout;
    actions->setSpacing(3);
    status_ = new QLabel(this);
    status_->setProperty("noFontScale", true);
    status_->setWordWrap(true);
    status_->setMinimumWidth(0);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    actions->addWidget(status_, 1);
    read_ = new QPushButton(this);
    read_->setProperty("noFontScale", true);
    apply_ = new QPushButton(this);
    apply_->setProperty("noFontScale", true);
    read_->setObjectName("h300Read");
    apply_->setObjectName("h300Apply");
    actions->addWidget(read_);
    actions->addWidget(apply_);
    grid->addLayout(actions, 6, 0, 1, 2);
    connect(read_, &QPushButton::clicked, this, &H300ConfigPanel::refresh);
    connect(apply_, &QPushButton::clicked, this, [this] {
        if (!monitor_ || busy_) return;
        H300RadioParameters p;
        std::optional<int> *values[] = {&p.bandwidthMHz, &p.txPowerLevel, &p.mcs, &p.ackTimeoutUs};
        for (int i = 0; i < 4; ++i)
            if (fields_[i]->currentIndex() >= 0) *values[i] = fields_[i]->currentData().toInt();
        busy_ = true;
        setEnabled(false);
        status_->setText(english_ ? "Applying…" : "下发中…");
        monitor_->applyParameters(target_, p);
    });
    bind(nullptr, false, false);
}

void H300ConfigPanel::bind(H300RadioLinkMonitor *monitor, bool english, bool dark)
{
    if (monitor && monitor_ == monitor && english_ == english && dark_ == dark) return;
    if (monitor && !monitor_) {
        monitor_ = monitor;
        connect(monitor_, &H300RadioLinkMonitor::snapshotChanged, this, &H300ConfigPanel::render);
        connect(monitor_, &H300RadioLinkMonitor::applyFinished, this, [this](bool ok, const QString &detail) {
            busy_ = false;
            setEnabled(true);
            if (ok) dirty_ = false;
            QString message = detail;
            if (!english_) {
                message.replace("Invalid parameters", "请选齐四项参数");
                message.replace("Interface changed", "网卡已切换");
                message.replace("Offline", "设备离线");
                message.replace("offline", "离线");
                message.replace("timeout", "超时");
                message.replace("ERROR", "拒绝");
                message.replace("error", "错误");
            }
            const bool readbackIncomplete = ok && detail != "OK";
            status_->setText(ok ? (readbackIncomplete
                                        ? (english_ ? "Applied; readback incomplete" : "已应用，回读不完整")
                                        : (english_ ? "Applied" : "已应用"))
                                : message);
            status_->setToolTip(status_->text());
            if (monitor_) render(monitor_->snapshot());
        });
    }
    english_ = english;
    dark_ = dark;
    title_->setText(english ? "H300 config" : "H300 配置");
    targets_[0]->setText("AP");
    targets_[1]->setText("STA");
    targets_[2]->setText(english ? "Both" : "双端");
    labels_[0]->setText(english ? "Bandwidth" : "带宽");
    labels_[1]->setText(english ? "Power" : "功率");
    labels_[2]->setText("MCS");
    labels_[3]->setText("ACK");
    fields_[2]->setItemText(0, english ? "Auto" : "自动");
    read_->setText(english ? "Read" : "读取");
    apply_->setText(english ? "Apply" : "应用");
    setStyleSheet(QStringLiteral(
        "QFrame#h300ConfigPanel {background:transparent;border:1px solid %1;border-radius:6px;}"
        "QFrame#h300TargetTrack {background:%5;border:1px solid %1;border-radius:7px;}"
        "QPushButton#h300Target {background:transparent;color:%4;border:1px solid transparent;border-radius:4px;padding:1px 5px;min-width:0;min-height:0;max-height:19px;}"
        "QPushButton#h300Target:checked {background:%2;color:#ffffff;border-color:%2;font-weight:bold;}"
        "QPushButton#h300Read {background:transparent;color:%4;border:1px solid %1;border-radius:4px;padding:0 5px;min-height:0;max-height:18px;}"
        "QPushButton#h300Apply {min-height:0;max-height:18px;background:%2;color:%3;border:none;border-radius:4px;padding:2px 7px;}"
        "QComboBox {min-height:0;max-height:18px;padding:0 1px 0 2px;} QComboBox::drop-down {width:10px;}")
        .arg(dark ? "#505761" : "#c4cbd2", dark ? "#D97757" : "#236ABD", dark ? "#171717" : "white", dark ? "#eeeeee" : "#20252b",
             dark ? "#30343a" : "#edf1f6"));
    showHint();
    render(monitor_ ? monitor_->snapshot() : H300RadioLinkSnapshot{});
}

void H300ConfigPanel::showHint()
{
    if (target_ == Target::Both) status_->setText(english_ ? "STA then AP" : "先写 STA 再写 AP");
    else if (target_ == Target::Ap) status_->setText(english_ ? "Local AP only" : "仅下发本地 AP 端");
    else status_->setText(english_ ? "Remote STA only" : "仅下发远端 STA 端");
}

void H300ConfigPanel::refresh()
{
    dirty_ = false;
    showHint();
    if (monitor_) {
        render(monitor_->snapshot());
        monitor_->refreshParameters(target_);
    }
}

void H300ConfigPanel::render(const H300RadioLinkSnapshot &s)
{
    const H300RadioNodeStatus *nodes[] = {&s.ap, &s.sta};
    for (int i = 0; i < 2; ++i) {
        const auto &node = *nodes[i];
        int level = H300NetAt::bars(!node.connStateKnown || node.connected, node.rssiValid, node.rssiDbm);
        if (level == 3 && node.rssiDbm >= -55) level = 4;
        bars_[i]->level = level;
        bars_[i]->update();
        readings_[i]->setText(level ? QString("%1 dBm").arg(node.rssiDbm) : "—");
    }
    if (dirty_ || busy_) return;
    const auto &p = (target_ == Target::Sta || (target_ == Target::Both && !s.hasAp) ? s.sta : s.ap).parameters;
    std::optional<int> values[] = {p.bandwidthMHz, p.txPowerLevel, p.mcs, p.ackTimeoutUs};
    if (target_ == Target::Both && s.hasAp && s.hasSta) {
        const auto &sta = s.sta.parameters;
        const std::optional<int> remote[] = {sta.bandwidthMHz, sta.txPowerLevel, sta.mcs, sta.ackTimeoutUs};
        for (int i = 0; i < 4; ++i)
            if (values[i] != remote[i]) values[i].reset();
    }
    for (int i = 0; i < 4; ++i) {
        auto *field = fields_[i];
        int index = values[i] ? field->findData(*values[i]) : -1;
        if (index < 0 && i == 3 && values[i]) {
            field->addItem(QString("%1 μs").arg(*values[i]), *values[i]);
            index = field->count() - 1;
        }
        field->setCurrentIndex(index);
    }
}
