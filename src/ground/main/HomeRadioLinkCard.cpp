#include "HomeRadioLinkCard.h"
#include <QDateTime>
#include <QLabel>
#include <QBoxLayout>

#include <QPainter>

namespace {
const QColor colors[] = { QColor("#808995"), QColor("#d75a51"), QColor("#bc851d"), QColor("#22935a") };
}
class RadioBars : public QWidget {
public:
    explicit RadioBars(QWidget *parent) : QWidget(parent) { setFixedSize(22, 14); }
    int level = 0;
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 3; ++i) {
            QColor color = colors[i < level ? level : 0];
            if (i >= level) color.setAlpha(90);
            p.setBrush(color);
            p.drawRoundedRect(QRectF(1 + i * 7, 9 - i * 4, 5, 5 + i * 4), 1.2, 1.2);
        }
    }
};

HomeRadioLinkCard::HomeRadioLinkCard(QWidget *parent) : QFrame(parent), monitor_(this)
{
    setObjectName("homeRadioLinkCard");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 3, 6, 3);
    layout->setSpacing(1);
    title_ = new QLabel(this);
    title_->setObjectName("homeTelemetrySummaryTitleLabel");
    auto *header = new QHBoxLayout;
    header->addWidget(title_);
    header->addStretch();
    badge_ = new QLabel(this);
    badge_->setObjectName("homeRadioLinkBadgeLabel");
    badge_->setText(QStringLiteral("●"));
    header->addWidget(badge_);
    layout->addLayout(header);
    for (int i = 0; i < 2; ++i) {
        layout->addSpacing(2);
        auto *row = new QHBoxLayout;
        roles_[i] = new QLabel(this);
        roles_[i]->setObjectName("homeRadioLinkRoleLabel");
        row->addWidget(roles_[i]);
        bars_[i] = new RadioBars(this);
        row->addStretch();
        row->addWidget(bars_[i]);
        layout->addLayout(row);
        values_[i] = new QLabel(this);
        values_[i]->setObjectName("homeRadioLinkValueLabel");
        layout->addWidget(values_[i]);
    }
    layout->addSpacing(2);
    quality_ = new QLabel(this);
    quality_->setObjectName("homeRadioLinkQualityLabel");
    quality_->setAlignment(Qt::AlignCenter);
    layout->addWidget(quality_);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Maximum);
    connect(&monitor_, &H300RadioLinkMonitor::snapshotChanged, this, &HomeRadioLinkCard::render);
    render({});
}

void HomeRadioLinkCard::refresh(bool remote, bool preview, bool english, const QString &host)
{
    remote_ = remote || preview;
    english_ = english;
    if (preview_ && !preview) monitor_.clearOverrideSnapshot();
    preview_ = preview;
    monitor_.setTarget(remote && !preview, host);
    if (preview) {
        H300RadioLinkSnapshot s;
        s.active = s.hasSta = s.hasAp = true;
        s.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
        s.boundLocalIp = "192.0.2.1";
        const int phase = int((s.updatedAtMs / 2000) % 4);
        const int levels[] = {-54, -71, -85, -56};
        s.ap = {"02:00:00:00:00:01", H300RadioRole::Ap, true, true, true, levels[phase], s.updatedAtMs};
        s.sta = {"02:00:00:00:00:02", H300RadioRole::Sta, true, true, true, phase == 3 ? -80 : levels[phase]-2, s.updatedAtMs};
        s.allNodes = {s.ap, s.sta};
        monitor_.setOverrideSnapshot(s);
    } else {
        render(monitor_.snapshot());
    }
}

