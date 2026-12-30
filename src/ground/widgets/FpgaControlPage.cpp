#include "FpgaControlPage.h"
#include "shared/theme/PlotAxis.h"
#include "ground/widgets/NavigationTabs.h"
#include "shared/theme/PlotSeriesRenderer.h"
#include "FpgaParameterStorage.h"
#include "shared/WaterCalibrationUnits.h"
#include <QMessageBox>
#include "FpgaVirtualTcpTransport.h"
#include "FpgaDeviceController.h"
#include "FpgaUsbSimulator.h"
#include "FpgaTelemetry.h"
#include "FpgaAdvancedParameters.h"
#include "FpgaExtensions.h"
#include "FpgaDliaSos.h"
#include "FpgaRates.h"
#include "ground/wave/FpgaTrendPeak.h"
#include "ground/wave/WavePlotFrame.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/CheckedIndicator.h"
#include "shared/theme/TopLevelCardStyle.h"
#include "VisualTextLabel.h"
#include "shared/config/ApplicationConfig.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "LabelTextSelection.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGridLayout>
#include <QJsonArray>
#include <QShowEvent>
#include <QFrame>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyleOptionButton>
#include <QSvgRenderer>
#include <QTabWidget>
#include <cstring>
#include <QTimer>
#include <QThread>
#include <QPointer>
#include <QVBoxLayout>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace {

constexpr double WmsQ31Scale = 2147483648.0;
// High-impedance DAC connector full scale for both channels.
constexpr double WmsOutputFullScaleV = 4.9768690;
const auto kTec103PollHzSetting = QStringLiteral("Fpga/localTec103PollHz");
const auto kLinkDacsOnStartSetting = QStringLiteral("Fpga/linkDacsOnStart");

void dispatchSimulationWhenIdle(QPointer<VaporView::Ground::Devices::FpgaDeviceController> controller,
    const std::shared_ptr<std::atomic<quint64>>& generation,quint64 expected,qint64 deadline,
    std::function<void()> action,std::function<void()> expired)
{
    if(!controller)return;
    if(generation->load(std::memory_order_acquire)!=expected) {expired();return;}
    if(!controller->connected() || QDateTime::currentMSecsSinceEpoch()>=deadline) {expired();return;}
    if(controller->busy()) {
        QTimer::singleShot(10,controller,[controller,generation,expected,deadline,
            action=std::move(action),expired=std::move(expired)]() mutable {
            dispatchSimulationWhenIdle(controller,generation,expected,deadline,std::move(action),std::move(expired));
        });return;
    }
    action();
}
class DacSpiInput final : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
    QValidator::State validate(QString& text,int& pos) const override {
        const auto state=QDoubleSpinBox::validate(text,pos);
        if(state==QValidator::Acceptable && !VaporView::FpgaRates::validSpi(quint32(valueFromText(text))))return QValidator::Invalid;
        return state;
    }
    void stepBy(int steps) override {
        using namespace VaporView::FpgaRates;
        if(steps>0 && value()+steps>SpiDefault)setValue(value()>=SpiDdrRequest ? SpiSerialRequest : SpiDdrRequest);
        else if(steps<0 && value()>SpiDefault)setValue(value()>SpiDdrRequest ? SpiDdrRequest : SpiDefault);
        else QDoubleSpinBox::stepBy(steps);
    }
};

class ConnectionStatusLabel final : public QLabel {
public:
    explicit ConnectionStatusLabel(QWidget *parent) : QLabel(parent) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(contentsRect(), alignment(), fontMetrics().elidedText(text(), Qt::ElideRight, contentsRect().width()));
    }
};

class CurrentTabSizeTabWidget final : public VaporView::Ground::Widgets::NavigationTabs {
public:
    explicit CurrentTabSizeTabWidget(QWidget *parent) : NavigationTabs(parent) {}
    QSize sizeHint() const override { return currentHint(false); }
    QSize minimumSizeHint() const override { return currentHint(true); }
    bool hasHeightForWidth() const override { return currentWidget() && currentWidget()->hasHeightForWidth(); }
    int heightForWidth(int width) const override {
        if (!hasHeightForWidth()) return sizeHint().height();
        const QSize chrome = sizeHint() - currentWidget()->sizeHint();
        return chrome.height() + currentWidget()->heightForWidth(std::max(0, width - chrome.width()));
    }
    void refreshHeight() {
        for (int i=0; i<count(); ++i)
            widget(i)->setSizePolicy(QSizePolicy::Expanding, i==currentIndex() ? QSizePolicy::Preferred : QSizePolicy::Ignored);
        if (currentWidget()) currentWidget()->adjustSize();
        updateGeometry();
        parentWidget()->adjustSize();
    }
private:
    QSize currentHint(bool minimum) const {
        QSize hint=minimum ? QTabWidget::minimumSizeHint() : QTabWidget::sizeHint();
        if (auto *page=currentWidget()) {
            const QSize content=minimum ? page->minimumSizeHint() : page->sizeHint();
            const QSize extent(hint.width(), tabBar()->sizeHint().height()+content.height());
            QStyleOptionTabWidgetFrame option;
            initStyleOption(&option);
            hint.setHeight(style()->sizeFromContents(QStyle::CT_TabWidget,&option,extent,this).height());
        }
        return hint;
    }
};

class CardScrollArea final : public QScrollArea {
public:
    explicit CardScrollArea(QWidget *parent) : QScrollArea(parent) {
        connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this]{ refreshMargins(); });
    }
    void refreshMargins() {
        if (widget() && widget()->layout()) {
            auto margins=bodyMargins;
            if (verticalScrollBar()->maximum()==0) margins.setRight(margins.right()+railWidth);
            widget()->layout()->setContentsMargins(margins);
        }
    }
    // Use the scroll area's allocation, not the form's minimum width: a wide
    // form must be able to collapse again when the log sidebar opens.
    QBoxLayout *parameterRow() {
        auto *row = new QBoxLayout(QBoxLayout::TopToBottom);
        parameterRows.append(row);
        return row;
    }
    void reflowParameters(int breakpoint) {
        parameterBreakpoint = breakpoint;
        const bool wide = width() >= breakpoint;
        const auto direction = wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        const bool changed = !parameterRows.isEmpty() && parameterRows.first()->direction() != direction;
        for (auto *row : parameterRows) {
            row->setDirection(direction);
            row->setSpacing(wide ? 18 : 4);
        }
        if (changed && widget()) {
            if (auto *params = widget()->findChild<QTabWidget *>("fpgaParameterTabs"))
                static_cast<CurrentTabSizeTabWidget *>(params)->refreshHeight();
        }
    }
    QMargins bodyMargins;
    int railWidth=0;
protected:
    void resizeEvent(QResizeEvent *event) override {
        reflowParameters(parameterBreakpoint);
        QScrollArea::resizeEvent(event);
        refreshMargins();
    }
private:
    QList<QBoxLayout *> parameterRows;
    int parameterBreakpoint = 0;
};

class FpgaCheckBox final : public QCheckBox {
public:
    explicit FpgaCheckBox(QWidget *parent) : QCheckBox(parent) {
        setAttribute(Qt::WA_Hover);
        setStyleSheet(QStringLiteral("QCheckBox::indicator, QCheckBox::indicator:checked, QCheckBox::indicator:hover { background: transparent; border: none; image: none; }"));
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        QCheckBox::paintEvent(event);
        QStyleOptionButton option; initStyleOption(&option);
        const QRect indicator=style()->subElementRect(QStyle::SE_CheckBoxIndicator,&option,this);
        const bool dark=VaporView::isDarkThemePalette(palette());
        QColor color=VaporView::appThemeColor(VaporView::AppThemeColor::Primary,dark);
        if (!isEnabled()) color.setAlphaF(0.6f);
        QPainter painter(this);
        if (isEnabled() && (option.state & QStyle::State_MouseOver))
            VaporView::drawCheckedIndicatorHover(painter, indicator, VaporView::appThemeColor(VaporView::AppThemeColor::TitleBarHover, dark));
        const QRectF iconRect=VaporView::checkedIndicatorIconRect(indicator);
        if (isChecked()) VaporView::drawSquareCheckBig(painter,iconRect,color);
        else VaporView::drawSquare(painter,iconRect,color);
    }
};

class SamplePlot final : public QWidget {
public:
    VaporView::AppThemeColor seriesColor = VaporView::AppThemeColor::PlotSeriesWaveBlue;
    QVector<double> samples;
    QVector<double> triggeredSamples;
    QVector<double> triggeredNormalizedH2;
    int displayOffset = 0;
    quint64 sampleStride = 1;
    QString emptyText = QStringLiteral("暂无数据");
    QElapsedTimer lastTrigger;
    QVector<double> filtered, referenceFiltered;
    int pendingPeak = 0, pendingCount = 0;
    quint32 pendingCycle = 0;
    quint32 triggerRate = 0, triggerPoints = 0;
    quint16 triggerFormat = 0;
    explicit SamplePlot(QWidget *parent) : QWidget(parent) { setProperty("fpgaFixedPlot",true); setFixedHeight(100); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
protected:
    void paintEvent(QPaintEvent *) override
    {
        using namespace VaporView::WavePlotFrame;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto theme = plotThemeFor(this);
        painter.fillRect(rect(), theme.background);
        const auto &trace = triggeredSamples.isEmpty() ? samples : triggeredSamples;
        const auto metrics = painter.fontMetrics();
        const int leftMargin = VaporView::PlotAxis::labelWidth(metrics) + 6;
        qreal rightMargin = 6;
        int columns = 4;
        QStringList xLabels, yLabels;
        double low = 0, high = 0;
        if (!trace.isEmpty()) {
            const auto [minimum, maximum] = std::minmax_element(trace.cbegin(), trace.cend());
            low = *minimum;
            high = *maximum;
            if (low == high) {
                const double padding = std::max(1e-6, std::abs(low) * 0.05);
                low -= padding;
                high += padding;
            }
            yLabels = VaporView::PlotAxis::ticks(low, high, 3, metrics, leftMargin - 4);

            // A preview retains the stride of the original capture.
            const quint64 lastIndex = quint64(trace.size() - 1) * sampleStride;
            const QString endLabel = QString::number(lastIndex);
            rightMargin = std::max(rightMargin, metrics.horizontalAdvance(endLabel) / 2.0 + 2.0);
            const int labelSpacing = metrics.horizontalAdvance(endLabel + QStringLiteral(".75")) + 6;
            const int maxColumns = lastIndex < 4 ? std::max(1, int(lastIndex)) : 4;
            const qreal available = width() - leftMargin - rightMargin;
            columns = available >= maxColumns * labelSpacing ? maxColumns
                : (maxColumns >= 2 && available >= 2 * labelSpacing ? 2 : 1);
            for (int i = 0; i <= (lastIndex ? columns : 0); ++i)
                xLabels.append(QString::number(double(lastIndex) * i / columns, 'g', 12));
        }

        const QRectF area = QRectF(rect()).adjusted(leftMargin, 4, -rightMargin, -metrics.height() - 8);
        setProperty("plotAreaLeft", area.left());
        setProperty("plotAreaTop", area.top());
        setProperty("plotAreaRight", area.right());
        setProperty("plotAreaBottom", area.bottom());
        setProperty("xAxisTickLabels", xLabels);
        setProperty("yAxisTickLabels", yLabels);
        if (area.width() <= 1 || area.height() <= 1)
            return;
        drawGrid(painter, area, columns, theme);
        if (trace.isEmpty()) {
            painter.setPen(theme.mutedText);
            painter.drawText(area, Qt::AlignCenter, emptyText);
            return;
        }

        const int lastIndex = int(trace.size() - 1);
        const double dx = area.width() / std::max(1, lastIndex);
        const double dy = area.height() / (high - low);
        painter.setPen(QPen(VaporView::appThemeColor(seriesColor, theme.dark), 1.5));
        VaporView::PlotSeriesRenderer::drawLine(painter, trace.size(), area, [&](int i) {
            const int shifted = i + displayOffset;
            const int index = shifted < trace.size() ? shifted : shifted - int(trace.size());
            return QPointF(area.left() + dx * i, area.bottom() - dy * (trace.at(index) - low));
        }, VaporView::PlotSeriesRenderer::Sampling::AllPoints);

        painter.setPen(theme.text);
        const int yIntervals = int(yLabels.size()) - 1;
        for (int i = 0; i <= yIntervals; ++i) {
            const qreal y = area.top() + area.height() * i / yIntervals;
            const qreal top = i == 0 ? area.top() - 2
                : (i == yIntervals ? area.bottom() - metrics.height() + 2 : y - metrics.height() / 2.0);
            VaporView::PlotAxis::drawLabel(painter, QRectF(2, top, leftMargin - 4, metrics.height()), yLabels.at(i));
        }
        for (int i = 0; i < xLabels.size(); ++i) {
            const qreal x = area.left() + area.width() * i / columns;
            const qreal labelWidth = metrics.horizontalAdvance(xLabels.at(i)) + 2;
            painter.drawText(QRectF(x - labelWidth / 2.0, area.bottom() + 2, labelWidth, metrics.height()),
                             Qt::AlignCenter, xLabels.at(i));
        }
    }
};
qint64 rawSample(const VaporView::FpgaWave::CompletedStream &stream, int index)
{
    const auto *word = stream.pointBytes.constData() + qsizetype(index) * 4;
    if (stream.format == 1) return qFromLittleEndian<quint32>(word);
    return qFromLittleEndian<qint32>(word);
}

// Locate the scan reset using the change in mean level across a modulation period.
// Treat the capture as circular so the same edge scores equally at either end.
int rawScanEdge(const VaporView::FpgaWave::CompletedStream &stream, quint32 modulationMilliHz)
{
    const int count = int(stream.totalPoints);
    if (count < 32 || !stream.rate || !modulationMilliHz) return -1;
    const int window = int(std::clamp(std::round(1000.0 * stream.rate / modulationMilliHz), 2.0, double(count / 16)));
    const auto sample = [&](int i) { return rawSample(stream, i); };
    qint64 left = 0, right = 0;
    for (int i = 0; i < window; ++i) {
        left += sample(count-window+i);
        right += sample(i);
    }
    QVector<qint64> changes(count);
    qint64 low = sample(0), high = low;
    int edge = 0;
    for (int i = 0; i < count; ++i) {
        changes[i] = std::abs(right-left);
        if (changes[i] > changes[edge]) edge = i;
        const qint64 value = sample(i);
        low = std::min(low, value);
        high = std::max(high, value);
        left += value - sample((i+count-window)%count);
        right += sample((i+window)%count) - value;
    }
    // A reset must stand out from the carrier, noise and other comparable edges.
    if (!changes[edge] || changes[edge] < 0.15 * window * (high-low)) return -1;
    for (int i = 0; i < count; ++i) {
        const int distance = std::abs(i-edge);
        if (std::min(distance, count-distance) > window && changes[i] > 0.8 * changes[edge]) return -1;
    }
    return edge;
}

// Score circular shifts of both harmonics against the last triggered sweep.
// Normalize the two components separately so a change in gain cannot choose the trigger.
int triggerShortSweep(SamplePlot &h1, SamplePlot &h2, const VaporView::FpgaWave::CompletedStream &stream, bool &held)
{
    const int n = int(h2.samples.size());
    const bool tracking = h2.triggeredSamples.size() == n && h2.triggerRate == stream.rate &&
        h2.triggerPoints == stream.totalPoints && h2.triggerFormat == stream.format;
    int offset = 0;
    if (tracking) {
        int components = 0;
        for (const SamplePlot *plot : {&h1, &h2}) {
            const auto &ref = plot->triggeredSamples;
            if (std::any_of(ref.cbegin(), ref.cend(), [&](double value) { return value != ref.front(); })) ++components;
        }
        const auto score = [&](int shift) {
            double result = 0;
            for (const SamplePlot *plot : {&h1, &h2}) {
                const auto &ref = plot->triggeredSamples;
                const auto &current = plot->samples;
                double xSum=0, ySum=0, xx=0, yy=0, xy=0;
                int count=0;
                for (int i=0; i<n; ++i) {
                    const double x=ref[(i+plot->displayOffset)%n], y=current[(i+shift)%n];
                    xSum+=x; ySum+=y; xx+=x*x; yy+=y*y; xy+=x*y; ++count;
                }
                const double energy = std::max(0.0, xx-xSum*xSum/count) * std::max(0.0, yy-ySum*ySum/count);
                if (energy>0) result += (xy-xSum*ySum/count)/std::sqrt(energy);
            }
            return result;
        };
        // Keep the previous phase on ties.
        offset = h2.displayOffset;
        double best = score(offset);
        for (int shift=0; shift<n; ++shift) {
            const double candidate = score(shift);
            if (candidate > best + 1e-6) { best = candidate; offset = shift; }
        }
        if (components && best >= 0.9*components) {
            // Keep the tracked lobe when two peaks are nearly equal, but anchor each
            // accepted sweep to a prominent H2 peak so small phase errors cannot accumulate.
            const auto &values = h2.samples;
            const auto [low, high] = std::minmax_element(values.cbegin(), values.cend());
            const double threshold = *high - 0.05 * (*high - *low);
            const int center = (offset + n/2) % n;
            for (int distance=0; distance<=n/2; ++distance) {
                for (int peak : {(center+distance)%n, (center-distance+n)%n}) {
                    if (values[peak] >= threshold && values[peak] >= values[(peak+n-1)%n]
                        && values[peak] >= values[(peak+1)%n]) return (peak+n-n/2)%n;
                }
            }
            return offset;
        }
        if (h2.lastTrigger.isValid() && h2.lastTrigger.elapsed()<500) {
            held=true;
            return h2.displayOffset;
        }
    }
    const int peak=int(std::max_element(h2.samples.cbegin(),h2.samples.cend())-h2.samples.cbegin());
    return (peak+n-n/2)%n;
}

// Compare only plausible peak positions, sampling at most about 50 points per trace.
double localCorrelation(const QVector<double> &reference, const QVector<double> &current,
                        int previous, int peak, int radius)
{
    const int n = int(current.size());
    double xSum=0, ySum=0, xx=0, yy=0, xy=0;
    int count=0;
    for (int i=-radius; i<=radius; i+=std::max(1, (radius+23)/24)) {
        const double x=reference[(previous+i+n)%n], y=current[(peak+i+n)%n];
        xSum+=x; ySum+=y; xx+=x*x; yy+=y*y; xy+=x*y; ++count;
    }
    const double energy = std::max(0.0,xx-xSum*xSum/count)*std::max(0.0,yy-ySum*ySum/count);
    return energy > 0 ? (xy-xSum*ySum/count)/std::sqrt(energy) : 0;
}

// Return a display offset, or -1 when no peak is credible. Filtering never changes the plots.
int triggerDliaSweep(SamplePlot &h1, SamplePlot &h2, const VaporView::FpgaWave::CompletedStream &stream,
                     bool &held, bool rerendering)
{
    const int n = int(h2.samples.size());
    // Very short scans cannot reliably distinguish a narrow line from a single sample.
    if (n < 32) return triggerShortSweep(h1, h2, stream, held);
    const bool tracking = h2.triggeredSamples.size()==n && h2.triggerRate==stream.rate
        && h2.triggerPoints==stream.totalPoints && h2.triggerFormat==stream.format;
    if (!tracking) h2.pendingCount = 0;
    const int previous = (h2.displayOffset+n/2)%n;
    const int radius = n/10;
    const int minWidth = std::max(3, n/33);
    const int maxWidth = n/4;
    // Bound work per candidate on long scans. At 100 points every sample is used.
    const int stride = std::max(1,n/128);
    const auto *raw = h2.samples.constData();
    h2.filtered.resize(n);
    auto *f = h2.filtered.data();
    for (int i=0; i<n; ++i) {
        const double left=raw[i ? i-1 : n-1], right=raw[i+1==n ? 0 : i+1];
        f[i] = std::clamp(raw[i], std::min(left,right), std::max(left,right));
    }
    // Exclude the two steepest edges so a two-sample transient cannot set the noise floor.
    double variation=0, largest=0, next=0;
    for (int i=0; i<n; ++i) {
        const double change = std::abs(f[i]-f[i ? i-1 : n-1]);
        variation += change;
        next = std::max(next,std::min(change,largest));
        largest = std::max(change,largest);
    }
    const double noiseFloor = 5*(variation-largest-next)/(n-2);
    const auto distance = [n](int a,int b) { return std::min(std::abs(a-b),n-std::abs(a-b)); };
    int best=-1, tracked=-1;
    double bestScore=0, bestMatch=0;
    for (int i=0; i<n; ++i) {
        if (f[i]<=f[i ? i-1 : n-1] || f[i]<f[(i+1)%n]) continue;
        int end=i;
        while (end-i<maxWidth && f[(end+1)%n]==f[i]) ++end;
        if (end-i>=maxWidth || f[(end+1)%n]>f[i]) continue;
        int peak=(i+end)/2 % n;
        // A median-filtered apex is often a three-point plateau.
        if (end-i<=2) {
            for (int j=i; j<=end; ++j) if (raw[j%n]>raw[peak]) peak=j%n;
        }
        const auto base = [&](int direction) {
            double low=f[peak];
            for (int d=1; d<=maxWidth; d+=stride) {
                const double v=f[(peak+n+direction*d)%n];
                if (v>f[peak]) break;
                low=std::min(low,v);
            }
            return low;
        };
        const double prominence=f[peak]-std::max(base(-1),base(1));
        if (prominence<=noiseFloor) continue;
        const double half=f[peak]-prominence*0.5;
        int width=1;
        for (int direction : {-1,1}) {
            for (int d=stride; width<=maxWidth && f[(peak+n+direction*d)%n]>=half; d+=stride) width+=stride;
        }
        if (width<minWidth || width>maxWidth) continue;
        const double score=prominence*width;
        if (score>bestScore) { bestScore=score; best=peak; }
        if (!tracking || distance(peak,previous)>radius) continue;
        const double match=localCorrelation(h2.referenceFiltered,h2.filtered,previous,peak,radius);
        if (match<0.85) continue;
        const double rank=match+0.25*localCorrelation(h1.triggeredSamples,h1.samples,previous,peak,radius);
        if (rank>bestMatch) { bestMatch=rank; tracked=peak; }
    }
    if (tracked>=0) best=tracked;
    if (tracking && tracked<0 && h2.lastTrigger.elapsed()<500) {
        if (best<0) h2.pendingCount=0;
        else if (!rerendering && (!h2.pendingCount || h2.pendingCycle!=stream.cycleId)) {
            if (distance(best,h2.pendingPeak)>minWidth) h2.pendingCount=0;
            h2.pendingPeak=best;
            h2.pendingCycle=stream.cycleId;
            ++h2.pendingCount;
        }
        if (h2.pendingCount<3) {
            held=true;
            return h2.displayOffset;
        }
    }
    h2.pendingCount=0;
    if (best<0) return -1;
    h2.referenceFiltered.swap(h2.filtered);
    return (best+n-n/2)%n;
}

}

