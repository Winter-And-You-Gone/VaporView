#pragma once

#include <QtGlobal>
#include <cmath>

namespace VaporView::FpgaUtc
{
// TIME's +/-1% qualifier is for triggering, not for UTC. The observed
// free-running EPSILON PPS (~+126 ppm) still passes hardware qualification.
constexpr quint32 NominalHz=100000000;
constexpr double CaptureToleranceHz=6000, TrackingToleranceHz=2500;
constexpr qint64 DriftPpm=20, MaxDriftUs=100000; // engineering budget, not an accuracy guarantee

inline qint64 driftUs(qint64 ageUs)
{
    return (ageUs*DriftPpm+999999)/1000000;
}

// One verified PPS and the calibrated rate in the same FPGA tick domain.
struct Reference {
    quint64 tick = 0, us = 0;
    double hz = 0;

    bool acceptsRate(double measured) const
    {
        return std::abs(measured-NominalHz)<=CaptureToleranceHz &&
            (!hz || std::abs(measured-hz)<=TrackingToleranceHz);
    }

    // Precondition: a calibrated rate and a tick at or after this reference.
    // Subtract before scaling so the absolute tick and epoch never go through double.
    qint64 elapsedUs(quint64 at) const
    {
        return qRound64(double(at-tick)*1000000.0/hz);
    }
};
}
