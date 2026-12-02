#pragma once
#include <QString>

namespace VaporView::Ground::Widgets
{
// Keep the familiar minimum width while exposing finer readings. Float telemetry
// uses the shortest decimals that round-trip to the received binary32 value.
inline QString environmentValueText(double value, int minimumDecimals)
{
    for (int decimals = minimumDecimals; decimals < 5; ++decimals) {
        const QString candidate = QString::number(value, 'f', decimals);
        const double rounded = candidate.toDouble();
        if (rounded == value || double(float(rounded)) == value)
            return candidate;
    }
    return QString::number(value, 'f', 5);
}
}