QString FpgaControlPage::text(const char *zh, const char *en) const { return QString::fromUtf8(english_ ? en : zh); }
void FpgaControlPage::label(QWidget *w, const QString &zh, const QString &en) {
    w->setProperty("fpgaZh",zh); w->setProperty("fpgaEn",en);
    if (auto *l=qobject_cast<QLabel*>(w)) l->setText(english_?en:zh);
    if (auto *b=qobject_cast<QAbstractButton*>(w)) {
        if (b->property("fpgaIconOnly").toBool()) {
            b->setText(QString()); b->setToolTip(english_?en:zh); b->setAccessibleName(english_?en:zh);
            return;
        }
        b->setText(english_?en:zh);
        const auto metrics=b->fontMetrics();
            b->setMinimumWidth(std::max(metrics.horizontalAdvance(zh),metrics.horizontalAdvance(en))+2*metrics.height());
    }
}

FpgaControlPage::FpgaControlPage(QWidget *parent) : QWidget(parent) {
    measurementClock_.start();
    setObjectName("fpgaControlPage");
    setAttribute(Qt::WA_StyledBackground, true);
    auto *root=new QVBoxLayout(this); root->setContentsMargins(0,4,0,8); root->setSpacing(12);
    auto card = [this](QWidget *parent, QBoxLayout *layout, const QString &zh, const QString &en, const QString &iconName, bool topLevel = true, QHBoxLayout **titleRow = nullptr) {
        auto *frame = new QFrame(parent);
        frame->setObjectName(QStringLiteral("fpgaSectionCard"));
        if (topLevel) VaporView::configureTopLevelCard(frame);
        auto *cardLayout = new QVBoxLayout(frame);
        cardLayout->setContentsMargins(1,0,1,1); cardLayout->setSpacing(0);
        auto *header = new QWidget(frame); header->setObjectName(QStringLiteral("sectionTitleBar"));
        header->setProperty("fpgaMultilineHeader", titleRow != nullptr);
        auto *headerLayout = new QHBoxLayout;
        headerLayout->setContentsMargins(10,2,10,2); headerLayout->setSpacing(6);
        if (titleRow) {
            auto *rows = new QVBoxLayout(header);
            rows->setContentsMargins(0, 0, 0, 4);
            rows->setSpacing(0);
            rows->addLayout(headerLayout);
            *titleRow = headerLayout;
        } else {
            header->setLayout(headerLayout);
        }
        auto *icon = new QLabel(header); icon->setObjectName(QStringLiteral("fpgaCardIcon"));
        icon->setProperty("fpgaIconName",iconName); icon->setFixedSize(20,20);
        headerLayout->addWidget(icon,0,Qt::AlignVCenter);
        auto *title = new VaporView::VisualTextLabel(header); title->setObjectName(QStringLiteral("sectionTitleLabel"));
        VaporView::configureSelectableCardTitle(title); label(title,zh,en);
        headerLayout->addWidget(title,1); cardLayout->addWidget(header);
        auto *body = new QWidget(frame); body->setObjectName(QStringLiteral("fpgaCardBody"));
        body->setAttribute(Qt::WA_StyledBackground,true); cardLayout->addWidget(body);
        if(layout)layout->addWidget(frame); return body;
    };
    auto *connectionContainer=new QWidget(this); connectionContainer->setObjectName("fpgaConnectionContainer");
    auto *connectionLayout=new QHBoxLayout(connectionContainer); connectionLayout->setContentsMargins(18,0,13,0); connectionLayout->setProperty("fpgaCardOuterMargins",true); root->addWidget(connectionContainer);
    auto *connection=card(connectionContainer,connectionLayout,QStringLiteral("FPGA 连接"),QStringLiteral("FPGA connection"),QStringLiteral("cpu"));
    auto *connectionHeader=connection->parentWidget()->findChild<QWidget*>(QStringLiteral("sectionTitleBar"),Qt::FindDirectChildrenOnly);
    auto *connectionHeaderLayout=qobject_cast<QHBoxLayout*>(connectionHeader->layout());
    connectionHeaderLayout->setStretch(1,0);
    auto *cl=new QHBoxLayout(connection);
    locator_=new VaporView::SingleLevelPopupComboBox(connection); locator_->setObjectName("fpgaLocator");
    locator_->setMinimumContentsLength(12); locator_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    locator_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    auto connectionAction=[this,connection](const char *name,const char *icon,const char *zh,const char *en) {
        auto *button=new QPushButton(connection); button->setObjectName(QString::fromLatin1(name));
        button->setFocusPolicy(Qt::TabFocus);
        button->setProperty("fpgaIconOnly",true); button->setProperty("fpgaIconName",QString::fromLatin1(icon));
        label(button,QString::fromUtf8(zh),QString::fromUtf8(en)); return button;
    };
    discover_=connectionAction("fpgaDiscover","refresh-cw","刷新设备","Refresh devices");
    discoveryStatus_=new ConnectionStatusLabel(connectionHeader); discoveryStatus_->setObjectName("fpgaDiscoveryStatus");
    backend_=new VaporView::SingleLevelPopupComboBox(connection); backend_->setObjectName("fpgaBackend");
    backend_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    backend_->addItem(QStringLiteral("Auto"),QStringLiteral("auto"));backend_->addItem(QStringLiteral("Cypress"),QStringLiteral("cypress"));backend_->addItem(QStringLiteral("WinUSB"),QStringLiteral("winusb"));
    backend_->addItem(QStringLiteral("模拟器"),QStringLiteral("simulator"));
    connect_=connectionAction("fpgaConnect","link","连接","Connect");
    disconnect_=connectionAction("fpgaDisconnect","unlink","断开","Disconnect");
    status_=new ConnectionStatusLabel(connectionHeader); status_->setObjectName("fpgaConnectionStatus");
    cl->addWidget(locator_,9); cl->addWidget(backend_,4); cl->addWidget(discover_); cl->addWidget(connect_); cl->addWidget(disconnect_);
    connectionHeaderLayout->addSpacing(12); connectionHeaderLayout->addWidget(discoveryStatus_,1); connectionHeaderLayout->addWidget(status_,2);
    auto *live = card(connectionContainer, connectionLayout, QStringLiteral("FPGA 实时状态"), QStringLiteral("FPGA live status"), QStringLiteral("activity"));
    auto *liveLayout = new QVBoxLayout(live);
    auto *scroll = new QScrollArea(live);
    scroll->setObjectName(QStringLiteral("fpgaManagementScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    managementStatus_ = new QLabel(scroll);
    managementStatus_->setObjectName(QStringLiteral("fpgaManagementState"));
    managementStatus_->setTextFormat(Qt::PlainText);
    managementStatus_->setWordWrap(true);
    managementStatus_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    scroll->setWidget(managementStatus_);
    liveLayout->addWidget(scroll);
    connectionLayout->setStretch(0, 3);
    connectionLayout->setStretch(1, 2);
    setTabOrder(locator_,backend_); setTabOrder(backend_,discover_); setTabOrder(discover_,connect_); setTabOrder(connect_,disconnect_);
    connect(discover_,&QAbstractButton::clicked,this,&FpgaControlPage::requestUsbDiscovery);
    connect(locator_,&QComboBox::currentIndexChanged,this,[this]{updateActions();});
    connect(backend_,&QComboBox::currentIndexChanged,this,[this]{
        emit configurationChanged(configuration());
        if(!usbRemote_&&!busy_&&!connected_) {
            // A backend change supersedes an outstanding discovery result.
            ++usbDiscoveryGeneration_;usbDiscovering_=false;usbDiscovery_={};
            requestUsbDiscovery();
        }
        else updateActions();
    });
    connect(connect_,&QAbstractButton::clicked,this,[this]{ lockOperation(); emit connectRequested(locator_->currentData().toString(),backend_->currentData().toString()); });
    connect(disconnect_,&QAbstractButton::clicked,this,[this]{ lockOperation(); emit disconnectRequested(); });
    tabs_=new VaporView::Ground::Widgets::NavigationTabs(this); tabs_->setObjectName(QStringLiteral("fpgaTabs")); root->addWidget(tabs_,1);
    auto *navigationBar = tabs_->tabBar();
    navigationBar->setObjectName(QStringLiteral("fpgaSectionNavigation"));
    navigationBar->setAttribute(Qt::WA_StyledBackground);
    navigationBar->setDrawBase(false);
    navigationBar->setExpanding(false);
    auto tab=[this](const QString &zh,const QString &en) {
        auto *scroll=new CardScrollArea(tabs_); scroll->setObjectName(QStringLiteral("mainCardsScrollArea")); scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        auto *body=new QWidget(scroll); scroll->setWidget(body); scroll->setProperty("fpgaZh",zh); scroll->setProperty("fpgaEn",en);
        connect(tabs_, &QTabWidget::currentChanged, scroll, [scroll]{ scroll->refreshMargins(); });
        tabs_->addTab(scroll,zh); return body;
    };
    auto *waves=tab(QStringLiteral("采样"),QStringLiteral("Sampling"));
    auto *waveLayout=new QVBoxLayout(waves);
    auto *samplingControls = static_cast<CardScrollArea *>(tabs_->widget(0))->parameterRow();
    waveLayout->addLayout(samplingControls);
    auto *capture=card(waves,samplingControls,QStringLiteral("采集控制"),QStringLiteral("Acquisition control"),QStringLiteral("play"));
    auto *captureLayout=new QVBoxLayout(capture);
    auto *actions=new QGridLayout; captureLayout->addLayout(actions);
    auto action=[this](QGridLayout *layout,int row,int col,const char *zh,const char *en,const QString &name,std::function<void()> fn) {
        auto *b=new QPushButton(this); label(b,QString::fromUtf8(zh),QString::fromUtf8(en)); b->setObjectName(name);
        layout->addWidget(b,row,col); onlineControls_.append(b); connect(b,&QPushButton::clicked,this,[this,fn]{ lockOperation(); fn(); }); return b;
    };
    action(actions,0,0,"开始 H1/H2","Start H1/H2","fpgaAcquisitionStart",[this]{emit acquisitionRequested(true, linkDacsOnStart());});
    action(actions,0,1,"停止 H1/H2","Stop H1/H2","fpgaAcquisitionStop",[this]{emit acquisitionRequested(false);});
    action(actions,1,0,"开始原始波形","Start raw waveform","fpgaRawStart",[this]{emit rawRequested(true);});
    action(actions,1,1,"停止原始波形","Stop raw waveform","fpgaRawStop",[this]{emit rawRequested(false);});
    linkDacs_ = new FpgaCheckBox(capture);
    linkDacs_->setObjectName("fpgaLinkDacsOnStart");
    linkDacs_->setChecked(VaporView::applicationConfigSettings().value(kLinkDacsOnStartSetting, true).toBool());
    connect(linkDacs_, &QCheckBox::toggled, this, [](bool checked) {
        auto settings = VaporView::applicationConfigSettings();
        VaporView::setPersistentSetting(settings, kLinkDacsOnStartSetting, checked);
    });
    label(linkDacs_, QStringLiteral("开始 H1/H2 时开启DAC0"), QStringLiteral("Enable DAC0 when starting H1/H2"));
    captureLayout->addWidget(linkDacs_);
    captureStatus_=new QLabel(capture); captureStatus_->setObjectName(QStringLiteral("fpgaCaptureStatus")); captureStatus_->setProperty("fpgaSecondaryText",true); captureStatus_->setWordWrap(true); captureLayout->addWidget(captureStatus_);
    auto *common=tab(QStringLiteral("公共参数"),QStringLiteral("Common settings"));
    auto *commonLayout=new QVBoxLayout(common);
    auto *shared=card(common,commonLayout,QStringLiteral("ADC0 采样设置"),QStringLiteral("ADC0 sampling settings"),QStringLiteral("timer")); auto *sl=new QGridLayout(shared);
    auto field=[this](QGridLayout *layout,int row,const char *zh,const char *en,const QString &name,quint32 address,double min,double max,int decimals,
                      std::function<double(const FpgaControlConfig&)> read,std::function<void(FpgaControlConfig&,double)> write,int column=0) {
        auto *input=name.endsWith("DacSpi")?new DacSpiInput(this):new QDoubleSpinBox(this); input->setObjectName(name); input->setDecimals(decimals); input->setRange(min,max); input->setKeyboardTracking(false);
        input->setAccessibleName(QString::fromUtf8(zh));
        auto *title=new QLabel(this);title->setObjectName(name+"Label");title->setWordWrap(true);
        label(title,QString::fromUtf8(zh),QString::fromUtf8(en));title->setBuddy(input);layout->addWidget(title,row,column);
        auto *actual=new QLabel(QStringLiteral("—"),this); actual->setObjectName(name+"Actual"); actual->setProperty("fpgaSecondaryText",true); actual->setWordWrap(true);
        layout->addWidget(input,row,column+1); layout->addWidget(actual,row,column+2);
        layout->setColumnStretch(column+1,2);
        layout->setColumnStretch(column+2,address ? 1 : 0);
        if (!address) actual->hide();
        fields_.append({input,read,write}); if (address) hardwareLabels_[address]=actual;
        connect(input,&QDoubleSpinBox::valueChanged,this,[this]{emit configurationChanged(configuration());});
        return input;
    };
    field(sl,0,"请求采样率 / Hz","Requested sampling / Hz","fpgaAdcRate",0x4014,1000,VaporView::FpgaRates::AdcMaxRequest,0,[](const auto &c){return c.adcRateHz;},[](auto &c,double v){c.adcRateHz=quint32(v);});
    field(sl,1,"CNV 脉宽 / 10 ns","CNV width / 10 ns","fpgaAdcCnvTicks",0x4030,2,20,0,[](const auto& c){return c.adcCnvTicks;},[](auto& c,double v){c.adcCnvTicks=quint32(v);});
    field(sl,2,"BUSY 超时 / 10 ns","BUSY timeout / 10 ns","fpgaAdcBusyTimeout",0x4034,40,1000000,0,[](const auto& c){return c.adcBusyTimeoutTicks;},[](auto& c,double v){c.adcBusyTimeoutTicks=quint32(v);});
    field(sl,0,"ADC0 周期点数","ADC0 points/cycle","fpgaAdcExpected0",0x401c,0,4294967295.0,0,[](const auto& c){return c.adcExpectedPoints[0];},[](auto& c,double v){c.adcExpectedPoints[0]=quint32(v);},3);
    auto *timingHint=new QLabel(shared);
    label(timingHint,QStringLiteral("ADC0 (1368 nm) 的采样率、脉宽和超时。请求 2000000 Hz：ADC 1.2 回读 1997395，高速旧版回读 1960784；周期点数请设为 0。改速前停扫，应用后重新开始采集。"),
          QStringLiteral("ADC0 (1368 nm) uses rate, pulse width and timeout. At 2000000 Hz: ADC 1.2 reads 1997395, older fast builds 1960784. Set points to 0. Stop scans before changing rate; restart after applying."));
    timingHint->setWordWrap(true);timingHint->setProperty("fpgaSecondaryText",true);sl->addWidget(timingHint,3,0,1,6);
    auto *adcActions=new QGridLayout;
    sl->addLayout(adcActions,2,3,1,3);
    action(adcActions,0,0,"应用 ADC 参数","Apply ADC settings","fpgaApply",[this]{emit applyRequested(configuration(),"adc");});
    refresh_=action(adcActions,0,1,"刷新读回","Refresh readback","fpgaRefresh",[this]{emit refreshRequested();});
    auto *parameters=tab(QStringLiteral("通道参数"),QStringLiteral("Channel settings"));auto *pl=new QVBoxLayout(parameters);
    auto *parameterScroll = static_cast<CardScrollArea *>(tabs_->widget(tabs_->count()-1));
    auto *parameterTabs=new CurrentTabSizeTabWidget(parameters);parameterTabs->setObjectName("fpgaParameterTabs");pl->addWidget(parameterTabs);
    connect(parameterTabs, &QTabWidget::currentChanged, parameterTabs, &CurrentTabSizeTabWidget::refreshHeight);
    auto *wmsPage=new QWidget(parameterTabs),*dliaPage=new QWidget(parameterTabs);
    parameterTabs->addTab(wmsPage,"WMS / DAC");parameterTabs->addTab(dliaPage,"DLIA");
    parameterTabs->refreshHeight();
    auto *wmsLayout=new QVBoxLayout(wmsPage),*dliaLayout=new QVBoxLayout(dliaPage);
    wmsLayout->setContentsMargins(0,4,0,0);
    wmsLayout->setSpacing(4);
    dliaLayout->setContentsMargins(0,dliaLayout->contentsMargins().top(),0,dliaLayout->contentsMargins().bottom());
    auto *wmsToolbar = parameterScroll->parameterRow();
    wmsLayout->addLayout(wmsToolbar);
    auto *wmsActions = new QGridLayout;
    wmsToolbar->addLayout(wmsActions, 1);
    action(wmsActions,0,0,"应用 WMS / DAC 参数","Apply WMS / DAC","fpgaApplyWms",[this] {
        const auto config = configuration();
        emit applyWmsRequested(config);
    });
    restoreWms_ = new QPushButton(wmsPage);
    restoreWms_->setObjectName("fpgaRestoreWmsDefaults");
    label(restoreWms_, QStringLiteral("恢复出厂默认"), QStringLiteral("Restore defaults"));
    wmsActions->addWidget(restoreWms_, 0, 1);
    connect(restoreWms_, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, restoreWms_->text(),
            text("将WMS0 / DAC0 参数恢复为出厂默认值？设备就绪时会立即应用并保存，离线时仅恢复界面参数。",
                 "Restore factory settings for WMS0 / DAC0? When ready, the device will apply and save them immediately. Offline, only the form is updated."),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || busy_) return;
        auto config = configuration();
        const auto defaults = FpgaControlConfig::factoryDefaults();
        config.wms = defaults.wms;
        config.dac = defaults.dac;
        setConfiguration(config);
        emit configurationChanged(config);
        if (ready_) { lockOperation(); emit applyWmsRequested(config); }
    });
    auto *dliaToolbar = parameterScroll->parameterRow();
    dliaLayout->addLayout(dliaToolbar);
    auto *dliaActions = new QGridLayout;
    dliaToolbar->addLayout(dliaActions, 1);
    action(dliaActions,0,0,"应用 DLIA 参数","Apply DLIA","fpgaApplyDlia",[this]{emit applyDliaRequested(configuration());});
    auto *voltageHint=new QLabel(wmsPage);voltageHint->setWordWrap(true);
    label(voltageHint,QStringLiteral("填写 DAC 高阻输出端的目标电压。锯齿和正弦均填峰峰值，负号表示反相。SPI 请求 / Hz：≤20000000、22222223 或 24600000。应用后需重新开始采集。"),
        QStringLiteral("Enter target voltages at the high-impedance DAC output. Use peak-to-peak amplitudes; a negative sign inverts the component. SPI request / Hz: ≤20000000, 22222223 or 24600000. Restart acquisition after applying."));wmsLayout->addWidget(voltageHint);
    auto *dliaHint=new QLabel(dliaPage);dliaHint->setWordWrap(true);label(dliaHint,QStringLiteral("仅提交解调参数，保留 WMS / DAC 设置。应用后需重新开始采集。"),QStringLiteral("Apply demodulation settings only; preserve WMS / DAC. Restart acquisition after applying."));dliaLayout->addWidget(dliaHint);
    auto *wmsChannels = new QHBoxLayout;
    wmsChannels->setObjectName("fpgaWmsChannels");
    wmsChannels->setSpacing(12);
    wmsLayout->addLayout(wmsChannels);
    auto *dliaChannels=new QHBoxLayout;dliaChannels->setObjectName("fpgaDliaChannels");dliaChannels->setSpacing(12);dliaLayout->addLayout(dliaChannels);
    auto readback=[this](QGridLayout *layout,int row,int column,int span,quint32 address,const QString &zh,const QString &en,const QString &module=QString()) {
        auto *title=new QLabel(this);title->setWordWrap(true);label(title,zh,en);layout->addWidget(title,row,column-1);
        auto *actual=new QLabel(QStringLiteral("—"),this);actual->setObjectName(QString("fpgaRegister%1").arg(address,4,16,QChar('0')));
        actual->setProperty("fpgaSecondaryText",true);actual->setProperty("fpgaModule",module);actual->setWordWrap(true);
        layout->addWidget(actual,row,column,1,span);hardwareLabels_[address]=actual;
    };
    auto parameterGrid = [](QBoxLayout *row, int stretch) {
        auto *grid = new QGridLayout;
        grid->setAlignment(Qt::AlignTop);
        grid->setSpacing(4);
        row->addLayout(grid, stretch);
        return grid;
    };
    for(int channel=0;channel<1;++channel) {
        QHBoxLayout *wmsHeader = nullptr;
        auto *group = card(wmsPage, wmsChannels, QStringLiteral("WMS%1 / DAC%1 · ").arg(channel) + VaporView::WaterCalibrationUnits::opticalChannel(channel),
                           QStringLiteral("WMS%1 / DAC%1 · ").arg(channel) + VaporView::WaterCalibrationUnits::opticalChannel(channel,true), QStringLiteral("audio-waveform"), true, &wmsHeader);
        wmsChannels->setStretch(channel, 1);
        auto *wmsBody = new QVBoxLayout(group);
        wmsBody->setAlignment(Qt::AlignTop);
        const quint32 w=0x2000+channel*0x100,d=0x5000+channel*0x100;
        auto *buttons=new QGridLayout; wmsHeader->addLayout(buttons);
        action(buttons,0,0,"扫描开","Scan on",QString("fpga%1ScanOn").arg(channel),[this,channel]{emit waveformRequested(channel,true);});
        action(buttons,0,1,"扫描关","Scan off",QString("fpga%1ScanOff").arg(channel),[this,channel]{emit waveformRequested(channel,false);});
        action(buttons,0,2,"DAC 开","DAC on",QString("fpga%1DacOn").arg(channel),[this,channel]{emit dacRequested(channel,true);});
        action(buttons,0,3,"DAC 关","DAC off",QString("fpga%1DacOff").arg(channel),[this,channel]{emit dacRequested(channel,false);});
        auto *wmsFields = parameterScroll->parameterRow();
        wmsBody->addLayout(wmsFields);
        auto *frequencyGrid = parameterGrid(wmsFields, 1);
        auto *grid = frequencyGrid;
        int row = 0;
        auto wf=[&,channel](const char *zh,const char *en,const char *name,quint32 offset,double minimum,double maximum,auto member,double scale=1.0) {
            field(grid,row++,zh,en,QString("fpga%1%2").arg(channel).arg(name),w+offset,minimum,maximum,scale==1.0?0:3,
                [channel,member,scale](const auto &c){return double(c.wms[channel].*member)/scale;},
                [channel,member,scale](auto &c,double v){
                    using Value=std::remove_reference_t<decltype(c.wms[channel].*member)>;
                    // Keep exact saved Q1.31 codes when the millivolt display is unchanged.
                    if(scale>1000 && std::abs(v-std::round(double(c.wms[channel].*member)/scale*1000)/1000)<1e-9)return;
                    c.wms[channel].*member=static_cast<Value>(std::clamp(std::round(v*scale),
                        double(std::numeric_limits<Value>::lowest()),double(std::numeric_limits<Value>::max())));
                });
        };
        wf("扫描频率 / Hz","Scan / Hz","Scan",0x10,0.001,1000,&FpgaControlConfig::Wms::scanMilliHz,1000);
        wf("调制频率 / Hz","Modulation / Hz","Sine",0x1c,0.001,100000,&FpgaControlConfig::Wms::sineMilliHz,1000);
        wf("请求更新率 / Hz","Requested update / Hz","Update",0x2c,1,VaporView::FpgaRates::DdrCapacity,&FpgaControlConfig::Wms::updateRateHz);
        wf("扫描相位 / 整圈码","Scan phase / turn code","Phase",0x24,0,4294967295.0,&FpgaControlConfig::Wms::phase);
        wf("相位模式","Phase mode","PhaseMode",0x40,0,2,&FpgaControlConfig::Wms::phaseMode);
        grid = parameterGrid(wmsFields, 1);
        row = 0;
        const double codesPerVolt = WmsQ31Scale / WmsOutputFullScaleV;
        const double maxV = std::numeric_limits<qint32>::max() / codesPerVolt;
        wf("锯齿峰峰值 / Vpp","Sawtooth / Vpp","ScanAmplitude",0x14,-2*WmsOutputFullScaleV,2*maxV,&FpgaControlConfig::Wms::scanAmplitude,codesPerVolt/2);
        wf("正弦峰峰值 / Vpp","Sine / Vpp","SineAmplitude",0x20,-2*WmsOutputFullScaleV,2*maxV,&FpgaControlConfig::Wms::sineAmplitude,codesPerVolt/2);
        wf("直流偏置 / V","DC bias / V","Bias",0x18,-WmsOutputFullScaleV,maxV,&FpgaControlConfig::Wms::bias,codesPerVolt);
        auto *dliaGroup=card(dliaPage,dliaChannels,QStringLiteral("DLIA%1 · ").arg(channel) + VaporView::WaterCalibrationUnits::opticalChannel(channel),QStringLiteral("DLIA%1 · ").arg(channel) + VaporView::WaterCalibrationUnits::opticalChannel(channel,true),QStringLiteral("chart-spline"));
        auto *dliaFields = parameterScroll->parameterRow();
        dliaGroup->setLayout(dliaFields);
        auto *dliaGrid = parameterGrid(dliaFields, 3);
        int dliaRow = 0;
        auto df=[&,channel](const char *zh,const char *en,const char *name,quint32 offset,double minimum,double maximum,auto member,double scale=1.0) {
            return field(dliaGrid,dliaRow++,zh,en,QString("fpga%1%2").arg(channel).arg(name),d+offset,minimum,maximum,scale==1.0?0:3,
                [channel,member,scale](const auto &c){return double(c.dlia[channel].*member)/scale;},
                [channel,member,scale](auto &c,double v){c.dlia[channel].*member=static_cast<std::remove_reference_t<decltype(c.dlia[channel].*member)>>(v*scale);});
        };
        df("解调参考 / Hz","Demodulation reference / Hz","Reference",0x10,0.001,100000,&FpgaControlConfig::Dlia::referenceMilliHz,1000);
        df("1f 相位 / 整圈码","1f phase / turn code","Phase1",0x14,0,4294967295.0,&FpgaControlConfig::Dlia::phase1);
        df("2f 相位校正 / 整圈码","2f phase correction / turn code","Phase2",0x18,0,4294967295.0,&FpgaControlConfig::Dlia::phase2);
        df("解调输出率 / Hz（0 = ADC 原生）","Output / Hz (0 = native ADC)","Output",0x4c,0,1000000,&FpgaControlConfig::Dlia::outputRateHz)
            ->setSpecialValueText(QStringLiteral("ADC 1:1"));
        df("解调模式 (2/3；6/7 旁路低通)","Mode (2/3; 6/7 bypass LPF)","Mode",0x20,0,7,&FpgaControlConfig::Dlia::mode);
        df("上传分片点数","Fragment points","FragmentPoints",0x40,1,256,&FpgaControlConfig::Dlia::fragmentPoints);
        auto* cutoffTitle=new QLabel(dliaGroup);label(cutoffTitle,QStringLiteral("内置低通档位 / Hz"),QStringLiteral("Builtin LPF cutoff / Hz"));dliaGrid->addWidget(cutoffTitle,dliaRow,0);
        auto* cutoff=new VaporView::SingleLevelPopupComboBox(dliaGroup);cutoff_[channel]=cutoff;cutoff->setObjectName(QStringLiteral("fpga%1Cutoff").arg(channel));
        for(int hz:{100,250,500,1000,2000,5000,10000})cutoff->addItem(QString::number(hz),hz);
        cutoff->setCurrentIndex(cutoff->findData(1000));cutoff->setProperty("fpgaExtension",VaporView::FpgaExtensions::DliaCutoff);onlineControls_.append(cutoff);
        dliaGrid->addWidget(cutoff,dliaRow++,1);
        connect(cutoff,&QComboBox::currentIndexChanged,this,[this,channel,cutoff]{config_.dlia[channel].cutoffHz=cutoff->currentData().toUInt();emit configurationChanged(configuration());});
        dliaGrid = parameterGrid(dliaFields, 2);
        dliaGrid->setColumnStretch(1, 1);
        dliaRow = 0;
        readback(dliaGrid,dliaRow++,1,2,d+0x5c,QStringLiteral("生效截止频率 / Hz"),QStringLiteral("Active cutoff / Hz"));
        auto dacf=[&,channel](const char *zh,const char *en,const char *name,quint32 offset,double minimum,double maximum,auto member) {
            field(grid,row++,zh,en,QString("fpga%1Dac%2").arg(channel).arg(name),quint32(0x3000+channel*0x100)+offset,minimum,maximum,0,
                [channel,member](const auto &c){return double(c.dac[channel].*member);},
                [channel,member](auto &c,double v){c.dac[channel].*member=static_cast<std::remove_reference_t<decltype(c.dac[channel].*member)>>(v);});
        };
        dacf("DAC 控制码","DAC control code","Control",0x10,0,1023,&FpgaControlConfig::Dac::deviceCtrl);
        dacf("DAC 清除码","DAC clear code","Clear",0x14,0,1048575,&FpgaControlConfig::Dac::clearCode);
        dacf("DAC 下限码","DAC minimum code","Min",0x18,0,1048575,&FpgaControlConfig::Dac::minCode);
        dacf("DAC 上限码","DAC maximum code","Max",0x1c,0,1048575,&FpgaControlConfig::Dac::maxCode);
        // Share spare width with the voltage estimates and historical readbacks.
        grid->setColumnStretch(2, 2);
        grid = frequencyGrid;
        row = grid->rowCount();
        dacf("请求 SPI / Hz","SPI request / Hz","Spi",0x3c,1,VaporView::FpgaRates::SpiDdrRequest,&FpgaControlConfig::Dac::spiClockHz);
        dacf("DAC 增益 / UQ2.30","DAC gain / UQ2.30","Gain",0x34,0,4294967295.0,&FpgaControlConfig::Dac::gain);
        dacf("DAC 偏移码","DAC offset code","Offset",0x38,-2147483648.0,2147483647.0,&FpgaControlConfig::Dac::offset);
        grid->setColumnStretch(2, 2);
        grid = parameterGrid(wmsFields, 1);
        grid->setColumnStretch(1, 1);
        row = 0;
        const quint32 dac=0x3000+channel*0x100;
        readback(grid,row++,1,2,dac+0x40,QStringLiteral("当前更新请求上限 / Hz"),QStringLiteral("Active update request limit / Hz"));
        readback(grid,row++,1,2,w+0x48,QStringLiteral("更新周期 / 10 ns"),QStringLiteral("Update period / 10 ns"));
        readback(grid,row++,1,2,w+8,QStringLiteral("WMS 状态"),QStringLiteral("WMS status"),"WMS");
        readback(grid,row++,1,2,w+12,QStringLiteral("WMS 错误寄存器"),QStringLiteral("WMS error register"));
        readback(grid,row++,1,2,dac+8,QStringLiteral("DAC 状态"),QStringLiteral("DAC status"),"DAC");
        readback(grid,row++,1,2,dac+12,QStringLiteral("DAC 错误寄存器"),QStringLiteral("DAC error register"));
        readback(grid,row++,1,2,w+0x3c,QStringLiteral("波形饱和次数"),QStringLiteral("Waveform saturation count"));
        readback(grid,row++,1,2,w+0x44,QStringLiteral("更新超限次数"),QStringLiteral("Update overrun count"));
        readback(grid,row++,1,2,dac+0x28,QStringLiteral("DAC 写入次数"),QStringLiteral("DAC write count"));
        readback(grid,row++,1,2,dac+0x2c,QStringLiteral("SPI 错误次数"),QStringLiteral("SPI error count"));
        for(quint32 base : {quint32(0x4000+channel*0x100),d}) {
            const QString module=base==d?"DLIA":"ADC";
            readback(dliaGrid,dliaRow++,1,2,base+8,module+QStringLiteral(" 状态"),module+" status",module);
            readback(dliaGrid,dliaRow++,1,2,base+12,module+QStringLiteral(" 错误寄存器"),module+" error register");
        }
        readback(dliaGrid,dliaRow++,1,2,0x4024+channel*0x100,QStringLiteral("ADC 丢样次数"),QStringLiteral("ADC sample drop count"));
        readback(dliaGrid,dliaRow++,1,2,d+0x34,QStringLiteral("滤波饱和次数"),QStringLiteral("Filter saturation count"));
        readback(dliaGrid,dliaRow++,1,2,d+0x48,QStringLiteral("帧容量丢弃次数"),QStringLiteral("Frame capacity drop count"));
        readback(dliaGrid,dliaRow++,1,2,d+0x50,QStringLiteral("生效抽取系数"),QStringLiteral("Active decimation factor"));
    }
    dliaChannels->setStretch(0,1);
    wmsLayout->addStretch();dliaLayout->addStretch();
    pl->addStretch();
    auto *sensors=tab(QStringLiteral("传感器"),QStringLiteral("Sensors")); auto *sensorLayout=new QVBoxLayout(sensors);
    auto *sensorCard=card(sensors,sensorLayout,QStringLiteral("传感器状态"),QStringLiteral("Sensor status"),QStringLiteral("gauge"));
    auto *sensorGrid=new QGridLayout(sensorCard);sensorGrid->setObjectName("fpgaSensorGrid");sensorGrid->setColumnStretch(1,1);
    const char *names[]={"PTB210","HC2A","EPSILON / BT982-K2","BMP390","SHT45","TEC103"}; const quint16 sources[]={0x40,0x41,0x42,0x43,0x44,0x48};
    for(int i=0;i<6;++i) {
        const auto source=sources[i]; const auto suffix=QString::number(source,16).rightJustified(4,QChar('0'));
        auto *name=new QLabel(QString::fromLatin1(names[i]),sensorCard); name->setObjectName("fpgaSensorName"+suffix);
        auto nameFont=name->font(); nameFont.setBold(true); name->setFont(nameFont); name->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);
        if(source==0x42) {
            navigationDevice_=new VaporView::SingleLevelPopupComboBox(sensorCard);
            navigationDevice_->setObjectName("fpgaNavigationDevice");
            navigationDevice_->addItems({"EPSILON","BT982-K2"});
            navigationDevice_->setAccessibleName(QStringLiteral("组合导航设备"));
            sensorGrid->addWidget(navigationDevice_,i,0);
            name->hide();
            connect(navigationDevice_,&QComboBox::currentIndexChanged,this,[this](int index) {
                config_.sensorParameters[0x42]["navigationDevice"]=index;
                emit configurationChanged(configuration());
            });
        } else sensorGrid->addWidget(name,i,0);
        auto *l=new ConnectionStatusLabel(sensorCard); l->setObjectName("fpgaSensor"+suffix); sensorLabels_[source]=l;
        sensorGrid->addWidget(l,i,1);
        auto* enable=action(sensorGrid,i,2,"启用","Enable","fpgaSensorEnable"+suffix,[this,source]{emit sensorEnableRequested(source,true);});
        auto* disable=action(sensorGrid,i,3,"停用","Disable","fpgaSensorDisable"+suffix,[this,source]{emit sensorEnableRequested(source,false);});
        if(source==0x48) {enable->setProperty("tec103BridgeControl",true);disable->setProperty("tec103BridgeControl",true);}
    }
    sensorLayout->addStretch();
    auto *alignment = card(waves, samplingControls, QStringLiteral("波形触发 / 对齐"),
                           QStringLiteral("Waveform trigger / alignment"), QStringLiteral("audio-waveform"));
    samplingControls->setStretch(0, 1);
    samplingControls->setStretch(1, 1);
    auto *alignmentLayout = new QVBoxLayout(alignment);
    waveformTrigger_ = new FpgaCheckBox(alignment);
    waveformTrigger_->setObjectName("fpgaWaveformTrigger");
    label(waveformTrigger_, QStringLiteral("波形触发对齐"), QStringLiteral("Align by waveform trigger"));
    alignmentLayout->addWidget(waveformTrigger_);
    connect(waveformTrigger_, &QCheckBox::toggled, this, [this] { refreshMeasurements(); });
    auto *waveHint=new QLabel(alignment); label(waveHint,QStringLiteral("关闭时按 FPGA 扫描起点显示。横轴为采样点序号。ADC 未确认前端校准时显示原码；解调显示数字幅值，不代表气体浓度。"),QStringLiteral("Off: use the FPGA scan origin. The horizontal axis shows the sample index. ADC displays raw codes until frontend calibration is confirmed. Demodulation displays digital amplitude, not concentration.")); waveHint->setWordWrap(true); alignmentLayout->addWidget(waveHint);
    auto *hint=new QLabel(alignment); label(hint,QStringLiteral("先开始 H1/H2。需要查看原始波形时，再开始原始波形上传。"),QStringLiteral("Start H1/H2 first. To view raw waveforms, start raw waveform upload as well.")); hint->setWordWrap(true); alignmentLayout->addWidget(hint);
    auto *faults=new QHBoxLayout;waveLayout->addLayout(faults);
    for(const auto &fault:QList<QPair<QString,QString>>{{"missing_cycle",QStringLiteral("模拟单周期丢片")},{"latch_dlia",QStringLiteral("模拟 DLIA 异常锁存")}}) {
        auto *button=new QPushButton(waves);button->setObjectName("fpgaSimulate_"+fault.first);
        label(button,fault.second,fault.first=="missing_cycle"?"Simulate one missing fragment":"Simulate latched DLIA fault");
        button->setProperty("fpgaSimulationControl",true);button->hide();faults->addWidget(button);
        connect(button,&QPushButton::clicked,this,[this,op=fault.first]{simulateOperation({{"op",op}});});
    }
    auto *waveChannels=new QHBoxLayout;waveChannels->setObjectName("fpgaWaveChannels");waveChannels->setSpacing(12);waveLayout->addLayout(waveChannels);
    for(int i=0;i<1;++i) {
        auto *g = card(waves, waveChannels, VaporView::WaterCalibrationUnits::opticalChannel(i),
                       VaporView::WaterCalibrationUnits::opticalChannel(i, true), QStringLiteral("audio-waveform"));
        auto *l = new QVBoxLayout(g);
        auto *frontend=new QGridLayout; l->addLayout(frontend);
        frontend->setVerticalSpacing(4);
        field(frontend,0,"电压系数 / V·code⁻¹","Voltage scale / V per code",QString("fpga%1Scale").arg(i),0,0.000000000001,100,12,[i](const auto &c){return c.frontend[i].voltsPerCode;},[i](auto &c,double v){c.frontend[i].voltsPerCode=v;});
        field(frontend,1,"极性 (+1 / -1)","Polarity (+1 / -1)",QString("fpga%1Polarity").arg(i),0,-1,1,0,[i](const auto &c){return c.frontend[i].polarity;},[i](auto &c,double v){c.frontend[i].polarity=v<0?-1:1;});
        auto *cal=new FpgaCheckBox(g); label(cal,QStringLiteral("已确认本路前端校准"),QStringLiteral("Frontend calibration confirmed")); cal->setObjectName(QString("fpga%1Calibrated").arg(i)); l->addWidget(cal);
        connect(cal,&QCheckBox::toggled,this,[this,i](bool v){config_.frontend[i].calibrated=v;emit configurationChanged(configuration());});
        for(quint16 source : {quint16(0x20+i),quint16(0x30+i)}) {
            auto *summary=new QLabel(g);summary->setObjectName(QString("fpgaWaveSummary%1").arg(source));summary->setWordWrap(true);waveLabels_[source]=summary;l->addWidget(summary);
            auto *plot=new SamplePlot(g);plot->setObjectName(QString("fpgaWavePlot%1").arg(source));plots_[source]=plot;
            if(source>=0x30) {
                auto *pair=new QGridLayout;l->addLayout(pair);
                auto *firstTitle=new QLabel("H1",g);auto *secondTitle=new QLabel("H2",g);
                firstPlotTitles_[source]=firstTitle;secondPlotTitles_[source]=secondTitle;
                auto *second=new SamplePlot(g);second->setObjectName(QString("fpgaWaveSecondPlot%1").arg(source));secondPlots_[source]=second;
                pair->addWidget(firstTitle,0,0);pair->addWidget(plot,1,0);
                pair->addWidget(secondTitle,2,0);pair->addWidget(second,3,0);
                pair->setColumnStretch(0,1);
                auto *iqPanel=new QWidget(g);iqPanels_[source]=iqPanel;l->addWidget(iqPanel);iqPanel->hide();
                auto *iqPair=new QGridLayout(iqPanel);iqPair->setContentsMargins(0,0,0,0);
                for(int component=0;component<2;++component) {
                    auto *title=new QLabel(component==0?"I2":"Q2",iqPanel);iqPair->addWidget(title,0,component);
                    auto *iqPlot=new SamplePlot(iqPanel);iqPlot->setObjectName(QString("fpgaWaveIqPlot%1_%2").arg(source).arg(component));
                    iqPlot->seriesColor = component == 0 ? VaporView::AppThemeColor::PlotSeriesWaveOrange : VaporView::AppThemeColor::PlotSeriesWaveQ2;
                    iqPlots_[source].append(iqPlot);iqPair->addWidget(iqPlot,1,component);iqPair->setColumnStretch(component,1);
                }
            } else l->addWidget(plot);
        }
    }
    waveChannels->setStretch(0,1);
    auto *advanced=tab(QStringLiteral("高级控制"),QStringLiteral("Advanced controls"));auto *advancedLayout=new QVBoxLayout(advanced);
    auto *advancedSensors=card(advanced,advancedLayout,QStringLiteral("传感器参数（断开后编辑，连接时应用）"),QStringLiteral("Sensor parameters (edit offline; apply on connect)"),QStringLiteral("sliders-horizontal"));
    auto *asl=new QVBoxLayout(advancedSensors);auto *sensorChoice=new VaporView::SingleLevelPopupComboBox(advancedSensors);sensorChoice->setObjectName("fpgaAdvancedSensor");asl->addWidget(sensorChoice);
    auto *sensorStack=new QWidget(advancedSensors);sensorStack->setObjectName("fpgaAdvancedSensorStack");asl->addWidget(sensorStack);
    auto *formsLayout=new QVBoxLayout(sensorStack);formsLayout->setContentsMargins(0,0,0,0);QList<QWidget*> sensorForms;
    for(int index=0;index<6;++index) {
        const auto source=sources[index];sensorChoice->addItem(QString::fromLatin1(names[index]),source);
        auto *body=new QWidget(sensorStack);formsLayout->addWidget(body);sensorForms.push_back(body);body->setVisible(index==0);
        auto *grid=new QGridLayout(body);int row=0;
        grid->setContentsMargins(0,0,0,0);
        if(source==0x48) {
            auto* hint=new QLabel(body);hint->setWordWrap(true);
            label(hint,QStringLiteral("TEC103 使用 GPIO TTL 38400 / 8N1，连接 LC0，内部通道为 TC1。温度、输出与参数请使用激光温控页。"),
                QStringLiteral("TEC103 uses LC0 GPIO TTL at 38400 / 8N1, internal TC1. Use Laser temperature for readings, output and parameters."));
            grid->addWidget(hint,row++,0,1,3);
        }
        for(const auto& spec:VaporView::FpgaRemote::sensorParameters())if(spec.source==source && source!=0x48) {
            const int column=3*(row%2);
            auto *title=new QLabel(QString::fromUtf8(spec.label),body);title->setWordWrap(true);grid->addWidget(title,row/2,column);
            auto *input=new QDoubleSpinBox(body);input->setObjectName(QString("fpgaSensorParameter%1").arg(spec.address,4,16,QChar('0')));input->setDecimals(0);input->setRange(spec.minimum,spec.maximum);input->setValue(spec.fallback);input->setKeyboardTracking(false);grid->addWidget(input,row/2,column+1);sensorParameterInputs_[spec.address]=input;
            auto *actual=new QLabel(body);actual->setWordWrap(true);grid->addWidget(actual,row/2,column+2);
            ++row;hardwareLabels_[spec.address]=actual;
            connect(input,&QDoubleSpinBox::valueChanged,this,[this,spec](double value){config_.sensorParameters[spec.source][spec.key]=value;emit configurationChanged(configuration());});
        }
        for(int column : {1,4}) { grid->setColumnStretch(column,2); grid->setColumnStretch(column+1,1); }
    }
    connect(sensorChoice,&QComboBox::currentIndexChanged,sensorStack,[sensorStack,sensorForms](int current) {
        for(int i=0;i<sensorForms.size();++i)sensorForms[i]->setVisible(i==current);
        sensorStack->updateGeometry();
    });
    auto number=[this](QGridLayout *grid,int row,const char *title,const char *name,double low,double high,double value,
                       int decimals=0,const char *englishTitle=nullptr,int column=0) {
        auto *caption=new QLabel(QString::fromUtf8(title),this);caption->setWordWrap(true);grid->addWidget(caption,row,column);
        if (englishTitle) label(caption, QString::fromUtf8(title), QString::fromUtf8(englishTitle));
        auto *spin=new QDoubleSpinBox(this);spin->setObjectName(QString::fromLatin1(name));spin->setRange(low,high);spin->setDecimals(decimals);spin->setValue(value);spin->setKeyboardTracking(false);grid->addWidget(spin,row,column+1);return spin;
    };
    auto operation=[this](QGridLayout *grid,int row,int col,const char *zh,const char *en,const char *name,std::function<QJsonObject()> request) {
        auto *button=new QPushButton(this);label(button,QString::fromUtf8(zh),QString::fromUtf8(en));button->setObjectName(QString::fromLatin1(name));
        grid->addWidget(button,row,col);onlineControls_.append(button);
        button->setFocusPolicy(Qt::TabFocus);
        connect(button,&QPushButton::clicked,this,[this,request] {
            const auto command=request();
            lockOperation();emit operationRequested(command);
        });return button;
    };
    struct ActualField { quint32 address; const char *zh; const char *en; };
    auto compactReadbacks=[&readback](QGridLayout *grid,int row,std::initializer_list<ActualField> fields,int columns=2) {
        auto *values=new QGridLayout;
        grid->addLayout(values,row,0,1,3);
        values->setVerticalSpacing(4);
        values->setHorizontalSpacing(8);
        for(int i=0;i<columns;++i) values->setColumnStretch(2*i+1,1);
        int index=0;
        for(const auto &field:fields) {
            readback(values,index/columns,1+2*(index%columns),1,field.address,QString::fromUtf8(field.zh),QString::fromUtf8(field.en));
            ++index;
        }
    };
    for(int channel=0;channel<1;++channel) {
        auto *featureCard=card(advanced,advancedLayout,VaporView::WaterCalibrationUnits::opticalChannel(channel) + QStringLiteral(" · SOS 滤波 / PPS 扫描"),
            VaporView::WaterCalibrationUnits::opticalChannel(channel,true) + QStringLiteral(" · SOS filter / PPS scan"),QStringLiteral("funnel"));
        auto *grid=new QGridLayout(featureCard);
        auto *hint=new QLabel(featureCard);hint->setWordWrap(true);
        label(hint,QStringLiteral("应用前自动停止采集，完成后请手动开始。SOS 按实际 ADC 输入率设计；普通参数提交保留自定义滤波。等待电平为有符号码，不代表电压。"),
            QStringLiteral("Apply stops acquisition; start it manually afterward. SOS uses the actual ADC input rate and survives ordinary parameter commits. Idle level is a signed code, not volts."));
        grid->addWidget(hint,0,0,1,3);
        const auto name=[channel](const char* key){return QString("fpga%1%2").arg(channel).arg(key);};
        auto *settings=new QGridLayout;grid->addLayout(settings,1,0,1,3);
        auto *order=number(settings,0,"Butterworth 阶数 (2–8)",qPrintable(name("SosOrder")),2,8,4,0,"Butterworth order (2–8)");
        auto *hz=number(settings,0,"SOS 截止频率 / Hz",qPrintable(name("SosHz")),1,499999,1000,0,"SOS cutoff / Hz",2);
        auto *sos=operation(grid,3,0,"应用 SOS 并回读","Apply SOS & verify",qPrintable(name("SosApply")),[channel,order,hz]{
            return QJsonObject{{"op","dlia_sos"},{"channel",channel},{"order",order->value()},{"hz",hz->value()}};
        });
        sos->setProperty("fpgaApiAddress",0x50f0+channel*0x100);sos->setProperty("fpgaApiValue",VaporView::FpgaDliaSos::Api);
        auto *builtin=operation(grid,3,1,"恢复 DLIA 页所选内置滤波","Restore builtin selected on DLIA page",qPrintable(name("SosBuiltin")),[this,channel]{
            return QJsonObject{{"op","dlia_cutoff"},{"channel",channel},{"hz",int(config_.dlia[channel].cutoffHz)}};
        });builtin->setProperty("fpgaExtension",VaporView::FpgaExtensions::DliaCutoff);
        auto *status=new QLabel(featureCard);status->setObjectName(name("SosStatus"));status->setWordWrap(true);grid->addWidget(status,4,0,1,3);
        auto *modeTitle=new QLabel(featureCard);label(modeTitle,QStringLiteral("扫描触发"),QStringLiteral("Scan trigger"));settings->addWidget(modeTitle,1,0);
        auto *mode=new VaporView::SingleLevelPopupComboBox(featureCard);mode->setObjectName(name("TriggerMode"));
        mode->addItem(QStringLiteral("连续扫描"),0);mode->addItem(QStringLiteral("PPS 单次扫描"),1);settings->addWidget(mode,1,1);
        auto *idle=number(settings,1,"等待电平 / signed Q1.31",qPrintable(name("IdleLevel")),-2147483648.0,2147483647.0,0,0,"Idle / signed Q1.31",2);
        auto *trigger=operation(grid,7,0,"应用触发设置","Apply trigger",qPrintable(name("TriggerApply")),[channel,mode,idle]{
            return QJsonObject{{"op","wms_trigger"},{"channel",channel},{"mode",mode->currentData().toInt()},{"idle",idle->value()}};
        });
        auto *snapshot=operation(grid,7,1,"记录一致扫描快照","Record coherent scan snapshot",qPrintable(name("PpsSnapshot")),[channel]{return QJsonObject{{"op","pps_snapshot"},{"channel",channel}};});
        for(auto *button:{trigger,snapshot}) {button->setProperty("fpgaApiAddress",0x2084+channel*0x100);button->setProperty("fpgaApiValue",VaporView::FpgaDliaSos::PpsApi);}
        auto *pps=new QLabel(featureCard);pps->setObjectName(name("PpsStatus"));pps->setWordWrap(true);grid->addWidget(pps,8,0,1,3);
    }
    auto *time=card(common,commonLayout,QStringLiteral("时间同步"),QStringLiteral("Time synchronization"),QStringLiteral("clock-arrow-up"));auto *tg=new QGridLayout(time);
    commonLayout->addStretch();
    auto *syncSettings=new QGridLayout;
    syncSettings->setHorizontalSpacing(8);
    tg->addLayout(syncSettings,0,0,1,3);
    auto *edge=number(syncSettings,0,"同步沿 (0 上升 / 1 下降)","fpgaTimeEdge",0,1,0,0,"Edge (0 rising / 1 falling)");
    auto *timeout=number(syncSettings,0,"同步超时 / ms","fpgaTimeTimeout",1,3600000,2000,0,"Timeout / ms",3);
    operation(syncSettings,0,2,"设置同步沿","Set edge","fpgaTimeSetEdge",[edge]{return QJsonObject{{"op","time"},{"action",3},{"value",edge->value()}};});
    operation(syncSettings,0,5,"设置同步超时","Set timeout","fpgaTimeSetTimeout",[timeout]{return QJsonObject{{"op","time"},{"action",4},{"value",timeout->value()}};});
    operation(tg,2,0,"启用同步","Enable sync","fpgaTimeEnable",[]{return QJsonObject{{"op","time"},{"action",1},{"value",1}};});operation(tg,2,1,"停用同步","Disable sync","fpgaTimeDisable",[]{return QJsonObject{{"op","time"},{"action",1},{"value",0}};});operation(tg,2,2,"重新捕获同步沿","Rearm sync","fpgaTimeRearm",[]{return QJsonObject{{"op","time"},{"action",2},{"value",0}};});
    calibrationStatus_=new QLabel(time);calibrationStatus_->setObjectName("fpgaPpsCalibrationStatus");calibrationStatus_->setWordWrap(true);tg->addWidget(calibrationStatus_,3,0,1,3);
    compactReadbacks(tg,4,{{0x1004,"同步开关","Sync"},{0x1060,"PPS 信号","PPS signal"},{0x100c,"历史告警","Latched faults"},
        {0x1024,"触发沿","Active edge"},{0x1048,"实测周期","Period"},{0x1064,"累计拒收","Rejected"},
        {0x1028,"超时设置","Timeout"},{0x1068,"相比 1 秒","vs 1 s"},{0x104c,"脉冲序号","Pulse no."},
        {0x1050,"板端时刻","Board time"},{0x1008,"周期校验","Qualification"},{0x1040,"串口时间","Serial time"}},3);
    // Snapshot only named form editors in this page, including collapsed parameter groups.
    auto addDefaults = [this](QVBoxLayout *layout, const QString &pageName, QBoxLayout *toolbar = nullptr) {
        auto *page = layout->parentWidget();
        QList<QPair<QWidget *, QByteArray>> editors;
        for (auto *widget : page->findChildren<QWidget *>()) {
            // This live preference changes polling immediately, even without Apply.
            if (widget == tec103PollHz_ || !widget->objectName().startsWith("fpga")) continue;
            if (qobject_cast<QDoubleSpinBox *>(widget)) editors.append({widget, "value"});
            else if (qobject_cast<QCheckBox *>(widget)) editors.append({widget, "checked"});
            else if (qobject_cast<QComboBox *>(widget)) editors.append({widget, "currentIndex"});
        }
        auto *actions = new QHBoxLayout;
        auto *save = new QPushButton(page);
        auto *restore = new QPushButton(page);
        save->setObjectName("fpgaSaveDefaults" + pageName);
        restore->setObjectName("fpgaRestoreDefaults" + pageName);
        label(save, QStringLiteral("保存为默认参数"), QStringLiteral("Save as defaults"));
        label(restore, QStringLiteral("恢复本页默认参数"), QStringLiteral("Restore page defaults"));
        save->setToolTip(text("在线保存全板已生效参数及本机预设。离线只保存本机预设。","Online: save active board settings and local preset. Offline: save local preset."));
        restore->setToolTip(text("只回填本机保存的本页参数，不写入设备，不停止采集。","Load this page’s local preset without writing to the device or stopping acquisition."));
        actions->addWidget(save);
        actions->addWidget(restore);
        actions->addStretch();
        if (toolbar) toolbar->insertLayout(0, actions, 1);
        else layout->insertLayout(0, actions);
        const QString key = "Fpga/pageDefaults/" + pageName;
        restore->setEnabled(VaporView::applicationConfigSettings().contains(key));
        connect(save, &QPushButton::clicked, this, [=] {
            auto saveLocal = [this,key,pageName,editors,restore] {
                QVariantMap values;
                for (const auto &[widget, property] : editors)
                    values.insert(widget->objectName(), widget->property(property));
                if (pageName == "Wms") {
                    // The three voltage editors display fewer digits than the FPGA codes.
                    const auto config = configuration();
                    for (int i = 0; i < 1; ++i) {
                        const auto &w = config.wms[i];
                        values.insert(QString("codes%1").arg(i), QVariantList{w.scanAmplitude, w.sineAmplitude, w.bias});
                    }
                }
                auto settings=VaporView::applicationConfigSettings();
                VaporView::setPersistentSetting(settings,key,values);
                if(connected_) {
                    QJsonObject actual=configuration().toJson();
                    QJsonArray filters;
                    for(int ch=0;ch<1;++ch) {
                        const auto d=0x5000u+ch*0x100;
                        filters.append(QJsonObject{{"profile",double(hardwareValues_.value(d+0x24))},
                            {"order",int(hardwareValues_.value(d+0x64))},{"cutoffHz",double(hardwareValues_.value(
                                (hardwareValues_.value(d+0x24)&0x80000000u)?d+0xec:d+0x5c))}});
                    }
                    actual["activeFilters"]=filters;
                    VaporView::setPersistentSetting(settings,QStringLiteral("Fpga/deviceDefaultReadback"),QJsonDocument(actual).toJson(QJsonDocument::Compact));
                }
                settings.sync();
                restore->setEnabled(settings.contains(key));
                if(settings.status()!=QSettings::NoError)status_->setText(text("本机默认参数写入失败","Local default settings write failed"));
            };
            if(!connected_) {saveLocal();return;}
            if(!ready_ || busy_ || defaultRequestPending_)return;
            if(hardwareValues_.value(VaporView::FpgaParameterStorage::ApiAddress)!=VaporView::FpgaParameterStorage::Api) {
                status_->setText(text("当前固件不支持设备默认参数。","Firmware does not support device defaults."));return;
            }
            pendingDefaultSave_=saveLocal;defaultRequestPending_=true;
            emit operationRequested({{"op","save_device_defaults"}});
        });
        connect(restore, &QPushButton::clicked, this, [=] {
            if (defaultRequestPending_) return;
            const auto values = VaporView::applicationConfigSettings().value(key).toMap();
            if (values.isEmpty()) return;
            // Keep connected edits in the form until an explicit action consumes them.
            QSignalBlocker block(this);
            if (pageName == "Wms") {
                for (int i = 0; i < 1; ++i) {
                    const auto codes = values.value(QString("codes%1").arg(i)).toList();
                    if (codes.size() != 3) continue;
                    auto &w = config_.wms[i];
                    w.scanAmplitude = codes[0].toInt();
                    w.sineAmplitude = codes[1].toInt();
                    w.bias = codes[2].toInt();
                }
            }
            for (const auto &[widget, property] : editors) {
                const auto it = values.constFind(widget->objectName());
                if (it != values.cend()) widget->setProperty(property, it.value());
            }
            block.unblock();
            if (!connected_) emit configurationChanged(configuration());
            status_->setText(text("已回填本页默认参数，未写入设备。", "Page defaults loaded. No device settings written."));
        });
    };
    auto *lc=card(advanced,advancedLayout,QStringLiteral("LC0 UART 状态"),QStringLiteral("LC UART status"),QStringLiteral("cable"));auto *lcGrid=new QGridLayout(lc);
    lcStatus_=new QLabel(lc);lcStatus_->setObjectName("fpgaLcStatus");lcStatus_->setWordWrap(true);lcGrid->addWidget(lcStatus_,0,0,1,3);
    const double savedHz = VaporView::applicationConfigSettings().value(kTec103PollHzSetting, 1.0).toDouble();
    tec103PollHz_ = number(lcGrid, 1, "TEC103 本地动态温度频率", "fpgaTec103PollHz", 0.1, 10.0,
                           savedHz >= 0.1 && savedHz <= 10.0 ? savedHz : 1.0, 1, "Local TEC103 temperature rate");
    tec103PollHz_->setSuffix(QStringLiteral(" Hz"));
    tec103PollHz_->setSingleStep(0.1);
    connect(tec103PollHz_, &QDoubleSpinBox::valueChanged, this, [](double hz) {
        auto settings = VaporView::applicationConfigSettings();
        VaporView::setPersistentSetting(settings, kTec103PollHzSetting, hz);
    });
    compactReadbacks(lcGrid,2,{{0x6800,"LC0 模块 ID","LC0 module ID"},{0x6808,"LC0 UART 状态","LC0 UART status"},{0x6828,"LC0 完成发送字节数","LC0 transmitted byte count"},{0x682c,"LC0 接收字节数","LC0 received byte count"}});
    auto *maintenance=card(advanced,advancedLayout,QStringLiteral("上传与看门狗"),QStringLiteral("Upload and watchdog"),QStringLiteral("wrench"));auto *maintenanceGrid=new QGridLayout(maintenance);
    auto *watchdog=number(maintenanceGrid,5,"看门狗超时 / ms (0 关闭，启用至少 30000)","fpgaWatchdogTimeout",0,3600000,0);operation(maintenanceGrid,5,2,"设置看门狗","Set watchdog","fpgaWatchdogSet",[watchdog]{return QJsonObject{{"op","watchdog"},{"value",watchdog->value()}};});
    auto *arbiter=number(maintenanceGrid,6,"仲裁模式 (0 优先级 / 1 轮转)","fpgaArbiter",0,1,0);auto *highWater=number(maintenanceGrid,7,"上传高水位 / 字节","fpgaHighWater",1,4294967295.0,4096);auto *burst=number(maintenanceGrid,8,"高优先级突发上限","fpgaHighBurst",1,65535,8);operation(maintenanceGrid,8,2,"应用上传参数","Apply stream settings","fpgaStreamConfigure",[=]{return QJsonObject{{"op","stream_config"},{"mode",arbiter->value()},{"high_water",highWater->value()},{"burst",burst->value()}};});
    compactReadbacks(maintenanceGrid,9,{{0x0040,"当前看门狗超时","Actual watchdog timeout"},{0x6134,"HC2A 探头报警字节","HC2A probe alarm byte"},{0x6140,"HC2A 最近解析报警","HC2A latest parsed alarm"},
        {0x6144,"HC2A 成功记录数","HC2A valid record count"},{0x6148,"HC2A 格式错误数","HC2A format error count"},{0x614c,"HC2A HCD2 诊断签名","HC2A HCD2 signature"},{0x615c,"HC2A 最近失败原因","HC2A latest failure reason"},{0x7010,"当前仲裁模式","Actual arbitration mode"},
        {0x7018,"当前高水位","Actual high-water mark"},{0x7034,"当前突发上限","Actual burst limit"}});
    advancedLayout->addStretch();
    addDefaults(waveLayout, "Sampling");
    addDefaults(commonLayout, "Common");
    addDefaults(wmsLayout, "Wms", wmsToolbar);
    addDefaults(dliaLayout, "Dlia", dliaToolbar);
    addDefaults(sensorLayout, "Sensors");
    addDefaults(advancedLayout, "Advanced");
    hint->setProperty("fpgaSecondaryText",true); waveHint->setProperty("fpgaSecondaryText",true);
    status_->setProperty("fpgaSecondaryText",true);
    for (auto *body : findChildren<QWidget*>(QStringLiteral("fpgaCardBody"))) {
        body->layout()->setContentsMargins(12,10,12,12); body->layout()->setSpacing(8);
    }
    sensorGrid->setVerticalSpacing(4);
    tg->setVerticalSpacing(4);
    sl->setVerticalSpacing(4);
    for (auto *body : {capture,alignment}) body->layout()->setSpacing(4);
    for(auto *body : {capture,alignment,shared,time}) body->layout()->setContentsMargins(12,7,12,7);
    for(auto *row : {wmsChannels,dliaChannels,waveChannels}) {
        for(int i=0;i<row->count();++i) {
            auto *body=row->itemAt(i)->widget()->findChild<QWidget*>("fpgaCardBody");
            body->layout()->setSpacing(4);
            body->layout()->setContentsMargins(12,8,12,8);
        }
    }
    for (auto *body : {waves,common,parameters,sensors,advanced}) {
        body->layout()->setProperty("fpgaCardOuterMargins",true);
        body->layout()->setContentsMargins(18,12,5,8); body->layout()->setSpacing(12);
    }
    for (auto *button : findChildren<QPushButton*>()) button->setFocusPolicy(Qt::TabFocus);
    for (auto *button : {disconnect_,refresh_}) button->setProperty("fpgaSecondaryAction",true);
    for (const char *name : {"fpgaAcquisitionStop","fpgaRawStop"}) findChild<QPushButton*>(QString::fromLatin1(name))->setProperty("fpgaSecondaryAction",true);
    setConfiguration(config_);setExtensions(0); setLanguage(false);setTheme(false); setConnectionState(false,false);
    auto *freshnessTimer = new QTimer(this);
    freshnessTimer->setInterval(1000);
    connect(freshnessTimer, &QTimer::timeout, this, [this] {
        if (!connected_) return;
        const auto now = measurementClock_.elapsed();
        const QScopedValueRollback rendering(rerendering_, true);
        for (auto it = readingTimes_.cbegin(); it != readingTimes_.cend(); ++it)
            if (now-it.value() >= 4000 && !historicalReadings_.contains(it.key())) {
                historicalReadings_.insert(it.key());
                updateSensor(latestReadings_.value(it.key()));
            }
        QVector<quint16> staleWaves;
        for (auto it = waveTimes_.cbegin(); it != waveTimes_.cend(); ++it)
            if (now-it.value() >= qMax(4000, latestWaves_[it.key()].previewIntervalMs * 2)) staleWaves.append(it.key());
        for (const quint16 source : staleWaves) {
            clearWaveformDisplay(source, "无实时波形 · 数据停止更新", "No live waveform · data stopped");
        }
    });
    freshnessTimer->start();
}

