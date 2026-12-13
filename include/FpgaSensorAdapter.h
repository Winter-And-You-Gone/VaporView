#pragma once

#include "FpgaSensorDecoder.h"
#include "data_types.h"
#include "Ai8TemperatureControllerProtocol.h"
#include <QMap>

namespace VaporView::FpgaSensor
{
struct Ai8Sample
{
    int channel = 1;
    double measuredC = 0.0;
    double setpointC = 0.0;
    double displayedSetpointC = 0.0;
    quint32 outputRaw = 0;
    quint8 alarm = 0;
    quint8 control = 0;
    quint16 host = 0;
    quint32 deviceStatus = 0;
    quint32 deviceError = 0;
    quint32 sampleCounter = 0;
    quint32 setResultRaw = 0;
    bool online = false;
    bool snapshotValid = false;
    bool measurementValid = false;
    bool inputError = false;
    bool systemFault = false;
    bool globalAlarm = false;
    bool alarmActive = false;
    bool setResultValid = false;
    bool setSucceeded = false;
};

struct EpsilonDisplayPosition
{
    double latitude, longitude, height;
    std::chrono::steady_clock::time_point received;
    bool rawGnss;
};

struct AdaptedMeasurements
{
    Reading reading;
    double sampleRateHz = 0.0;
    std::optional<EpsilonData> epsilon;
    std::optional<Ai8Sample> ai8;
    std::optional<Ai8TemperatureControllerProtocol::LiveData> ai8Live;
    std::optional<EpsilonDisplayPosition> epsilonDisplayPosition;
    bool epsilonStatusFresh = false;
    bool orientationInitialized = false;
    bool navigationInitialized = false;
    bool headingInitialized = false;
    bool utcInitialized = false;
    bool attitudeValid = false;
    bool navigationValid = false;
    bool utcValid = false;
    // Valid measurement times survive coalescing with unrelated EPSILON packets.
    std::optional<std::chrono::steady_clock::time_point> epsilonPositionTime;
    std::optional<std::chrono::steady_clock::time_point> epsilonVelocityTime;
};

class FpgaSensorAdapter
{
public:
    // Host policy in FPGA timestamp ticks; deliberately not a protocol constant.
    explicit FpgaSensorAdapter(quint64 epsilonStatusMaxAgeTicks = 200000000,
                               int ai8Channel = 1);
    AdaptedMeasurements accept(const Reading &reading);
    void reset();
    void resetRate(quint16 source) {
        rates_.remove(source);
        if(source==0x42) {
            btHeadingTick_.reset();btAltitudeTick_.reset();btUtcTick_.reset();btFixTick_.reset();
            rawPosition_.reset();fusedPosition_.reset();
            epsilon_={};epsilonStatusTimestamp_.reset();epsilonPosition_={};epsilonVelocity_={};
            for(int id=0;id<256;++id)rates_.remove(quint16(0x4200+id));
        }
        if(source==0x46) {for(int i=1;i<=8;++i)rates_.remove(quint16(0x4600+i));ai8ScanSnapshots_={};ai8ScanTicks_={};ai8ScanConsecutiveFailures_={};}
        if(source==0x4a)for(int i=1;i<=2;++i)rates_.remove(quint16(0x4a00+i));
    }
    void setAi8Channel(int channel) { ai8Channel_ = channel; }
    void setAi8PollIntervalMs(quint32 pollMs) {
        ai8ScanMaxAgeTicks_ = qMax<quint64>(500000000ULL, quint64(pollMs) * 300000ULL);
    }

private:
    struct RateWindow {
        quint64 start = 0, last = 0, count = 0;
        double hz = 0.0;
    };
    double updateRate(const Reading &reading, quint16 key);
    struct NavigationSample {
        std::optional<quint64> tick;
        std::chrono::steady_clock::time_point received{};
        bool valid = false;
        bool requiresStatus = true;
    };
    QMap<quint16, RateWindow> rates_;
    QByteArray bmpCalibration_;
    SensorKind navigationKind_ = SensorKind::Unknown;
    std::optional<quint64> btHeadingTick_, btAltitudeTick_, btUtcTick_, btFixTick_;
    EpsilonData epsilon_;
    std::optional<quint64> epsilonStatusTimestamp_;
    NavigationSample epsilonPosition_, epsilonVelocity_;
    struct DisplaySample {
        quint64 tick;
        EpsilonDisplayPosition position;
    };
    std::optional<DisplaySample> rawPosition_, fusedPosition_;
    quint64 epsilonStatusMaxAgeTicks_;
    int ai8Channel_;
    quint64 ai8ScanMaxAgeTicks_ = 500000000ULL;
    std::array<std::optional<Ai8Sample>,8> ai8ScanSnapshots_;
    std::array<quint64,8> ai8ScanTicks_{};
    std::array<int,8> ai8ScanConsecutiveFailures_{};
};
} // namespace VaporView::FpgaSensor
