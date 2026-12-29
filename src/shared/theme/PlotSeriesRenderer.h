#pragma once

#include <QBitArray>
#include <QPaintEngine>
#include <QPainter>
#include <QPolygonF>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace VaporView::PlotSeriesRenderer
{
enum class Sampling { PixelExtrema, AllPoints };

// Keep entry, exit and both extrema in acquisition order in each screen column.
// A non-finite sample always terminates the current stroke.
template<typename PointAt>
void drawLine(QPainter &painter, int count, const QRectF &area, PointAt pointAt, Sampling sampling = Sampling::PixelExtrema)
{
    const double scale = painter.device()->devicePixelRatioF();
    const int columns = std::max(1, int(std::ceil(area.width() * scale)));
    const bool dense = sampling == Sampling::PixelExtrema && count > 2 * columns;
    const bool splitStroke = count > 128 && painter.testRenderHint(QPainter::Antialiasing) &&
        painter.paintEngine()->type() == QPaintEngine::Raster && painter.pen().style() == Qt::SolidLine &&
        painter.pen().brush().style() == Qt::SolidPattern && painter.pen().color().alpha() == 255 &&
        painter.opacity() == 1.0;
    QPolygonF line;
    line.reserve(dense ? std::min(count, 4 * columns) : count);
    int first = -1, low = 0, high = 0, last = 0;
    double column = 0, lowY = 0, highY = 0;
    const auto flushColumn = [&] {
        if (first < 0) return;
        line.append(pointAt(first));
        for (int index : {std::min(low, high), std::max(low, high)}) {
            if (index != first && index != last) line.append(pointAt(index));
        }
        if (last != first) line.append(pointAt(last));
        first = -1;
    };
    const auto flushLine = [&] {
        flushColumn();
        if (line.size() == 1) painter.drawPoint(line.first());
        else if (line.size() > 128 && splitStroke) {
            // Limit the rasterizer's antialiased stroke outline on dense,
            // high-amplitude waves; adjacent runs share their endpoint.
            constexpr qsizetype segmentsPerRun = 16;
            for (qsizetype i = 0; i + 1 < line.size(); i += segmentsPerRun)
                painter.drawPolyline(line.constData() + i,
                                     int(std::min(segmentsPerRun + 1, line.size() - i)));
        } else if (!line.isEmpty()) painter.drawPolyline(line);
        line.clear();
    };
    for (int i = 0; i < count; ++i) {
        const QPointF p = pointAt(i);
        if (!std::isfinite(p.y()) || !std::isfinite(p.x())) {
            flushLine();
        } else if (!dense) {
            line.append(p);
        } else {
            const double x = std::floor((p.x() - area.left()) * scale);
            if (first < 0 || x != column) {
                flushColumn();
                first = low = high = i;
                lowY = highY = p.y();
                column = x;
            }
            if (p.y() < lowY) { lowY = p.y(); low = i; }
            if (p.y() > highY) { highY = p.y(); high = i; }
            last = i;
        }
    }
    flushLine();
}

// Only coincident markers share a cell. Isolated outliers remain visible.
class ScatterCells
{
public:
    ScatterCells(const QRectF &area, int count, qreal cellSize)
        : origin_(area.topLeft()), step_(cellSize),
          columns_(std::max(1, int(std::ceil(area.width() / step_)) + 1)),
          rows_(std::max(1, int(std::ceil(area.height() / step_)) + 1))
    {
        // Even a short series can cluster in one cell. Use a sparse set when
        // a bitmap would cost more than a pointer per input sample.
        const qsizetype size = qsizetype(columns_) * rows_;
        if (size <= qsizetype(count) * 8 * qsizetype(sizeof(void *))) occupied_.resize(size);
    }

    bool accept(const QPointF &point)
    {
        const double x = std::floor((point.x() - origin_.x()) / step_);
        const double y = std::floor((point.y() - origin_.y()) / step_);
        if (!(x >= 0 && x < columns_ && y >= 0 && y < rows_)) return true;
        const qsizetype i = qsizetype(y) * columns_ + qsizetype(x);
        if (occupied_.isEmpty()) {
            const auto previousSize = sparse_.size();
            sparse_.insert(i);
            return sparse_.size() != previousSize;
        }
        if (occupied_.testBit(i)) return false;
        occupied_.setBit(i);
        return true;
    }

private:
    QPointF origin_;
    qreal step_;
    int columns_, rows_;
    QBitArray occupied_;
    QSet<qsizetype> sparse_;
};

template<typename PointAt>
void drawScatter(QPainter &painter, int count, const QRectF &area, qreal radius, PointAt pointAt)
{
    ScatterCells cells(area, count, radius / painter.device()->devicePixelRatioF());
    for (int i = 0; i < count; ++i) {
        const QPointF p = pointAt(i);
        if (std::isfinite(p.y()) && std::isfinite(p.x()) && cells.accept(p))
            painter.drawEllipse(p, radius, radius);
    }
}
}