FpgaControlConfig FpgaControlPage::configuration() const {
    auto c=config_; for(const auto &f:fields_)f.write(c,f.input->value());
    c.backend=backend_->currentData().toString();c.pressureSource=0x40; c.recordSensors=true;c.recordDlia=true;c.recordRaw=false;return c;
}
void FpgaControlPage::setConfiguration(const FpgaControlConfig &inputConfig) {
    config_=FpgaControlConfig::fromJson(inputConfig.toJson());
    const auto &c=config_;
    const QSignalBlocker navigationBlock(navigationDevice_);
    navigationDevice_->setCurrentIndex(c.sensorParameters.value(0x42).value("navigationDevice").toInt(1));
    if(auto *cutoff=cutoff_[0]) {const QSignalBlocker block(cutoff);cutoff->setCurrentIndex(cutoff->findData(c.dlia[0].cutoffHz));}
    for(const auto& spec:VaporView::FpgaRemote::sensorParameters())if(auto *input=sensorParameterInputs_.value(spec.address)){const QSignalBlocker block(input);input->setValue(c.sensorParameters.value(spec.source).value(spec.key).toDouble(hardwareValues_.value(spec.address,spec.fallback)));}
    for(const auto &f:fields_){const QSignalBlocker block(f.input);f.input->setValue(f.read(c));}
    if (backend_->currentData().toString() != QLatin1String(VaporView::Ground::Devices::FpgaVirtualTcpBackend)) {
        const QSignalBlocker block(backend_);
        backend_->setCurrentIndex(backend_->findData(c.backend));
    }
    if(auto *cal=findChild<QCheckBox*>("fpga0Calibrated")){const QSignalBlocker b(cal);cal->setChecked(c.frontend[0].calibrated);}
    updateActions();
}
void FpgaControlPage::lockOperation(){busy_=true;updateActions();}
void FpgaControlPage::finishMotorOperation(const QJsonObject&, bool) {}
void FpgaControlPage::updateActions(){
    const bool legacyBtDraft = hardwareValues_.value(0x6200)==0x00420101
        && config_.sensorParameters.value(0x42).value("navigationDevice").toInt()==1;
    navigationDevice_->setEnabled(!busy_ && (!connected_ || ((hardwareValues_.contains(0x6280) || legacyBtDraft)
        && !(hardwareValues_.value(0x6204)&1))));
    for(const auto& spec:VaporView::FpgaRemote::sensorParameters())if(auto *input=sensorParameterInputs_.value(spec.address))input->setEnabled(!busy_ && (!connected_ || (hardwareValues_.contains(0x6004+(spec.source-0x40)*0x100) && !(hardwareValues_.value(0x6004+(spec.source-0x40)*0x100)&1))));
    const auto backend = backend_->currentData().toString();
    const bool virtualTcp = backend == QLatin1String(VaporView::Ground::Devices::FpgaVirtualTcpBackend);
    locator_->setToolTip(locator_->currentText()+"\n"+(virtualTcp
        ? text("虚拟 FPGA 的本机回环端点。", "Local loopback endpoint for the virtual FPGA.")
        : backend == QStringLiteral("simulator")
        ?text("本地 VLP1 协议模拟器，不打开实体 USB。","Local VLP1 protocol simulator; no physical USB access.")
        :text("选择 GP01 FX3（04B4:00F1），插拔后点击刷新设备。连接时核验固件身份。","Select GP01 FX3 (04B4:00F1); refresh after plugging/unplugging. Firmware identity is verified on connect.")));
    auto selected=locator_->currentData(Qt::UserRole+1).toJsonObject();
    const auto devices=usbDiscovery_.value("devices").toArray();
    if(locator_->currentIndex()==0 && devices.size()==1) selected=devices.first().toObject();
    const bool usable=property("fpgaUiTestMode").toBool() || ((!usbRemote_||backend!="simulator")&&selected.value("available").toBool()&&!selected.value("locator").toString().isEmpty()
        &&(backend=="auto"||backend==selected.value("backend").toString())&&usbDiscovery_.value("error").toString().isEmpty());
    connect_->setEnabled(!connected_&&!busy_&&!usbDiscovering_&&usbHostAvailable_&&usable);
    locator_->setEnabled(!connected_&&!busy_&&!usbDiscovering_&&usbHostAvailable_);
    backend_->setEnabled(!virtualTcp && !connected_ && !busy_ && !usbDiscovering_);
    restoreWms_->setEnabled(!busy_);
    discover_->setEnabled(!busy_&&!usbDiscovering_&&usbHostAvailable_);
    disconnect_->setEnabled(connected_&&!busy_);for(auto *w:onlineControls_) {
        const quint32 bit=w->property("fpgaExtension").toUInt();
        const auto apiAddress=w->property("fpgaApiAddress").toUInt();
        const bool api=!apiAddress || hardwareValues_.value(apiAddress)==w->property("fpgaApiValue").toUInt();
        const bool tec103=!w->property("tec103BridgeControl").toBool()
            || (hardwareValues_.value(0x6800)==0x00480100);
        w->setEnabled(ready_&&!busy_&&(!bit || (extensions_&bit))&&tec103&&api);
    }refresh_->setEnabled(connected_&&!busy_);
}
void FpgaControlPage::updateCaptureStatus(){
    if(!captureStatus_)return;
    if(!connected_) {
        captureStatus_->setText(text("采集状态：未连接","Capture: offline"));
        captureStatus_->setToolTip(captureStatus_->text());
        return;
    }
    bool acquiring=true;
    for(quint32 control:{0x4004u,0x5004u})
        acquiring &= hardwareValues_.contains(control) && (hardwareValues_.value(control)&1);
    const bool raw=rawEnabled_.value(0x20,false);
    const auto dacState = [this](quint32 base) {
        if (!ready_ || !hardwareValues_.contains(base+4) || !hardwareValues_.contains(base+8))
            return text("等待读回", "awaiting readback");
        const quint32 status = hardwareValues_.value(base+8);
        if (status & 0x80) return text("故障", "fault");
        if (!(hardwareValues_.value(base+4) & 1)) return text("已关闭", "off");
        if (!hardwareValues_.contains(4)) return text("已开启，就绪未知", "on, readiness unknown");
        const bool operational = (hardwareValues_.value(4) & 1) && (status & 7) == 3;
        return operational ? text("已开启并就绪", "on and ready") : text("已开启，未就绪", "on, not ready");
    };
    captureStatus_->setText(text("H1/H2：%1 · 原始波形：%2\nDAC0（1368 nm 原位）：%3", "H1/H2: %1 · Raw waveform: %2\nDAC0 (1368 nm in-situ): %3")
        .arg(acquiring?text("运行中","running"):text("已停止","stopped"))
        .arg(raw?text("上传中","uploading"):text("已停止","stopped")).arg(dacState(0x3000)));
    captureStatus_->setToolTip(captureStatus_->text());
}
void FpgaControlPage::setExtensions(quint32 bits) {
    extensions_=bits & ~(VaporView::FpgaExtensions::Ai8Scan | VaporView::FpgaExtensions::Ai8Parameters | VaporView::FpgaExtensions::Rd105);
    updateActions();
}
void FpgaControlPage::setTemperatureConnectionState(bool connected,const QString& detail,bool identifying)
{
    setProperty("tec103Connected",connected);
    setProperty("tec103Identifying",identifying);
    setProperty("tec103ConnectionDetail",detail);
    if(auto* label=sensorLabels_.value(0x48)) {
        label->setText((connected?text("TEC103 已连接","TEC103 connected")
            :identifying ? text("TEC103 连接中","Connecting TEC103") : text("TEC103 未连接","TEC103 disconnected"))+(detail.isEmpty()?QString():QStringLiteral(" · ")+detail));
        label->setToolTip(label->text());
    }
}
void FpgaControlPage::showEvent(QShowEvent *event){
    QWidget::showEvent(event);
    if(usbHostAvailable_&&!usbDiscovering_&&!busy_&&!connected_)requestUsbDiscovery();
}
void FpgaControlPage::requestUsbDiscovery(){
    if(!usbHostAvailable_||usbDiscovering_||busy_)return;
    ++usbDiscoveryGeneration_;usbDiscovering_=true;
    discoveryStatus_->setText(text("正在查找…","Searching…"));discoveryStatus_->setToolTip(discoveryStatus_->text());updateActions();emit discoverDevicesRequested();
}
void FpgaControlPage::setVirtualTcpMode()
{
    const QSignalBlocker blocker(backend_);
    backend_->addItem(QStringLiteral("Virtual TCP"), QString::fromLatin1(VaporView::Ground::Devices::FpgaVirtualTcpBackend));
    backend_->setCurrentIndex(backend_->count() - 1);
    rebuildUsbDevices();
}

