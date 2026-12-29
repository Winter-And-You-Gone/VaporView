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
    void setSelection(const QSet<QString>&, int focusRow = -1);
    QSet<QString> selection() const { return selected_; }
    // A point click supplies its raw row. A rectangle or empty click supplies -1.
    std::function<void(int)> selectionChanged;
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
private:
    Mode mode_;
    QVector<PeakRecord> rows_;
    int wavelength_ = 1368;
    QSet<QString> selected_;
    int focusRow_ = -1;
    QPoint start_, end_;
    bool dragging_ = false;
    QPair<double,double> bounds_{0,1};
    quint64 minTimeUs_ = 0, maxTimeUs_ = 0;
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
    int wavelength = 1368;
    int activeCurve = -1, selectedCurve = -1;
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent *) override;
};
}
