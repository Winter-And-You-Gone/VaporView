#include "FpgaSensorAdapter.h"
#include "EpsilonProtocol.h"

#include <cmath>

namespace VaporView::FpgaSensor
{
namespace
{
double unsigned16(const QByteArray &b, int i)
{
    return quint16(quint8(b[i])) | (quint16(quint8(b[i + 1])) << 8);
}
double signed16(const QByteArray &b, int i) { return qint16(unsigned16(b, i)); }
double signed8(const QByteArray &b, int i) { return qint8(b[i]); }
bool compensate(const QByteArray &b, quint32 rawP, quint32 rawT, double &p, double &t)
{
    if (b.size() != 21 || rawP >= 0x1000000 || rawT >= 0x1000000) return false;
    // Bosch BMP390 Table 24 / appendix 8.4--8.6; calibration 0x31..0x45.
    const double t1 = std::ldexp(unsigned16(b, 0), 8);
    const double t2 = std::ldexp(unsigned16(b, 2), -30);
    const double t3 = std::ldexp(signed8(b, 4), -48);
    const double p1 = std::ldexp(signed16(b, 5) - 16384, -20);
    const double p2 = std::ldexp(signed16(b, 7) - 16384, -29);
    const double p3 = std::ldexp(signed8(b, 9), -32);
    const double p4 = std::ldexp(signed8(b, 10), -37);
    const double p5 = std::ldexp(unsigned16(b, 11), 3);
    const double p6 = std::ldexp(unsigned16(b, 13), -6);
    const double p7 = std::ldexp(signed8(b, 15), -8);
    const double p8 = std::ldexp(signed8(b, 16), -15);
    const double p9 = std::ldexp(signed16(b, 17), -48);
    const double p10 = std::ldexp(signed8(b, 19), -48);
    const double p11 = std::ldexp(signed8(b, 20), -65);
    const double delta = rawT - t1;
    t = delta * t2 + delta * delta * t3;
    const double tSquared = t * t, tCubed = tSquared * t;
    const double raw = rawP;
    p = p5 + p6*t + p7*tSquared + p8*tCubed
        + raw*(p1 + p2*t + p3*tSquared + p4*tCubed)
        + raw*raw*(p9 + p10*t) + raw*raw*raw*p11;
    return std::isfinite(p) && std::isfinite(t);
}
bool horizontalPositionValid(const EpsilonData &d)
{
    return std::isfinite(d.latitude_deg) && std::abs(d.latitude_deg) <= 90
        && std::isfinite(d.longitude_deg) && std::abs(d.longitude_deg) <= 180;
}
bool llhFinite(const EpsilonData &d)
{
    return horizontalPositionValid(d) && std::isfinite(d.height_m);
}
bool velocityFinite(const EpsilonData &d)
{
    return std::isfinite(d.vel_n_mps) && std::isfinite(d.vel_e_mps) && std::isfinite(d.vel_d_mps);
}
}

FpgaSensorAdapter::FpgaSensorAdapter(quint64 maxAge, int channel)
    : epsilonStatusMaxAgeTicks_(maxAge), ai8Channel_(channel) {}

void FpgaSensorAdapter::reset()
{
    navigationKind_=SensorKind::Unknown;
    btHeadingTick_.reset();btAltitudeTick_.reset();btUtcTick_.reset();btFixTick_.reset();
    rates_.clear();
    bmpCalibration_.clear();
    rawPosition_.reset();fusedPosition_.reset();
    epsilon_ = EpsilonData{};
    epsilonStatusTimestamp_.reset();
    epsilonPosition_={};epsilonVelocity_={};
    ai8ScanSnapshots_={};ai8ScanTicks_={};ai8ScanConsecutiveFailures_={};
}

double FpgaSensorAdapter::updateRate(const Reading &reading, quint16 key)
{
    // Count before presentation coalesces readings. FPGA ticks describe the
    // data cadence even when USB delivers a burst or a replay runs faster.
    if (!(reading.flags & 1)) return 0.0;
    auto it = rates_.find(key);
    if (it == rates_.end() || reading.timestamp < it->last
        || reading.timestamp - it->last > 500000000) {
        rates_[key] = {reading.timestamp, reading.timestamp, 0, 0.0};
        return 0.0;
    }
    it->last = reading.timestamp;
    ++it->count;
    const quint64 elapsed = reading.timestamp - it->start;
    if (elapsed >= 100000000) {
        it->hz = double(it->count) * 100000000.0 / double(elapsed);
        it->start = reading.timestamp;
        it->count = 0;
    }
    return it->hz;
}

AdaptedMeasurements FpgaSensorAdapter::accept(const Reading &input)
{
    AdaptedMeasurements out;
    out.reading = input;
    if (!input.validity.structure || !input.validity.crc) return out;
    if (input.source==0x42 && navigationKind_!=input.kind) {
        resetRate(0x42);
        navigationKind_=input.kind;
    }
    if (input.kind == SensorKind::Bt982) {
        const auto now=std::chrono::steady_clock::now();
        constexpr double missing=std::numeric_limits<double>::quiet_NaN();
        const auto type=input.rawPayload.left(6).right(3);
        const auto fresh=[&](const std::optional<quint64>& tick) {
            return tick && input.timestamp>=*tick && input.timestamp-*tick<=epsilonStatusMaxAgeTicks_;
        };
        if(!input.validity.deviceOnline || (input.flags&16))resetRate(0x42);
        else if(type=="GGA" || type=="RMC") {
            if(input.latitudeDeg && input.longitudeDeg && input.validity.measurement) {
                if(type=="GGA") {
                    if(input.altitudeM) {epsilon_.height_m=*input.altitudeM;btAltitudeTick_=input.timestamp;}
                    else btAltitudeTick_.reset();
                    static constexpr int fixCodes[]={0,3,4,3,6,5};
                    epsilon_.gnss_fix_code=fixCodes[input.ggaQuality.value_or(0)];
                    epsilon_.gnss_satellites=input.gnssSatellites.value_or(-1);
                    epsilon_.hdop=input.hdop.value_or(missing);
                    epsilon_.diff_age_s=input.diffAgeS.value_or(missing);
                    btFixTick_=input.timestamp;
                } else if(input.gnssUtcMs) {
                    epsilon_.utc_unix_s=*input.gnssUtcMs/1000;
                    epsilon_.utc_microseconds=quint32(*input.gnssUtcMs%1000)*1000;
                    btUtcTick_=input.timestamp;
                } else btUtcTick_.reset();
                epsilon_.latitude_deg=*input.latitudeDeg;
                epsilon_.longitude_deg=*input.longitudeDeg;
                epsilonPosition_={input.timestamp,now,true,false};
            } else {
                epsilonVelocity_={};
                epsilonPosition_={};btAltitudeTick_.reset();btUtcTick_.reset();btFixTick_.reset();
            }
        } else if(type=="THS" || input.rawPayload.startsWith("#HEADINGA,")) {
            if(input.trueHeadingDeg && input.validity.measurement) {
                epsilon_.yaw_deg=*input.trueHeadingDeg;
                btHeadingTick_=input.timestamp;
            } else btHeadingTick_.reset();
        }
        if((type=="RMC" || type=="VTG") && input.validity.deviceOnline && !(input.flags&16)) {
            epsilon_.gnss_speed_mps=input.gnssSpeedMps.value_or(missing);
            epsilon_.gnss_course_deg=input.gnssCourseDeg.value_or(missing);
            epsilonVelocity_={input.timestamp,now,input.gnssSpeedMps || input.gnssCourseDeg,false};
        }
        // Ground track is not a NED velocity vector or an antenna heading.
        epsilon_.vel_n_mps=epsilon_.vel_e_mps=epsilon_.vel_d_mps=missing;
        if(!fresh(epsilonVelocity_.tick)) {
            epsilonVelocity_={};
            epsilon_.gnss_speed_mps=epsilon_.gnss_course_deg=missing;
        }
        epsilon_.gnss_velocity_valid=epsilonVelocity_.valid && std::isfinite(epsilon_.gnss_speed_mps);
        if(epsilonVelocity_.valid)out.epsilonVelocityTime=epsilonVelocity_.received;
        out.navigationValid=fresh(epsilonPosition_.tick);
        if(out.navigationValid)out.epsilonPositionTime=epsilonPosition_.received;
        else epsilon_.latitude_deg=epsilon_.longitude_deg=epsilon_.height_m=std::numeric_limits<double>::quiet_NaN();
        if(!fresh(btAltitudeTick_))epsilon_.height_m=std::numeric_limits<double>::quiet_NaN();
        if(!fresh(btFixTick_)) {
            epsilon_.gnss_fix_code=out.navigationValid?2:0;
            epsilon_.gnss_satellites=-1;
            epsilon_.hdop=epsilon_.diff_age_s=missing;
        }
        out.utcValid=epsilon_.gnss_time_valid=fresh(btUtcTick_);
        if(!out.utcValid){epsilon_.utc_unix_s=0;epsilon_.utc_microseconds=0;}
        epsilon_.heading_valid=fresh(btHeadingTick_);
        if(!epsilon_.heading_valid)epsilon_.yaw_deg=std::numeric_limits<double>::quiet_NaN();
        epsilon_.roll_deg=epsilon_.pitch_deg=std::numeric_limits<double>::quiet_NaN();
        epsilon_.hardware_name="BT982-K2";
        epsilon_.timestamp=now;
        epsilon_.valid=input.validity.deviceOnline && !(input.flags&16);
        ++epsilon_.raw_frame_count;
        out.epsilon=epsilon_;
    }
    else if (input.kind == SensorKind::Bmp390)
    {
        if (!input.bmpCalibration.isEmpty())
            bmpCalibration_ = input.bmpCalibration.size() == 21 ? input.bmpCalibration : QByteArray{};
        out.reading.pressurePa.reset();
        out.reading.temperatureC.reset();
        out.reading.validity.measurement = false;
        double p, t;
        if (input.validity.measurement && input.bmpPressureRaw && input.bmpTemperatureRaw
            && compensate(bmpCalibration_, *input.bmpPressureRaw, *input.bmpTemperatureRaw, p, t))
        {
            out.reading.pressurePa = p;
            out.reading.temperatureC = t;
            out.reading.validity.measurement = true;
        }
    }
    else if (input.kind == SensorKind::Ai8 && (input.schema == 2 || input.schema == 3))
    {
        Ai8Sample s;
        s.channel = input.schema==3?int(input.ai8Channel.value_or(0)):ai8Channel_;
        s.deviceStatus = input.ai8DeviceStatus.value_or(0);
        s.deviceError = input.ai8DeviceError.value_or(0);
        s.sampleCounter = input.ai8SampleCounter.value_or(0);
        s.online = (s.deviceStatus & 1) != 0;
        s.snapshotValid = input.validity.measurement && s.online
            && (s.deviceStatus & 0x1ffe) == 0 && input.ai8PvRaw && input.ai8SpRaw
            && input.ai8SvRaw && input.ai8OpRaw && input.ai8Alarm && input.ai8Control
            && input.ai8Host && input.ai8SetResult && input.ai8SampleCounter;
        s.measuredC = input.ai8PvRaw.value_or(0) / 10.;
        s.setpointC = input.ai8SpRaw.value_or(0) / 10.;
        s.displayedSetpointC = input.ai8SvRaw.value_or(0) / 10.;
        s.outputRaw = input.ai8OpRaw.value_or(0);
        s.alarm = quint8(input.ai8Alarm.value_or(0));
        s.control = quint8(input.ai8Control.value_or(0));
        s.host = quint16(input.ai8Host.value_or(0));
        s.inputError = (s.alarm & 1) != 0;
        s.systemFault = (s.host & 0x100) != 0;
        s.globalAlarm = (s.host & 0x200) != 0;
        // Input errors invalidate this channel's PV. A threshold alarm or an
        // alarm elsewhere in the instrument does not invalidate a good input.
        s.measurementValid = s.snapshotValid && !s.inputError && !s.systemFault;
        s.alarmActive = s.alarm != 0 || s.systemFault || s.globalAlarm;
        s.setResultRaw = input.ai8SetResult.value_or(0);
        s.setResultValid = (s.setResultRaw & 0x10000) != 0;
        s.setSucceeded = s.setResultValid && (s.setResultRaw & 0xffff) == 0;
        out.ai8 = s;
        Ai8TemperatureControllerProtocol::LiveData live;
        live.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
        live.setpointsC.fill(std::numeric_limits<double>::quiet_NaN());
        live.setpointsValid = true;
        if (s.channel >= 1 && s.channel <= Ai8TemperatureControllerProtocol::kChannelCount)
        {
            const int index = s.channel - 1;
            if (s.measurementValid) live.measuredC[index] = s.measuredC;
            if (s.snapshotValid) live.setpointsC[index] = s.setpointC;
            const int shift = s.channel % 2 ? 8 : 0;
            live.alarmStatusRegisters[index / 2] = quint16(s.alarm) << shift;
            if(s.snapshotValid)live.controlStates[index]=Ai8TemperatureControllerProtocol::decodeChannelControlState(quint16(s.control)<<8,1);
            live.valid = s.measurementValid;
            if(s.snapshotValid) {
                live.detailedChannel=quint8(s.channel);live.setpointC=s.setpointC;live.displayedSetpointC=s.displayedSetpointC;
                live.outputRaw=quint16(s.outputRaw);live.alarmRaw=s.alarm;live.controlRaw=s.control;
            }
            // The FPGA snapshot supplies exactly one channel, not all eight.
            // Global all-channel validity flags must remain false.
            live.mainStatusRaw = s.host;
            live.mainStatusValid = s.snapshotValid;
        }
        if(input.schema==3 && s.channel>=1 && s.channel<=8) {
            live.sampleTicksValid=true;
            for(int i=0;i<8;++i) {
                if(input.timestamp<ai8ScanTicks_[i] || input.timestamp-ai8ScanTicks_[i]>ai8ScanMaxAgeTicks_) {
                    ai8ScanSnapshots_[i].reset();
                }
            }
            const int index = s.channel - 1;
            if (s.snapshotValid && s.systemFault) {
                ai8ScanSnapshots_ = {};
                ai8ScanTicks_ = {};
                ai8ScanConsecutiveFailures_ = {};
            } else if (s.snapshotValid) {
                ai8ScanTicks_[index] = input.timestamp;
                ai8ScanSnapshots_[index] = s;
                ai8ScanConsecutiveFailures_[index] = 0;
            } else if (ai8ScanConsecutiveFailures_[index] < 2 && ++ai8ScanConsecutiveFailures_[index] == 2) {
                ai8ScanSnapshots_[index].reset();
            }
            live.valid=false;
            bool allSnapshots=true;
            for(int i=0;i<8;++i) {
                const auto& cached=ai8ScanSnapshots_[i];
                allSnapshots&=cached.has_value();
                if(!cached)continue;
                live.sampleTicks[i]=ai8ScanTicks_[i];
                if(cached->measurementValid)live.measuredC[i]=cached->measuredC;
                live.setpointsC[i]=cached->setpointC;
                const int shift=(i+1)%2?8:0;
                const quint16 mask=quint16(0xffu<<shift);
                live.alarmStatusRegisters[i/2]=(live.alarmStatusRegisters[i/2]&~mask)|(quint16(cached->alarm)<<shift);
                live.controlStates[i]=Ai8TemperatureControllerProtocol::decodeChannelControlState(quint16(cached->control)<<8,1);
                live.valid|=cached->measurementValid;
            }
            live.alarmStatusValid=allSnapshots;
            live.controlStatesValid=allSnapshots;
        }
        out.ai8Live = live;
        out.reading.validity.measurement = s.measurementValid;
    }
    else if (input.kind == SensorKind::Epsilon && input.validity.measurement && input.epsilonMessageId)
    {
        const quint8 id = *input.epsilonMessageId;
        if (epsilonStatusTimestamp_ && input.timestamp < *epsilonStatusTimestamp_)
        {
            rawPosition_.reset();fusedPosition_.reset();
            epsilon_ = EpsilonData{};
            epsilonStatusTimestamp_.reset();
            epsilonPosition_={};epsilonVelocity_={};
        }
        // Raw FPGA ticks are a different epoch and remain in Reading.timestamp.
        // Business-model freshness uses the host's monotonic clock.
        epsilon_.timestamp = std::chrono::steady_clock::now();
        if (!EpsilonProtocol::decodeCorePacket(epsilon_, id,
                reinterpret_cast<const std::uint8_t *>(input.epsilonData.constData()),
                std::size_t(input.epsilonData.size()))) return out;
        if (id == 0x50 || id == 0x53) epsilonStatusTimestamp_ = input.timestamp;
        out.epsilonStatusFresh = epsilonStatusTimestamp_ && input.timestamp >= *epsilonStatusTimestamp_
            && input.timestamp - *epsilonStatusTimestamp_ <= epsilonStatusMaxAgeTicks_;
        const auto filter = epsilon_.filter_status_bits;
        out.orientationInitialized = out.epsilonStatusFresh && (filter & 1);
        out.navigationInitialized = out.epsilonStatusFresh && (filter & 2);
        out.headingInitialized = out.epsilonStatusFresh && (filter & 4);
        out.utcInitialized = out.epsilonStatusFresh && (filter & 8);
        EpsilonProtocol::resolveAttitudeState(epsilon_, epsilon_.timestamp);
        out.attitudeValid = (id == 0x41 || id == 0x63 || id == 0x64 || id == 0x50)
            && std::isfinite(epsilon_.roll_deg) && std::isfinite(epsilon_.pitch_deg)
            && std::isfinite(epsilon_.yaw_deg) && (id != 0x50 || out.orientationInitialized);
        const bool navigationPacket = id == 0x42 || id == 0x50 || id == 0x5c || id == 0x5d || id == 0x5f;
        bool finiteNavigation = id == 0x42 ? std::isfinite(epsilon_.ned_n_m) && std::isfinite(epsilon_.ned_e_m)
            && std::isfinite(epsilon_.ned_d_m) && velocityFinite(epsilon_)
            : id == 0x5f ? velocityFinite(epsilon_)
            : id == 0x5d ? std::isfinite(epsilon_.ecef_x_m) && std::isfinite(epsilon_.ecef_y_m) && std::isfinite(epsilon_.ecef_z_m)
            : llhFinite(epsilon_) && (id != 0x50 || velocityFinite(epsilon_));
        const bool insUsable = out.navigationInitialized && !EpsilonProtocol::navigationFaultBlocksIns(epsilon_);
        out.navigationValid = navigationPacket && insUsable && finiteNavigation;
        if (id == 0x59)
            out.navigationValid = epsilon_.gnss_fix_code >= 2 && epsilon_.gnss_fix_code <= 9 && llhFinite(epsilon_);
        out.utcValid = (id == 0x50 || id == 0x51 || id == 0x59)
            && (id == 0x59 ? epsilon_.gnss_time_valid : out.utcInitialized)
            && epsilon_.utc_unix_s >= 946684800 && epsilon_.utc_microseconds < 1000000;
        const auto remember = [&](NavigationSample& sample, bool valid) {
            sample={input.timestamp,epsilon_.timestamp,valid,id!=0x59};
        };
        if(id==0x50 || id==0x5c || id==0x59) remember(epsilonPosition_,out.navigationValid);
        if(id==0x42 || id==0x50 || id==0x5f || id==0x59)
            remember(epsilonVelocity_,out.navigationValid && (id!=0x59 || epsilon_.gnss_velocity_valid));
        const auto validTime = [&](const NavigationSample& sample)
            -> std::optional<std::chrono::steady_clock::time_point> {
            if(!sample.valid || !sample.tick || input.timestamp<*sample.tick
                || input.timestamp-*sample.tick>epsilonStatusMaxAgeTicks_) return std::nullopt;
            if(sample.requiresStatus ? !insUsable
                : epsilon_.gnss_fix_code<2 || epsilon_.gnss_fix_code>9) return std::nullopt;
            return sample.received;
        };
        out.epsilonPositionTime=validTime(epsilonPosition_);
        out.epsilonVelocityTime=validTime(epsilonVelocity_);
        // Select coordinates before the controller coalesces packets. This cache
        // is for display only, never for flight, recording or map validity.
        const auto expire = [&](std::optional<DisplaySample>& sample) {
            if (sample && (input.timestamp < sample->tick ||
                           input.timestamp - sample->tick > epsilonStatusMaxAgeTicks_))
                sample.reset();
        };
        expire(rawPosition_);
        expire(fusedPosition_);
        if (epsilon_.gnss_fix_code < 2 || epsilon_.gnss_fix_code > 9) {
            rawPosition_.reset();
            fusedPosition_.reset();
        } else {
            if (!insUsable)
                fusedPosition_.reset();
            if (id == 0x50 || id == 0x5c || id == 0x59) {
                auto& sample = id == 0x59 ? rawPosition_ : fusedPosition_;
                const bool sourceValid = id == 0x59 || insUsable;
                if (sourceValid && horizontalPositionValid(epsilon_))
                    sample = DisplaySample{input.timestamp, {epsilon_.latitude_deg, epsilon_.longitude_deg,
                        epsilon_.height_m, epsilon_.timestamp, id == 0x59}};
                else
                    sample.reset();
            }
            if (fusedPosition_) out.epsilonDisplayPosition = fusedPosition_->position;
            else if (rawPosition_) out.epsilonDisplayPosition = rawPosition_->position;
        }
        const double rate=updateRate(input,quint16(0x4200+id));
        switch(id) {
        case 0x40: epsilon_.imu_packet_rate_hz=rate;break;
        case 0x41: epsilon_.ahrs_packet_rate_hz=rate;break;
        case 0x42: epsilon_.insgps_packet_rate_hz=rate;break;
        case 0x50: epsilon_.sys_state_packet_rate_hz=rate;break;
        case 0x53: epsilon_.status_packet_rate_hz=rate;break;
        case 0x59: epsilon_.raw_gnss_packet_rate_hz=rate;break;
        case 0x5a: epsilon_.satellite_packet_rate_hz=rate;break;
        case 0x5c: epsilon_.geodetic_packet_rate_hz=rate;break;
        case 0x5d: epsilon_.ecef_packet_rate_hz=rate;break;
        case 0x63: epsilon_.euler_orien_packet_rate_hz=rate;break;
        case 0x64: epsilon_.quat_orien_packet_rate_hz=rate;break;
        }
        epsilon_.valid = true; // A decoded packet; the separate flags describe each measurement.
        epsilon_.last_packet_id = id;
        epsilon_.last_serial_number = input.epsilonSequence.value_or(0);
        ++epsilon_.raw_frame_count;
        out.epsilon = epsilon_;
    }
    // Calibration is metadata; AI8 failed polls are not new snapshots.
    const bool sample = input.pressureMilliPa || input.bmpPressureRaw || input.bmpTemperatureRaw
        || (input.temperatureC && input.humidityPct) || input.distanceMm || out.epsilon
        || (out.ai8 && out.ai8->online && !(out.ai8->deviceStatus & 0x1ffe)) || input.rd105ActualMicroC;
    if (sample) out.sampleRateHz = updateRate(input,input.ai8Channel?quint16(0x4600+*input.ai8Channel)
        :input.rd105Channel?quint16(0x4a00+*input.rd105Channel):input.source);
    return out;
}
} // namespace VaporView::FpgaSensor