void FpgaControlPage::bindLocalTec103Polling(VaporView::Ground::Devices::FpgaDeviceController *controller)
{
    connect(tec103PollHz_, &QDoubleSpinBox::valueChanged, controller,
            &VaporView::Ground::Devices::FpgaDeviceController::setTec103PollHz);
    QMetaObject::invokeMethod(controller, [controller, hz = tec103PollHz_->value()] {
        controller->setTec103PollHz(hz);
    }, Qt::QueuedConnection);
}

void FpgaControlPage::setUsbDiscoveryHost(bool remote,bool available){
    if(usbRemote_==remote&&usbHostAvailable_==available)return;
    tec103PollHz_->setEnabled(!remote);
    usbRemote_=remote;usbHostAvailable_=available;usbDiscovering_=false;++usbDiscoveryGeneration_;usbDiscovery_={};
    if(auto *model=qobject_cast<QStandardItemModel*>(backend_->model()))
        model->item(backend_->findData(QStringLiteral("simulator")))->setEnabled(!remote);
    rebuildUsbDevices();
    if(isVisible()&&available&&!busy_)requestUsbDiscovery();
}
void FpgaControlPage::setUsbDiscoveryResult(const QJsonObject &result){
    usbDiscovery_=result;usbDiscovering_=false;rebuildUsbDevices();
}
void FpgaControlPage::rebuildUsbDevices(){
    const auto previous=locator_->currentData().toString();
    const QSignalBlocker block(locator_);locator_->clear();
    locator_->addItem(text("自动选择唯一 GP01 设备","Auto-select sole GP01"),QString());
    const auto devices=usbDiscovery_.value("devices").toArray();
    for(const auto &value:devices){
        const auto device=value.toObject();
        QString title=device.value("label").toString()+" · "+device.value("driver").toString();
        if(!device.value("available").toBool())title+=text("（驱动后端不可用）"," (driver backend unavailable)");
        locator_->addItem(title,device.value("locator").toString());
        const int index=locator_->count()-1;locator_->setItemData(index,device,Qt::UserRole+1);
        locator_->setItemData(index,title+"\n"+device.value("locator").toString(),Qt::ToolTipRole);
    }
    int index=previous.isEmpty()?-1:locator_->findData(previous);
    if(index<0)index=devices.size()==1?1:0;
    locator_->setCurrentIndex(index);
    const bool simulated=backend_->currentData().toString()==QStringLiteral("simulator");
    const bool virtualTcp = backend_->currentData().toString() == QLatin1String(VaporView::Ground::Devices::FpgaVirtualTcpBackend);
    const QString host = virtualTcp ? text("虚拟 FPGA TCP", "Virtual FPGA TCP")
        : text(simulated?"本地模拟器":usbRemote_?"天空端 USB":"本机 USB",
               simulated?"Local simulator":usbRemote_?"Sky USB":"Local USB");
    const auto error=usbDiscovery_.value("error").toString();
    discoveryStatus_->setText(!usbHostAvailable_?text("请先连接 SkyCore","Connect SkyCore")
        :!error.isEmpty()?host+" · "+error:!usbDiscovery_.contains("devices")?host+text(" · 等待枚举"," · Awaiting discovery")
        :devices.isEmpty()?host+text(" · 未发现 04B4:00F1"," · No 04B4:00F1 found")
        :host+text(" · %1 台设备"," · %1 device(s)").arg(devices.size()));
    discoveryStatus_->setToolTip(discoveryStatus_->text());
    updateActions();
}
void FpgaControlPage::setTransportConnected(bool connected){
    if (connected_ == connected) return;
    const bool lost=connected_&&!connected;connected_=connected;
    if (!connected_ && ready_) { ready_ = false; emit readyChanged(); }
    if(lost){
        setManagementState({});
        for(auto it=latestReadings_.cbegin();it!=latestReadings_.cend();++it)historicalReadings_.insert(it.key());
        rawEnabled_.clear();
        for (quint32 address : {0x3004u,0x3008u}) hardwareValues_.remove(address);
        const auto sources = plots_.keys();
        for(const quint16 source : sources) {
            clearWaveformDisplay(source, "无实时波形 · FPGA 连接已断开", "No live waveform · FPGA disconnected");
        }
        for (auto *l : hardwareLabels_) {
            if (l->property("historicalReadback").toBool() || l->text() == QStringLiteral("—")) continue;
            l->setText(text("历史值 · ","Historical · ") + l->text());
            l->setProperty("historicalReadback", true);
        }
    }
    refreshMeasurements();setConnectionState(ready_,busy_,connectionDetail_);
}
void FpgaControlPage::setConnectionState(bool ready,bool busy,const QString &detail){
    const bool changed = ready_ != ready;
    const bool lost=ready_&&!ready;ready_=ready;if(ready_)connected_=true;busy_=busy;connectionDetail_=detail;
    if (changed) emit readyChanged();
    if (!ready_) {
        pairingMatches_=0;pairingResidualUs_=0;
        if (lost || !connected_) {
            for (quint32 a=0x1000;a<=0x1068;a+=4) hardwareValues_.remove(a);
        }
    }
    updatePpsStatus();
    status_->setText(ready?text("已连接","Connected"):connected_?text("已连接未就绪 · 禁止写操作","Connected, not ready · Writes disabled"):text("离线","Offline"));
    if (backend_->currentData().toString() == QLatin1String(VaporView::Ground::Devices::FpgaVirtualTcpBackend))
        status_->setText(text("虚拟 FPGA TCP · ", "Virtual FPGA TCP · ") + status_->text());
    if(!usbRemote_&&backend_->currentData().toString()==QStringLiteral("simulator"))
        status_->setText(text("协议模拟 · ","Protocol simulation · ")+status_->text());
    status_->setText(status_->text()+(busy?text(" · 正在处理"," · Working"):QString())+(detail.isEmpty()?QString():" · "+detail));
    if(ready && hardwareValues_.value(VaporView::FpgaParameterStorage::ApiAddress)==VaporView::FpgaParameterStorage::Api) {
        const auto state=hardwareValues_.value(VaporView::FpgaParameterStorage::Status);
        status_->setText(status_->text()+text(" · 本次上电："," · Boot: ")+((state&8)?text("参数存储异常","storage error"):
            ((state>>4)&3)==1?text("上次参数","last settings"):((state>>4)&3)==2?text("用户默认","user defaults"):text("出厂参数","factory settings")));
    }
    status_->setToolTip(status_->text());
    updateCaptureStatus();
    if(lost){
        for(auto it=latestReadings_.cbegin();it!=latestReadings_.cend();++it)historicalReadings_.insert(it.key());
        const auto sources = plots_.keys();
        for(const quint16 source : sources) {
            clearWaveformDisplay(source, "无实时波形 · FPGA 未就绪", "No live waveform · FPGA not ready");
        }
        refreshMeasurements();
    }
    updateActions();
}
bool FpgaControlPage::linkDacsOnStart() const
{
    return linkDacs_->isChecked();
}

