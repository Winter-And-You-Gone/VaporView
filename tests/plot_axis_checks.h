#pragma once

#include "shared/theme/PlotAxis.h"
#include <QWidget>
#include <QPixmap>
#include <QDebug>
#include <limits>

namespace PlotAxisChecks
{
inline const QList<QPair<double, double>> ranges{{2, 49}, {0, 20}, {-1000, 1000}, {.001, .009}};

inline QFont scaledFont(const QWidget& widget, int percent)
{
    QFont font = widget.font();
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() * percent / 100);
    else
        font.setPixelSize(qRound(font.pixelSize() * percent / 100.));
    return font;
}

inline void checkScale(qreal& previous, qreal left)
{
    if (left <= previous) qFatal("scaled margin did not grow: %g -> %g", previous, left);
    previous = left;
}

inline void verify(QWidget *plot, qreal& left, const QFont& font, int padding)
{
    if (plot->grab().isNull()) qFatal("could not render plot");
    const qreal actual = plot->property("plotAreaLeft").toReal();
    if (!left) left = actual;
    if (actual <= 0 || actual != left)
        qFatal("%s axis moved from %g to %g", qPrintable(plot->objectName()), left, actual);
    auto ticks = plot->property("yAxisTickLabels").toStringList();
    if (ticks.isEmpty()) {
        for (const char *key : {"yAxisTopLabel", "yAxisMiddleLabel", "yAxisBottomLabel"})
            ticks.append(plot->property(key).toString());
    }
    if (ticks.size() < 2) qFatal("missing axis ticks");
    const QFontMetrics metrics(font);
    const int width = int(left) - padding;
    double previous = std::numeric_limits<double>::infinity();
    for (const auto& text : ticks) {
        bool ok = false;
        const double value = text.toDouble(&ok);
        if (!ok || !std::isfinite(value) || !(value < previous))
            qFatal("%s invalid or clipped tick %s in %g px", qPrintable(plot->objectName()), qPrintable(text), left - padding);
        // Render with transparent guard bands so even compressed scientific labels
        // are checked at the drawing font and actual available width.
        QImage ink(width + 16, metrics.height() + 8, QImage::Format_ARGB32_Premultiplied);
        ink.fill(Qt::transparent);
        QPainter painter(&ink);
        painter.setFont(font);
        VaporView::PlotAxis::drawLabel(painter, QRectF(8, 4, width, metrics.height()), text);
        painter.end();
        bool visible = false;
        for (int y = 0; y < ink.height(); ++y)
            for (int x = 0; x < ink.width(); ++x)
                if (qAlpha(ink.pixel(x, y))) {
                    if (x < 8 || x >= width + 8) qFatal("tick crossed gutter: %s", qPrintable(text));
                    visible = true;
                }
        if (!visible) qFatal("missing tick: %s", qPrintable(text));
        previous = value;
    }
}
}
