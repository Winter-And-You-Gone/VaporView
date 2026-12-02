#pragma once

#include <array>
#include <cmath>
#include <algorithm>

namespace VaporView::Ground::Devices
{
// Synthetic WGS84 navigation used by the FPGA protocol simulator.
struct FpgaSimulatorNavigation
{
    double latitudeRadians;
    double longitudeRadians;
    double heightM;
    double northM;
    double eastM;
    double downM;
    std::array<double, 3> velocityNed;
    std::array<double, 3> accelerationNed;
    double headingRadians;
    double headingRateRadiansPerSecond;
};

FpgaSimulatorNavigation fpgaSimulatorNavigationAt(double seconds);
double fpgaSimulatorNavigationLoopSeconds();

inline double simulatorCanopy(const FpgaSimulatorNavigation& nav)
{
    constexpr double degrees=57.29577951308232;
    return 0.5+0.5*std::cos((nav.longitudeRadians*degrees-120.136)*190)*std::cos((nav.latitudeRadians*degrees-30.253)*180);
}

struct SimulatorAttitude {
    double roll, pitch, yaw;
    std::array<double,3> angularVelocity;
    std::array<double,3> body(const std::array<double,3>& v) const
    {
        const double cr=std::cos(roll), sr=std::sin(roll), cp=std::cos(pitch), sp=std::sin(pitch);
        const double forward=std::cos(yaw)*v[0]+std::sin(yaw)*v[1];
        const double right=-std::sin(yaw)*v[0]+std::cos(yaw)*v[1];
        const double down=sp*forward+cp*v[2];
        return {cp*forward-sp*v[2], cr*right+sr*down, -sr*right+cr*down};
    }
};

inline SimulatorAttitude simulatorAttitudeAt(double t, const FpgaSimulatorNavigation& nav)
{
    constexpr double rad=0.017453292519943295;
    const auto angles = [=](double seconds, const FpgaSimulatorNavigation& n) {
        const double speed=std::hypot(n.velocityNed[0],n.velocityNed[1]);
        return std::array<double,2>{
            std::clamp(std::atan(speed*n.headingRateRadiansPerSecond/9.7936),-18*rad,18*rad)+0.3*rad*std::sin(seconds),
            std::clamp(0.65*std::atan2(-n.velocityNed[2],std::max(1.,speed))-1.2*rad,-12*rad,12*rad)+0.2*rad*std::sin(seconds*0.7)};
    };
    const auto [roll,pitch]=angles(t,nav);
    constexpr double dt=0.001;
    const auto before=angles(t-dt,fpgaSimulatorNavigationAt(t-dt));
    const auto after=angles(t+dt,fpgaSimulatorNavigationAt(t+dt));
    const double rollRate=(after[0]-before[0])/(2*dt), pitchRate=(after[1]-before[1])/(2*dt);
    const double yawRate=nav.headingRateRadiansPerSecond;
    return {roll,pitch,nav.headingRadians,{rollRate-yawRate*std::sin(pitch),
        pitchRate*std::cos(roll)+yawRate*std::sin(roll)*std::cos(pitch),
        -pitchRate*std::sin(roll)+yawRate*std::cos(roll)*std::cos(pitch)}};
}
}