void FpgaControlPage::finishDeviceDefaults(const QJsonObject& result) {
    defaultRequestPending_=false;
    auto save=std::exchange(pendingDefaultSave_,{});
    if(!result.value("ok").toBool() || !result.value("verified").toBool()) {
        status_->setText(text("设备默认参数未确认 · ","Device defaults unconfirmed · ")+result.value("detail").toString());return;
    }
    status_->setText(save ? text("设备默认参数已校验并保存","Device defaults verified and saved") : text("设备默认参数已恢复","Device defaults restored"));
    if(save)save();
}

void FpgaControlPage::setUtcPairingProgress(int matches,qint64 residualUs)
{
    pairingMatches_=matches;
    pairingResidualUs_=residualUs;
    updatePpsStatus();
}

QString FpgaControlPage::ppsFaults(quint32 errors) const
{
    QStringList faults;
    if (errors&1) faults<<text("超时","Timeout");
    if (errors&32) faults<<text("时钟故障","Clock fault");
    if (errors&~33u) faults<<text("其他错误","Other fault");
    return faults.isEmpty() ? text("无","None") : faults.join(" / ");
}

void FpgaControlPage::updatePpsStatus()
{
    const auto& v=hardwareValues_;
    const auto status=v.value(0x1060);
    const bool available=ready_ && v.contains(0x1060);
    const bool enabled=v.value(0x1004)&1, recent=enabled && (status&4), serial=status&8;
    const bool qualified=recent && (status&1);
    const quint32 period=v.value(0x1048), nominal=v.value(0x1068);
    const quint64 tick=(quint64(v.value(0x1054))<<32)|v.value(0x1050);
    const quint64 utc=(quint64(v.value(0x105c))<<32)|v.value(0x1058);
    const bool anchored=qualified && serial && (status&2) && v.contains(0x1058) && v.contains(0x105c)
        && utc>=946684800000000ULL && utc<=0xffffffffULL*1000000 && utc%1000000==0;
    const auto raw=[&v](quint32 a) {return QStringLiteral("0x%1: 0x%2").arg(a,4,16,QChar('0')).arg(v.value(a),8,16,QChar('0'));};
    const auto field=[&](quint32 a,const QString& value) {
        auto* label=hardwareLabels_.value(a);
        label->setText(available && v.contains(a) ? value : QStringLiteral("—"));
        label->setToolTip(available && v.contains(a) ? raw(a) : QString());
    };
    field(0x1004,enabled ? text("已启用","Enabled") : text("已停用","Disabled"));
    field(0x1060,!enabled ? text("停用","Off") : recent ? text("已收到","Present") : text("无近期脉冲","No pulse"));
    field(0x100c,ppsFaults(v.value(0x100c)));
    const bool measured=qualified && period && nominal;
    field(0x1048,measured ? QString::number(double(period)/nominal,'f',8)+" s" : "—");
    const double deviation=measured ? (double(period)/nominal-1)*1e6 : 0;
    field(0x1068,!measured ? QStringLiteral("—") : period==nominal ? text("无偏差","On target") :
        (period<nominal ? text("短 %1 µs","%1 µs short") : text("长 %1 µs","%1 µs long")).arg(std::abs(deviation),0,'f',2));
    if (available && measured) hardwareLabels_.value(0x1068)->setToolTip(
        QString::number(deviation,'f',2)+" ppm · "+raw(0x1048)+" / "+raw(0x1068));
    field(0x1040,serial ? text("已更新","Fresh") : text("无有效时间","Unavailable"));
    field(0x104c,QString::number(v.value(0x104c)));
    field(0x1064,text("%1 次","%1").arg(v.value(0x1064)));
    field(0x1024,v.value(0x1024) ? text("下降沿","Falling") : text("上升沿","Rising"));
    field(0x1028,QString::number(v.value(0x1028))+" ms");
    field(0x1050,recent && nominal && v.contains(0x1054) ? QString::number(double(tick)/nominal,'f',3)+" s" : "—");
    field(0x1008,qualified ? text("1 Hz 合格","1 Hz OK") : text("连续 %1/3","%1/3 good").arg((status>>8)&3));
    QString state;
    if (!available) state=text("等待读取同步状态","Waiting for sync status");
    else if (!enabled) state=text("同步已停用","Sync disabled");
    else if (!recent) state=text("等待 PPS，请检查信号和触发沿","Waiting for PPS; check signal and edge");
    else if (!qualified) state=text("等待连续 3 个合格的 1 秒周期","Waiting for 3 consecutive one-second intervals");
    else if (!serial) state=text("PPS 周期合格，等待串口时间","PPS qualified; waiting for serial time");
    else if (anchored) state=text("最近脉冲 · UTC %1  已锚定（绝对精度未验证）","Last pulse · UTC %1  Anchored (absolute accuracy unverified)")
        .arg(QDateTime::fromSecsSinceEpoch(qint64(utc/1000000),QTimeZone::UTC).toString("yyyy-MM-dd HH:mm:ss"));
    else if (v.value(0x6280)) state=text("自动锚定仅支持 EPSILON","Auto-anchor requires EPSILON");
    else if (std::abs(pairingResidualUs_)>100000) state=text("报文与整秒相差 %1 ms，暂不锚定","Serial offset %1 ms; anchoring suspended")
        .arg(std::abs(pairingResidualUs_)/1000.0,0,'f',2);
    else if (pairingMatches_) state=text("自动配对 %1/3 · 报文偏差 %2 ms","Pairing %1/3 · Serial residual %2 ms")
        .arg(pairingMatches_).arg(pairingResidualUs_/1000.0,0,'f',2);
    else state=text("PPS 周期合格，等待匹配 EPSILON 时间","PPS qualified; waiting for EPSILON time");
    calibrationStatus_->setText(anchored && available ? state : state+text(" · UTC 未确认"," · UTC unconfirmed"));
    calibrationStatus_->setToolTip(available ? text("周期和捕获时刻按 FPGA 标称频率换算；捕获时刻从板端计时起点算起。串口延时和 PPS 相位需独立验证。",
        "Period and time since FPGA clock start use the nominal rate. Verify serial delay and PPS phase separately.")+
        "\n"+raw(0x1060)+"  "+raw(0x1054)+"  "+raw(0x1050)+"\n"+raw(0x105c)+"  "+raw(0x1058) : QString());
}

