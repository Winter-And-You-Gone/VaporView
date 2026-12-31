#include "FpgaSensorAdapter.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace VaporView::FpgaSensor;
namespace Ai8TemperatureControllerProtocol = VaporView::Ai8TemperatureControllerProtocol;
namespace
{
void require(bool v, const char *why) { if (!v) { std::cerr << why << '\n'; std::exit(1); } }
void put16(QByteArray &b, quint16 v) { b.append(char(v)); b.append(char(v >> 8)); }
void put32(QByteArray &b, quint32 v) { for (int i=0;i<4;++i) b.append(char(v >> (i*8))); }
void record(QByteArray &b, quint16 tag, quint8 type, const QByteArray &v)
{
    put16(b,tag); b.append(char(type)); b.append(char(v.size())); b.append(v);
    while (b.size()%4) b.append(char(0));
}
QByteArray value32(quint32 v) { QByteArray b; put32(b,v); return b; }
quint8 crc8(const QByteArray &b)
{
    quint8 c=0; for(int i=0;i<4;++i) { c ^= quint8(b[i]); for(int j=0;j<8;++j) c=(c&1)?quint8((c>>1)^0x8c):quint8(c>>1); } return c;
}
QByteArray frame(quint8 id, const QByteArray &data)
{
    QByteArray b; b.append(char(0xfc)); b.append(char(id)); b.append(char(data.size())); b.append(char(7)); b.append(char(crc8(b)));
    quint16 c=0; for(auto v:data) { c ^= quint16(quint8(v))<<8; for(int j=0;j<8;++j) c=c&0x8000?quint16((c<<1)^0x1021):quint16(c<<1); }
    b.append(char(c>>8)); b.append(char(c)); b.append(data); b.append(char(0xfd)); return b;
}
template<class T> void at(QByteArray &b, int offset, T v) { std::memcpy(b.data()+offset,&v,sizeof(v)); }
Reading eps(quint8 id, const QByteArray &b, quint64 tick)
{
    return FpgaSensorDecoder::decode(frame(id,b),0x42,0x1200,0,tick);
}
}
int main()
{
    FpgaSensorAdapter adapter;
    const auto navLine=[&](const QByteArray& line,quint64 tick){return adapter.accept(FpgaSensorDecoder::decode(line,0x42,0x1202,4,tick));};
    auto bt=navLine("$GNRMC,073551.00,A,2243.08050950,N,11401.10579872,E,0.009,230.6,190324,3.2,W,A,C*55\r\n",100);
    require(bt.navigationValid && bt.utcValid && bt.epsilon->utc_unix_s==1710833751 && !bt.epsilon->heading_valid,"dated GNSS fix and UTC are independent of heading");
    bt=navLine("$GNTHS,77.25,A*2E\r\n",101);
    require(bt.epsilonPositionTime && bt.epsilon->heading_valid && !bt.attitudeValid,"dual antenna heading preserves recent position without inventing IMU attitude");
    bt=navLine("$GNGGA,073355.00,,,,,0,00,9999.0,,,,,,*4F\r\n",102);
    require(!bt.epsilonPositionTime && !bt.utcValid,"no fix invalidates position and GNSS time");
    QByteArray raw; put16(raw,1); put16(raw,2);
    record(raw,0x101,3,value32(6461000)); record(raw,0x102,3,value32(8499712));
    auto reading=FpgaSensorDecoder::decode(raw,0x43);
    require(!adapter.accept(reading).reading.pressurePa,"BMP must await calibration");
    QByteArray cal; put16(cal,1); put16(cal,1);
    record(cal,0x100,11,QByteArray::fromHex("986d4c4bf9fd1c4d1706019349005a03fa800f08f5"));
    adapter.accept(FpgaSensorDecoder::decode(cal,0x43));
    auto compensated=adapter.accept(reading);
    // Python reference from the source-reviewed Bosch polynomial, not hardware validation.
    require(compensated.reading.pressurePa && std::abs(*compensated.reading.pressurePa-101537.00931008058)<1e-7,"BMP golden pressure Pa");
    require(compensated.reading.temperatureC && std::abs(*compensated.reading.temperatureC-23.606603474356234)<1e-10,"BMP golden temperature C");
    adapter.reset(); require(!adapter.accept(reading).reading.pressurePa,"BMP reconnect clears calibration");
    adapter.accept(FpgaSensorDecoder::decode(cal,0x43));
    reading.bmpPressureRaw=0x1000000; require(!adapter.accept(reading).reading.pressurePa,"BMP unsigned 24-bit bounds");

    QByteArray ahrs(48,char(0)); at<float>(ahrs,12,0.25f); at<float>(ahrs,24,1.f);
    auto attitude=adapter.accept(eps(0x41,ahrs,100));
    require(attitude.epsilon && attitude.attitudeValid && !attitude.navigationValid && !attitude.utcValid,"indoor AHRS does not invent GNSS/UTC");
    require(std::abs(attitude.epsilon->roll_deg-14.32394487827)<1e-8,"AHRS radians to degrees");
    QByteArray state(102,char(0)); at<quint16>(state,2,0x6f); at<quint32>(state,6,1700000000); at<quint32>(state,10,500000);
    at<double>(state,14,0.5); at<double>(state,22,-1.0); at<double>(state,30,12.5);
    auto system=adapter.accept(eps(0x50,state,1000));
    require(system.navigationValid && system.utcValid && system.orientationInitialized,"SYS_STATE own initialized flags");
    require(std::abs(system.epsilon->latitude_deg-28.64788975654)<1e-8 && std::abs(system.epsilon->longitude_deg+57.29577951308)<1e-8,"latitude first and signed longitude");
    QByteArray ins(72,char(0)); at<float>(ins,24,-100.f); at<float>(ins,32,20.f); at<float>(ins,44,-3.f);
    auto navigation=adapter.accept(eps(0x42,ins,1001));
    require(navigation.navigationValid && navigation.epsilon->ned_n_m==-100 && navigation.epsilon->ned_d_m==20,"NED remains local distance, down positive");
    require(!adapter.accept(eps(0x42,ins,200001001)).navigationValid,"stale associated status cannot authorize navigation");
    adapter.reset(); require(!adapter.accept(eps(0x42,ins,1001)).navigationValid,"reconnect loses old status");
    adapter.accept(eps(0x50,state,1000)); at<quint32>(state,10,1000000);
    require(!adapter.accept(eps(0x50,state,1001)).utcValid,"invalid UTC microseconds");
    auto bad=frame(0x50,state); bad[5]=char(quint8(bad[5])^1);
    require(!adapter.accept(FpgaSensorDecoder::decode(bad,0x42,0x1200)).epsilon,"CRC failure never alters measurement");
    require(!adapter.accept(eps(0x50,QByteArray(101,char(0)),1002)).epsilon,"SYS_STATE exact length");
    require(!adapter.accept(eps(0x7f,QByteArray(4,char(0)),1003)).epsilon,"unknown ID is retained raw only");

    FpgaSensorAdapter coalesced;
    const auto position=coalesced.accept(eps(0x50,state,1000));
    auto imuOnly=coalesced.accept(eps(0x40,QByteArray(56,0),1001));
    require(!imuOnly.navigationValid && imuOnly.epsilonPositionTime==position.epsilonPositionTime
        && imuOnly.epsilonVelocityTime==position.epsilonVelocityTime && imuOnly.epsilonPositionTime,
        "coalescing an IMU packet retains independently valid position and velocity times");
    QByteArray status(4,0);at<quint16>(status,2,0x6f);
    coalesced.accept(eps(0x53,status,200001000));
    imuOnly=coalesced.accept(eps(0x40,QByteArray(56,0),200001001));
    require(imuOnly.epsilonStatusFresh && !imuOnly.epsilonPositionTime && !imuOnly.epsilonVelocityTime,
        "fresh status or IMU cannot revive expired position and velocity");
    coalesced.accept(eps(0x50,state,200001002));
    require(!coalesced.accept(eps(0x53,QByteArray(4,0),200001003)).epsilonPositionTime,
        "filter initialization loss invalidates accumulated navigation");
    QByteArray gnss(74,0);at<double>(gnss,8,0.5);at<double>(gnss,16,-1.0);at<quint16>(gnss,72,0x126);
    auto rawPosition=coalesced.accept(eps(0x59,gnss,200001004));
    require(rawPosition.epsilonPositionTime && !rawPosition.epsilonVelocityTime,
        "raw GNSS position without a velocity-valid bit cannot authorize speed");
    FpgaSensorAdapter horizontal;
    auto noHeight = gnss;
    at<double>(noHeight,24,std::numeric_limits<double>::quiet_NaN());
    const auto fix = horizontal.accept(eps(0x59,noHeight,1));
    require(fix.epsilonDisplayPosition && fix.epsilonDisplayPosition->rawGnss
        && !std::isfinite(fix.epsilonDisplayPosition->height) && !fix.navigationValid && !fix.epsilonPositionTime,
        "horizontal GNSS fix is display-only when height is missing");
    FpgaSensorAdapter barometer;
    auto pressureState = state;
    at<quint16>(pressureState,0,0x0011);
    at<quint16>(pressureState,2,0x023f);
    const auto allowed = barometer.accept(eps(0x50,pressureState,1));
    require(allowed.navigationValid && allowed.epsilonPositionTime && allowed.epsilonVelocityTime
        && allowed.epsilonDisplayPosition && !allowed.epsilonDisplayPosition->rawGnss
        && allowed.epsilon->system_status_bits == 0,
        "ignore absent barometer in system state");
    barometer.accept(eps(0x59,gnss,2));
    at<quint16>(pressureState,2,0x123f);
    const auto baroStatus = barometer.accept(eps(0x53,pressureState.left(4),3));
    require(baroStatus.epsilon && !baroStatus.epsilon->system_status_bits && baroStatus.epsilonDisplayPosition
        && !baroStatus.epsilonDisplayPosition->rawGnss, "status packet retains cached INS");
    require(barometer.accept(eps(0x50,pressureState,4)).navigationValid,
        "ignore absent barometer regardless of pressure aiding flag");
    at<quint16>(pressureState,2,0x023f);
    at<quint16>(pressureState,0,0x0015);
    const auto combined = barometer.accept(eps(0x50,pressureState,5));
    require(combined.epsilon && combined.epsilon->system_status_bits == 5 && !combined.navigationValid
        && combined.epsilonPositionTime && !combined.epsilonVelocityTime
        && combined.epsilonDisplayPosition && combined.epsilonDisplayPosition->rawGnss
        && combined.epsilonPositionTime == combined.epsilonDisplayPosition->received
        && std::abs(combined.epsilon->latitude_deg-28.64788975654)<1e-8
        && std::abs(combined.epsilon->longitude_deg+57.29577951308)<1e-8 && combined.epsilon->height_m == 0.0,
        "additional gyro fault blocks INS but retains raw GNSS");
    at<quint16>(pressureState,0,0x0011);
    barometer.accept(eps(0x50,pressureState,6));
    require(!barometer.accept(eps(0x42,ins,200000007)).navigationValid,
        "unused barometer exception cannot revive expired filter status");
    FpgaSensorAdapter display;
    auto faultState = state;
    at<quint16>(faultState,0,0x0011); at<quint16>(faultState,2,0x0239);
    at<double>(faultState,14,0.0);
    at<quint16>(gnss,72,3); at<double>(gnss,24,42.5);
    const auto rawFix = display.accept(eps(0x59,gnss,10));
    auto fault = display.accept(eps(0x50,faultState,11));
    require(fault.epsilonPositionTime && fault.epsilonPositionTime == rawFix.epsilonPositionTime
        && !fault.navigationValid && !fault.epsilonVelocityTime && fault.epsilonDisplayPosition
        && fault.epsilonDisplayPosition->rawGnss && fault.epsilon && fault.epsilon->height_m == 42.5
        && fault.epsilon->latitude_deg == rawFix.epsilon->latitude_deg && fault.epsilon->longitude_deg == rawFix.epsilon->longitude_deg,
        "uninitialized INS preserves fresh 3D GNSS without authorizing velocity");
    display.accept(eps(0x5c,QByteArray(32,0),12));
    auto shown = display.accept(eps(0x40,QByteArray(56,0),13)).epsilonDisplayPosition;
    require(shown && shown->received==fault.epsilonDisplayPosition->received
        && std::abs(shown->latitude-28.64788975654)<1e-8 && shown->longitude < -57,
        "coalesced geodetic and IMU packets preserve raw coordinates and age");
    display.accept(eps(0x50,state,14));
    shown = display.accept(eps(0x59,gnss,15)).epsilonDisplayPosition;
    require(shown && !shown->rawGnss && shown->height==12.5, "prefer healthy INS");
    shown = display.accept(eps(0x53,faultState.left(4),16)).epsilonDisplayPosition;
    require(shown && shown->rawGnss, "status failure falls back to recent GNSS");
    require(!display.accept(eps(0x50,faultState,200000016)).epsilonDisplayPosition, "raw fix expires");
    display.accept(eps(0x59,gnss,200000017));
    require(!display.accept(eps(0x59,QByteArray(74,0),200000018)).epsilonDisplayPosition, "loss of fix clears display");
    display.accept(eps(0x59,gnss,200000019));
    display.resetRate(0x42);
    require(!display.accept(eps(0x50,faultState,200000020)).epsilonDisplayPosition, "restart clears display");
    coalesced.resetRate(0x42);
    require(!coalesced.accept(eps(0x40,QByteArray(56,0),200001005)).epsilonPositionTime,
        "individual EPSILON restart clears old accumulated navigation");

    QByteArray ai; put16(ai,2); put16(ai,13);
    const quint16 tags[]={0x460,0x461,0x462,0x463,0x464,0x465,0x466,0x467,1,2,4,0x14,0x15};
    const qint32 vals[]={-25,400,400,500,0x20,1,0x200,0x10000,1,0x2000120,12,40000000,-2500000};
    for(int i=0;i<13;++i) record(ai,tags[i],i<3||i>=11?7:3,value32(quint32(vals[i])));
    auto aiReading=FpgaSensorDecoder::decode(ai,0x46);
    auto sample=adapter.accept(aiReading);
    require(sample.ai8 && sample.ai8->measurementValid && sample.ai8->measuredC==-2.5 && sample.ai8->setpointC==40,"AI8 signed tenths");
    require(aiReading.ai8SpMicroC==40000000 && aiReading.ai8PvMicroC==-2500000,"AI8 optional tag14 is SP, tag15 is PV");
    require(sample.ai8->alarmActive && sample.ai8->online && sample.ai8->setSucceeded,"alarm independent of connection and verified set result");
    auto alarmReading=FpgaSensorDecoder::decode(ai,0x46,0x1100,0x11);
    auto alarmSample=adapter.accept(alarmReading);
    require(alarmSample.ai8 && alarmSample.ai8->measurementValid && alarmSample.ai8->alarmActive
        && alarmSample.ai8Live && alarmSample.ai8Live->measuredC[0]==-2.5,
        "FPGA alarm flag preserves a complete online AI8 temperature snapshot");
    const auto alarmPacket=[&](quint32 status,quint32 alarm,quint32 host) {
        QByteArray payload;put16(payload,2);put16(payload,13);
        for(int i=0;i<13;++i) {
            const quint32 value=tags[i]==1?status:tags[i]==0x464?alarm:tags[i]==0x466?host:quint32(vals[i]);
            record(payload,tags[i],i<3||i>=11?7:3,value32(value));
        }
        return FpgaSensorDecoder::decode(payload,0x46,0x1100,0x11);
    };
    require(adapter.accept(alarmPacket(1,0x20,0)).ai8->measurementValid,"channel alarm alone keeps PV visible");
    require(adapter.accept(alarmPacket(1,0,0x200)).ai8->measurementValid,"host alarm alone keeps PV visible");
    require(adapter.accept(alarmPacket(1,2,0)).ai8->measurementValid,"threshold alarm does not invalidate a measured temperature");
    const auto inputFault=adapter.accept(alarmPacket(1,1,0x214));
    require(inputFault.ai8 && inputFault.ai8->snapshotValid && inputFault.ai8->inputError
        && inputFault.ai8->globalAlarm && !inputFault.ai8->systemFault && !inputFault.ai8->measurementValid
        && !inputFault.reading.validity.measurement && std::isnan(inputFault.ai8Live->measuredC[0]),
        "selected-channel input error invalidates PV without being mistaken for a system fault");
    require(inputFault.ai8Live->detailedChannel==1 && inputFault.ai8Live->alarmRaw==1
        && inputFault.ai8Live->mainStatusValid && inputFault.ai8Live->mainStatusRaw==0x214
        && inputFault.ai8Live->setpointsC[0]==40,
        "input error preserves confirmed target and diagnostic metadata independently of PV validity");
    const auto systemFault=adapter.accept(alarmPacket(1,0,0x100));
    require(systemFault.ai8->systemFault && !systemFault.ai8->globalAlarm && !systemFault.ai8->measurementValid,
        "instrument system fault is distinct from global alarm and invalidates the measurement");
    require(!alarmPacket(1,0,0).validity.measurement,"unexplained packet error remains invalid");
    for(quint32 status:{0u,3u,5u,7u,0x89u}) {
        const auto failed=alarmPacket(status,0x20,0x200);
        require(!failed.validity.measurement && !adapter.accept(failed).ai8->measurementValid,
            "alarm cannot mask offline, timeout, CRC, response or Modbus exception failures");
    }
    alarmReading.ai8PvRaw.reset();
    require(!adapter.accept(alarmReading).ai8->measurementValid,"alarm cannot authorize an incomplete snapshot");
    require(sample.ai8Live && sample.ai8Live->measuredC[0]==-2.5 && std::isnan(sample.ai8Live->measuredC[1]),"AI8 maps only selected channel");
    require(sample.ai8Live->detailedChannel==1 && sample.ai8Live->setpointC==40 && sample.ai8Live->outputRaw==500 && sample.ai8Live->alarmRaw==0x20 && !sample.ai8Live->alarmStatusValid && !sample.ai8Live->controlStatesValid,"selected channel details never claim all-channel validity");
    require(sample.ai8Live->setpointsValid && sample.ai8Live->setpointsC[0] == 40 &&
        std::isnan(sample.ai8Live->setpointsC[1]), "single-channel snapshots expose only that channel's target");
    FpgaSensorAdapter scan;
    auto scanReading = aiReading;
    scanReading.schema = 3;
    scanReading.ai8Channel = 1;
    scanReading.timestamp = 1000;
    scan.accept(scanReading);
    scanReading.ai8Channel = 2;
    scanReading.ai8SpRaw = -155;
    scanReading.timestamp = 2000;
    auto scanned = scan.accept(scanReading);
    require(scanned.ai8Live->setpointsValid && scanned.ai8Live->setpointsC[0] == 40 &&
        scanned.ai8Live->setpointsC[1] == -15.5 && std::isnan(scanned.ai8Live->setpointsC[2]),
        "scan accumulates independent channel targets without inventing unread channels");
    scanReading.timestamp = 3000;
    scanReading.ai8DeviceStatus = 2;
    scanned = scan.accept(scanReading);
    require(scanned.ai8Live->setpointsC[1] == -15.5 && scanned.ai8Live->sampleTicks[1] == 2000 &&
        !scanned.ai8->snapshotValid && !scanned.reading.validity.measurement,
        "one timeout retains the last confirmed target and tick");
    scanReading.timestamp = 500002001;
    scanReading.ai8Channel = 1;
    require(std::isnan(scan.accept(scanReading).ai8Live->setpointsC[1]),
        "expired target uses the same freshness window as its measured temperature");
    scanReading = aiReading;
    scanReading.schema = 3; scanReading.ai8Channel = 1;
    scan.accept(scanReading);
    scan.resetRate(0x46);
    scanReading.ai8Channel = 2;
    require(std::isnan(scan.accept(scanReading).ai8Live->setpointsC[0]),
        "restarting AI8 clears targets accumulated before the restart");
    FpgaSensorAdapter mixedScan;
    AdaptedMeasurements mixed;
    for(int channel=1;channel<=8;++channel) {
        auto reading=aiReading;reading.schema=3;reading.ai8Channel=channel;reading.timestamp=1000+channel;
        reading.ai8Alarm=channel<=2?0:1;reading.ai8Host=0x214;reading.ai8PvRaw=channel<=2?250:9110;
        mixed=mixedScan.accept(reading);
        require(mixed.ai8Live->controlStates[channel-1]!=Ai8TemperatureControllerProtocol::ChannelControlState::Unknown,
            "partial scan identifies the channel metadata actually received");
        if(channel<8)require(!mixed.ai8Live->alarmStatusValid && !mixed.ai8Live->controlStatesValid,
            "partial scan does not claim unread channels have known alarm or control states");
    }
    require(mixed.ai8Live->valid && mixed.ai8Live->alarmStatusValid && mixed.ai8Live->controlStatesValid
        && mixed.ai8Live->measuredC[0]==25 && mixed.ai8Live->measuredC[1]==25,
        "two connected inputs remain usable while the other six channels cause a global alarm");
    for(int i=2;i<8;++i)require(std::isnan(mixed.ai8Live->measuredC[i])
        && Ai8TemperatureControllerProtocol::decodeChannelAlarmStatus(mixed.ai8Live->alarmStatusRegisters[i/2],i+1)==1,
        "unconnected scan channels retain their individual input error without publishing fault PVs");
    auto failedScan=aiReading;failedScan.schema=3;failedScan.ai8Channel=2;failedScan.timestamp=2000;failedScan.ai8DeviceStatus=3;
    mixed=mixedScan.accept(failedScan);
    require(mixed.ai8Live->measuredC[1]==25 && mixed.ai8Live->alarmStatusValid,
        "single failed scan retains healthy PV and alarm metadata");
    mixed=mixedScan.accept(failedScan);
    require(mixed.ai8Live->valid && mixed.ai8Live->measuredC[0]==25 && std::isnan(mixed.ai8Live->measuredC[1])
        && mixed.ai8Live->controlStates[1]==Ai8TemperatureControllerProtocol::ChannelControlState::Unknown
        && mixed.ai8Live->controlStates[2]!=Ai8TemperatureControllerProtocol::ChannelControlState::Unknown
        && !mixed.ai8Live->alarmStatusValid,
        "failed scan clears only its channel and preserves fresh input-alarm metadata on other channels");
    failedScan.timestamp+=500000001;
    mixed=mixedScan.accept(failedScan);
    require(!mixed.ai8Live->valid && mixed.ai8Live->controlStates[2]==Ai8TemperatureControllerProtocol::ChannelControlState::Unknown,
        "expired partial-scan alarm metadata cannot stay latched in the UI");
    auto healthyScan=aiReading;healthyScan.schema=3;healthyScan.ai8Channel=1;healthyScan.timestamp=600000000;healthyScan.ai8Alarm=0;healthyScan.ai8Host=0;
    mixedScan.accept(healthyScan);
    healthyScan.ai8Channel=2;healthyScan.timestamp++;healthyScan.ai8Host=0x100;
    mixed=mixedScan.accept(healthyScan);
    require(!mixed.ai8Live->valid && std::isnan(mixed.ai8Live->measuredC[0]) && std::isnan(mixed.ai8Live->measuredC[1]),
        "instrument-wide system fault invalidates measurements retained before that fault");
    require(ai8ScanWindowMs(1000) == 5000 && ai8ScanWindowMs(3000, 200, 1) == 9600 &&
            ai8ScanWindowMs(500, 300, 1) == 14400 && ai8ScanWindowMs(500, 99999, 99) == 192000,
            "AI8 window includes bounded retries for all eight channels");
    FpgaSensorAdapter timed;
    timed.setAi8ScanTiming(500, 300, 1);
    auto poll = [&](int channel, quint64 ms) {
        auto reading = aiReading;
        reading.schema = 3; reading.ai8Channel = channel; reading.timestamp = ms * 100000ULL;
        reading.ai8Alarm = 0; reading.ai8Host = 0; reading.ai8PvRaw = 250;
        return timed.accept(reading);
    };
    poll(1, 100);
    require(poll(2, 10100).ai8Live->measuredC[0] == 25, "AI8 retries allow a ten-second gap");
    require(std::isnan(poll(3, 14501).ai8Live->measuredC[0]), "AI8 expires after 14.4 seconds");
    timed.deferAi8ScanExpiry(1500000000ULL);
    const auto resumed = poll(4, 29500);
    require(resumed.ai8Live->sampleTicks[2] == 1450100000ULL,
            "bus deferral does not retimestamp cached samples or drop them on sub-frame jitter");
    require(std::isnan(resumed.ai8Live->measuredC[0]) && resumed.ai8Live->measuredC[1] == 25 &&
            resumed.ai8Live->measuredC[2] == 25 && std::isnan(resumed.ai8Live->measuredC[4]),
            "AI8 pause preserves active channels only");
    FpgaSensorAdapter slowScan;
    slowScan.setAi8PollIntervalMs(3000);
    AdaptedMeasurements slowMixed;
    for (int channel = 1; channel <= 8; ++channel) {
        auto reading = aiReading;
        reading.schema = 3;
        reading.ai8Channel = channel;
        reading.timestamp = quint64(channel) * 100000000ULL;
        reading.ai8Alarm = channel == 3 ? 0 : 1;
        reading.ai8Host = 0x214;
        reading.ai8PvRaw = channel == 3 ? 221 : 9110;
        slowMixed = slowScan.accept(reading);
    }
    require(slowMixed.ai8Live && slowMixed.ai8Live->valid && slowMixed.ai8Live->measuredC[2] == 22.1,
        "slow 8-channel scan keeps a single healthy channel valid across its poll window");
    aiReading.ai8DeviceStatus=3; sample=adapter.accept(aiReading);
    require(!sample.ai8->measurementValid && sample.ai8->online,"AI8 transport failure isolates stale snapshot");
    aiReading.ai8SetResult=0; require(!adapter.accept(aiReading).ai8->setSucceeded,"zero result without valid bit is not success");

    FpgaSensorAdapter rates;
    Reading pressure; pressure.source=0x40;pressure.kind=SensorKind::Ptb210;
    pressure.validity.structure=true;pressure.validity.measurement=true;
    pressure.pressureMilliPa=101325000;pressure.flags=1;
    const quint64 origin=9007199254740993ULL;
    pressure.timestamp=origin;
    require(rates.accept(pressure).sampleRateHz==0.0,"one sample cannot establish a frequency");
    auto invalid=pressure;invalid.validity.crc=false;invalid.timestamp=origin+50000000;
    require(rates.accept(invalid).sampleRateHz==0.0,"CRC errors never contribute to sample rate");
    pressure.timestamp=origin+100000000;
    require(rates.accept(pressure).sampleRateHz==1.0,"PTB frequency uses tick differences without u64 precision loss");
    pressure.timestamp=origin+200000000;
    require(rates.accept(pressure).sampleRateHz==1.0,"successive one-second windows do not overcount their boundary");

    AdaptedMeasurements fast;
    for(int i=0;i<=1000;++i) {
        Reading lidar;lidar.kind=SensorKind::Sdfm300;lidar.source=0x45;
        lidar.flags=1;lidar.validity.structure=true;lidar.distanceMm=120000;
        lidar.timestamp=origin+quint64(i)*100000;
        fast=rates.accept(lidar);
    }
    require(fast.sampleRateHz==1000.0,"batched high-rate data is not limited by USB or UI callback cadence");
    pressure.timestamp=origin+300000000;
    require(rates.accept(pressure).sampleRateHz==1.0,"different sensor sources retain independent rates");
    pressure.timestamp=origin+900000001;
    require(rates.accept(pressure).sampleRateHz==0.0,"data resuming after expiry establishes a new rate baseline");
    pressure.timestamp=10;
    require(rates.accept(pressure).sampleRateHz==0.0,"FPGA clock rollback clears the old frequency epoch");
    pressure.timestamp=100000010;
    require(rates.accept(pressure).sampleRateHz==1.0,"new clock epoch can establish its frequency");
    rates.resetRate(0x40);pressure.timestamp+=100000000;
    require(rates.accept(pressure).sampleRateHz==0.0,"per-device restart clears its rate baseline");
    rates.reset();
    require(rates.accept(pressure).sampleRateHz==0.0,"USB reconnect clears all rate windows");
    pressure.flags=0;pressure.timestamp+=100000000;
    require(rates.accept(pressure).sampleRateHz==0.0,"invalid FPGA timestamps do not fabricate a frequency");

    rates.reset();
    for(int i=0;i<=200;++i) {
        auto packet=eps(0x41,ahrs,origin+quint64(i)*500000);packet.flags=1;
        fast=rates.accept(packet);
    }
    require(fast.sampleRateHz==200.0,"EPSILON frequency counts raw packets before presentation coalescing");
    require(fast.epsilon->ahrs_packet_rate_hz==200.0 && fast.epsilon->imu_packet_rate_hz==0.0,
        "EPSILON packet-specific rates count their own IDs before presentation coalescing");

    FpgaSensorAdapter observations;
    Reading lastPacket;
    lastPacket.flags=1;
    for (int i=0; i<=5; ++i) {
        lastPacket.timestamp=quint64(i)*20000000;
        observations.recordObservationEpoch(lastPacket,0);
        observations.recordObservationEpoch(lastPacket,1);
    }
    auto nav=eps(0x41,ahrs,100000001);
    require(observations.accept(nav).epsilon->raw_satellite_epoch_rate_hz==5.0,
        "dual FPGA receivers at 5 Hz report 5 complete epochs per second per receiver");
    nav.timestamp+=300000000;
    require(observations.accept(nav).epsilon->raw_satellite_epoch_rate_hz==0.0,
        "continued navigation does not keep an expired PPK rate alive");
    observations.recordObservationEpoch(lastPacket,0);
    observations.resetRate(0x42);
    lastPacket.timestamp+=100000000;
    observations.recordObservationEpoch(lastPacket,0);
    nav.timestamp=lastPacket.timestamp;
    require(observations.accept(nav).epsilon->raw_satellite_epoch_rate_hz==0.0,
        "reconnecting EPSILON starts a new observation window");
    // Several independent EPSILON packets may share a tick, as in a batched source.
    auto packet=eps(0x41,ahrs,origin+100000000);packet.flags=1;
    rates.accept(packet);
    packet.timestamp+=100000000;
    require(rates.accept(packet).sampleRateHz==2.0,"equal timestamps do not discard independent packets");

    rates.reset();
    auto calibration=FpgaSensorDecoder::decode(cal,0x43,0x1100,1,origin);
    rates.accept(calibration);
    auto bmp=FpgaSensorDecoder::decode(raw,0x43,0x1100,1,origin+100000000);
    require(rates.accept(bmp).sampleRateHz==0.0,"BMP calibration is not counted as a pressure sample");
    bmp.timestamp+=100000000;
    require(rates.accept(bmp).sampleRateHz==1.0,"BMP sample rate starts at the first raw measurement");
    std::cout << "fpga sensor adapter tests passed\n";
}
