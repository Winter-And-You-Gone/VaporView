#include "shared/theme/SingleLevelPopupComboBox.h"
#include "SessionAllanPage.h"
#include "ground/wave/WavePlotFrame.h"
#include "SessionWaveformFeatures.h"
#include "ground/calibration/RecordedConcentrations.h"
#include <QComboBox>
#include <QDir>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>

namespace VaporView::Ground::SessionUi {
namespace {
struct Sample { quint64 time, segment; double value; };
struct Point { qsizetype m, pairs; double tau, deviation; };
struct Result {
    QVector<Point> points;
    QString unit, error;
    qsizetype valid = 0, total = 0, segments = 0;
    double interval = 0;
};

Result analyze(const QString& directory, int source)
{
    Result result;
    QVector<Sample> rows;
    const int channel = source % 2 == 0 ? 0x31 : 0x30;
    if (source < 2) {
        const auto scan = Calibration::visitSessionConcentrations(QDir(directory).filePath("calibration_snapshot.json"),
            [&](quint64, const QJsonObject& row) {
                if (row["fpga_channel"].toInt() == channel) {
                    const double value = row["valid"].toBool() ? row["initial_concentration"].toDouble(qQNaN()) : qQNaN();
                    rows.append({row["host_time_us"].toString().toULongLong(), row["segment_id"].toString().toULongLong(), value});
                    if (std::isfinite(value)) result.unit = row["unit"].toString();
                }
                return true;
            });
        if (scan.status != Calibration::ConcentrationStatus::Ok) { result.error = scan.error; return result; }
    } else {
        const auto features = SessionWaveformFeatures::read(directory);
        if (!features.success) { result.error = features.error; return result; }
        for (const auto& row : features.records)
            if (int(row.channel) == channel) rows.append({row.hostTimeUs, row.segmentId, row.invalidReason().isEmpty() ? row.peak : qQNaN()});
        result.unit = "1";
    }
    result.total = rows.size();
    QVector<quint64> intervals;
    for (qsizetype i = 1; i < rows.size(); ++i) {
        const auto& prev = rows[i-1];
        const auto& row = rows[i];
        if (row.segment == prev.segment && prev.time && row.time > prev.time)
            intervals.append(row.time - prev.time);
    }
    if (intervals.isEmpty()) return result;
    const auto mid = intervals.begin() + intervals.size()/2;
    std::nth_element(intervals.begin(), mid, intervals.end());
    const double dt = intervals.size()%2 ? double(*mid) : 0.5 * (double(*mid) + double(*std::max_element(intervals.begin(),mid)));
    result.interval = dt / 1e6;
    QVector<QVector<double>> prefixes;
    bool newSegment = true;
    double baseline = 0;
    qsizetype longest = 0;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (!row.time || !std::isfinite(row.value)) { newSegment = true; continue; }
        if (newSegment || row.segment != rows[i-1].segment || row.time <= rows[i-1].time ||
            std::abs(double(row.time - rows[i-1].time) - dt) > dt * 0.2) {
            prefixes.append(QVector<double>{0});
            baseline = row.value;
        }
        newSegment = false;
        ++result.valid;
        auto& sum = prefixes.last();
        sum.append(sum.last() + (row.value - baseline));
        longest = std::max(longest, sum.size()-1);
    }
    result.segments = prefixes.size();
    // All adjacent m-sample averages within a contiguous run contribute to OADEV.
    for (qsizetype m = 1; m <= longest/2; m = std::max(m+1, qsizetype(std::ceil(m * 1.25)))) {
        double squares = 0;
        qsizetype pairs = 0;
        for (const auto& sum : prefixes) {
            for (qsizetype i = 2*m; i < sum.size(); ++i) {
                const double delta = ((sum[i] - sum[i-m]) - (sum[i-m] - sum[i-2*m])) / m;
                squares += delta * delta;
                ++pairs;
            }
        }
        const double deviation = std::sqrt(squares / (2.0 * pairs));
        if (!std::isfinite(deviation)) { result.error = QStringLiteral("σA overflow"); return result; }
        result.points.append({m, pairs, m * result.interval, deviation});
    }
    return result;
}
}