void FpgaControlPage::setHardwareValues(const QMap<quint32,quint32> &v){
    if(v.contains(0x6280) && v.value(0x6280)<=1 && (v.value(0x6204)&1)) {
        config_.sensorParameters[0x42]["navigationDevice"]=int(v.value(0x6280));
        const QSignalBlocker block(navigationDevice_);
        navigationDevice_->setCurrentIndex(v.value(0x6280));
    }
    using namespace VaporView::FpgaParameterStorage;
    const bool deviceConfig=v.value(ApiAddress)==Api && v.contains(Command) &&
        (hardwareValues_.value(ApiAddress)!=Api || hardwareValues_.value(Command)!=v.value(Command));
    const auto previousValues = hardwareValues_;
    hardwareValues_=v;
    hardwareValues_.removeIf([](QMap<quint32,quint32>::iterator it){ return VaporView::FpgaExtensions::retiredRegister(it.key()); });
    using namespace VaporView::FpgaRates;
    const bool serial=v.value(0x3000)==dacId(0,6);
    for(int ch=0;ch<1;++ch) {
        auto limit=[&](const QString& suffix,quint32 maximum) {
            auto *input=findChild<QDoubleSpinBox*>(QStringLiteral("fpga%1").arg(ch)+suffix);
            if(!input)return;
            const QSignalBlocker block(input);
            input->setMaximum(qMax(input->value(),double(maximum)));
        };
        limit("DacSpi",serial?SpiSerialRequest:SpiDdrRequest);
        limit("Update",serial?SerialCapacity:DdrCapacity);
    }
    if(deviceConfig) {
        auto next=configuration();
        auto read=[&](quint32 address,auto& dest){if(v.contains(address)) dest=static_cast<std::remove_reference_t<decltype(dest)>>(v.value(address));};
        read(0x4010,next.adcRateHz);read(0x4030,next.adcCnvTicks);read(0x4034,next.adcBusyTimeoutTicks);
        for(int ch=0;ch<1;++ch) {
            const quint32 offset=ch*0x100,w=0x2000+offset,d=0x5000+offset,a=0x3000+offset;
            auto& wave=next.wms[ch];auto& lockin=next.dlia[ch];auto& dac=next.dac[ch];
            read(0x401c+offset,next.adcExpectedPoints[ch]);read(w+0x10,wave.scanMilliHz);read(w+0x14,wave.scanAmplitude);
            read(w+0x18,wave.bias);read(w+0x1c,wave.sineMilliHz);read(w+0x20,wave.sineAmplitude);read(w+0x24,wave.phase);
            read(w+0x28,wave.updateRateHz);read(w+0x40,wave.phaseMode);
            read(d+0x10,lockin.referenceMilliHz);read(d+0x14,lockin.phase1);read(d+0x18,lockin.phase2);read(d+0x1c,lockin.outputRateHz);
            read(d+0x20,lockin.mode);read(d+0x40,lockin.fragmentPoints);read(d+0x5c,lockin.cutoffHz);
            read(a+0x10,dac.deviceCtrl);read(a+0x14,dac.clearCode);read(a+0x18,dac.minCode);read(a+0x1c,dac.maxCode);
            read(a+0x24,dac.spiClockHz);read(a+0x34,dac.gain);read(a+0x38,dac.offset);
            for(auto pair:{qMakePair("SosOrder",d+0x64),qMakePair("SosHz",(v.value(d+0x24)&0x80000000u)?d+0xec:d+0x5c),qMakePair("IdleLevel",w+0x50)}) {
                if(auto *spin=findChild<QDoubleSpinBox*>(QString("fpga%1%2").arg(ch).arg(pair.first));spin && v.contains(pair.second)) {
                    const QSignalBlocker block(spin);spin->setValue(qint32(v.value(pair.second)));
                }
            }
            if(auto *mode=findChild<QComboBox*>(QString("fpga%1TriggerMode").arg(ch));mode && v.contains(w+0x4c)) {
                const QSignalBlocker block(mode);mode->setCurrentIndex(mode->findData(v.value(w+0x4c)));
            }
        }
        for(const auto& spec:VaporView::FpgaRemote::sensorParameters())if(v.contains(spec.address))next.sensorParameters[spec.source][spec.key]=double(v.value(spec.address));
        for(const auto& pair : {qMakePair("fpgaTimeEdge",0x1024),qMakePair("fpgaTimeTimeout",0x1028),qMakePair("fpgaArbiter",0x7010),
            qMakePair("fpgaHighWater",0x7018),qMakePair("fpgaHighBurst",0x7034),qMakePair("fpgaWatchdogTimeout",0x0040)})
            if(auto *spin=findChild<QDoubleSpinBox*>(pair.first);spin && v.contains(pair.second)) {
                const QSignalBlocker block(spin);spin->setValue(v.value(pair.second));
            }
        setConfiguration(next);emit configurationChanged(next);
    }
    for(int ch=0;ch<1;++ch) {
        const quint32 d=0x5000+ch*0x100,w=0x2000+ch*0x100;
        if(auto *label=findChild<QLabel*>(QString("fpga%1SosStatus").arg(ch))) {
            const bool supported=v.value(d+0xf0)==VaporView::FpgaDliaSos::Api,custom=v.value(d+0x24)&0x80000000u;
            label->setText(!supported?text("当前固件未确认 SOS API","SOS API not confirmed"):
                custom?text("已生效：%1 阶 SOS · Fc %2 Hz · 设计 Fs %3 Hz / 实际 %4 Hz · 代次 %5",
                    "Active: order %1 SOS · Fc %2 Hz · Design Fs %3 Hz / actual %4 Hz · Generation %5")
                    .arg(v.value(d+0x64)).arg(v.value(d+0xec)).arg(v.value(d+0xe8)).arg(v.value(d+0xfc)).arg(v.value(d+0xf8)):
                text("已生效：内置滤波 %1 Hz · 实际 ADC %2 Hz","Active: builtin %1 Hz · Actual ADC %2 Hz").arg(v.value(d+0x5c)).arg(v.value(d+0xfc)));
        }
        if(auto *label=findChild<QLabel*>(QString("fpga%1PpsStatus").arg(ch))) {
            const auto state=v.value(w+0x54);
            label->setText(v.value(w+0x84)!=VaporView::FpgaDliaSos::PpsApi?text("当前固件未确认 PPS 扫描 API","PPS scan API not confirmed"):
                text("实际模式 %1 · 等待码 %2 · 已就绪 %3 / 扫描忙 %4 / PPS 合格 %5\n接受 %6 · 漏接 %7 · 不合格 %8 · 完成 %9 · 中止 %10 · PPS 序号 %11\n完成计数不代表 USB 帧完整；快照写入当前会话记录。",
                     "Mode %1 · Idle code %2 · Armed %3 / Busy %4 / PPS qualified %5\nAccepted %6 · Missed %7 · Rejected %8 · Completed %9 · Aborted %10 · PPS sequence %11\nCompletion is not USB frame integrity; snapshots are saved with the current session.")
                .arg(v.value(w+0x4c)).arg(qint32(v.value(w+0x50))).arg(bool(state&1)).arg(bool(state&2)).arg(bool(state&64))
                .arg(v.value(w+0x58)).arg(v.value(w+0x5c)).arg(v.value(w+0x88)).arg(v.value(w+0x7c)).arg(v.value(w+0x80)).arg(v.value(w+0x60)));
        }
    }
    updatePpsStatus();
    lcStatus_->setText(text("LC0 模块匹配：%1\nTEC103 原位：CON11 5/7；TTL 38400 / 8N1，内部 TC1；参数与温度在激光温控页显示。", "LC0 module matches: %1\nTEC103 in-situ: CON11 5/7; TTL 38400 / 8N1, internal TC1. See Laser temperature for readings and parameters.").arg(v.value(0x6800)==0x00480100));
    for(const auto& spec:VaporView::FpgaRemote::sensorParameters())if(!config_.sensorParameters.value(spec.source).contains(spec.key) && v.contains(spec.address))if(auto *input=sensorParameterInputs_.value(spec.address)){const QSignalBlocker block(input);input->setValue(v.value(spec.address));}
    updateActions();
    for(int ch=0;ch<1;++ch)if(v.contains(0x403c+ch*0x100)&&v.contains(0x50)) {
        const quint16 source=0x20+ch;
        const bool enabled=(v.value(0x403c+ch*0x100)&1)&&(v.value(0x50)&(1u<<ch));
        if (rawEnabled_.contains(source) && rawEnabled_.value(source) == enabled) continue;
        const bool restarting = enabled && rawEnabled_.contains(source);
        rawEnabled_[source]=enabled;
        if (restarting)
            clearWaveformDisplay(source, "等待新的原始波形", "Waiting for new raw waveform");
        else if (!enabled)
            clearWaveformDisplay(source, "无实时波形 · 原始波形上传已停止", "No live waveform · raw upload stopped");
    }
    updateCaptureStatus();
    for(auto it=v.cbegin();it!=v.cend();++it)if(auto *l=hardwareLabels_.value(it.key())) {
        const auto module=l->property("fpgaModule").toString();
        const quint32 base=it.key()&~0xffu,offset=it.key()&0xff;
        if (base==0x1000) continue; // Rendered together from the PPS snapshot.
        const bool cutoff = (base == 0x5000 || base == 0x5100) && offset == 0x5c;
        if (!rerendering_ && !cutoff && previousValues.contains(it.key()) && previousValues.value(it.key()) == it.value()
            && !l->property("historicalReadback").toBool()) continue;
        l->setProperty("historicalReadback", false);
        if((base==0x5000 || base==0x5100) && offset==0x5c && (v.value(base+0x24)&0x80000000u)) {
            l->setText(text("实际：自定义 %1 阶 SOS，%2 Hz；内置档位仅在高级控制显式恢复时应用。",
                "Active: order %1 SOS, %2 Hz; restore the selected builtin explicitly in Advanced controls.")
                .arg(v.value(base+0x64)).arg(v.value(base+0xec)));continue;
        }
        if ((base==0x2000||base==0x2100) && (offset==0x14||offset==0x18||offset==0x20)) {
            const qint32 code = qint32(it.value());
            const bool bias = offset == 0x18;
            const double volts = (bias ? 1 : 2) * double(code) * WmsOutputFullScaleV / WmsQ31Scale;
            l->setText(text("寄存器估算 %1 %2","Register estimate %1 %2").arg(volts,0,'f',3).arg(bias ? "V" : "Vpp"));
            l->setToolTip(text("按标定公式将 FPGA 的 WMS 参数寄存器码换算为电压。实际模拟电压请在对应输出端用示波器测量。",
                "Voltage calculated from the FPGA WMS parameter register using the calibration. Measure the analog voltage at the corresponding output with an oscilloscope."));
        } else if((it.key()&0xff)==8 && !module.isEmpty()) {
            l->setText(QString("%1 · %2 %3 · %4 %5 · %6 %7 · %8 %9").arg(module)
                .arg(text("启用","Enabled")).arg(bool(it.value()&1)).arg(text("就绪","Ready")).arg(bool(it.value()&(module=="ADC"?0x10:2)))
                .arg(text("待生效","Pending")).arg(bool(it.value()&4)).arg(text("错误","Error")).arg(bool(it.value()&0x80)));
        } else if ((base >= 0x2000 && base <= 0x2100) || (base >= 0x3000 && base <= 0x3100) ||
                   (base >= 0x5000 && base <= 0x5100)) {
            l->setText(text("实际 %1", "Actual %1").arg(it.value()));
        } else l->setText(QString("%1 0x%2 = %3 (0x%4)").arg(module).arg(it.key(),4,16,QChar('0')).arg(it.value()).arg(it.value(),8,16,QChar('0')));
    }
}
void FpgaControlPage::updateSensor(const VaporView::FpgaSensor::Reading &r){
    if (!VaporView::FpgaExtensions::liveSensor(r.source)) return;
    auto *l=sensorLabels_.value(r.source);if(!l)return;latestReadings_[r.source]=r;if(!rerendering_&&connected_)historicalReadings_.remove(r.source);QStringList parts;
    if (!rerendering_) readingTimes_[r.source] = measurementClock_.elapsed();
    if(r.pressurePa)parts<<QString::number(*r.pressurePa,'f',3)+" Pa";if(r.temperatureC)parts<<QString::number(*r.temperatureC,'f',2)+" °C";
    if(r.humidityPct)parts<<QString::number(*r.humidityPct,'f',2)+" %RH";
    if(r.rd105TargetMicroC)parts<<QStringLiteral("SP %1 °C").arg(*r.rd105TargetMicroC/1000000.0,0,'f',5);
    if(r.rd105ActualMicroC)parts<<QStringLiteral("PV %1 °C").arg(*r.rd105ActualMicroC/1000000.0,0,'f',5);
    if(r.hc2aDeviceError)parts<<text("HC2A 探头报警 ","HC2A probe alarm ")+QString::number(*r.hc2aDeviceError);
    if(r.kind==VaporView::FpgaSensor::SensorKind::Bt982) {
        parts<<"BT982-K2";
        if(r.latitudeDeg && r.longitudeDeg)parts<<QString("%1°, %2°").arg(*r.latitudeDeg,0,'f',7).arg(*r.longitudeDeg,0,'f',7);
        if(r.trueHeadingDeg)parts<<text("真航向 %1°","True heading %1°").arg(*r.trueHeadingDeg,0,'f',2);
    }
    if(r.epsilonMessageId)parts<<"FDILink "+QString::number(*r.epsilonMessageId,16);
    if(r.kind==VaporView::FpgaSensor::SensorKind::Epsilon)parts<<text("通信包有效不代表 GNSS 定位或 UTC 有效","Valid communication does not imply valid GNSS position or UTC");
    if(r.kind==VaporView::FpgaSensor::SensorKind::Bmp390&&!r.pressurePa)parts<<text(r.bmpCalibration.isEmpty()?"等待本会话校准，未生成气压值":"需主机补偿原码，未生成气压值",r.bmpCalibration.isEmpty()?"Waiting for session calibration; pressure unavailable":"Raw codes require host compensation; pressure unavailable");
    if(r.validity.continuityLoss)parts<<text("采样连续性中断","Sampling continuity lost");
    if(!r.validity.deviceOnline)parts<<text("设备离线 / 历史值","Device offline / historical value");
    parts<<text(r.validity.measurement?"测量有效":"测量无效",r.validity.measurement?"Valid measurement":"Invalid measurement");
    parts<<QString("flags 0x%1 · tick %2").arg(r.flags,0,16).arg(r.timestamp);
    if(!connected_||historicalReadings_.contains(r.source))parts.prepend(text("离线记录 / 历史值","Offline / historical"));l->setText(parts.join(" · "));
    l->setToolTip(l->text());
}
void FpgaControlPage::clearWaveformDisplay(quint16 source, const QString &zh, const QString &en)
{
    latestWaves_.remove(source);
    waveTimes_.remove(source);
    QVector<SamplePlot*> plots;
    if (auto *plot = static_cast<SamplePlot*>(plots_.value(source))) plots.append(plot);
    if (auto *plot = static_cast<SamplePlot*>(secondPlots_.value(source))) plots.append(plot);
    for (auto *plot : iqPlots_.value(source)) plots.append(static_cast<SamplePlot*>(plot));
    for (auto *plot : plots) {
        plot->samples.clear();
        plot->triggeredSamples.clear();
        plot->triggeredNormalizedH2.clear();
        plot->displayOffset = 0;
        plot->setProperty("sampleCount", 0);
        plot->setProperty("sampleMinimum", QVariant());
        plot->setProperty("sampleMaximum", QVariant());
        plot->setProperty("previewStride", 1);
        if (plot->isVisible()) plot->update();
    }
    if (auto *panel = iqPanels_.value(source)) panel->setVisible(false);
    auto *summary = waveLabels_.value(source);
    label(summary, zh, en);
    summary->setToolTip(summary->text());
    emit waveformDisplayUpdated(source, {}, {}, summary->text(), 0, false);
}

