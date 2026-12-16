#pragma once

#include <QPainter>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>

namespace VaporView::PlotAxis
{
inline int labelWidth(const QFontMetrics& fm)
{
    return fm.horizontalAdvance(QStringLiteral("-8.88e-88"));
}

// Scale both sides before subtracting when the domain crosses zero and
// exceeds the representable double span. Constant series sit at mid-height.
inline double normalized(double value, double low, double high)
{
    if (!(high > low)) return .5;
    const double span = high - low;
    if (std::isfinite(span)) return (value - low) / span;
    return (value * .5 - low * .5) / (high * .5 - low * .5);
}

// Generate the entire scale together. Prefer ordinary decimals, then use
// significant digits for extreme magnitudes or a large common offset.
inline QStringList ticks(double low, double high, int intervals, const QFontMetrics& fm, int width)
{
    const bool crossesZero = low < 0 && high > 0;
    const double step = crossesZero
        ? high / intervals - low / intervals
        : (high - low) / intervals;
    if (!(high > low)) {
        QStringList labels(intervals + 1, QString());
        labels[intervals / 2] = QString::number(low, 'g', 4);
        return labels;
    }
    if (intervals == 1 && !std::isfinite(step))
        return {QString::number(high, 'g', 4), QString::number(low, 'g', 4)};
    // Keep tenths on ordinary scales, and two significant digits of a sub-unit step.
    const int decimals = step >= 100 || step == 0 ? 0 : std::clamp(1 - int(std::floor(std::log10(step))), 1, 8);
    QStringList labels;
    constexpr int maxDigits = std::numeric_limits<double>::max_digits10;
    for (int digits = 2; digits <= maxDigits; ++digits) {
        const bool fixed = digits == 2;
        labels.clear();
        bool fits = true;
        double previous = std::numeric_limits<double>::infinity();
        for (int i = 0; i <= intervals; ++i) {
            double value = crossesZero
                ? high * (double(intervals - i) / intervals) + low * (double(i) / intervals)
                : (i == intervals ? low : high - i * step);
            if (std::abs(value) < step * 1e-10) value = 0;
            QString label = fixed ? QString::number(value, 'f', decimals)
                                  : QString::number(value, 'g', digits);
            if (fixed && decimals) {
                while (label.endsWith('0')) label.chop(1);
                if (label.endsWith('.')) label.chop(1);
                if (label == "-0") label = "0";
            }
            label.replace("e+0", "e").replace("e+", "e").replace("e-0", "e-");
            const double rounded = label.toDouble();
            if (rounded >= previous || std::abs(rounded - value) > step * .05) {
                if (digits == maxDigits) {
                    labels.append(QString());
                    continue;
                }
                break;
            }
            previous = rounded;
            labels.append(label);
            fits = fits && fm.horizontalAdvance(label) <= width;
        }
        if (labels.size() == intervals + 1 && (fits || !fixed)) return labels;
    }
    return labels;
}

// Very close values can require more significant digits than the fixed gutter.
// Preserve the digits and the axis position even in that case.
inline void drawLabel(QPainter& painter, QRectF box, const QString& label)
{
    const int width = painter.fontMetrics().horizontalAdvance(label);
    if (width <= box.width()) {
        painter.drawText(box, Qt::AlignRight | Qt::AlignVCenter, label);
        return;
    }
    painter.save();
    painter.translate(box.topLeft());
    painter.scale(box.width() / width, 1);
    painter.drawText(QRectF(0, 0, width, box.height()), Qt::AlignRight | Qt::AlignVCenter, label);
    painter.restore();
}
}
