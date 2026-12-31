#include "ground/navigation/SatelliteSignalPanel.h"
#include "ppk/EpsilonRinexWriter.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/TopLevelCardStyle.h"

#include <QBoxLayout>
#include <QDateTime>
#include <QEvent>
#include <QTimeZone>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

namespace VaporView::Ground::Navigation
{
void SatelliteSignalFeed::publish(Source source, const Ppk::RawSatelliteEpoch& epoch, Clock::time_point now)
{
    auto copy = std::make_shared<const Ppk::RawSatelliteEpoch>(epoch);
    std::lock_guard lock(mutex_);
    samples_[source][epoch.receiver] = {now, std::move(copy)};
}

void SatelliteSignalFeed::clear(Source source)
{
    std::lock_guard lock(mutex_);
    samples_.erase(source);
}

SatelliteSignalFeed::Receivers SatelliteSignalFeed::recent(Source source, Clock::time_point now) const
{
    Receivers result;
    std::lock_guard lock(mutex_);
    const auto it = samples_.find(source);
    if (it != samples_.end())
        for (const auto& [rx, sample] : it->second)
            if (now - sample.received < std::chrono::seconds(3)) result.emplace(rx, sample.epoch);
    return result;
}

namespace
{
using Observation = Ppk::RawSatelliteObservation;
using Satellite = std::pair<int, int>;

QString systemName(int system)
{
    switch (system) {
    case 1: return "GPS";
    case 2: return "GLONASS";
    case 3: return "BDS";
    case 4: return "Galileo";
    case 6: return "QZSS";
    default: return QString("SYS %1").arg(system);
    }
}

QString satelliteName(const Satellite& sat)
{
    const auto [system, prn] = sat;
    const QString prefix = system == 1 ? "G" : system == 2 ? "R" : system == 3 ? "C" :
                           system == 4 ? "E" : system == 6 ? "J" : QString("%1/").arg(system);
    return prefix + QStringLiteral("%1").arg(prn, 2, 10, QLatin1Char('0'));
}

// Signal codes on the same carrier count once. Retain the original frequency
// index in the table, even if the D4G mapping cannot resolve it.
QString bandName(const Observation& o)
{
    const auto signal = Ppk::epsilonRinexSignal(o.system, o.frequency);
    if (!signal.code) return {};
    const char band = signal.code[0];
    if (o.system == 3) return band == '2' ? "B1I" : band == '7' ? "B2I" : "B3I";
    if (o.system == 4) return band == '1' ? "E1" : band == '5' ? "E5a" : "E5b";
    return QStringLiteral("L") + QLatin1Char(band);
}

QColor bandColor(const QString& band)
{
    if (band == "L1" || band == "E1") return QColor("#478fdf");
    if (band == "L2") return QColor("#38ac91");
    if (band == "L5" || band == "E5a") return QColor("#ad82dd");
    if (band == "B1I") return QColor("#e38451");
    if (band == "B2I" || band == "E5b") return QColor("#25aaca");
    if (band == "B3I") return QColor("#d6a43c");
    return QColor("#90969e");
}

class SignalBar final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const QRect rect = option.rect.adjusted(8, 0, -8, 0);
        const int width = rect.width() - option.fontMetrics.horizontalAdvance("100.0") - 8;
        if (width > 0) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            const QRectF track(rect.x(), rect.center().y() - 3, width, 7);
            p->setBrush(appThemeColor(AppThemeColor::Border, isDarkThemeEnabled()));
            p->drawRoundedRect(track, 3, 3);
            p->setBrush(index.data(Qt::UserRole).value<QColor>());
            const double ratio = std::clamp(index.data().toDouble() / 60.0, 0.0, 1.0);
            p->drawRoundedRect(QRectF(track.topLeft(), QSizeF(width * ratio, track.height())), 3, 3);
            p->restore();
        }
        p->save();
        p->setPen(appThemeColor(AppThemeColor::Text, isDarkThemeEnabled()));
        p->drawText(rect, Qt::AlignVCenter | Qt::AlignRight, index.data().toString());
        p->restore();
    }
};

