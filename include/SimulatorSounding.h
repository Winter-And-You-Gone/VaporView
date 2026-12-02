#pragma once

#include <cmath>
#include <algorithm>
#include <QRandomGenerator>

namespace VaporView {
enum class SimulatorDataMode { Realistic, Random };

namespace Sounding {
inline double noise() { return 2.0 * QRandomGenerator::global()->generateDouble() - 1.0; }

// Constant cruise speed with two seconds of acceleration/deceleration at each end.
inline double leg(double t, double duration, double from, double to)
{
    constexpr double ramp = 2.0;
    const double speed = (to - from) / (duration - ramp);
    if (t < ramp) return from + speed * t * t / (2 * ramp);
    if (t > duration - ramp) return to - speed * (duration - t) * (duration - t) / (2 * ramp);
    return from + speed * (t - ramp / 2);
}

inline double soundingHeightM(double seconds)
{
    const double t = std::fmod(seconds, 112.0);
    if (t < 16) return leg(t, 16, 5, 60);
    if (t < 21) return 60;
    if (t < 40) return leg(t - 21, 19, 60, 130);
    if (t < 45) return 130;
    if (t < 64) return leg(t - 45, 19, 130, 200);
    if (t < 69) return 200;
    return leg(t - 69, 43, 200, 5);
}

inline constexpr double zoneTargetsC[] = {28,30,26.5,35,41.5,36,23,31};
inline constexpr double kSimulatedInSitu1368Slope = 8000.0;
inline constexpr double kSimulatedColumn816Slope = 20000000.0;

inline double saturationHpa(double c)
{
    return 6.1121 * std::exp((18.678 - c / 234.5) * c / (257.14 + c));
}

struct Observation {
    double heightM, pressurePa, temperatureC, humidityPct, cabinC, cabinHumidityPct, concentrationPpmv;
    double inSitu1368, column816;
};

inline Observation observeAt(double t, double lat, double lon, double agl, SimulatorDataMode mode)
{
    const double city = 0.5 + 0.5 * std::tanh((lon - 120.154) / 0.0018);
    const double south = 0.5 - 0.5 * std::tanh((lat - 30.233) / 0.0015);
    const double grove = std::exp(-std::pow((lat-30.253)/0.002,2) - std::pow((lon-120.136)/0.003,2));
    const double shade = (1-city) * (south + (1-south)*grove);
    const double lake = 1-city-shade;
    const bool random = mode == SimulatorDataMode::Random;
    const double baseC = 20.4 + 0.85*city - 0.65*lake - 0.20*shade
        + 0.06*std::sin(t/3) + (random ? 3.0 : 0.02)*noise();
    const double baseRh = 69 - 6.5*city + 5.5*lake + 2*shade
        + 0.6*std::sin(t/4) + (random ? 12.0 : 0.08)*noise();
    const double p0 = 101520 + 12*std::sin(t/1800);
    const double pressureNoise = 3*noise();
    struct Layer { double c, rh, pressure, ppmv; };
    const auto layer = [&](double h) {
        const double c = baseC - 0.0072*h + 0.18*std::expm1(-h/35);
        const double rh = std::clamp(baseRh - 0.075*h + 2.5*std::expm1(-h/45), 15.0, 98.0);
        const double vaporPa = rh*saturationHpa(c);
        const double tv = (c+273.15)/(1-0.378*vaporPa/p0);
        const double pressure = p0*std::exp(-9.7936*(7.2+h)/(287.05*tv)) + pressureNoise;
        return Layer{c,rh,pressure,1e6*vaporPa/pressure};
    };
    const auto air = layer(agl);
    const double cabin = std::clamp(32.8 + 0.35*(air.c-20) + 0.45*std::sin(t/65),31.5,34.0);
    const double lidar = 6 + agl + 0.35*std::sin(t/2.7) + 0.025*noise();
    constexpr int slices = 16;
    double sum = 0;
    for (int i=0;i<slices;++i) sum += layer(lidar*(i+0.5)/slices).ppmv;
    return {lidar, air.pressure, air.c, air.rh, cabin,
            std::clamp(air.rh*saturationHpa(air.c)/saturationHpa(cabin),15.0,75.0),
            air.ppmv, air.ppmv*0.10 + 4*noise(), 2*lidar*sum/slices*(1+0.004*noise())};
}

inline Observation observe(double t, SimulatorDataMode mode)
{
    return observeAt(t, 30.2556566, 120.1582333, soundingHeightM(t), mode);
}

// z is the offset from the line center in units of Gaussian linewidth (sigma).
inline double absorption(double z) { return std::exp(-0.5 * z * z); }
inline double secondHarmonic(double z) { return (1 - z * z) * absorption(z); }
}
}
