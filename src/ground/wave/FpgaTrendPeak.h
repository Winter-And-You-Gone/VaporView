#pragma once

#include "FpgaHarmonics.h"

namespace VaporView::FpgaWave
{
// Three-point boxcar with replicated endpoints. Its full-cycle mean H1 is
// identical to the input mean H1 because every sample contributes three times.
inline double filteredTrendPeak(const CompletedStream& cycle)
{
    if (cycle.dliaPoints.size() < 3) return qQNaN();
    HarmonicReferenceMean reference;
    double left = 0, center = 0, maximum = -std::numeric_limits<double>::infinity();
    for (qsizetype i = 0; i < cycle.dliaPoints.size(); ++i) {
        const auto& p = cycle.dliaPoints[i];
        const double h1 = cycle.format == 1 ? std::hypot(double(p.i1), double(p.q1)) : p.h1;
        const double h2 = cycle.format == 1 ? std::hypot(double(p.i2), double(p.q2)) : p.h2;
        if (h1 < 0) return qQNaN();
        reference.add(h1);
        if (i == 0) left = center = h2;
        else {
            maximum = std::max(maximum, left + center + h2);
            left = center;
            center = h2;
        }
    }
    maximum = std::max(maximum, left + center + center);
    return normalizedSecondHarmonic(reference.value(), maximum / 3.0);
}
}
