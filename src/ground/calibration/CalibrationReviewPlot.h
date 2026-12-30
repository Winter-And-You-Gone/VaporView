#pragma once
#include "CalibrationProject.h"
#include "ground/wave/WavePlotFrame.h"
#include <QWidget>
#include <array>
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
    VaporView::WavePlotFrame::FrameCache cache_{this};
    void drawPlot(QPainter &);
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
private:
    Mode mode_;
    QVector<PeakRecord> rows_;
    int wavelength_ = 816;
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
    int wavelength = 816;
    int activeCurve = -1, selectedCurve = -1;
    using QWidget::QWidget;
    void invalidatePlot() { cache_.invalidate(); }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    // Only the four rendered coefficients are needed from each full calibration dataset.
    using Line = std::array<double, 4>;
    static Line lineFor(const StageFit &curve);
    QVector<Line> cachedLines_;
    QVector<QPointF> cachedPoints_;
    QVector<double> cachedDeviations_;
    QString cachedUnit_;
    int cachedWavelength_ = 0, cachedSelection_ = -1;
    VaporView::WavePlotFrame::FrameCache cache_{this};
    void drawPlot(QPainter &);
};
}