void setRow(QTableWidget *table, int row, const QStringList& values, const QString& band)
{
    for (int col = 0; col < values.size(); ++col) {
        auto *item = table->item(row, col);
        if (!item) {
            item = new QTableWidgetItem;
            item->setTextAlignment(Qt::AlignCenter);
            table->setItem(row, col, item);
        }
        item->setText(values[col]);
        if (col == 3) item->setData(Qt::UserRole, bandColor(band));
    }
}
} // namespace

class SatelliteSkyPlot final : public QWidget
{
public:
    using QWidget::QWidget;
    std::map<Satellite, QPoint> directions;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool dark = isDarkThemeEnabled();
        const QPointF center = rect().center();
        const int h = fontMetrics().height();
        const double radius = std::min(width(), height()) / 2.0 - h - 6;
        if (radius < 10) return;
        p.setPen(appThemeColor(AppThemeColor::BorderStrong, dark));
        for (int i = 1; i <= 3; ++i) p.drawEllipse(center, radius*i/3, radius*i/3);
        p.drawLine(center - QPointF(radius, 0), center + QPointF(radius, 0));
        p.drawLine(center - QPointF(0, radius), center + QPointF(0, radius));
        p.setPen(appThemeColor(AppThemeColor::TextSecondary, dark));
        for (int i = 0; i < 4; ++i) {
            const double angle = qDegreesToRadians(90.0*i);
            const auto pt = center + QPointF(std::sin(angle), -std::cos(angle)) * (radius + h/2 + 3);
            p.drawText(QRectF(pt.x()-h/2, pt.y()-h/2, h, h), Qt::AlignCenter, QString("NESW").mid(i, 1));
        }
        QList<QRectF> labels;
        QFont f = font();
        f.setPixelSize(std::max(10, h * 2 / 3));
        p.setFont(f);
        for (const auto& [sat, direction] : directions) {
            const double az = qDegreesToRadians(double(direction.x()));
            const QPointF pt = center + QPointF(std::sin(az), -std::cos(az)) * (radius * (90-direction.y()) / 90.0);
            p.setPen(Qt::NoPen);
            p.setBrush(appThemeColor(AppThemeColor::Primary, dark));
            p.drawEllipse(pt, 3.8, 3.8);
            p.setPen(appThemeColor(AppThemeColor::TextStrong, dark));
            const auto name = satelliteName(sat);
            const int w = p.fontMetrics().horizontalAdvance(name) + 4;
            for (QPointF offset : {QPointF(5, -h/2), QPointF(-5-w, -h/2), QPointF(-w/2, 4), QPointF(-w/2, -4-h)}) {
                const QRectF box(pt + offset, QSizeF(w, h));
                if (!rect().contains(box.toAlignedRect()) || std::any_of(labels.begin(), labels.end(),
                    [&](const QRectF& other) { return box.intersects(other); })) continue;
                labels.append(box);
                p.drawText(box, Qt::AlignCenter, name);
                break;
            }
        }
    }
};

