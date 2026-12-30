#include "CalibrationReviewPlot.h"
#include "shared/theme/PlotAxis.h"
#include "shared/theme/PlotSeriesRenderer.h"
#include "shared/WaterCalibrationUnits.h"
#include "ground/wave/WavePlotFrame.h"
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace VaporView::Ground::Calibration
{
CalibrationReviewPlot::CalibrationReviewPlot(Mode mode, QWidget *parent):QWidget(parent), mode_(mode) {setMinimumHeight(230);}
void CalibrationReviewPlot::setStage(const ConcentrationStage& s,int w) {
    const auto rows = s.samples.value(w);
    if (rows_.constData() != rows.constData() || rows_.size() != rows.size()) {
        rows_ = rows;
        bounds_ = range();
        minTimeUs_ = maxTimeUs_ = rows.isEmpty() ? 0 : rows.first().feature.hostTimeUs;
        for (const auto& row : rows) {
            minTimeUs_ = std::min(minTimeUs_,row.feature.hostTimeUs);
            maxTimeUs_ = std::max(maxTimeUs_,row.feature.hostTimeUs);
        }
    }
    wavelength_=w;selected_.clear();focusRow_=-1;excluded_.clear();
    for(const auto& op:s.operations){if(op.excluded)excluded_.insert(op.recordId);else excluded_.remove(op.recordId);}cache_.invalidate();
}
void CalibrationReviewPlot::setSelection(const QSet<QString>& ids,int focusRow)
{
    selected_=ids;
    focusRow_=focusRow;
    cache_.invalidate();
}
QRectF CalibrationReviewPlot::plotRect() const {const int line = fontMetrics().height(); return QRectF(rect()).adjusted(8,2*line+8,-8,-2*line-8);}
QPair<double,double> CalibrationReviewPlot::range() const
{
    double lo=std::numeric_limits<double>::infinity(),hi=-lo;
    for(const auto& r:rows_)if(std::isfinite(r.feature.peak)){lo=std::min(lo,r.feature.peak);hi=std::max(hi,r.feature.peak);}
    if(!std::isfinite(lo))return {0,1};if(lo==hi){lo-=0.5;hi+=0.5;}const double pad=(hi-lo)*0.08;return {lo-pad,hi+pad};
}
QPointF CalibrationReviewPlot::position(int i, const QRectF& box) const
{
    const auto& rows=rows_;const auto bounds=bounds_;
    const quint64 span = maxTimeUs_ - minTimeUs_;
    const double x = span
        ? double(rows[i].feature.hostTimeUs - minTimeUs_) / double(span)
        : double(i)/std::max(1,int(rows.size())-1);
    const auto v=rows[i].feature.peak;
    return {box.left()+x*box.width(),std::isfinite(v)?box.bottom()-(v-bounds.first)/(bounds.second-bounds.first)*box.height():box.bottom()};
}
void CalibrationReviewPlot::paintEvent(QPaintEvent *event)
{
    cache_.paint(event, [this](QPainter &p) { drawPlot(p); });
    if (dragging_) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor("#267fb4"), 1, Qt::DashLine));
        p.setBrush(QColor(38,127,180,35));
        p.drawRect(QRect(start_, end_).normalized());
    }
}