void FpgaControlPage::updateWaveform(const VaporView::FpgaWave::CompletedStream &s, bool replay){
    auto *plot=static_cast<SamplePlot*>(plots_.value(s.source));auto *l=waveLabels_.value(s.source);if(!plot||!l)return;
    if (!replay && (!ready_ || !rawEnabled_.value(s.source, true))) return;
    const bool adc=s.source<0x30;const int channel=adc?s.source-0x20:s.source-0x30;const auto c=configuration();const bool volts=adc&&c.frontend[channel].calibrated;
    auto *second=static_cast<SamplePlot*>(secondPlots_.value(s.source));
    const int component=!adc&&s.format==2?4:0;
    const QString pairName=s.format==1?QStringLiteral("I1 / Q1"):QStringLiteral("H1 / H2");
    if(!adc) {
        second->seriesColor = s.format == 1 ? VaporView::AppThemeColor::PlotSeriesWaveQ1 : VaporView::AppThemeColor::PlotSeriesWaveOrange;
        const auto titles=pairName.split(" / ");
        firstPlotTitles_.value(s.source)->setText(titles.value(0));secondPlotTitles_.value(s.source)->setText(titles.value(1));
        iqPanels_.value(s.source)->setVisible(s.format==1);
    }
    QVector<SamplePlot*> activePlots{plot};if(second)activePlots.append(second);
    for(auto *iq:iqPlots_.value(s.source))activePlots.append(static_cast<SamplePlot*>(iq));
    double maxH2 = std::numeric_limits<double>::quiet_NaN();
    double maxNormalizedH2 = std::numeric_limits<double>::quiet_NaN();
    // Three-point boxcar with replicated endpoints, applied before display decimation.
    bool filterTrend = !adc && !s.preview && s.totalPoints >= 3;
    VaporView::FpgaWave::HarmonicReferenceMean filteredReference;
    double filteredMax = -std::numeric_limits<double>::infinity();
    std::pair<double, double> left, center;
    const auto filterPoint = [&](std::pair<double, double> right) {
        filteredReference.add((left.first + center.first + right.first) / 3.0);
        filteredMax = std::max(filteredMax, (left.second + center.second + right.second) / 3.0);
        left = center;
        center = right;
    };
    QVector<double> normalizedH2;
    const auto publishDisplay = [&]() {
        QVector<QVector<double>> samples;
        QStringList components = adc ? QStringList{QStringLiteral("ADC")}
            : s.format == 1 ? QStringList{QStringLiteral("I1"), QStringLiteral("Q1"), QStringLiteral("I2"), QStringLiteral("Q2")}
                            : QStringList{QStringLiteral("H1"), QStringLiteral("H2")};
        for (int i = 0; i < components.size(); ++i) {
            const auto *trace = activePlots[i];
            samples.append(trace->triggeredSamples.isEmpty() ? trace->samples : trace->triggeredSamples);
        }
        if (!adc) {
            samples.append(second->triggeredNormalizedH2.isEmpty() ? normalizedH2 : second->triggeredNormalizedH2);
            components.append(QStringLiteral("H2/mean(H1)"));
        }
        // Triggered plots use full-resolution samples and share the same circular offset.
        if (plot->displayOffset > 0) {
            for (auto &trace : samples)
                std::rotate(trace.begin(), trace.begin() + plot->displayOffset, trace.end());
        }
        emit waveformDisplayUpdated(s.source, samples, components, l->text(), s.totalPoints, s.preview, plot->sampleStride);
        if (!adc && !rerendering_)
            emit secondHarmonicPeakReady(s.source, s.cycleId, s.timestamp,
                filterTrend ? VaporView::FpgaWave::normalizedSecondHarmonic(filteredReference.value(), filteredMax) : maxNormalizedH2,
                s.preview, filterTrend ? maxNormalizedH2 : qQNaN());
    };
    const quint32 expectedBytes=adc?(s.format<=1?4u:0u):s.format==0?8u:s.format==1?16u:s.format==2?24u:0u;
    const quint32 availablePoints = expectedBytes ? quint32(s.pointBytes.size() / expectedBytes) : 0;
    const quint32 displayPoints = s.preview ? availablePoints : s.totalPoints;
    const bool incomplete = !s.complete || s.partial || s.overflow || s.continuityError;
    if (incomplete || !expectedBytes || s.bytesPerPoint != expectedBytes || !displayPoints
        || s.pointBytes.size() % expectedBytes != 0 || displayPoints != availablePoints
        || (s.preview && (!s.previewStride || displayPoints > VaporView::FpgaRemote::kMaxPreviewPoints || quint64(displayPoints-1)*s.previewStride >= s.totalPoints))) {
        const QString zh = replay ? QStringLiteral("历史回放 · ") : QStringLiteral("无实时波形 · ");
        const QString en = replay ? QStringLiteral("Historical replay · ") : QStringLiteral("No live waveform · ");
        clearWaveformDisplay(s.source, zh + (incomplete ? "当前周期缺片或质量异常" : "当前波形格式或长度无效"),
            en + (incomplete ? "current cycle incomplete or faulty" : "current waveform format or length invalid"));
        if (!adc && !rerendering_)
            emit secondHarmonicPeakReady(s.source, s.cycleId, s.timestamp,
                std::numeric_limits<double>::quiet_NaN(), false, qQNaN());
        return;
    }
    if (!rerendering_) {
        latestWaves_[s.source] = s;
        if (replay) waveTimes_.remove(s.source);
        else waveTimes_[s.source] = measurementClock_.elapsed();
    }
    // One displayed sample per received point; only explicit remote previews have a stride.
    const int count = int(displayPoints);
    const int fields = adc ? 1 : s.format == 1 ? 4 : 2;
    for (auto *p : activePlots) p->samples.clear();
    for (int i = 0; i < fields; ++i) activePlots[i]->samples.reserve(count);
    if (!adc) normalizedH2.reserve(count);
    const double adcScale = volts ? c.frontend[channel].voltsPerCode * c.frontend[channel].polarity : 1.0;
    VaporView::FpgaWave::HarmonicReferenceMean referenceH1;
    for (int i = 0; i < count; ++i) {
        if (adc) {
            plot->samples.append(rawSample(s, i) * adcScale);
            continue;
        }
        const char *point = s.pointBytes.constData() + qsizetype(i) * expectedBytes + component * 4;
        std::array<double, 4> values{};
        for (int j = 0; j < fields; ++j) {
            values[j] = qFromLittleEndian<qint32>(point + j * 4);
            activePlots.at(j)->samples.append(values[j]);
        }
        const double h1 = fields == 4 ? std::hypot(values[0], values[1]) : values[0];
        const double h2 = fields == 4 ? std::hypot(values[2], values[3]) : values[1];
        normalizedH2.append(h2);
        maxH2 = std::isfinite(maxH2) ? std::max(maxH2, h2) : h2;
        referenceH1.add(h1);
        if (h1 < 0) filterTrend = false;
        if (filterTrend) {
            const std::pair<double, double> sample{h1, h2};
            if (i == 0) left = center = sample;
            else filterPoint(sample);
        }
    }
    int rawEdge = -1;
    if (adc) {
        plot->triggeredSamples.clear();
        if (waveformTrigger_->isChecked() && !s.preview) {
            const quint32 modulation = hardwareValues_.value(0x201c+channel*0x100, c.wms[channel].sineMilliHz);
            rawEdge = rawScanEdge(s, modulation);
        }
        plot->displayOffset = std::max(0, rawEdge);
    }
    bool heldSweep = false;
    if (!adc) {
        if (filterTrend) filterPoint(center);
        for (double &sample : normalizedH2)
            sample = VaporView::FpgaWave::normalizedSecondHarmonic(referenceH1.value(), sample);
        maxNormalizedH2 = VaporView::FpgaWave::normalizedSecondHarmonic(referenceH1.value(), maxH2);
    }
    const bool trigger = waveformTrigger_->isChecked() && !adc && s.format != 1 && !s.preview && second->samples.size() > 2;
    const int offset = trigger ? triggerDliaSweep(*plot, *second, s, heldSweep, rerendering_) : -1;
    if (offset >= 0) {
        if (!heldSweep) {
            plot->triggeredSamples = plot->samples;
            second->triggeredSamples = second->samples;
            second->triggeredNormalizedH2 = normalizedH2;
            plot->displayOffset = second->displayOffset = offset;
            second->triggerRate = s.rate;
            second->triggerPoints = s.totalPoints;
            second->triggerFormat = s.format;
            second->lastTrigger.start();
        }
    } else if (second) {
        plot->triggeredSamples.clear(); second->triggeredSamples.clear();
        second->triggeredNormalizedH2.clear();
        plot->displayOffset = second->displayOffset = 0;
    }
    const bool valid=s.complete&&!s.partial&&!s.overflow&&!s.continuityError;
    l->setText(QString("%1 · %2 · %3 Hz · %4 %5 · %6%7").arg((adc ? QStringLiteral("ADC%1") : QStringLiteral("DLIA%1")).arg(channel) + " · " + VaporView::WaterCalibrationUnits::opticalChannel(channel,english_))
        .arg(s.totalPoints).arg(s.rate).arg(text("点","points")).arg(volts?"V":text("原码 / 数字幅值","raw / digital amplitude"))
        .arg(text(valid?"完整周期":"异常 / 不完整周期",valid?"Complete cycle":"Invalid / partial cycle"))
        .arg(!adc&&s.format==0&&!s.preview?text(" · 本周期 2f 最大值 "," · Cycle 2f maximum ")+QString::number(maxH2):QString()));
    if(s.preview)l->setText(QString("%1 · %2/%3 %4 · %5 %6 · %7 Hz · %8").arg(text("天空端波形预览","Sky waveform preview"))
        .arg(displayPoints).arg(s.totalPoints).arg(text("点","points")).arg(text("抽稀间隔","stride")).arg(s.previewStride).arg(s.rate)
        .arg(volts?"V":text("原码 / 数字幅值","raw / digital amplitude")));
    if(!adc)l->setText(l->text()+" · "+(s.format==1?QStringLiteral("I1 / Q1 / I2 / Q2"):pairName));
    if (!waveformTrigger_->isChecked())
        l->setText(l->text() + text(" · FPGA 扫描起点", " · FPGA scan origin"));
    if (rawEdge >= 0) l->setText(l->text() + text(" · 跳变沿起点", " · Scan edge aligned"));
    if (trigger && offset < 0)
        l->setText(l->text() + text(" · 未锁定，FPGA 扫描起点", " · Unlocked, FPGA scan origin"));
    else if (trigger)
        l->setText(l->text() + (heldSweep ? text(" · 等待相似周期，显示上次触发", " · Waiting for trigger, showing previous sweep")
                                          : text(" · H1/H2 波形触发", " · H1/H2 waveform trigger")));
    if (replay) l->setText(text("历史回放 · ", "Historical replay · ") + l->text());
    l->setToolTip(l->text());
    for (auto *p : activePlots)
        p->sampleStride = s.preview ? s.previewStride : 1;
    for (auto *p : activePlots) {
        p->setProperty("sampleCount", p->samples.size());
        p->setProperty("previewStride", s.preview ? s.previewStride : 1);
        if (!p->samples.isEmpty()) {
            const auto mm = std::minmax_element(p->samples.cbegin(), p->samples.cend());
            p->setProperty("sampleMinimum", *mm.first);
            p->setProperty("sampleMaximum", *mm.second);
        }
        // QWidget paints the cached samples when the plot becomes visible.
        if (p->isVisible()) p->update();
    }
    publishDisplay();
}
void FpgaControlPage::setManagementState(const QJsonObject& state)
{
    QStringList lines;
    for(auto it=state.begin();it!=state.end();++it) {
        const auto o=it.value().toObject();const auto w=o.value("words").toArray();if(w.size()!=7)continue;
        const int msg=o.value("message").toInt();
        if(msg==0x1400)lines<<text("系统状态 %1；错误汇总 %2；事件丢失 %3；生产端丢失 %4","Status %1; errors %2; event drops %3; producer drops %4")
            .arg(w[0].toInteger()).arg(w[1].toInteger()).arg(w[4].toInteger()).arg(w[5].toInteger());
        if(msg==0x1201)lines<<text("PPS #%1 · UTC %2","PPS #%1 · UTC %2").arg(w[0].toInteger())
            .arg(w[5].toInt() ? text("已锚定","anchored") : text("未确认","unconfirmed"));
        if ((msg==0x1401 || msg==0x1402) && VaporView::FpgaExtensions::retiredRegister(quint32(w[0].toInt()) << 8)) continue;
        if(w[0].toInt()==0x10 && (msg==0x1401 || msg==0x1402)) {
            if (msg==0x1402) lines<<text("PPS 新增告警：%1","New PPS fault: %1").arg(ppsFaults(w[2].toInt()));
            else lines<<text("PPS：%1 · 历史告警：%2","PPS: %1 · Latched faults: %2")
                .arg((w[1].toInt()&0x100) ? text("已收到","Present") : text("无近期脉冲","No pulse"),ppsFaults(w[2].toInt()));
            continue;
        }
        if(msg==0x1401)lines<<text("模块页 0x%1：状态 0x%2；错误 0x%3；存在 %4","Module page 0x%1: status 0x%2; errors 0x%3; present %4")
            .arg(quint32(w[0].toDouble()),2,16,QChar('0')).arg(quint32(w[1].toDouble()),8,16,QChar('0'))
            .arg(quint32(w[2].toDouble()),8,16,QChar('0')).arg(w[3].toDouble());
        if(msg==0x1402)lines<<text("模块页 0x%1：新增错误 0x%2；累计 0x%3","Module page 0x%1: new errors 0x%2; accumulated 0x%3")
            .arg(quint32(w[0].toDouble()),2,16,QChar('0')).arg(quint32(w[2].toDouble()),8,16,QChar('0'))
            .arg(quint32(w[1].toDouble()),8,16,QChar('0'));
    }
    managementStatus_->setProperty("waiting", lines.isEmpty());
    managementStatus_->setText(lines.isEmpty() ? text("等待状态数据", "Waiting for status") : lines.join(QChar('\n')));
}
void FpgaControlPage::setLanguage(bool en){
    english_ = en;
    const auto retranslate = [this](QWidget *root) {
        for (auto *widget : root->findChildren<QWidget *>())
            if (widget->property("fpgaZh").isValid())
                label(widget, widget->property("fpgaZh").toString(), widget->property("fpgaEn").toString());
    };
    retranslate(this);
    const auto emptyText = text("暂无数据", "No data");
    for (auto *widget : findChildren<QWidget *>()) {
        if (widget->property("fpgaFixedPlot").toBool()) {
            static_cast<SamplePlot *>(widget)->emptyText = emptyText;
            widget->update();
        }
    }
    const bool rendering=rerendering_;rerendering_=true;setHardwareValues(hardwareValues_);rerendering_=rendering;
    backend_->setItemText(backend_->findData(QStringLiteral("simulator")),text("模拟器","Simulator"));
    for(int i=0;i<tabs_->count();++i)tabs_->setTabText(i,tabs_->widget(i)->property(en?"fpgaEn":"fpgaZh").toString());
    for(auto it=sensorLabels_.cbegin();it!=sensorLabels_.cend();++it)if(!latestReadings_.contains(it.key()))it.value()->setText(text("等待有效样本","Waiting for valid sample"));
    for(auto it=waveLabels_.cbegin();it!=waveLabels_.cend();++it) {
        if (latestWaves_.contains(it.key())) continue;
        auto *summary = it.value();
        if (!summary->property("fpgaZh").isValid())
            label(summary, "等待波形", "Waiting for waveform");
        summary->setToolTip(summary->text());
        emit waveformDisplayUpdated(it.key(), {}, {}, summary->text(), 0, false);
    }
    refreshMeasurements();
    if (managementStatus_->property("waiting").toBool() || managementStatus_->text().isEmpty()) setManagementState({});
    if(!usbDiscovering_)rebuildUsbDevices();setConnectionState(ready_,busy_,connectionDetail_);
}
void FpgaControlPage::refreshMeasurements(){rerendering_=true;const auto readings=latestReadings_;for(const auto &reading:readings)updateSensor(reading);const auto waves=latestWaves_;for(const auto &wave:waves)updateWaveform(wave,!waveTimes_.contains(wave.source));rerendering_=false;}
void FpgaControlPage::selectSamplingTab()
{
    if (tabs_ && tabs_->count() > 0)
        tabs_->setCurrentIndex(0);
}

