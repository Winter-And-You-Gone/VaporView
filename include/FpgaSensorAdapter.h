#pragma once

#include "FpgaSensorDecoder.h"
#include "data_types.h"
#include "Ai8TemperatureControllerProtocol.h"
#include <QMap>
#include <limits>

namespace VaporView::FpgaSensor
{
inline quint64 ai8ScanWindowMs(quint32 pollIntervalMs, quint32 timeoutMs = 0, quint32 retryLimit = 0)
{
    const quint64 retryRoundMs = 8ULL * qMin<quint64>(timeoutMs, 2000ULL) * (qMin<quint64>(retryLimit, 3ULL) + 1ULL);
    return qMax<quint64>(5000ULL, 3ULL * qMax<quint64>(pollIntervalMs, retryRoundMs));
}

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
    void recordObservationEpoch(const Reading& lastPacket, quint8 receiver);
    void reset();
    void resetRate(quint16 source) {
        rates_.remove(source);
        if(source==0x42) {
            btHeadingTick_.reset();btAltitudeTick_.reset();btUtcTick_.reset();btFixTick_.reset();
            rawPosition_.reset();fusedPosition_.reset();
            epsilon_={};epsilonStatusTimestamp_.reset();epsilonPosition_={};epsilonVelocity_={};
            for(int id=0;id<256;++id)rates_.remove(quint16(0x4200+id));
            observationRates_.clear();
        }
        if(source==0x46) {for(int i=1;i<=8;++i)rates_.remove(quint16(0x4600+i));ai8ScanSnapshots_={};ai8ScanTicks_={};ai8ScanConsecutiveFailures_={};}
        if(source==0x4a)for(int i=1;i<=2;++i)rates_.remove(quint16(0x4a00+i));
    }
    void setAi8Channel(int channel) { ai8Channel_ = channel; }
    void setAi8PollIntervalMs(quint32 pollMs) {
        setAi8ScanTiming(pollMs);
    }
    void setAi8ScanTiming(quint32 pollMs, quint32 timeoutMs = 0, quint32 retryLimit = 0) {
        ai8ScanMaxAgeTicks_ = ai8ScanWindowMs(pollMs, timeoutMs, retryLimit) * 100000ULL;
    }
    void deferAi8ScanExpiry(quint64 pauseTicks) {
        for (size_t i = 0; i < ai8ScanSnapshots_.size(); ++i) {
            if (ai8ScanSnapshots_[i])
                ai8ScanTicks_[i] += qMin(pauseTicks, std::numeric_limits<quint64>::max() - ai8ScanTicks_[i]);
        }
    }

private:
    struct RateWindow {
        quint64 start = 0, last = std::numeric_limits<quint64>::max(), count = 0;
        double hz = 0.0;
        double record(quint64 tick);
    };
    double updateRate(const Reading &reading, quint16 key);
    struct NavigationSample {
        std::optional<quint64> tick;
        std::chrono::steady_clock::time_point received{};
        bool valid = false;
        bool requiresStatus = true;
    };
    QMap<quint16, RateWindow> rates_;
    QMap<quint8, RateWindow> observationRates_;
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
    // Bus pauses change expiry only. Trend deduplication needs the original FPGA tick.
    std::array<quint64,8> ai8SampleTicks_{};
    std::array<int,8> ai8ScanConsecutiveFailures_{};
};
} // namespace VaporView::FpgaSensor