SatelliteSignalPanel::SatelliteSignalPanel(QWidget *parent) : QWidget(parent)
{
    setObjectName("satelliteSignalPanel");
    setAttribute(Qt::WA_StyledBackground);
    auto *root = new QVBoxLayout(this);
    root->setSpacing(12);
    auto makeCard = [this]() {
        auto *card = new QFrame(this);
        card->setProperty("signalCard", true);
        configureTopLevelCard(card);
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(14, 10, 14, 12);
        layout->setSpacing(8);
        return layout;
    };
    auto makeTitle = [](QBoxLayout *layout) {
        auto *title = new QLabel();
        title->setProperty("signalTitle", true);
        layout->addWidget(title);
        return title;
    };
    auto makeTable = [](QVBoxLayout *layout, const char *name, int columns) {
        auto *table = new QTableWidget(0, columns);
        table->setObjectName(name);
        table->setFrameShape(QFrame::NoFrame);
        table->setShowGrid(false);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::NoSelection);
        table->setFocusPolicy(Qt::NoFocus);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(3, columns == 4 ? QHeaderView::Stretch : QHeaderView::Fixed);
        if (columns > 4) table->setColumnWidth(3, 190);
        table->horizontalHeader()->setMinimumSectionSize(54);
        table->horizontalHeader()->setSectionsClickable(false);
        table->setItemDelegateForColumn(3, new SignalBar(table));
        table->setMinimumHeight(202);
        table->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        layout->addWidget(table, 1);
        return table;
    };

    auto *summary = makeCard();
    auto *top = new QHBoxLayout;
    summary->addLayout(top);
    sourceLabel_ = makeTitle(top);
    sourceLabel_->setObjectName("satelliteSource");
    sourceLabel_->setWordWrap(true);
    top->setStretch(0, 1);
    receiver_ = new SingleLevelPopupComboBox();
    receiver_->setObjectName("satelliteReceiver");
    receiver_->setFocusPolicy(Qt::TabFocus);
    top->addWidget(receiver_);
    counts_ = new QLabel();
    counts_->setObjectName("satelliteCounts");
    counts_->setWordWrap(true);
    summary->addWidget(counts_);
    hint_ = new QLabel();
    hint_->setObjectName("satelliteHint");
    hint_->setWordWrap(true);
    summary->addWidget(hint_);
    root->addWidget(summary->parentWidget());

    auto *charts = new QHBoxLayout;
    charts->setSpacing(12);
    auto *skyCard = makeCard();
    skyTitle_ = makeTitle(skyCard);
    sky_ = new SatelliteSkyPlot();
    sky_->setObjectName("satelliteSkyPlot");
    sky_->setMinimumSize(200, 212);
    skyCard->addWidget(sky_, 1);
    charts->addWidget(skyCard->parentWidget(), 2);
    auto *bandCard = makeCard();
    bandsTitle_ = makeTitle(bandCard);
    bands_ = makeTable(bandCard, "satelliteBands", 4);
    charts->addWidget(bandCard->parentWidget(), 3);
    root->addLayout(charts, 1);

    auto *detailCard = makeCard();
    detailsTitle_ = makeTitle(detailCard);
    details_ = makeTable(detailCard, "satelliteDetails", 10);
    details_->horizontalHeader()->setStretchLastSection(true);
    note_ = new QLabel();
    note_->setWordWrap(true);
    note_->setProperty("signalNote", true);
    detailCard->addWidget(note_);
    root->addWidget(detailCard->parentWidget(), 1);
    timer_ = new QTimer(this);
    timer_->setInterval(500);
    connect(timer_, &QTimer::timeout, this, &SatelliteSignalPanel::refresh);
    connect(receiver_, &QComboBox::currentIndexChanged, this, &SatelliteSignalPanel::refresh);
    applyAppearance();
    setEnglish(false);
}

void SatelliteSignalPanel::applyAppearance()
{
    const QString style = applyAppThemeTokens(QStringLiteral(
        "QWidget#satelliteSignalPanel { background: @vv-window; }"
        "QFrame[signalCard=true] { background: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 10px; }"
        "QLabel[signalTitle=true] { color: @vv-text-strong; font-weight: 600; }"
        "QLabel[signalNote=true], QLabel#satelliteHint { color: @vv-text-secondary; }"
        "QTableWidget { background: @vv-surface-raised; color: @vv-text; border: none; }"
        "QTableWidget::item { padding: 0 5px; border-bottom: 1px solid @vv-border; }"
        "QHeaderView::section { background: @vv-surface-alt; color: @vv-text-secondary; padding: 5px; border: none; }"),
        isDarkThemeEnabled());
    if (styleSheet() != style) setStyleSheet(style);
}

void SatelliteSignalPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::PaletteChange)
        QTimer::singleShot(0, this, &SatelliteSignalPanel::applyAppearance);
}