class AllanPlot final : public QWidget
{
public:
    using QWidget::QWidget;
    QVector<Point> points;
    QString unit;
    bool english = false;
protected:
    void paintEvent(QPaintEvent*) override
    {
        const auto theme = WavePlotFrame::plotThemeFor(this);
        QPainter p(this);
        p.fillRect(rect(), theme.background);
        if (points.isEmpty()) return;
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF area = QRectF(rect()).adjusted(78, 26, -42, -48);
        if (area.width() < 1 || area.height() < 1) return;
        auto bounds = std::minmax_element(points.begin(), points.end(), [](const Point& a, const Point& b){ return a.deviation < b.deviation; });
        const bool logY = bounds.first->deviation > 0;
        const double x0 = std::log10(points.first().tau), x1 = std::log10(points.last().tau);
        double y0 = logY ? std::log10(bounds.first->deviation) : 0;
        double y1 = logY ? std::log10(bounds.second->deviation) : bounds.second->deviation;
        if (y1 == y0) { y1 += logY ? 0.5 : 1; if (logY) y0 -= 0.5; }
        const auto text = theme.text;
        p.setPen(text);
        p.drawText(QRectF(5, 0, width()-10, 22), Qt::AlignCenter, QStringLiteral("σA (%1) · %2").arg(unit, logY ? "log" : (english ? "linear" : "线性")));
        p.drawText(QRectF(0,height()-24,width(),24), Qt::AlignCenter, english ? "Averaging time τ (s) · log" : "平均时间 τ (s) · log");
        for (int k = 0; k <= 4; ++k) {
            const double f = k / 4.0, x = area.left()+f*area.width(), y = area.bottom()-f*area.height();
            p.setPen(theme.grid);
            p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
            p.setPen(text);
            const double v = y0 + f*(y1-y0);
            p.drawText(QRectF(0,y-10,area.left()-6,20), Qt::AlignRight | Qt::AlignVCenter, QString::number(logY ? std::pow(10,v) : v,'g',3));
            if (x0 != x1 || k == 2) p.drawText(QRectF(x-38,area.bottom()+2,76,18), Qt::AlignCenter, QString::number(std::pow(10,x0+f*(x1-x0)),'g',3));
        }
        p.setPen(QPen(appThemeColor(AppThemeColor::PlotSeriesWaveBlue, theme.dark), 1.5));
        QPolygonF line;
        for (const auto& pt : points) {
            const double fx = x1 == x0 ? 0.5 : (std::log10(pt.tau)-x0)/(x1-x0);
            const double fy = ((logY ? std::log10(pt.deviation) : pt.deviation)-y0)/(y1-y0);
            line << QPointF(area.left()+fx*area.width(),area.bottom()-fy*area.height());
        }
        p.drawPolyline(line);
        p.setBrush(p.pen().color());
        for (const auto& pos : line) p.drawEllipse(pos, 3, 3);
    }
};

