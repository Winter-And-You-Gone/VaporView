#pragma once
#include <atomic>

#include "FpgaHarmonics.h"

namespace VaporView::FpgaWave
{
// Percent positions are basis points. End zero follows the cycle length.
struct TrendWindow {
    int first = 0, end = 0;
    bool percent = false;
    std::pair<int,int> points(int n) const {
        auto point = [this,n](int x) { return percent ? int(qint64(x) * n / 10000) : std::min(x, n); };
        return {point(first), end ? point(end) : n};
    }
    quint64 key() const { return (quint64(first) << 32) | (quint64(end) << 1) | percent; }
    static TrendWindow decode(quint64 k) { return {int(k >> 32), int((k >> 1) & 0x7fffffff), bool(k & 1)}; }
};

// Snapshot both boundaries together, including across queued GUI delivery.
inline std::atomic<quint64> trendWindowKeys[2]{};
struct TrendResult {
    quint64 key;
    double peak = qQNaN(), unfiltered = qQNaN();
};

inline TrendResult trendPeak(const CompletedStream& cycle, double fullPeak)
{
    TrendResult result{trendWindowKeys[cycle.source & 1].load()};
    if (!std::isfinite(fullPeak)) return result;
    const auto window = TrendWindow::decode(result.key);
    const int n = int(cycle.dliaPoints.size());
    if (!window.first && !window.end) result.peak = fullPeak;
    if (!n || cycle.preview || quint32(n) != cycle.totalPoints) return result;
    const auto [first, end] = window.points(n);
    if (first >= end) return result;
    HarmonicReferenceMean reference;
    double maximum = -std::numeric_limits<double>::infinity(), raw = maximum;
    double left = 0, center = 0;
    bool filter = n >= 3;
    for (qsizetype i = 0; i < cycle.dliaPoints.size(); ++i) {
        const auto& p = cycle.dliaPoints[i];
        const double h1 = cycle.format == 1 ? std::hypot(double(p.i1), double(p.q1)) : p.h1;
        const double h2 = cycle.format == 1 ? std::hypot(double(p.i2), double(p.q2)) : p.h2;
        if (h1 < 0) filter = false;
        reference.add(h1);
        if (i < first || i >= end) continue;
        raw = std::max(raw, h2);
        // Replicate selected edges so excluded spikes cannot enter the filter.
        if (i == first) left = center = h2;
        else {
            maximum = std::max(maximum, left + center + h2);
            left = center;
            center = h2;
        }
    }
    maximum = std::max(maximum, left + center + center);
    const double original = result.key ? normalizedSecondHarmonic(reference.value(), raw) : fullPeak;
    const double filtered = filter ? normalizedSecondHarmonic(reference.value(), maximum / 3.0) : qQNaN();
    if (!std::isfinite(filtered)) return {result.key, original};
    return {result.key, filtered, original};
}
}