void SatelliteSignalPanel::setEnglish(bool english)
{
    english_ = english;
    skyTitle_->setText(english ? "Sky plot" : "卫星天空图");
    bandsTitle_->setText(english ? "Bands by constellation" : "频段统计");
    detailsTitle_->setText(english ? "Raw observations" : "原始观测明细");
    receiver_->setAccessibleName(english ? "Receiver" : "接收机");
    bands_->setHorizontalHeaderLabels(english ? QStringList{"System", "Band", "Sats", "Mean SNR (dB-Hz)"}
                                             : QStringList{"星座", "频段", "卫星数", "平均信噪比 (dB-Hz)"});
    details_->setHorizontalHeaderLabels(english
        ? QStringList{"PRN", "Band", "Signal ID", "SNR (dB-Hz)", "Elev.", "Az.", "Tracking", "Phase (cyc)", "Range (m)", "Doppler (Hz)"}
        : QStringList{"卫星", "频段", "频点编号", "信噪比 (dB-Hz)", "仰角", "方位角", "跟踪字", "载波相位 (周)", "伪距 (m)", "多普勒 (Hz)"});
    note_->setText(english
        ? "Counts use mapped D4G bands with positive SNR. # marks unknown IDs. Means use the strongest signal per satellite per band."
        : "仅统计信噪比大于 0 且可按 D4G 规则映射的频段。同星同频取最强信号计算均值。# 表示未映射编号。");
    displayed_.reset();
    refresh();
}

void SatelliteSignalPanel::setProvider(const SatelliteSignalFeed *feed, std::function<Source()> source,
                                       std::function<QString()> gnssSummary)
{
    feed_ = feed;
    source_ = std::move(source);
    gnssSummary_ = std::move(gnssSummary);
    if (isVisible()) refresh();
}

void SatelliteSignalPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    refresh();
    timer_->start();
}

void SatelliteSignalPanel::hideEvent(QHideEvent *event)
{
    timer_->stop();
    QWidget::hideEvent(event);
}

void SatelliteSignalPanel::refresh()
{
    const auto source = source_ ? source_() : Source::Offline;
    const auto samples = feed_ ? feed_->recent(source) : SatelliteSignalFeed::Receivers{};
    const QSignalBlocker blocker(receiver_);
    const QVariant selected = receiver_->currentData();
    int index = 0;
    for (const auto& [id, epoch] : samples) {
        const auto name = QString(english_ ? "Receiver %1" : "接收机 %1").arg(id);
        if (index == receiver_->count()) receiver_->addItem(name, id);
        else if (receiver_->itemText(index) != name) {
            receiver_->setItemText(index, name);
            receiver_->setItemData(index, id);
        }
        ++index;
    }
    while (receiver_->count() > index) receiver_->removeItem(receiver_->count() - 1);
    receiver_->setVisible(!samples.empty());
    const auto found = selected.isValid() ? samples.find(selected.toInt()) : samples.end();
    receiver_->setCurrentIndex(found == samples.end() ? 0 : receiver_->findData(selected));
    const auto epoch = samples.empty() ? nullptr : samples.at(receiver_->currentData().toInt());
    QString title = QStringLiteral("EPSILON  ·  0x77");
    if (source == Source::Fpga) title += QStringLiteral("  ·  FPGA");
    if (source == Source::Remote) title += english_ ? "  ·  Remote" : "  ·  远程";
    if (source == Source::Direct) title += english_ ? "  ·  Direct" : "  ·  直连";
    if (epoch) {
        const auto utc = QDateTime::fromMSecsSinceEpoch(epoch->utcNanoseconds() / 1000000, QTimeZone::UTC);
        title += utc.toString("  ·  HH:mm:ss.zzz 'UTC'");
    }
    sourceLabel_->setText(title);
    if (!epoch || epoch->observations.empty()) {
        QString message = english_ ? "Waiting for a complete epoch. Check the live PPK rate (0x77) under Output. If zero, apply the profile and restart EPSILON outside acquisition."
                                   : "等待完整观测。请核对【通信输出】中 PPK 原始观测的实时频率。若持续为零，请在非采集期间应用配置并重启 EPSILON。";
        if (source == Source::Offline) message = english_ ? "Connect EPSILON to view satellite signals." : "请连接 EPSILON 查看卫星信号。";
        if (source == Source::Remote) message += english_ ? " Check that SkyCore supports satellite details."
                                                        : "请确认天空端 SkyCore 支持逐星数据。";
        if (source == Source::Replay) message = english_ ? "Live satellite signals are unavailable during replay." : "回放期间不显示实时卫星信号。";
        if (epoch) message = english_ ? "No observations in this epoch." : "当前时刻没有卫星观测。";
        hint_->setText(message);
        hint_->show();
        const auto summary = gnssSummary_ && (source == Source::Fpga || source == Source::Remote)
            ? gnssSummary_() : QString();
        counts_->setText(summary);
        counts_->setVisible(!summary.isEmpty());
        displayed_.reset();
        bands_->setRowCount(0);
        details_->setRowCount(0);
        sky_->directions.clear();
        sky_->update();
        return;
    }
    if (displayed_ == epoch) return;
    displayed_ = epoch;
    hint_->hide();
    counts_->show();
    renderEpoch(*epoch);
}