void FpgaControlPage::setTheme(bool dark,int fontScalePercent){
    VaporView::Ground::Widgets::scaleNavigation(this, qBound(60, fontScalePercent, 180));
    using namespace VaporView;setProperty(kAppDarkThemeProperty,dark);setPalette(appThemePalette(dark));
    const qreal scale=qBound(60,fontScalePercent,180)/100.0;
    const auto pixels=[scale](int value){return qRound(value*scale);};
    findChild<QScrollArea*>("fpgaManagementScroll")->setFixedHeight(pixels(40));
    findChild<QWidget*>("fpgaConnectionContainer")->layout()->setSpacing(pixels(12));
    for(auto *widget:findChildren<QWidget*>())if(widget->property("fpgaFixedPlot").toBool())widget->setFixedHeight(pixels(100));
    // Match the home card inset and reserve the same scrollbar rail above the tabs.
    const int shadowInset=int(std::ceil(kTopLevelCardShadowBlurRadius*scale*0.6))+1;
    findChild<QWidget*>("fpgaConnectionContainer")->layout()->setContentsMargins(pixels(18),0,shadowInset+pixels(8),0);
    for(int i=0;i<tabs_->count();++i) {
        auto *scroll=static_cast<CardScrollArea*>(tabs_->widget(i));
        scroll->bodyMargins=QMargins(pixels(18),pixels(12),shadowInset,pixels(8));
        scroll->railWidth=pixels(8);
        scroll->reflowParameters(pixels(800));
        scroll->refreshMargins();
    }
    const QString cardStyle = applyAppThemeTokens(QStringLiteral(
        "QFrame#fpgaSectionCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 12px; }"
        "QFrame#fpgaSectionCard > QWidget#sectionTitleBar { background-color: @vv-surface-raised; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 11px; border-top-right-radius: 11px; }"
        "QFrame#fpgaSectionCard > QWidget#sectionTitleBar[fpgaMultilineHeader=false] { min-height: %1px; max-height: %1px; }"
        "QFrame#fpgaSectionCard > QWidget#sectionTitleBar[fpgaMultilineHeader=true] { min-height: %1px; }"
        "QWidget#fpgaCardBody { background-color: @vv-surface-raised; border: none; border-bottom-left-radius: 11px; border-bottom-right-radius: 11px; }"
        "QLabel { background-color: transparent; border: none; color: @vv-text; }"
        "QLabel#sectionTitleLabel { font-size: %2px; font-weight: 700; padding: 0; margin: 0; }"
        "QLabel[fpgaSecondaryText=\"true\"] { color: @vv-text-secondary; font-weight: 400; }"
        ).arg(pixels(40)).arg(pixels(16)), dark);
    setStyleSheet(cardStyle + applyAppThemeTokens(QStringLiteral(
        "QWidget#fpgaControlPage { background-color: @vv-window; }"
        "QWidget#fpgaControlPage QTabWidget::pane { border: none; background-color: @vv-window; }"
        "QWidget#fpgaControlPage QTabWidget#fpgaTabs::tab-bar { left: %3px; }"
        "QWidget#fpgaControlPage QScrollArea, QWidget#fpgaControlPage QScrollArea > QWidget, QWidget#fpgaControlPage QScrollArea > QWidget > QWidget { background-color: @vv-window; border: none; }"
        "QWidget#fpgaControlPage QScrollArea#mainCardsScrollArea QScrollBar:vertical { width: %2px; }"
        "QWidget#fpgaControlPage QPushButton[fpgaSecondaryAction=\"true\"] { background-color: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; }"
        "QWidget#fpgaControlPage QPushButton[fpgaSecondaryAction=\"true\"]:hover { background-color: @vv-primary-subtle; color: @vv-primary; border-color: @vv-primary; }"
        "QWidget#fpgaControlPage QPushButton[fpgaSecondaryAction=\"true\"]:focus { border-color: @vv-focus; }"
        "QWidget#fpgaControlPage QPushButton[fpgaSecondaryAction=\"true\"]:disabled { background-color: @vv-surface-alt; color: @vv-text-muted; border-color: @vv-border; }"
        "QWidget#fpgaControlPage QPushButton[fpgaIconOnly=\"true\"] { background-color: transparent; border: 1px solid transparent; border-radius: 7px; padding: 0; min-width: %1px; max-width: %1px; min-height: %1px; max-height: %1px; }"
        "QWidget#fpgaControlPage QPushButton[fpgaIconOnly=\"true\"]:hover, QWidget#fpgaControlPage QPushButton[fpgaIconOnly=\"true\"]:pressed { background-color: @vv-surface-alt; border-color: transparent; }"
        "QWidget#fpgaControlPage QPushButton[fpgaIconOnly=\"true\"]:focus { border-color: @vv-focus; }"
        "QWidget#fpgaControlPage QPushButton[fpgaIconOnly=\"true\"]:disabled { background-color: transparent; border-color: transparent; }")
        .arg(pixels(40)-2).arg(pixels(8)).arg(pixels(18)),dark));
    locator_->setMinimumWidth(pixels(200)); locator_->setMaximumWidth(QWIDGETSIZE_MAX); locator_->setFixedHeight(pixels(40));
    backend_->setMinimumWidth(pixels(104)); backend_->setMaximumWidth(QWIDGETSIZE_MAX); backend_->setFixedHeight(pixels(40));
    for (auto *button : {discover_,connect_,disconnect_}) {
        button->setFixedSize(pixels(40),pixels(40)); button->setIconSize(QSize(pixels(20),pixels(20)));
        QFile file(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("resources/lucide/%1.svg").arg(button->property("fpgaIconName").toString())));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto source=file.readAll();
        QIcon icon;
        for (auto mode : {QIcon::Normal,QIcon::Disabled}) {
            const auto color=mode==QIcon::Disabled ? AppThemeColor::ToolbarDisabled
                : (button==disconnect_ ? AppThemeColor::ToolbarRed
                   : (button==connect_ ? AppThemeColor::ToolbarGreen : AppThemeColor::Primary));
            auto svg=source; svg.replace("currentColor",appThemeColorName(color,dark).toUtf8());
            const qreal dpr=button->devicePixelRatioF(); const int size=pixels(20);
            QPixmap pixmap(qRound(size*dpr),qRound(size*dpr)); pixmap.setDevicePixelRatio(dpr); pixmap.fill(Qt::transparent);
            QSvgRenderer renderer(svg); QPainter painter(&pixmap); renderer.render(&painter,QRectF(0,0,size,size)); painter.end();
            icon.addPixmap(pixmap,mode);
        }
        button->setIcon(icon);
    }
    const QString iconObjectName = QStringLiteral("fpgaCardIcon");
    auto icons = findChildren<QLabel *>(iconObjectName);
    for (auto *icon : icons) {
        const int size=pixels(20); icon->setFixedSize(size,size);
        QFile file(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("resources/lucide/%1.svg").arg(icon->property("fpgaIconName").toString())));
        if (!file.open(QIODevice::ReadOnly)) continue;
        QByteArray svg=file.readAll(); svg.replace("currentColor",appThemeColorName(AppThemeColor::TextTitle,dark).toUtf8());
        const qreal dpr=icon->devicePixelRatioF(); QPixmap pixmap(qRound(size*dpr),qRound(size*dpr)); pixmap.setDevicePixelRatio(dpr); pixmap.fill(Qt::transparent);
        QSvgRenderer renderer(svg); QPainter painter(&pixmap); renderer.render(&painter,QRectF(0,0,size,size)); painter.end(); icon->setPixmap(pixmap);
    }
    updateTopLevelCardShadows(this,scale);update();
}
void FpgaControlPage::setSensorTransportPath(VaporView::SensorTransportPath path)
{
    sensorTransportPath_ = path;
    setProperty("sensorTransportPath", VaporView::sensorTransportPathToString(path));
}

FpgaControlPage::~FpgaControlPage() { stopUiTestController(); }

VaporView::Ground::Devices::FpgaDeviceController* FpgaControlPage::uiTestController() const
{ return simulation_.controller; }

void FpgaControlPage::stopUiTestController()
{
    cancelPendingUiTestOperations();
    simulation_.receiver.reset(); // Discard queued results before restoring the view.
    if(simulation_.worker) {
        QMetaObject::invokeMethod(simulation_.controller,&VaporView::Ground::Devices::FpgaDeviceController::disconnectDevice,Qt::BlockingQueuedConnection);
        simulation_.worker->quit();simulation_.worker->wait();simulation_.worker.reset();
    }
    simulation_.controller=nullptr;simulation_.transport=nullptr;
}

void FpgaControlPage::cancelPendingUiTestOperations()
{
    simulation_.dispatchGeneration->fetch_add(1,std::memory_order_acq_rel);
}

void FpgaControlPage::simulateOperation(const QJsonObject &request)
{
    if(!property("fpgaUiTestMode").toBool() || !simulation_.controller)return;
    auto *controller=simulation_.controller;
    auto *transport=simulation_.transport;
    const auto op=request.value("op").toString();
    if(op=="disconnect")cancelPendingUiTestOperations();
    if (request.contains("channel") && request.value("channel").toInt(-1) != 0) return;
    const int source=request.value("source").toInt(-1);
    if ((request.contains("source") || op=="sensor" || op=="sensor_config")
        && !(source>=0x40 && source<=0x44) && !(source==0x48 && op=="sensor")) return;
    if (op.startsWith("motor") || op.startsWith("ai8") || op=="temperature" || op=="device_temperature"
        || op=="sensor_action" || op=="maintenance" || op=="channel_acquisition" || request.value("section")=="ai8") return;
    if(op=="discover") {
        QPointer<QObject> receiver(simulation_.receiver.get());
        QMetaObject::invokeMethod(controller,[this,controller,receiver] {
            const auto result=controller->discoverDevices();
            if(receiver)QMetaObject::invokeMethod(receiver,[this,result]{setUsbDiscoveryResult(result);},Qt::QueuedConnection);
        },Qt::QueuedConnection);
        return;
    }
    if(op!="missing_cycle"&&op!="latch_dlia")lockOperation();
    const auto config=configuration();
    QPointer<QObject> receiver(simulation_.receiver.get());
    auto action=[this,controller,transport,request,op,config,receiver] {
        const bool enabled=request.value("enabled").toBool();
        if(op=="missing_cycle"||op=="latch_dlia")transport->injectFault(op);
        else if(op=="connect") {
            controller->setConfiguration(config);
            controller->connectDevice("simulation://fpga","simulator",request.value("recover").toBool(true)
                ? VaporView::Ground::Devices::FpgaDeviceController::ConnectMode::RecoverEnabledModules
                : VaporView::Ground::Devices::FpgaDeviceController::ConnectMode::PreserveRunningModules);
        }
        else if(op=="disconnect")controller->disconnectDevice();
        else if(op=="refresh")controller->refresh();
        else if(op=="configure")controller->applyConfiguration(FpgaControlConfig::fromJson(request.value("configuration").toObject()),request.value("section").toString("all"));
        else if(op=="sensor") {
            if(enabled)controller->connectSensor(request);
            else controller->setSensorEnabled(quint16(request.value("source").toInt()),false);
        }
        else if(op=="sensor_config")controller->configureSensor(request);
        else if(op=="acquisition")controller->setAcquisition(enabled, request.value("enableDacs").toBool(), config);
        else if(op=="raw")controller->setRawEnabled(enabled);
        else if(op=="wms")controller->setWaveform(request.value("channel").toInt(),enabled);
        else if(op=="dac")controller->setDac(request.value("channel").toInt(),enabled);
        else controller->executeOperation(request);
    };
    const auto generation=simulation_.dispatchGeneration;
    const auto expected=generation->load(std::memory_order_acquire);
    const auto deadline=QDateTime::currentMSecsSinceEpoch()+10000;
    const auto expired=[this,receiver,generation,expected,request] {
        if(receiver)QMetaObject::invokeMethod(receiver,[this,receiver,generation,expected,request] {
            if(!receiver)return;
            if(generation->load(std::memory_order_acquire)!=expected) {
                return;
            }
            cancelPendingUiTestOperations();setConnectionState(ready_,false,QStringLiteral("等待 FPGA 空闲已取消或超时；操作未发送。"));
            emit simulationOperationFailed(false);
        },Qt::QueuedConnection);
    };
    const bool safety=op=="disconnect" || op=="connect";
    QMetaObject::invokeMethod(controller,[controller,generation,expected,deadline,safety,
        action=std::move(action),expired]() mutable {
        if(generation->load(std::memory_order_acquire)!=expected) {expired();return;}
        if(safety)action();
        else dispatchSimulationWhenIdle(controller,generation,expected,deadline,std::move(action),expired);
    },Qt::QueuedConnection);
}

void FpgaControlPage::setUiTestState(bool enabled, bool dataStalled, bool partialFailure,
                                      qint64 elapsedMs, VaporView::SensorTransportPath path)
{
    setSensorTransportPath(path);
    const bool wasEnabled=property("fpgaUiTestMode").toBool();
    if(enabled&&!wasEnabled) {
        setProperty("tec103Ports", QJsonObject{});
        setTemperatureConnectionState(false, {});
        clearMeasurements();
        simulation_=Simulation{};simulation_.saved=configuration();
        simulation_.savedUsb=usbDiscovery_;simulation_.savedUsbRemote=usbRemote_;simulation_.savedUsbAvailable=usbHostAvailable_;
        const auto firmware=property("fpgaHistoricalExtensionsFixture").toBool()
            ? VaporView::Ground::Devices::FpgaSimulatorFirmware::HistoricalExtensions
            : VaporView::Ground::Devices::FpgaSimulatorFirmware::SosPps;
        auto transport=VaporView::Ground::Devices::makeFpgaUsbSimulator(nullptr,
            VaporView::Ground::Devices::FpgaSimulatorStartup::Idle,firmware);
        const auto discovery=transport->discoverDevices();
        simulation_.transport=transport.get();
        simulation_.receiver=std::make_unique<QObject>();
        simulation_.worker=std::make_unique<QThread>();
        simulation_.controller=new VaporView::Ground::Devices::FpgaDeviceController(std::move(transport));
        auto *controller=simulation_.controller;
        simulation_.desired=configuration();controller->setConfiguration(configuration());
        auto *receiver=simulation_.receiver.get();
        const auto publish=[this] {emit simulationStateChanged(ready_,busy_,hardwareValues_,configuration().pressureSource);};
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::transportConnectionChanged,receiver,[this,publish](bool connected) {
            setTransportConnected(connected);publish();
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::connectionChanged,receiver,[this,publish](bool ready,bool busy,const QString& detail) {
            setConnectionState(ready,busy,text("界面测试 · VLP1 协议模拟器 · ","UI test · VLP1 protocol simulator · ")+detail);publish();
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::utcPairingProgress,receiver,
            [this](int matches,qint64 residual){setUtcPairingProgress(matches,residual);});
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::hardwareValuesChanged,receiver,[this,publish](const auto& values) {
            if (hardwareValues_ == values) return;
            setHardwareValues(values);publish();
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::temperaturePortsChanged,receiver,[this,publish](const QJsonObject& ports) {
            if (property("tec103Ports").toJsonObject() == ports) return;
            setProperty("tec103Ports",ports);publish();
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::temperatureConnectionChanged,receiver,[this,publish](bool connected,const QString& detail,bool identifying) {
            setTemperatureConnectionState(connected,detail,identifying);publish();
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::temperatureDataUpdated,receiver,[this](const auto& data) {
            emit simulationTemperatureDataUpdated(data);
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::capabilitiesUpdated,receiver,[this](quint32 bits){setExtensions(bits);});
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::managementUpdated,receiver,[this](const auto& state){setManagementState(state);});
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::measurementUpdated,receiver,[this](const auto& m) {
            if (!VaporView::FpgaExtensions::liveSensor(m.reading.source)) return; updateSensor(m.reading);emit simulationMeasurementsUpdated(m);
        });
        connect(controller, &VaporView::Ground::Devices::FpgaDeviceController::harmonicCycleReady, receiver,
            [this](quint64 host, const auto& cycle) {
                if (cycle.source != 0x30) return;
                const double raw = cycle.normalizedFeature->quality ? qQNaN() : cycle.fullCyclePeak;
                const auto trend = VaporView::FpgaWave::trendPeak(cycle, raw);
                emit simulationCycleTrendReady(cycle.source, cycle.cycleId, cycle.timestamp, host,
                    trend.peak, trend.unfiltered, trend.key);
            }, Qt::DirectConnection);
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::waveformUpdated,receiver,[this](const auto& wave){if (!plots_.contains(wave.source)) return; updateWaveform(wave);emit simulationWaveformUpdated(wave);});
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::sensorConfigurationApplied,receiver,[this](quint16 source,const QMap<quint32,quint32>& values) {
            if (VaporView::FpgaExtensions::liveSensor(source)) emit simulationSensorConfigurationApplied(source,values);
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::operationFailed,receiver,[this](bool ready) {
            emit simulationOperationFailed(ready);
        });
        connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::logRecordGenerated,receiver,[this](const auto& record) {
            emit simulationLogRecord(record);
        });
        connect(simulation_.worker.get(),&QThread::finished,controller,&QObject::deleteLater);
        controller->moveToThread(simulation_.worker.get());
        simulation_.worker->setObjectName(QStringLiteral("fpgaUiTestUsbWorker"));simulation_.worker->start();
        setUsbDiscoveryHost(false,true);setUsbDiscoveryResult(discovery);
        setTransportConnected(false);setConnectionState(false,false);setHardwareValues({});
        for(auto *l:hardwareLabels_)l->setText(QStringLiteral("—"));
    }
    setProperty("fpgaUiTestMode", enabled);
    for(auto *w:findChildren<QWidget*>())if(w->property("fpgaSimulationControl").toBool())w->setVisible(enabled);
    if (!enabled)
    {
        if(wasEnabled){stopUiTestController();
            const QSignalBlocker blocker(this);setConfiguration(simulation_.saved);
            setUsbDiscoveryHost(simulation_.savedUsbRemote,simulation_.savedUsbAvailable);setUsbDiscoveryResult(simulation_.savedUsb);}
        clearMeasurements();
        setTransportConnected(false);
        setConnectionState(false, false);
        return;
    }

    Q_UNUSED(elapsedMs);
    auto *controller=simulation_.controller;
    auto *transport=simulation_.transport;
    if(simulation_.stalled!=dataStalled||simulation_.partialFailure!=partialFailure) {
        simulation_.stalled=dataStalled;simulation_.partialFailure=partialFailure;
        QMetaObject::invokeMethod(controller,[transport,dataStalled,partialFailure]{transport->setScenario(dataStalled,partialFailure);},Qt::QueuedConnection);
    }
    const auto desired=configuration();
    if(simulation_.desired.toJson()!=desired.toJson()) {
        simulation_.desired=desired;
        QMetaObject::invokeMethod(controller,[controller,desired]{controller->setConfiguration(desired);},Qt::QueuedConnection);
    }
    if(!wasEnabled)emit simulationStateChanged(false,false,{},configuration().pressureSource);
    updateActions();
}

void FpgaControlPage::clearMeasurements()
{
    hardwareValues_.clear();
    latestReadings_.clear();
    latestWaves_.clear();
    historicalReadings_.clear();
    readingTimes_.clear();
    waveTimes_.clear();rawEnabled_.clear();
    for (auto *label : sensorLabels_)
        label->setText(text("等待有效样本", "Waiting for valid sample"));
    for (const quint16 source : plots_.keys())
        clearWaveformDisplay(source, "等待波形", "Waiting for waveform");
    for(auto *title:firstPlotTitles_)title->setText("H1");
    for(auto *title:secondPlotTitles_)title->setText("H2");
    for (auto *label : hardwareLabels_)
        label->setText(QStringLiteral("—"));
    setManagementState({});
}
