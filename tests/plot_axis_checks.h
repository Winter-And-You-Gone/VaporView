#pragma once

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

inline void verify(QWidget *plot, qreal& left, const QFontMetrics& metrics, int padding)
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
    double previous = std::numeric_limits<double>::infinity();
    for (const auto& text : ticks) {
        bool ok = false;
        const double value = text.toDouble(&ok);
        if (!ok || !(value < previous) || metrics.horizontalAdvance(text) > left - padding)
            qFatal("%s invalid or clipped tick %s in %g px", qPrintable(plot->objectName()), qPrintable(text), left - padding);
        previous = value;
    }
}
}