void CalibrationReviewPlot::drawPlot(QPainter &p)
{
    const auto theme = WavePlotFrame::plotThemeFor(this);
    p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),theme.background);
    const auto box=plotRect();p.setPen(theme.border);p.drawRect(box);
    const int line = fontMetrics().height();
    const bool reviewing = mode_ == Mode::Review;
    const auto channel = WaterCalibrationUnits::opticalChannel(wavelength_ == 816 ? 1 : 0);
    const auto title = reviewing ? QStringLiteral("%1 · 归一化峰值 R · 单击查看，拖动框选").arg(channel)
                                 : QStringLiteral("%1 · 周期峰值 R").arg(channel);
    p.setPen(theme.text);
    p.drawText(QRect(4,0,width()-8,line), Qt::AlignCenter, fontMetrics().elidedText(title,Qt::ElideRight,width()-8));
    const QRectF above(box.left(),box.top()-line-2,box.width(),line);
    const QRectF below(box.left(),box.bottom()+2,box.width(),line);
    p.drawText(above,Qt::AlignLeft | Qt::AlignVCenter,QString::number(bounds_.second,'g',4));
    p.drawText(below,Qt::AlignLeft | Qt::AlignVCenter,QString::number(bounds_.first,'g',4));
    p.drawText(QRect(0,height()-line-2,width(),line),Qt::AlignCenter,QStringLiteral("北京时间 / 阶段周期"));
    const QString legend = reviewing ? QStringLiteral("蓝：有效   灰：人工排除   红：无效")
                                     : QStringLiteral("蓝：有效   红：无效");
    p.drawText(above,Qt::AlignRight | Qt::AlignVCenter,legend);
    const auto& rows=rows_;
    using VaporView::PlotSeriesRenderer::ScatterCells;
    const qreal step = 3.0 / devicePixelRatioF();
    ScatterCells validCells(box, rows.size(), step), excludedCells(box, rows.size(), step), invalidCells(box, rows.size(), step);
    // Drawing may be thinned. Selection and statistics always inspect every raw peak.
    for(int i=0;i<rows.size();++i) {
        const auto& r=rows[i];const bool selected=selected_.contains(r.feature.id);
        const bool invalid=!r.feature.invalidReason().isEmpty(),excluded=reviewing && excluded_.contains(r.feature.id);
        const auto point = position(i,box);
        auto &cells = invalid ? invalidCells : excluded ? excludedCells : validCells;
        if (!selected && i != focusRow_ && !cells.accept(point)) continue;
        p.setPen(selected?QPen(theme.text,2):Qt::NoPen);
        p.setBrush(invalid?QColor("#c15b5b"):excluded?QColor("#9b9da3"):QColor("#267fb4"));
        p.drawEllipse(point,selected?5:3,selected?5:3);
    }
    if (focusRow_ >= 0 && focusRow_ < rows.size()) {
        p.setPen(QPen(theme.text,2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(position(focusRow_,box),7,7);
    }
}
void CalibrationReviewPlot::mousePressEvent(QMouseEvent *e){if(mode_!=Mode::Review || e->button()!=Qt::LeftButton)return;start_=end_=e->position().toPoint();dragging_=true;}
void CalibrationReviewPlot::mouseMoveEvent(QMouseEvent *e){if(dragging_){end_=e->position().toPoint();update();}}
void CalibrationReviewPlot::mouseReleaseEvent(QMouseEvent *e)
{
    if(!dragging_)return;end_=e->position().toPoint();dragging_=false;
    if(!(e->modifiers()&Qt::ControlModifier))selected_.clear();
    const auto& rows=rows_;const auto selection=QRect(start_,end_).normalized();
    const auto box=plotRect();
    int nearest = -1;
    if((start_-end_).manhattanLength()<6) {
        double distance=144;
        for(int i=0;i<rows.size();++i){const auto d=position(i,box)-end_;const double sq=d.x()*d.x()+d.y()*d.y();if(sq<distance){distance=sq;nearest=i;}}
        if(nearest>=0)selected_={rows[nearest].feature.id};
    }else for(int i=0;i<rows.size();++i)if(selection.contains(position(i,box).toPoint()))selected_.insert(rows[i].feature.id);
    cache_.invalidate();if(selectionChanged)selectionChanged(nearest);
}
QColor CalibrationFitPlot::lineColor(int index)
{
    return QColor::fromHsl((211 + 137 * index) % 360, 175, 125);
}
CalibrationFitPlot::Line CalibrationFitPlot::lineFor(const StageFit &curve)
{
    const auto &f = curve.parameters;
    return {f.a, f.b, f.rMin, f.rMax};
}

void CalibrationFitPlot::paintEvent(QPaintEvent *event)
{
    const bool changed = wavelength != cachedWavelength_ || selectedCurve != cachedSelection_ ||
        unit != cachedUnit_ || deviations != cachedDeviations_ ||
        !std::equal(points.cbegin(), points.cend(), cachedPoints_.cbegin(), cachedPoints_.cend(),
                    [](QPointF a, QPointF b) { return a.x() == b.x() && a.y() == b.y(); }) ||
        !std::equal(curves.cbegin(), curves.cend(), cachedLines_.cbegin(), cachedLines_.cend(),
                    [](const StageFit &curve, const Line &line) { return lineFor(curve) == line; });
    cache_.paint(event, [this](QPainter &p) {
        drawPlot(p);
        cachedWavelength_ = wavelength;
        cachedSelection_ = selectedCurve;
        cachedUnit_ = unit;
        // Retained references to public elements can bypass Qt's copy-on-write detach.
        cachedPoints_.assign(points.cbegin(), points.cend());
        cachedDeviations_.assign(deviations.cbegin(), deviations.cend());
        cachedLines_.resize(curves.size());
        std::transform(curves.cbegin(), curves.cend(), cachedLines_.begin(), lineFor);
    }, changed);
}

void CalibrationFitPlot::drawPlot(QPainter &painter)
{
    painter.setRenderHint(QPainter::Antialiasing);
    const auto theme = WavePlotFrame::plotThemeFor(this);
    painter.fillRect(rect(), theme.background);
    const auto text = theme.text;
    const auto fm = painter.fontMetrics();
    const int line = fm.height();
    painter.setPen(text);
    painter.drawText(QRect(0,0,width(),2*line), Qt::AlignCenter,
                     QStringLiteral("%1 nm · 阶段均值与线性拟合").arg(wavelength));
    if (curves.isEmpty() && points.isEmpty()) {
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("等待已完成阶段")); return;
    }
    double xmin = INFINITY, xmax = -INFINITY, ymin = INFINITY, ymax = -INFINITY;
    for (int i = 0; i < points.size(); ++i) {
        xmin = std::min(xmin, points.at(i).x() - deviations.at(i)); xmax = std::max(xmax, points.at(i).x() + deviations.at(i));
        ymin = std::min(ymin, points.at(i).y()); ymax = std::max(ymax, points.at(i).y());
    }
    for (const auto& curve : curves) {
        xmin = std::min(xmin, curve.parameters.rMin); xmax = std::max(xmax, curve.parameters.rMax);
    }
    for (const auto& curve : curves) for (double x : {xmin,xmax}) {
        const double y = std::fma(curve.parameters.a, x, curve.parameters.b);
        ymin = std::min(ymin,y); ymax = std::max(ymax,y);
    }
    const auto pad = [](double& low, double& high) {
        const double margin = high > low ? (high-low)*0.05 : std::max(1e-8,std::abs(low)*0.05);
        low -= margin; high += margin;
    };
    pad(xmin,xmax); pad(ymin,ymax);
    const int yWidth = PlotAxis::labelWidth(fm);
    const QRectF box = QRectF(rect()).adjusted(line + yWidth + 18, 2*line+6, -std::max(24,yWidth/2+4), -3*line-12);
    if (box.width()<20 || box.height()<20) return;
    const auto map = [&](double x,double y) {
        return QPointF(box.left()+(x-xmin)/(xmax-xmin)*box.width(),box.bottom()-(y-ymin)/(ymax-ymin)*box.height());
    };
    const int nx = std::clamp(int(box.width() / (yWidth + 24)), 1, 6);
    const int ny = std::clamp(int(box.height() / (2*line)), 1, 5);
    WavePlotFrame::drawGrid(painter, box, nx, theme, ny);
    const auto xLabels = PlotAxis::ticks(xmin, xmax, nx, fm, yWidth);
    const auto yLabels = PlotAxis::ticks(ymin, ymax, ny, fm, yWidth);
    WavePlotFrame::setPlotProperty(this, "plotAreaLeft", box.left());
    WavePlotFrame::setPlotProperty(this, "xAxisTickLabels", xLabels);
    WavePlotFrame::setPlotProperty(this, "yAxisTickLabels", yLabels);
    painter.setPen(text);
    for (int i = 0; i <= nx; ++i) {
        const qreal x = box.right() - box.width() * i / nx;
        const int w = std::min(yWidth, fm.horizontalAdvance(xLabels[i]) + 2);
        PlotAxis::drawLabel(painter, QRectF(x - w / 2., box.bottom() + 3, w, line), xLabels[i]);
    }
    for (int i = 0; i <= ny; ++i) {
        const qreal y = box.top() + box.height() * i / ny;
        PlotAxis::drawLabel(painter, QRectF(box.left() - yWidth - 5, y - line, yWidth, 2*line), yLabels[i]);
    }
    painter.save(); painter.translate(line,box.center().y()); painter.rotate(-90);
    painter.drawText(QRectF(-box.height()/2,-line/2,box.height(),line),Qt::AlignCenter,QStringLiteral("参考浓度 C (%1)").arg(unit)); painter.restore();
    painter.drawText(QRectF(box.left(),box.bottom()+line+6,box.width(),2*line),Qt::AlignCenter,
                     QStringLiteral("归一化峰值 R（无量纲） · 横向误差棒 ±1 SD"));
    painter.save(); painter.setClipRect(box.adjusted(-1,-1,1,1));
    for (int i=0; i<curves.size(); ++i) {
        const auto& f = curves.at(i).parameters;
        painter.setPen(QPen(lineColor(i), i == selectedCurve ? 3 : 2,
                            i != selectedCurve ? Qt::DashLine : Qt::SolidLine));
        painter.drawLine(map(xmin,std::fma(f.a,xmin,f.b)),map(xmax,std::fma(f.a,xmax,f.b)));
    }
    painter.setPen(QPen(text,1.5)); painter.setBrush(theme.background);
    for (int i=0; i<points.size(); ++i) {
        const auto& pt = points.at(i); auto a=map(pt.x()-deviations.at(i),pt.y()), b=map(pt.x()+deviations.at(i),pt.y());
        painter.drawLine(a,b);
        for (auto end : {a,b}) painter.drawLine(end-QPointF(0,3),end+QPointF(0,3));
        painter.drawEllipse(map(pt.x(),pt.y()),3.5,3.5);
    }
    painter.restore();
}
}