void HomeRadioLinkCard::render(const H300RadioLinkSnapshot &s)
{
    title_->setText(QStringLiteral("H300"));
    bool found = !s.allNodes.isEmpty() || s.hasAp || s.hasSta;
    bool linked = s.ap.connected || s.sta.connected;
    for (const auto &node : s.allNodes) linked |= node.connected;
    QString status;
    if (!remote_) status = english_ ? "Local" : "本地";
    else if (!found) status = english_ ? "No H300" : "未检测";
    else if (linked) status = english_ ? "Linked" : "已连接";
    else status = english_ ? "Offline" : "未连接";
    badge_->setToolTip(status);
    badge_->setAccessibleName(status);
    title_->setToolTip(status);
    const QString badgeStyle = QString("color:%1;font-weight:bold;").arg(colors[remote_ && found ? (linked ? 3 : 1) : 0].name());
    if (badge_->styleSheet() != badgeStyle) badge_->setStyleSheet(badgeStyle);
    QStringList tip;
    H300RadioNodeStatus rows[] = {s.ap, s.sta};
    int spare = 0;
    for (const auto &node : s.allNodes) {
        if (node.role == H300RadioRole::Ap || node.role == H300RadioRole::Sta) continue;
        while (spare < 2 && !rows[spare].mac.isEmpty()) ++spare;
        if (spare == 2) break;
        rows[spare++] = node;
    }
    int valid = 0, weakest = 3;
    for (int i = 0; i < 2; ++i) {
        const auto &node = rows[i];
        QString role = i == 0 ? "AP" : "STA";
        if (!node.mac.isEmpty()) {
            switch (node.role) {
            case H300RadioRole::Group: role = english_ ? "Group" : "组播"; break;
            case H300RadioRole::ApSta: role = "AP/STA"; break;
            case H300RadioRole::Unknown: role = english_ ? "Node" : "节点"; break;
            default: break;
            }
        }
        roles_[i]->setText(role);
        bool down = node.connStateKnown && !node.connected;
        int level = H300NetAt::bars(remote_ && !down, node.rssiValid, node.rssiDbm);
        auto value = level ? QString("%1 dBm").arg(node.rssiDbm) :
            (remote_ && down ? QString(english_ ? "Down" : "断开") : QString("--"));
        values_[i]->setText(value);
        const QString style = QString("color:%1;").arg(colors[remote_ && down ? 1 : level].name());
        if (values_[i]->styleSheet() != style) values_[i]->setStyleSheet(style);
        bars_[i]->level = level;
        bars_[i]->update();
        if (level) { ++valid; weakest = std::min(level, weakest); }
        tip << QString("%1  %2  %3  %4").arg(role, node.mac,
            node.connStateKnown ? (node.connected ? (english_ ? "Linked" : "已连接") : (english_ ? "Offline" : "未连接")) : "--", value);
    }
    bool diff = valid == 2 && H300NetAt::asymmetric(rows[0].rssiDbm, rows[1].rssiDbm);
    QString quality = "--";
    if (diff) quality = QString(english_ ? "Diff %1 dB" : "差值 %1 dB").arg(std::abs(rows[0].rssiDbm - rows[1].rssiDbm));
    else if (valid && linked) {
        const QStringList labels = english_ ? QStringList{"Weak","Fair","Strong"} : QStringList{"信号较弱","信号中等","信号良好"};
        quality = labels.at(weakest - 1);
    }
    quality_->setText(quality);
    const QString qualityStyle = QString("color:%1;").arg(colors[diff ? 2 : (valid && linked ? weakest : 0)].name());
    if (quality_->styleSheet() != qualityStyle) quality_->setStyleSheet(qualityStyle);
    values_[0]->ensurePolished();
    const int valueWidth = values_[0]->fontMetrics().horizontalAdvance(QStringLiteral("-105 dBm"));
    setFixedWidth(std::max({76, minimumSizeHint().width(), valueWidth + 14}));
    setFixedHeight(layout()->totalMinimumSize().height());
    tip.prepend(status);
    tip << s.boundLocalIp;
    if (s.updatedAtMs) tip << QDateTime::fromMSecsSinceEpoch(s.updatedAtMs).toString(Qt::ISODate);
    setToolTip(tip.join('\n'));
}