void SatelliteSignalPanel::renderEpoch(const Ppk::RawSatelliteEpoch& epoch)
{
    std::vector<const Observation *> rows;
    for (const auto& obs : epoch.observations) rows.push_back(&obs);
    std::sort(rows.begin(), rows.end(), [](const Observation *a, const Observation *b) {
        return std::tie(a->system, a->prn, a->frequency) < std::tie(b->system, b->prn, b->frequency);
    });

    std::map<std::pair<int, QString>, std::map<int, float>> strengths;
    std::map<Satellite, std::set<QString>> frequencies;
    sky_->directions.clear();
    details_->setRowCount(int(rows.size()));
    int row = 0;
    for (const auto *obs : rows) {
        const auto& o = *obs;
        const Satellite satellite{o.system, o.prn};
        const auto band = bandName(o);
        setRow(details_, row++, {
            satelliteName(satellite), band.isEmpty() ? QString("#%1").arg(o.frequency) : band,
            QString::number(o.frequency), QString::number(o.snrDbHz, 'f', 1),
            QString::number(o.elevationDeg) + QChar(0xb0), QString::number(o.azimuthDeg) + QChar(0xb0),
            QStringLiteral("0x") + QString("%1").arg(o.trackingStatus, 2, 16, QLatin1Char('0')).toUpper(),
            QString::number(o.carrierPhaseCycles, 'f', 3), QString::number(o.pseudoRangeM, 'f', 3),
            QString::number(o.dopplerHz, 'f', 2)}, band);
        if (!o.prn || o.snrDbHz <= 0) continue;
        if (o.elevationDeg <= 90 && o.azimuthDeg < 360)
            sky_->directions[satellite] = QPoint(o.azimuthDeg, o.elevationDeg);
        if (band.isEmpty()) continue;
        frequencies[satellite].insert(band);
        auto& strongest = strengths[{o.system, band}][o.prn];
        strongest = std::max(strongest, o.snrDbHz);
    }
    sky_->update();
    bands_->setRowCount(int(strengths.size()));
    row = 0;
    for (const auto& [key, sats] : strengths) {
        double sum = 0;
        for (const auto& [prn, value] : sats) sum += value;
        setRow(bands_, row++, {systemName(key.first), key.second, QString::number(sats.size()),
                               QString::number(sum / sats.size(), 'f', 1)}, key.second);
    }
    int single = 0, dual = 0, multi = 0;
    for (const auto& [sat, bands] : frequencies) {
        if (bands.size() == 1) ++single;
        else if (bands.size() == 2) ++dual;
        else ++multi;
    }
    counts_->setText(QString(english_ ? "Mapped satellites %1    Single %2    Dual %3    Triple or more %4"
                                     : "已识别卫星 %1    单频 %2    双频 %3    三频及以上 %4")
                         .arg(frequencies.size()).arg(single).arg(dual).arg(multi));
}
} // namespace VaporView::Ground::Navigation
