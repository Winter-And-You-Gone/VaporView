#include "CalibrationReviewPlot.h"
#include "shared/theme/PlotSeriesRenderer.h"
#include "shared/WaterCalibrationUnits.h"
#include "shared/theme/AppTheme.h"
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace VaporView::Ground::Calibration
{
CalibrationReviewPlot::CalibrationReviewPlot(QWidget *parent):QWidget(parent) {setMinimumHeight(230);setMouseTracking(true);}
void CalibrationReviewPlot::setStage(const ConcentrationStage& s,int w) {
    const auto rows = s.samples.value(w);
    if (rows_.constData() != rows.constData() || rows_.size() != rows.size()) {
        rows_ = rows;
        bounds_ = range();
    }
    wavelength_=w;selected_.clear();excluded_.clear();
    for(const auto& op:s.operations){if(op.excluded)excluded_.insert(op.recordId);else excluded_.remove(op.recordId);}update();
}
void CalibrationReviewPlot::setSelection(const QSet<QString>& ids) {selected_=ids;update();}
QRectF CalibrationReviewPlot::plotRect() const {return QRectF(rect()).adjusted(64,20,-20,-42);}
QPair<double,double> CalibrationReviewPlot::range() const
{
    double lo=std::numeric_limits<double>::infinity(),hi=-lo;
    for(const auto& r:rows_)if(std::isfinite(r.feature.peak)){lo=std::min(lo,r.feature.peak);hi=std::max(hi,r.feature.peak);}
    if(!std::isfinite(lo))return {0,1};if(lo==hi){lo-=0.5;hi+=0.5;}const double pad=(hi-lo)*0.08;return {lo-pad,hi+pad};
}
QPointF CalibrationReviewPlot::position(int i) const
{
    const auto& rows=rows_;const auto bounds=bounds_;const auto box=plotRect();
    const auto first=rows.first().feature.hostTimeUs,last=rows.last().feature.hostTimeUs;
    const double x=last>first?double(rows[i].feature.hostTimeUs-first)/double(last-first):double(i)/std::max(1,int(rows.size())-1);
    const auto v=rows[i].feature.peak;
    return {box.left()+x*box.width(),std::isfinite(v)?box.bottom()-(v-bounds.first)/(bounds.second-bounds.first)*box.height():box.bottom()};
}
void CalibrationReviewPlot::paintEvent(QPaintEvent *)
{
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),palette().base());
    const auto box=plotRect();p.setPen(palette().mid().color());p.drawRect(box);
    p.setPen(palette().text().color());p.drawText(QRectF(0,0,width(),20),Qt::AlignCenter,QStringLiteral("%1 · 归一化峰值 R · 单击查看，拖动框选").arg(WaterCalibrationUnits::opticalChannel(wavelength_ == 816 ? 1 : 0)));
    p.drawText(QRectF(0,height()-30,width(),25),Qt::AlignCenter,QStringLiteral("主机 UTC 时间 / 阶段周期"));
    const auto bounds=bounds_;p.drawText(2,35,QString::number(bounds.second,'g',4));p.drawText(2,int(box.bottom()),QString::number(bounds.first,'g',4));
    const auto &rows = rows_;
    using VaporView::PlotSeriesRenderer::ScatterCells;
    const qreal step = 3.0 / devicePixelRatioF();
    ScatterCells validCells(box, rows.size(), step), excludedCells(box, rows.size(), step), invalidCells(box, rows.size(), step);
    // Drawing may be thinned. Selection and statistics always inspect every raw peak.
    for(int i=0;i<rows.size();++i) {
        const auto& r=rows[i];const bool selected=selected_.contains(r.feature.id);
        const bool invalid=!r.feature.invalidReason().isEmpty(),excluded=excluded_.contains(r.feature.id);
        const QPointF point = position(i);
        auto &cells = invalid ? invalidCells : excluded ? excludedCells : validCells;
        if (!selected && !cells.accept(point)) continue;
        p.setPen(selected?QPen(palette().text().color(),2):Qt::NoPen);
        p.setBrush(invalid?QColor("#c15b5b"):excluded?QColor("#9b9da3"):QColor("#267fb4"));
        p.drawEllipse(point,selected?5:3,selected?5:3);
    }
    p.setPen(palette().text().color());p.drawText(int(box.left()+6),int(box.top()+18),QStringLiteral("蓝：有效   灰：人工排除   红：质量无效（恢复不能绕过）"));
    if(dragging_){p.setPen(QPen(QColor("#267fb4"),1,Qt::DashLine));p.setBrush(QColor(38,127,180,35));p.drawRect(QRect(start_,end_).normalized());}
}
void CalibrationReviewPlot::mousePressEvent(QMouseEvent *e){if(e->button()!=Qt::LeftButton)return;start_=end_=e->position().toPoint();dragging_=true;}
void CalibrationReviewPlot::mouseMoveEvent(QMouseEvent *e){if(dragging_){end_=e->position().toPoint();update();}}
void CalibrationReviewPlot::mouseReleaseEvent(QMouseEvent *e)
{
    if(!dragging_)return;end_=e->position().toPoint();dragging_=false;
    if(!(e->modifiers()&Qt::ControlModifier))selected_.clear();
    const auto& rows=rows_;const auto selection=QRect(start_,end_).normalized();
    if((start_-end_).manhattanLength()<6) {
        int nearest=-1;double distance=144;
        for(int i=0;i<rows.size();++i){const auto d=position(i)-end_;const double sq=d.x()*d.x()+d.y()*d.y();if(sq<distance){distance=sq;nearest=i;}}
        if(nearest>=0)selected_.insert(rows[nearest].feature.id);
    }else for(int i=0;i<rows.size();++i)if(selection.contains(position(i).toPoint()))selected_.insert(rows[i].feature.id);
    update();if(selectionChanged)selectionChanged();
}
QColor CalibrationFitPlot::lineColor(int index)
{
    return QColor::fromHsl((211 + 137 * index) % 360, 175, 125);
}
void CalibrationFitPlot::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), palette().base());
    const auto text = palette().text().color();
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
        xmin = std::min(xmin, points[i].x() - deviations[i]); xmax = std::max(xmax, points[i].x() + deviations[i]);
        ymin = std::min(ymin, points[i].y()); ymax = std::max(ymax, points[i].y());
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
    const auto tick = [](double v){ return QString::number(v,'g',7); };
    const int yWidth = std::max(fm.horizontalAdvance(tick(ymin)), fm.horizontalAdvance(tick(ymax)));
    const QRectF box = QRectF(rect()).adjusted(line + yWidth + 18, 2*line+6, -std::max(24,fm.horizontalAdvance(tick(xmax))/2+4), -3*line-12);
    if (box.width()<20 || box.height()<20) return;
    const auto map = [&](double x,double y) {
        return QPointF(box.left()+(x-xmin)/(xmax-xmin)*box.width(),box.bottom()-(y-ymin)/(ymax-ymin)*box.height());
    };
    const int nx = std::clamp(int(box.width() / (fm.horizontalAdvance(tick(xmax)) + 24)), 1, 6);
    const int ny = std::clamp(int(box.height() / (2*line)), 1, 5);
    for (int i=0; i<=nx; ++i) {
        const double x = xmin + (xmax-xmin)*i/nx; const auto pos = map(x,ymin);
        painter.setPen(palette().mid().color()); painter.drawLine(pos,QPointF(pos.x(),box.top()));
        painter.setPen(text); painter.drawText(QRectF(pos.x()-80,box.bottom()+3,160,line),Qt::AlignCenter,tick(x));
    }
    for (int i=0; i<=ny; ++i) {
        const double y = ymin + (ymax-ymin)*i/ny; const auto pos = map(xmin,y);
        painter.setPen(palette().mid().color()); painter.drawLine(pos,QPointF(box.right(),pos.y()));
        painter.setPen(text); painter.drawText(QRectF(line,pos.y()-line,box.left()-line-5,2*line),Qt::AlignRight|Qt::AlignVCenter,tick(y));
    }
    painter.save(); painter.translate(line,box.center().y()); painter.rotate(-90);
    painter.drawText(QRectF(-box.height()/2,-line/2,box.height(),line),Qt::AlignCenter,QStringLiteral("参考浓度 C (%1)").arg(unit)); painter.restore();
    painter.drawText(QRectF(box.left(),box.bottom()+line+6,box.width(),2*line),Qt::AlignCenter,
                     QStringLiteral("归一化峰值 R（无量纲） · 横向误差棒 ±1 SD"));
    painter.save(); painter.setClipRect(box.adjusted(-1,-1,1,1));
    for (int i=0; i<curves.size(); ++i) {
        const auto& f = curves[i].parameters;
        painter.setPen(QPen(lineColor(i), i == selectedCurve ? 3 : 2,
                            i == activeCurve && i != selectedCurve ? Qt::DashLine : Qt::SolidLine));
        painter.drawLine(map(xmin,std::fma(f.a,xmin,f.b)),map(xmax,std::fma(f.a,xmax,f.b)));
    }
    painter.setPen(QPen(text,1.5)); painter.setBrush(palette().base());
    for (int i=0; i<points.size(); ++i) {
        const auto& pt = points[i]; auto a=map(pt.x()-deviations[i],pt.y()), b=map(pt.x()+deviations[i],pt.y());
        painter.drawLine(a,b);
        for (auto end : {a,b}) painter.drawLine(end-QPointF(0,3),end+QPointF(0,3));
        painter.drawEllipse(map(pt.x(),pt.y()),3.5,3.5);
    }
    painter.restore();
}
}
