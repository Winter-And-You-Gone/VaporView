#pragma once
#include "CalibrationProject.h"
#include <QWidget>
#include <functional>

namespace VaporView::Ground::Calibration
{
class CalibrationReviewPlot final : public QWidget
{
public:
    enum class Mode { Review, Acquisition };
    explicit CalibrationReviewPlot(Mode mode = Mode::Review, QWidget *parent = nullptr);
    void setStage(const ConcentrationStage&, int wavelength);
    void setSelection(const QSet<QString>&);
    QSet<QString> selection() const { return selected_; }
    // A point click supplies its raw row. A box selection keeps the current page.
    std::function<void(int)> selectionChanged;
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
private:
    Mode mode_;
    ConcentrationStage stage_;
    int wavelength_ = 816;
    QSet<QString> selected_;
    QPoint start_, end_;
    bool dragging_ = false;
    QPair<double,double> bounds_{0,1};
    qint64 firstTimeUs_ = 0, lastTimeUs_ = 0;
    QSet<QString> excluded_;
    QRectF plotRect() const;
    QPointF position(int index, const QRectF& box) const;
    QPair<double,double> range() const;
};
class CalibrationFitPlot final : public QWidget
{
public:
    QVector<StageFit> curves;
    QVector<QPointF> points;
    QVector<double> deviations;
    QString unit;
    static QColor lineColor(int index);
    int wavelength = 816;
    int activeCurve = -1, selectedCurve = -1;
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent *) override;
};
}
