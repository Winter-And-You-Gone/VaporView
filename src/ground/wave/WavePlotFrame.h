#pragma once

#include "shared/theme/AppTheme.h"
#include "shared/theme/PlotSeriesRenderer.h"

#include <QPainter>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace VaporView::WavePlotFrame
{
struct PlotTheme
{
    bool dark;
    QColor background;
    QColor grid;
    QColor border;
    QColor text;
    QColor mutedText;
};

inline PlotTheme plotThemeFor(bool dark)
{
    return {
        dark,
        appThemeColor(AppThemeColor::Surface, dark),
        appThemeColor(AppThemeColor::PlotGrid, dark),
        appThemeColor(AppThemeColor::PlotBorder, dark),
        appThemeColor(AppThemeColor::PlotText, dark),
        appThemeColor(AppThemeColor::PlotMutedText, dark)
    };
}

inline PlotTheme plotThemeFor(const QWidget *widget)
{
    return plotThemeFor(isDarkThemePalette(widget->palette()));
}

template<typename PointAt>
void drawPeakSeries(QPainter &painter, const QRectF &area, int count, bool dark, bool single,
                    bool scatter, PointAt pointAt)
{
    const QColor color = appThemeColor(single ? AppThemeColor::PlotSeriesWaveBlue
                                              : AppThemeColor::PlotSeriesWaveOrange, dark);
    painter.save();
    if (scatter || count == 1) {
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        PlotSeriesRenderer::drawScatter(painter, count, area, single ? 2.2 : 2.5, pointAt);
    } else {
        painter.setPen(QPen(color, single ? 1.0 : 1.5));
        PlotSeriesRenderer::drawLine(painter, count, area, pointAt);
    }
    painter.restore();
}

inline int minimumPlotHeightForYTicks(int labelHeight, int tickCount = 4)
{
    const int h = std::max(10, labelHeight);
    const int intervals = std::max(1, tickCount - 1);
    if (intervals == 1) return std::max(1, 2 * h - 2);
    // End labels are clamped inside the frame. Allow one pixel for rounding.
    return std::max(1, int(std::ceil(intervals * (1.5 * h - 2.0))) + 1);
}

inline int adaptiveYIntervals(qreal plotHeight, int labelHeight, int minIntervals = 3, int maxIntervals = 12)
{
    const qreal step = std::max<qreal>(34.0, static_cast<qreal>(std::max(10, labelHeight)) * 2.2);
    return std::clamp(static_cast<int>(std::floor(plotHeight / step)), minIntervals, maxIntervals);
}

inline void drawGrid(QPainter &painter, const QRectF &plotRect, int intervals, const PlotTheme &theme, int yIntervals = 6)
{
    painter.setPen(QPen(theme.grid, 1));
    for (int i = 0; i <= intervals; ++i)
    {
        const qreal x = plotRect.left() + plotRect.width() * i / static_cast<qreal>(intervals);
        painter.drawLine(QPointF(x, plotRect.top()), QPointF(x, plotRect.bottom()));
    }
    const int horizontalIntervals = std::max(1, yIntervals);
    for (int i = 0; i <= horizontalIntervals; ++i)
    {
        const qreal y = plotRect.top() + plotRect.height() * i / static_cast<qreal>(horizontalIntervals);
        painter.drawLine(QPointF(plotRect.left(), y), QPointF(plotRect.right(), y));
    }

    painter.setPen(QPen(theme.border, 1));
    painter.drawRect(plotRect);
}
}