SessionAllanPage::SessionAllanPage(QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    auto *actions = new QHBoxLayout;
    source_ = new VaporView::SingleLevelPopupComboBox;
    source_->setObjectName("allanSource");
    source_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    source_->addItems({"816", "1368", "816", "1368"});
    run_ = new QPushButton;
    run_->setObjectName("allanCalculate");
    actions->addWidget(source_);
    actions->addWidget(run_);
    actions->addStretch();
    layout->addLayout(actions);
    summary_ = new QLabel;
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    plot_ = new AllanPlot(this);
    plot_->setMinimumHeight(160);
    layout->addWidget(plot_, 2);
    table_ = new QTableWidget(0,4);
    table_->setObjectName("allanResults");
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    layout->addWidget(table_, 1);
    connect(source_, &QComboBox::currentIndexChanged, this, [this]{ reset(); });
    connect(run_, &QPushButton::clicked, this, &SessionAllanPage::calculate);
    setEnglish(false);
}
void SessionAllanPage::setSession(const QString& directory)
{
    directory_ = directory;
    reset();
}
void SessionAllanPage::setEnglish(bool english)
{
    english_ = english;
    plot_->english = english;
    for (int i = 0; i < 4; ++i) {
        const auto quantity = i < 2 ? (english ? "Water concentration" : "水汽浓度") : (english ? "Normalized peak" : "归一化峰值");
        source_->setItemText(i, QStringLiteral("%1 nm · %2").arg(i%2 ? 1368 : 816).arg(quantity));
    }
    run_->setText(english ? "Calculate Allan deviation" : "计算艾伦偏差");
    const QStringList headers = english ? QStringList{"Averaging time τ (s)", "Samples per mean", "Allan deviation σA", "Overlapping pairs"}
                                        : QStringList{"平均时间 τ (s)", "每组样本数", "艾伦偏差 σA", "重叠差分对数"};
    table_->setHorizontalHeaderLabels(headers);
    reset();
}
void SessionAllanPage::reset()
{
    ++generation_;
    table_->setRowCount(0);
    plot_->points.clear();
    plot_->update();
    summary_->setText(directory_.isEmpty() ? (english_ ? "Open a session to analyze its stability." : "请打开要分析的会话。")
        : (english_ ? "Select a channel and calculate. Gaps above ±20% of the median sampling interval split the series." : "选择通道后开始计算。采样间隔偏离中位数超过 20% 时分段计算。"));
    run_->setEnabled(!directory_.isEmpty() && !busy_);
}
void SessionAllanPage::calculate()
{
    reset();
    busy_ = true;
    run_->setEnabled(false);
    summary_->setText(english_ ? "Calculating…" : "正在计算…");
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, generation = generation_] {
        watcher->deleteLater();
        busy_ = false;
        run_->setEnabled(!directory_.isEmpty());
        if (generation != generation_) return;
        const auto result = watcher->result();
        if (!result.error.isEmpty() || result.points.isEmpty()) {
            summary_->setText(result.error.isEmpty() ? (english_ ? "Too few contiguous valid samples on this channel." : "该通道连续有效样本不足。")
                : (english_ ? QStringLiteral("Cannot read selected series: %1") : QStringLiteral("无法读取所选数据：%1")).arg(result.error));
            return;
        }
        const auto min = std::min_element(result.points.begin(),result.points.end(),[](const Point& a,const Point& b){ return a.deviation < b.deviation; });
        summary_->setText((english_ ? QStringLiteral("Valid samples %1/%2 · %3 segments · Sample interval %4 s\nObserved minimum σA = %5 %6 at τ = %7 s (%8 pairs)")
                                    : QStringLiteral("有效样本 %1/%2 · 连续段 %3 · 采样间隔 %4 s\n实测最小 σA = %5 %6，对应平均时间 τ = %7 s（%8 对）"))
            .arg(result.valid).arg(result.total).arg(result.segments).arg(result.interval,0,'g',6).arg(min->deviation,0,'g',7).arg(result.unit).arg(min->tau,0,'g',6).arg(min->pairs));
        plot_->points = result.points;
        plot_->unit = result.unit;
        plot_->update();
        table_->setRowCount(result.points.size());
        for (int i = 0; i < result.points.size(); ++i) {
            const auto& pt = result.points[i];
            const QStringList values{QString::number(pt.tau,'g',8), QString::number(pt.m), QString::number(pt.deviation,'g',8), QString::number(pt.pairs)};
            for (int j = 0; j < values.size(); ++j) table_->setItem(i,j,new QTableWidgetItem(values[j]));
        }
    });
    watcher->setFuture(QtConcurrent::run(analyze, directory_, source_->currentIndex()));
}
}
