#include "FpgaUsbSimulator.h"
#include "FpgaHarmonics.h"
#include "FpgaDeviceController.h"
#include "FpgaSensorAdapter.h"
#include "FpgaTelemetry.h"
#include "ground/devices/FpgaSimulatorTrajectory.h"
#include "ground/devices/RemoteSkyController.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/UnifiedRawDat.h"
#include <QFile>
#include "test_settings_sandbox.h"
#include "IndependentCalibrationFixture.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace VaporView;
using namespace VaporView::Ground::Devices;
namespace
{
void check(bool condition, const char *message) { if (!condition) throw std::runtime_error(message); }
template<class Predicate> void wait(Predicate done, const char *message, int timeout = 12000)
{
    QElapsedTimer clock;clock.start();
    while (!done() && clock.elapsed()<timeout) {QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
    check(done(),message);
}
void events(int ms) { QElapsedTimer t;t.start();wait([&]{return t.elapsed()>=ms;},"elapsed event interval",ms+1000); }
QByteArray bytes(const std::vector<std::uint8_t>& b) { return {reinterpret_cast<const char*>(b.data()),qsizetype(b.size())}; }
void trajectory()
{
    constexpr double degrees = 180.0 / 3.14159265358979323846;
    constexpr double groundHeight = 15.0;
    const double period = fpgaSimulatorNavigationLoopSeconds();
    const auto start = fpgaSimulatorNavigationAt(0);
    const auto end = fpgaSimulatorNavigationAt(period);
    check(period > 135.0 && period < 140.0 && std::abs(start.latitudeRadians * degrees - 30.2556566) < 1e-6 &&
          std::abs(start.longitudeRadians * degrees - 120.1582333) < 1e-6 &&
          std::abs(start.heightM - groundHeight) < 1e-9,
          "trajectory starts at in77 on the simulated ground");
    const double startSpeed = std::hypot(start.velocityNed[0], start.velocityNed[1]);
    check(startSpeed > 70.0 && startSpeed < 80.0,
          "the revised loop preserves the five-times-faster horizontal speed");
    check(std::hypot(end.northM - start.northM, end.eastM - start.eastM) < 1e-6 &&
          std::abs(end.heightM - start.heightM) < 1e-9 &&
          std::hypot(end.velocityNed[0] - start.velocityNed[0], end.velocityNed[1] - start.velocityNed[1]) < 1e-6,
          "trajectory closes at in77 without a position or velocity jump");
    // Independent OSM checkpoints cover the southern shore, both causeways and the return.
    const std::array<std::array<double, 2>, 15> checkpoints{{
        {30.2482389, 120.1560885}, {30.2377887, 120.1521554}, {30.2322668, 120.1482021},
        {30.2309416, 120.1397001}, {30.2351850, 120.1373635}, {30.2412334, 120.1348552},
        {30.2495160, 120.1322976}, {30.2539615, 120.1308621},
        {30.2531746, 120.1346615}, {30.2523710, 120.1350904},
        {30.2535121, 120.1402059}, {30.2549374, 120.1416786},
        {30.2595579, 120.1458221}, {30.2614347, 120.1474858}, {30.2616221, 120.1525273},
    }};
    std::size_t checkpoint = 0;
    bool ascending = false, descending = false;
    double maxHeight = groundHeight;
    auto previous = start;
    for (int tick = 1; tick <= int(period * 10); ++tick) {
        const auto sample = fpgaSimulatorNavigationAt(tick * 0.1);
        const double latitude = sample.latitudeRadians * degrees;
        const double longitude = sample.longitudeRadians * degrees;
        if (checkpoint < checkpoints.size() &&
            std::hypot((latitude - checkpoints[checkpoint][0]) * 111000.0,
                       (longitude - checkpoints[checkpoint][1]) * 96000.0) < 15.0)
            ++checkpoint;
        check(sample.heightM >= groundHeight - 1e-8 && sample.heightM <= groundHeight + 200.0 + 1e-8 &&
              std::abs(sample.heightM + sample.downM - groundHeight) < 1e-8,
              "height and local down remain within the simulated 0 to 200 metre ground clearance");
        if (sample.heightM > groundHeight + 0.1) {
            check(latitude > 30.230 && latitude < 30.255 && longitude > 120.130 && longitude < 120.141,
                  "ascent and descent occur on Su Causeway");
            ascending |= sample.velocityNed[2] < -0.01;
            descending |= sample.velocityNed[2] > 0.01;
        }
        maxHeight = std::max(maxHeight, sample.heightM);
        check(std::hypot(sample.northM - previous.northM, sample.eastM - previous.eastM) < 15.0 &&
              std::abs(sample.heightM - previous.heightM) < 2.0 &&
              std::isfinite(sample.headingRadians) && std::isfinite(sample.headingRateRadiansPerSecond),
              "consecutive trajectory samples do not jump across the lake or vertically");
        previous = sample;
    }
    check(checkpoint == checkpoints.size() && ascending && descending && maxHeight > groundHeight + 199.99,
          "loop follows both causeways in order and smoothly climbs to 200 metres before landing");
    for (double t : {3.0, 20.0, 50.0, 60.0, 75.0, 110.0, 130.0}) {
        constexpr double dt = 0.00001;
        const auto before = fpgaSimulatorNavigationAt(t - dt);
        const auto current = fpgaSimulatorNavigationAt(t);
        const auto after = fpgaSimulatorNavigationAt(t + dt);
        const std::array<double, 3> positionBefore{before.northM, before.eastM, before.downM};
        const std::array<double, 3> positionAfter{after.northM, after.eastM, after.downM};
        for (std::size_t i = 0; i < 3; ++i) {
            check(std::abs((positionAfter[i] - positionBefore[i]) / (2 * dt) - current.velocityNed[i]) < 0.02 &&
                  std::abs((after.velocityNed[i] - before.velocityNed[i]) / (2 * dt) - current.accelerationNed[i]) < 0.05,
                  "reported velocity and acceleration match the simulated position over time");
        }
        check(std::abs(std::remainder(current.headingRadians -
              std::atan2(current.velocityNed[1], current.velocityNed[0]), 2 * 3.14159265358979323846)) < 1e-8,
              "heading follows the horizontal direction of travel");
    }
}
void soundingProfile()
{
    double previousColumn=0, previousPressure=102000;
    for(int h=0;h<=200;h+=10) {
        const auto air=Sounding::observeAt(3,30.242,120.135,h,SimulatorDataMode::Realistic);
        const double vapor=Sounding::saturationHpa(air.temperatureC)*air.humidityPct/100;
        check(std::abs(air.concentrationPpmv-vapor*1e8/air.pressurePa)<1e-6,"Buck water mole fraction");
        check(std::abs(air.inSitu1368-0.1*air.concentrationPpmv)<=4,"in-situ optical path");
        check(air.column816>previousColumn && air.pressurePa<previousPressure,"column increases and pressure decreases");
        check(std::abs(air.cabinHumidityPct*Sounding::saturationHpa(air.cabinC)/100-vapor)<1e-8,"ventilated cabin vapor pressure");
        previousColumn=air.column816;
        previousPressure=air.pressurePa;
    }
    check(previousColumn>5.6e6 && previousColumn<6.3e6 && previousPressure>98900 && previousPressure<99200,"causeway summit column and pressure");
}

// Compare complete, decoded cycles and their co-timed sensor readings during takeoff.
// RunningDemo enables both DLIAs and the environmental sensors as on a configured board.
double scanVariance(FpgaSimulatorDataMode mode)
{
    const bool realistic = mode == FpgaSimulatorDataMode::Realistic;
    auto transport = realistic ? makeFpgaUsbSimulator(nullptr, FpgaSimulatorStartup::RunningDemo)
        : makeFpgaUsbSimulator(nullptr, FpgaSimulatorStartup::RunningDemo, FpgaSimulatorFirmware::Rd105Integrated, mode);
    check(transport->open(), "sounding board opens");
    FpgaVlp1::StreamParser parser;
    FpgaWave::Assembler assembler;
    FpgaSensor::FpgaSensorAdapter adapter;
    QVector<double> peaks;
    double firstHeight = 0, lastHeight = 0, firstPressure = 0, lastPressure = 0;
    bool secondChannel = false;
    quint64 takeoffTick = 0;
    QThread::msleep(350); // Board clock is already running before the first acquisition.
    wait([&] {
        QByteArray chunk;
        while (transport->read(chunk, 16384)>0) {
            for (const auto &f : parser.feed(reinterpret_cast<const uint8_t*>(chunk.constData()),chunk.size())) {
                const auto &h = f.header;
                if (!takeoffTick) takeoffTick=h.timestamp;
                const double time=h.timestamp/1e8;
                const double height=6-fpgaSimulatorNavigationAt(time).downM+0.35*std::sin(time/2.7);
                if (h.source == 0x30 || h.source == 0x31) {
                    const auto wave = assembler.accept({h.source,h.message,h.flags,h.cycleId,h.timestamp,bytes(f.payload)});
                    if (!wave) continue;
                    const auto feature = FpgaWave::normalizedCycleFeature(*wave);
                    check(feature.validPoints==wave->totalPoints && feature.peak>0.003 && feature.peak<0.4,
                          "all decoded samples are finite and both channels are within calibration");
                    if (h.source==0x30) peaks.push_back(feature.peak);
                    else secondChannel = true;
                    if (realistic) {
                        check(h.source==0x30 ? feature.peak>0.17 && feature.peak<0.22 : feature.peak>0.008 && feature.peak<0.012,
                              "decoded low-altitude West Lake peaks have wavelength-specific scales");
                        const auto &points = wave->dliaPoints;
                        const int n = int(points.size());
                        check(std::abs(feature.peakIndex-(n-1)*0.5)<=1 && feature.minimum < -0.4*feature.peak,
                              "center peak with negative side lobes");
                        for (int i=0; i<n/2; ++i) {
                            const auto &a=points[i], &b=points[n-1-i];
                            check(a.h2==b.h2, "symmetric normalized 2f scan");
                        }
                    }
                } else if (h.source==0x40 || h.source==0x43 || h.source==0x45) {
                    const auto reading = adapter.accept(FpgaSensor::FpgaSensorDecoder::decode(bytes(f.payload),h.source,
                        h.message,h.flags,h.timestamp)).reading;
                    if (h.source==0x45) {
                        check(reading.distanceMm.has_value(), "decoded range");
                        lastHeight = *reading.distanceMm/1000.;
                        if (!firstHeight) firstHeight=lastHeight;
                        if (realistic) check(std::abs(lastHeight-height)<0.05, "radar follows sounding within 5 cm");
                    } else {
                        check(reading.pressurePa.has_value(), "decoded and compensated pressure");
                        lastPressure=*reading.pressurePa;
                        if (!firstPressure) firstPressure=lastPressure;
                        if (realistic) check(std::abs(lastPressure-(101434+(h.source==0x43 ? 22 : 0)))<12,
                                             "both barometers follow the pressure-height law");
                    }
                }
            }
        }
        return peaks.size()>=32 && secondChannel;
    }, "collect 32 complete sounding cycles");
    double sum=0, squares=0;
    for (double peak : peaks) { sum+=peak; squares+=peak*peak; }
    return squares/peaks.size()-std::pow(sum/peaks.size(),2);
}

void protocol()
{
    auto transport=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::RunningDemo);check(transport->open(),"simulator opens without hardware");
    check(!transport->diagnostic().hardwareBackendAvailable && transport->diagnostic().fields.value("mode")=="simulation",
          "transport truthfully identifies simulation");
    FpgaVlp1::StreamParser parser;FpgaSensor::FpgaSensorAdapter adapter;FpgaWave::Assembler assembler;
    QSet<quint16> sensors,waves;QSet<quint8> epsilonIds;EpsilonData epsilonData;
    bool bmp=false,navigation=false;
    const auto collect=[&] {
        QByteArray b;const auto count=transport->read(b,16384);check(count>=0&&count<=503,"bounded fragmented reads");
        for(const auto& f:parser.feed(reinterpret_cast<const std::uint8_t*>(b.constData()),b.size())) {
            if(f.header.frameType!=FpgaVlp1::FrameType::Data)continue;
            if(f.header.source>=0x40) {
                const auto sample=adapter.accept(FpgaSensor::FpgaSensorDecoder::decode(bytes(f.payload),f.header.source,
                    f.header.message,f.header.flags,f.header.timestamp));
                check(sample.reading.validity.structure && sample.reading.validity.crc,"valid TLV or FDILink wire payload");
                if(sample.reading.validity.measurement)sensors.insert(f.header.source);
                if(f.header.source==0x43)bmp=sample.reading.pressurePa.has_value();
                if(sample.epsilon) {
                    epsilonIds.insert(*sample.reading.epsilonMessageId);epsilonData=*sample.epsilon;
                    navigation|=sample.navigationValid&&sample.utcValid;
                }
            } else {
                const auto wave=assembler.accept({f.header.source,f.header.message,f.header.flags,
                    f.header.cycleId,f.header.timestamp,bytes(f.payload)});
                if(wave){check(wave->complete,"all emitted waveform fragments form a complete cycle");waves.insert(wave->source);}
            }
        }
    };
    wait([&]{collect();return sensors.size()==8&&sensors.contains(0x41)&&sensors.contains(0x4a)&&!sensors.contains(0x48)&&waves.contains(0x30)&&waves.contains(0x31)&&bmp&&navigation
        &&epsilonIds.size()==14&&epsilonData.ecef_packet_rate_hz>0;},
         "eight production sensors including RD105, HC2A, calibrated BMP and valid EPSILON navigation traverse the actual decoder");
    check(epsilonIds==QSet<quint8>({0x39,0x40,0x41,0x42,0x50,0x51,0x53,0x59,0x5a,0x5c,0x5d,0x5f,0x63,0x64}),
        "all supported core EPSILON navigation messages traverse real FDILink frames");
    check(epsilonData.device_info_valid&&epsilonData.hardware_name=="EPSILON2"&&epsilonData.firmware_name=="SIM",
        "fixed-width device identity does not overlap the firmware version");
    check(epsilonData.latitude_deg>30.229&&epsilonData.latitude_deg<30.263&&epsilonData.longitude_deg>120.129
        &&epsilonData.longitude_deg<120.159&&std::abs(epsilonData.height_m+epsilonData.ned_d_m-15)<1e-5,
        "LLH and local NED share one simulated trajectory");
    const double latitude = epsilonData.latitude_deg * 3.14159265358979323846 / 180.0;
    const double longitude = epsilonData.longitude_deg * 3.14159265358979323846 / 180.0;
    const double radius = 6378137.0 / std::sqrt(1 - 0.00669437999014 * std::sin(latitude) * std::sin(latitude));
    check(std::abs(epsilonData.ecef_x_m - (radius + epsilonData.height_m) * std::cos(latitude) * std::cos(longitude)) < 0.01 &&
          std::abs(epsilonData.ecef_y_m - (radius + epsilonData.height_m) * std::cos(latitude) * std::sin(longitude)) < 0.01 &&
          std::abs(epsilonData.ecef_z_m - (radius * (1 - 0.00669437999014) + epsilonData.height_m) * std::sin(latitude)) < 0.01,
          "actual FDILink ECEF and WGS84 position describe the same point");
    check(epsilonData.gnss_velocity_valid&&epsilonData.gnss_time_valid&&epsilonData.gnss_tilt_valid
        &&epsilonData.heading_valid&&!epsilonData.floating_ambiguity_heading&&epsilonData.diff_age_s>0,
        "RTK fixed simulator supplies truthful velocity, time, heading and correction-age fields");
    check(std::abs(epsilonData.pressure_altitude_m-44330*(1-std::pow(epsilonData.pressure_pa/101325,1/5.255)))<0.1&&epsilonData.pressure_pa>100000&&epsilonData.imu_temp_c>23
        &&std::hypot(epsilonData.mag_x_mg,epsilonData.mag_y_mg,epsilonData.mag_z_mg)>400
        &&std::abs(epsilonData.body_vel_x_mps)>0.4&&std::isfinite(epsilonData.ned_acc_e_mps2),
        "IMU environment, magnetic field, body motion and navigation acceleration are populated");
    check(epsilonData.attitude_source_count==3&&epsilonData.attitude_delta_max_deg<0.0001
        &&std::abs(epsilonData.quat_w*epsilonData.quat_w+epsilonData.quat_x*epsilonData.quat_x
            +epsilonData.quat_y*epsilonData.quat_y+epsilonData.quat_z*epsilonData.quat_z-1)<1e-6,
        "all attitude sources agree and the quaternion is normalized");
    // Invalid register access returns an error instead of silently accepting it.
    const auto request=bytes(FpgaVlp1::buildReadReg(777,0xdeac,1));
    transport->write(request.left(7));transport->write(request.mid(7));bool rejected=false;
    wait([&]{QByteArray b;transport->read(b,16384);
        for(const auto& f:parser.feed(reinterpret_cast<const std::uint8_t*>(b.constData()),b.size()))
            if(f.header.frameType==FpgaVlp1::FrameType::Response&&f.header.sequence==777)
                rejected=f.payload.size()==4&&qFromLittleEndian<quint32>(f.payload.data())==5;
        return rejected;},"partial command reads are reassembled and bad register accesses fail");
    transport->close();QByteArray b;check(transport->read(b,10)==-1,"closed simulator cannot produce stale bytes");
}
void currentFirmwareContract()
{
    auto transport=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::CurrentHcd2);check(transport->open(),"old HCD2 fixture opens");
    FpgaVlp1::StreamParser parser;quint32 sequence=1000;
    const auto exchange=[&](const std::vector<std::uint8_t>& request) {
        const auto expected=qFromLittleEndian<quint32>(request.data()+12);
        transport->write(bytes(request));std::vector<std::uint8_t> payload;bool received=false;
        wait([&] {QByteArray part;transport->read(part,16384);
            for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(part.constData()),part.size()))
                if(frame.header.frameType==FpgaVlp1::FrameType::Response&&frame.header.sequence==expected){payload=frame.payload;received=true;}
            return received;},"simulated command returns a matching CRC checked response");
        return payload;
    };
    const auto value=[](const std::vector<std::uint8_t>& payload,int offset=0){check(payload.size()>=std::size_t(offset+4),"complete register response");return qFromLittleEndian<quint32>(payload.data()+offset);};
    const auto read=[&](quint32 address){const auto p=exchange(FpgaVlp1::buildReadReg(++sequence,address,1));check(value(p)==0,"documented register is readable");return value(p,12);};
    const auto write=[&](quint32 address,quint32 setting){return value(exchange(FpgaVlp1::buildWriteReg(++sequence,address,{setting})));};
    const auto action=[&](quint16 source,quint16 message,quint32 operation,quint32 setting=0) {
        std::vector<std::uint8_t> p;for(auto v:{operation,setting})for(int i=0;i<4;++i)p.push_back(quint8(v>>(i*8)));
        return value(exchange(FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command,++sequence,source,message,p)));
    };
    check(value(exchange(FpgaVlp1::buildGetCapabilities(++sequence)),24)==0x29,"old HCD2 profile retains its original extension word");
    check(read(0x6500)==0x00450200 && read(0x6510)==460800,"SDFM300 revision and default baud match firmware");
    check(action(0x45,11,1,0)==0 && read(0x6508)==2,"SDFM300 READY remains set when reception is disabled");
    for(quint32 rate:{9600u,19200u,38400u,115200u,230400u,256000u,460800u})
        check(write(0x6510,rate)==0 && read(0x6510)==rate,"SDFM300 accepts every documented baud");
    check(write(0x6510,500000)==7 && write(0x651c,1)==6 && write(0x6504,4)==7,
        "SDFM300 rejects old baud, measurement writes and unsupported commit");
    for(quint32 address:{0x6514u,0x6518u,0x6544u,0x654cu,0x6550u,0x6558u})
        check(value(exchange(FpgaVlp1::buildReadReg(++sequence,address,1)))==5 && write(address,1)==5,
            "withdrawn TFA register reads and writes fail");
    check(action(0x45,11,32)==13 && action(0x45,11,33,1)==13,"legacy TFA actions are unsupported");
    check(action(0x45,11,1,1)==0 && write(0x6510,115200)==8 && action(0x45,11,1,0)==0,
        "SDFM300 requires reception disabled before changing baud");
    check(read(0x6100)==0x00410106&&read(0x614c)==0x48434432&&read(0x6114)==99&&read(0x6118)==0,"HC2A identity, HCD2 signature and discovery defaults match firmware");
    check(action(0x41,11,16)==14&&action(0x41,11,2)==14&&write(0x6134,0)==6&&write(0x6104,5)==7,
        "HC2A rejects obsolete HMP compensation and commit without changing diagnostics");
    check(write(0x6114,240)==7&&write(0x6118,2)==7,"HC2A rejects HMP address and serial format");
    check(value(exchange(FpgaVlp1::buildReadReg(++sequence,0x6668,1)))==5&&write(0x6680,1)==5,
        "withdrawn AI8 scanning and parameter addresses are absent");
    check(read(0x6800)==0x00480100&&read(0x6900)==0x00490100&&read(0x683c)==256,
        "LC pages identify raw UART modules instead of historical RD105");
    check(value(exchange(FpgaVlp1::buildReadReg(++sequence,0x681c,1)))==11&&action(0x48,11,18)==4,
        "empty LC receive reads and historical RD105 actions are rejected");
    check(read(0x6200)==0x00420102 && read(0x6280)==0 && read(0x6210)==921600,"navigation starts in EPSILON mode");
    check(write(0x6280,2)==7 && write(0x6280,1)==0 && read(0x6280)==1 && read(0x6210)==115200,"BT982 selection restores its UART baud");
    check(write(0x6280,0)==0 && read(0x6210)==921600,"switching back restores EPSILON baud");
    check(read(0x1000)==0x00020200&&read(0x1044)==0&&read(0x1060)==0&&write(0x1078,1)==7,
        "PPS snapshot starts unqualified and cannot guess a UTC anchor");
    check(read(0x6700)==0x00470200&&read(0x6714)==100&&read(0x6718)==500000&&read(0x671c)==1000000&&read(0x6730)==4,
        "DM422 revision and fixed pulse timing match production firmware");
    for(qint32 pulses:{-10000,10000})check(write(0x6710,quint32(pulses))==0&&qint32(read(0x6710))==pulses,
        "DM422 target register accepts both signed 10000-pulse bounds");
    for(qint32 pulses:{0,-10001,10001})check(write(0x6710,quint32(pulses))==7&&read(0x6710)==10000,
        "DM422 rejects zero and out-of-range targets without changing the accepted target");
    check(write(0x6714,1000)==0&&read(0x6714)==1000&&read(0x6718)==50000,
        "1000 Hz produces a 50000-tick half-period at 100 MHz");
    check(write(0x6714,1001)==7&&read(0x6714)==1000&&write(0x6718,10)==6&&action(0x47,12,1,40)==11,
        "DM422 rejects out of range configuration, writes to pulse timing and unarmed movement");
    check(write(4,1)==0&&action(0x47,12,5)==0&&action(0x47,12,4,1)==0&&action(0x47,12,1,40)==0,
        "real heartbeat and enable arm an explicit finite movement");
    check(read(0x6708)&8,"finite movement reports busy before completion");events(450);
    check(read(0x6724)==40&&read(0x6728)==0&&(read(0x673c)&4),"finite movement completes and counts output pulses");
    events(1700);check((read(0x673c)&8)&&!(read(0x673c)&1),"two seconds without host heartbeat faults and releases DM422");
    check(action(0x47,12,5)==0&&action(0x47,12,1,40)==11,"a recovered heartbeat cannot replay movement through a latched fault");
    check(action(0x47,12,4,0)==0&&action(0x47,12,4,1)==0&&(read(0x673c)&1),"explicit disable and enable restore DM422 after watchdog fault");
    for(qint32 pulses:{-10000,10000}) {
        check(action(0x47,12,1,quint32(pulses))==0&&qint32(read(0x6710))==pulses&&(read(0x6708)&8),
            "armed DM422 starts either signed 10000-pulse request");
        check(action(0x47,12,2)==0&&!(read(0x6708)&8),"STOP can interrupt a 10000-pulse request without waiting for completion");
    }
    transport->close();
    auto historical=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::HistoricalExtensions);
    check(historical->open(),"historical extension fixture remains explicit and separate");
    historical->write(bytes(FpgaVlp1::buildGetCapabilities(++sequence)));QByteArray part;historical->read(part,16384);
    const auto frames=FpgaVlp1::StreamParser{}.feed(reinterpret_cast<const std::uint8_t*>(part.constData()),part.size());
    check(frames.size()==1&&value(frames.front().payload,24)==0x3f,"historical extension coverage uses an explicit 0x3f profile");
}
void controls()
{
    FpgaDeviceController controller;
    FpgaControlConfig desired;desired.backend="simulator";controller.setConfiguration(desired);
    check(controller.discoverDevices().value("devices").toArray().size()==1,
          "local factory discovers a simulator independently of physical USB");
    QSet<quint16> sensors,waves;QMap<quint16,int> waveCount;QString failure;bool configuredRaw=false;QObject observer;
    LogRecord connectionLog;
    QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,&observer,[&](const LogRecord& r){
        if(r.level>=LogLevel::Error)failure=r.message;
        if(r.fields.value("event")==QStringLiteral("fpga_device_connection_result"))connectionLog=r;
    });
    QObject::connect(&controller,&FpgaDeviceController::measurementUpdated,&observer,[&](const auto& r){if(r.reading.validity.measurement)sensors.insert(r.reading.source);});
    QObject::connect(&controller,&FpgaDeviceController::waveformUpdated,&observer,[&](const auto& w){if(w.complete){waves.insert(w.source);++waveCount[w.source];
        if(w.source==0x20)configuredRaw=w.totalPoints==8000&&w.signed32Samples.size()==8000&&
            std::all_of(w.signed32Samples.cbegin(),w.signed32Samples.cend(),[](qint32 v){return v==std::lround(0x10000000/256.0);});}});
    controller.connectDevice("simulation://fpga","simulator");
    const auto idle=[&]{check(failure.isEmpty(),qPrintable(failure));return controller.ready()&&!controller.busy();};
    wait(idle,"real controller handshake and connection recovery complete");
    const auto lidarCommand=[&](quint32 status,quint32 count) {
        const auto values=controller.hardwareValues();
        check(values.value(0x6564)==status && values.value(0x6568)==count,"SDFM300 command direction and completed frame count");
    };
    lidarCommand(2,1);
    controller.setSensorEnabled(0x45,true);wait(idle,"SDFM300 starts");lidarCommand(6,2);
    controller.setSensorEnabled(0x45,false);wait(idle,"SDFM300 stops");lidarCommand(2,3);
    check(!(controller.hardwareValues().value(0x6504)&1),"stop gates SDFM300 receiver");
    for(quint16 source:{0x40,0x41,0x42,0x43,0x44,0x45,0x46}) {
        controller.connectSensor({{"op","sensor"},{"source",source},{"enabled",true}});wait(idle,"explicit sensor startup");
    }
    check(connectionLog.fields.value("file").toString().endsWith("FpgaDeviceController.cpp") &&
          connectionLog.fields.value("function").toString().contains("Connection") &&
          connectionLog.fields.value("line").toInt()>0,
          "FPGA connection result keeps the business call location before signal forwarding");
    controller.applyConfiguration(desired,"wms");wait(idle,"apply WMS configuration before output");
    for(int ch=0;ch<2;++ch){controller.setDac(ch,true);wait(idle,"explicit DAC startup");}
    controller.setAcquisition(true);wait(idle,"explicit acquisition startup");
    wait([&]{return sensors.size()==7&&waves.size()==2;},"controller receives six sensors and both DLIA channels");
    controller.setTemperature(-2.5);wait(idle,"signed AI8 setpoint transaction completes");
    check(qint16(controller.hardwareValues().value(0x6654))==-25&&controller.hardwareValues().value(0x6648)==1,
          "AI8 setpoint confirmation and readback are observable");
    auto config=FpgaControlConfig{};config.wms[0].scanMilliHz=125000;config.dlia[0].outputRateHz=5000;
    config.backend="simulator";
    config.wms[0].scanAmplitude=0;config.wms[0].sineAmplitude=0;config.wms[0].bias=0x10000000;
    controller.applyConfiguration(config);wait(idle,"WMS, DAC, shared ADC and DLIA configuration commits pass");
    check(controller.hardwareValues().value(0x2010)==125000&&controller.hardwareValues().value(0x504c)==5000,
          "actual register readbacks reflect applied configuration");
    controller.setAcquisition(true);wait(idle,"acquisition starts through normal controller commands");
    controller.setRawEnabled(true);wait(idle,"RAW upload starts");
    wait([&]{return waves.contains(0x20)&&waves.contains(0x21);},"multi-fragment RAW cycles complete on both channels");
    check(configuredRaw,"applied scan frequency, amplitudes and DC bias change actual generated ADC bytes");
    controller.setWaveform(0,false);wait(idle,"channel one WMS stops independently");
    controller.setDac(0,false);wait(idle,"channel one DAC stops independently");
    check(controller.hardwareValues().value(0x2004)==0&&controller.hardwareValues().value(0x2104)==1&&
          controller.hardwareValues().value(0x3004)==0&&controller.hardwareValues().value(0x3104)==1,
          "WMS and DAC preserve channel two state");
    controller.setSensorEnabled(0x40,false);wait(idle,"PTB disable commits");
    check(controller.hardwareValues().value(0x6004)==0,"sensor control changes actual enable register");
    controller.setAcquisition(false);wait(idle,"stop and drain succeeds");events(300);const auto stopped=waveCount;
    events(300);check(waveCount==stopped,"stopped ADC and DLIA no longer emit new waves");
    QVector<quint32> shutdownWrites;
    const auto capture=QObject::connect(&controller,&FpgaDeviceController::rawCommand,&observer,
        [&](quint64,const QByteArray& bytes) {
            FpgaVlp1::StreamParser parser;
            for (const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),size_t(bytes.size()))) {
                if (frame.header.message!=3 || frame.payload.size()!=12) continue;
                const auto address=qFromLittleEndian<quint32>(frame.payload.data());
                if ((address==0x6560 || address==0x6504) && !qFromLittleEndian<quint32>(frame.payload.data()+8))
                    shutdownWrites.append(address);
            }
        });
    controller.disconnectDevice();check(!controller.ready(),"disconnect clears readiness");
    QObject::disconnect(capture);
    check(shutdownWrites==QVector<quint32>{0x6560,0x6504},"USB shutdown sends SDFM300 stop before disabling reception");
    controller.connectDevice("simulation://fpga","simulator");wait(idle,"simulator reconnect performs a fresh handshake");
    controller.disconnectDevice();
}
void selectiveControls()
{
    FpgaDeviceController controller;
    FpgaControlConfig desired;desired.backend="simulator";controller.setConfiguration(desired);
    QSet<quint16> sensors;QMap<quint16,int> sampleCounts;QVector<quint64> pingTicks;bool waveform=false;QObject observer;
    QObject::connect(&controller,&FpgaDeviceController::measurementUpdated,&observer,[&](const auto& r){if(r.reading.validity.measurement){sensors.insert(r.reading.source);++sampleCounts[r.reading.source];}});
    QObject::connect(&controller,&FpgaDeviceController::waveformUpdated,&observer,[&](const auto&){waveform=true;});
    QObject::connect(&controller,&FpgaDeviceController::rawUsbBytes,&observer,[&,parser=FpgaVlp1::StreamParser{}](quint64,const QByteArray& bytes) mutable {
        for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size()))
            if(frame.header.frameType==FpgaVlp1::FrameType::Response&&frame.header.message==0xfe)pingTicks.append(frame.header.timestamp);
    });
    controller.connectDevice("simulation://fpga","simulator");
    const auto idle=[&]{return controller.ready()&&!controller.busy();};
    wait(idle,"selective simulator completes its idle-board handshake");
    for(quint32 base:{0x2000u,0x2100u,0x3000u,0x3100u,0x4000u,0x4100u,0x5000u,0x5100u,
                      0x6000u,0x6100u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u})
        check(controller.hardwareValues().value(base+4)==0,"idle simulated board starts with every sensor and acquisition/output channel stopped");
    events(250);check(sensors.isEmpty()&&!waveform,"idle simulated board emits no device measurements or waveforms");
    controller.connectSensor({{"op","sensor"},{"source",0x40},{"enabled",true}});wait(idle,"requested PTB connects");
    wait([&]{return sensors.contains(0x40);},"requested PTB produces real decoded simulator data");
    const int firstCount=sampleCounts.value(0x40);events(250);
    check(sampleCounts.value(0x40)==firstCount,"PTB polling respects its one-second register interval");
    check(sensors==QSet<quint16>{0x40}&&!waveform,"single-device connection produces only the selected source");
    controller.connectSensor({{"op","sensor"},{"source",0x44},{"enabled",true}});wait(idle,"second independent device connects");
    wait([&]{return sensors.contains(0x44);},"second source produces measurements");
    check(controller.hardwareValues().value(0x6004)==1&&controller.hardwareValues().value(0x6404)==1,
        "connecting a second simulated device preserves the first");
    int navMessage=0;
    QObject::connect(&controller,&FpgaDeviceController::measurementUpdated,&observer,[&](const auto& m){
        if(m.reading.source==0x42 && m.epsilonPositionTime)navMessage=m.reading.message;
    });
    for(int device:{1,0}) {
        controller.connectSensor({{"op","sensor"},{"source",0x42},{"enabled",true},{"baud",device?921600:115200},
                                  {"parameters",QJsonObject{{"navigationDevice",device}}}});
        wait(idle,"navigation device selected and enabled");
        wait([&]{return navMessage==(device?0x1202:0x1200);},"selected navigation device supplies position");
        check(controller.hardwareValues().value(0x6280)==quint32(device) && controller.hardwareValues().value(0x6210)==(device?115200u:921600u),"device and baud match readback");
    }
    controller.setSensorEnabled(0x40,false);wait(idle,"first simulated sensor disconnects independently");
    check(controller.connected()&&controller.hardwareValues().value(0x6404)==1,"individual stop keeps USB and the other sensor running");
    controller.disconnectDevice();
    controller.connectDevice("simulation://fpga","simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
    wait(idle,"host reconnect reads the same simulated board");
    check(controller.hardwareValues().value(0x6004)==0&&controller.hardwareValues().value(0x6404)==1,
        "opening USB preserves stopped and running sensors instead of power-cycling the board");
    check(pingTicks.size()==2&&pingTicks.last()>pingTicks.first(),"protocol responses preserve the board timebase across host reconnects");
    controller.disconnectDevice();
}

void controllerMotorWatchdog()
{
    FpgaDeviceController controller(makeFpgaUsbSimulator());
    controller.connectDevice("simulation://fpga","simulator");
    const auto idle=[&]{return controller.ready()&&!controller.busy();};
    wait(idle,"motor integration starts from an idle current board");
    check(!(controller.hardwareValues().value(4)&1),"cold simulated board has its system gate closed");
    controller.executeOperation({{"op","motor_config"},{"frequency",20}});wait(idle,"motor integration configures a finite low speed move");
    controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});wait(idle,"explicit motor enable opens the system gate and establishes heartbeat");
    check((controller.hardwareValues().value(4)&1)&&(controller.hardwareValues().value(0x673c)&1),
        "cold start enables the actual core through the global system gate");
    int heartbeats=0;QObject observer;
    QObject::connect(&controller,&FpgaDeviceController::rawCommand,&observer,[&](quint64,const QByteArray& data) {
        FpgaVlp1::StreamParser parser;
        for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(data.constData()),data.size()))
            if(frame.header.message==12&&frame.header.source==0x47&&frame.payload.size()==8&&qFromLittleEndian<quint32>(frame.payload.data())==5)++heartbeats;
    });
    QTimer hostHeartbeat,readback;hostHeartbeat.setInterval(200);readback.setInterval(100);
    QObject::connect(&hostHeartbeat,&QTimer::timeout,&observer,[&]{controller.executeOperation({{"op","motor_heartbeat"}});});
    QObject::connect(&readback,&QTimer::timeout,&observer,[&]{if(idle())controller.refresh();});
    hostHeartbeat.start();readback.start();
    controller.executeOperation({{"op","motor"},{"action",1},{"value",40}});
    wait([&]{return controller.hardwareValues().value(0x6724)==40&&bool(controller.hardwareValues().value(0x673c)&4);},
        "real host timer heartbeats keep a move longer than two seconds alive");
    check(heartbeats>=9&&!(controller.hardwareValues().value(0x673c)&8),"controller forwards real host leases during periodic readbacks");
    hostHeartbeat.stop();const int sent=heartbeats;
    wait([&]{return bool(controller.hardwareValues().value(0x673c)&8);},"read-only polling cannot prevent the two second motor watchdog");
    check(heartbeats==sent&&!(controller.hardwareValues().value(0x673c)&1),"controller never fabricates heartbeat when the host timer stops");
    readback.stop();controller.disconnectDevice();
}

struct Child
{
    QProcess process;
    ~Child(){if(process.state()!=QProcess::NotRunning){process.write("quit\n");process.closeWriteChannel();
        if(!process.waitForFinished(5000)){process.kill();process.waitForFinished(3000);}}}
};
quint16 startSimulator(Child& child, const QTemporaryDir& directory, const QString& program,
                       QStringList arguments, const QString& expectedHost)
{
    QTcpServer reservation;
    check(reservation.listen(QHostAddress::LocalHost, 0), "reserve local telemetry port");
    const auto port = reservation.serverPort();
    reservation.close();
    arguments << "--sky-config" << directory.filePath("sky.json") << "--telemetry-tcp-port"
              << QString::number(port) << "--ipc-port" << "0";
    auto executable = QCoreApplication::applicationDirPath() + '/' + program;
#ifdef Q_OS_WIN
    executable += ".exe";
#endif
    child.process.setProcessChannelMode(QProcess::MergedChannels);
    child.process.start(executable, arguments);
    check(child.process.waitForStarted(5000), qPrintable(program + " failed to start"));
    const auto endpoint = QStringLiteral("%1:%2").arg(expectedHost).arg(port);
    const auto listening = QStringLiteral("TCP 遥测服务端已开始监听：%1。").arg(endpoint).toUtf8();
    QByteArray output;
    wait([&] {
        output += child.process.readAll();
        return output.contains(listening) || child.process.state() == QProcess::NotRunning;
    }, qPrintable(program + " did not report listening on " + endpoint));
    check(output.contains(listening), qPrintable(program + " exited before listening on " + endpoint));
    const bool random = arguments.contains("random") || arguments.contains("--simulate-random");
    check(output.contains(QStringLiteral("数据模式：").toUtf8() + (random ? "random" : "realistic")), "startup reports selected data mode");
    return port;
}
void processTest()
{
    QTemporaryDir directory;check(directory.isValid(),"isolated simulator config and recording directory");
    const QString skyCore = "VaporViewSkyCore";
    const QString simulator = "VaporViewFpgaSimulator";
    const QString loopback = "127.0.0.1";
    {
        Child child;
        startSimulator(child, directory, skyCore, {"--simulate"}, "0.0.0.0");
    }
    for (const auto& program : {skyCore, simulator}) {
        Child child;
        QStringList arguments{"--telemetry-host", loopback};
        if (program == skyCore) arguments << "--simulate" << "--simulate-mode" << "random";
        else arguments << "--simulate-random";
        startSimulator(child, directory, program, arguments, loopback);
    }
    {
        QProcess invalid;
        invalid.start(QCoreApplication::applicationDirPath() + '/' + simulator, {"--simulate-mode", "bad"});
        check(invalid.waitForFinished(5000) && invalid.exitStatus()==QProcess::NormalExit && invalid.exitCode()!=0
              && invalid.readAllStandardError().contains("--simulate-mode"), "invalid data mode is rejected with a diagnostic");
    }
    Child child;
    const auto port = startSimulator(child, directory, skyCore, {"--simulate","--recording-dir",directory.filePath("data")}, "0.0.0.0");
    RemoteSkyController remote;QJsonObject status;QSet<quint16> sensors,waves;
    QJsonObject skyConfig;
    QMap<quint16, FpgaWave::CompletedStream> previews;
    QObject::connect(remote.telemetryService(), &GroundTelemetryService::skyConfigReceived,
        [&](const auto& document) { skyConfig = document; });
    bool basic=false,position=false,fullCyclePeakReceived=false;QMap<quint32,DeviceOperationResponse> replies;
    QObject::connect(&remote,&RemoteSkyController::fpgaStatusUpdated,[&](const auto& s){status=s;});
    QObject::connect(&remote,&RemoteSkyController::fpgaSensorUpdated,[&](const auto& s){sensors.insert(s.source);});
    QObject::connect(&remote,&RemoteSkyController::fpgaWaveformUpdated,[&](const auto& s){waves.insert(s.source);
        previews.insert(s.source, s);
        fullCyclePeakReceived |= s.source>=0x30 && s.hasFullCyclePeak && std::isfinite(s.fullCyclePeak);});
    QObject::connect(&remote,&RemoteSkyController::basicTelemetryUpdated,[&](const auto& b){
        basic|=(b.validity_flags&BasicHasPressure)&&std::isfinite(b.pressure_hpa);
        position|=(b.validity_flags&BasicHasPosition)&&(b.validity_flags&BasicHasNedVelocity)
            &&b.latitude_deg>30.229&&b.latitude_deg<30.263&&b.longitude_deg>120.129&&b.longitude_deg<120.159
            &&b.height_m>=15&&b.height_m<=45;
    });
    QObject::connect(&remote,&RemoteSkyController::deviceOperationResponseReceived,[&](const auto& response){replies.insert(response.request_id,response);});
    check(remote.openTcp("127.0.0.1",port),"Ground controller connects to the real simulator process");
    wait([&]{check(child.process.state()!=QProcess::NotRunning,"simulator stays running");return !status.isEmpty();},
         "standalone simulator reports its standby status");
    check(!status.value("connected").toBool() && !status.value("ready").toBool() &&
          !status.value("busy").toBool(), "standalone simulated board stays disconnected at startup");
    check(sensors.isEmpty()&&waves.isEmpty(),"standalone service does not pre-enable devices for display");
    check(status.value("simulation").toBool(),"normal status explicitly identifies simulated measurements");
    auto operation=[&](const QJsonObject& request) {
        const auto id=remote.sendFpgaControl(request);check(id!=0,"remote FPGA operation submitted");
        wait([&]{return replies.contains(id);},"final FPGA response received");
        check(replies[id].error_code==CommandErrorCode::Ok,qPrintable(replies[id].error_message));
    };
    operation({{"op","connect"},{"backend","auto"},{"locator","simulation://fpga"}});
    wait([&]{return status.value("ready").toBool()&&!status.value("busy").toBool();},
         "standalone simulated board completes its requested handshake");
    for(quint16 source:{0x40,0x41,0x42,0x43,0x44,0x45,0x46})operation({{"op","sensor"},{"source",source},{"enabled",true}});
    operation({{"op","acquisition"},{"enabled",true}});
    wait([&]{return sensors.size()==7&&waves.size()==2&&basic&&position;},
        "explicit startup yields sensors, waveforms and valid EPSILON position/velocity through SkyCore telemetry");
    operation({{"op","temperature"},{"celsius",32.5}});
    operation({{"op","raw"},{"enabled",true}});
    wait([&]{return waves.contains(0x20)&&waves.contains(0x21);},"RAW previews cross process and telemetry boundaries");
    remote.requestSkyConfig();
    wait([&] { return !skyConfig.isEmpty(); }, "read live Sky settings");
    for (auto source : {0x20, 0x21, 0x30, 0x31})
        check(previews.value(source).previewStride == 10, "all four FPGA sources inherit the common stride");
    auto waveConfig = skyConfig["wave_tcp"].toObject();
    waveConfig["downsample_ratio"] = 5;
    skyConfig["wave_tcp"] = waveConfig;
    auto rates = skyConfig["telemetry"].toObject();
    rates["waveform_rate_hz"] = 4;
    rates["dlia_preview"] = QJsonObject{{"downsample_ratio", 3}, {"rate_hz", 2}};
    skyConfig["telemetry"] = rates;
    remote.sendCommand(CommandId::SetSkyConfig, QJsonDocument(skyConfig).toJson(QJsonDocument::Compact));
    wait([&] {
        for (auto source : {0x20, 0x21, 0x30, 0x31}) {
            const auto& frame = previews.value(source);
            const int stride = source < 0x30 ? 5 : 3;
            if (frame.previewStride != stride || frame.previewIntervalMs != (source < 0x30 ? 250 : 500) ||
                frame.pointBytes.size() != ((frame.totalPoints + stride - 1) / stride) * frame.bytesPerPoint)
                return false;
        }
        return true;
    }, "running SkyCore applies default ADC and independent DLIA settings through to Ground on both channels");
    IndependentCalibrationTest::Rig calibration;
    calibration.service->ensureSimulationFile();calibration.service->synchronize();
    QJsonObject calibrationSnapshot;QString calibrationError;
    check(calibration.service->prepare(calibrationSnapshot,&calibrationError),qPrintable(calibrationError));
    calibrationSnapshot.remove("vcal_document");
    remote.sendCommand(CommandId::StartRecording,QJsonDocument(calibrationSnapshot).toJson(QJsonDocument::Compact));
    wait([&]{return status.value("recording_state").toInt()==1;},"recording becomes active");
    sensors.clear();waves.clear();
    wait([&]{return sensors.size()==7&&waves.size()==4&&fullCyclePeakReceived&&
        status.value("recording_statistics").toObject().value("waveform_frames").toString().toULongLong()>5;},
         "recording saves complete harmonic cycles while bounded previews carry full-cycle peaks");
    const auto session=status.value("session_directory").toString();
    check(session.startsWith(directory.filePath("data/")),"simulated recordings are isolated from real sessions");
    remote.sendCommand(CommandId::StopRecording);
    wait([&]{return status.value("recording_state").toInt()==0;},"recording stops and flushes the writer");
    check(!QFile::exists(session+"/raw/fpga_vlp1.dat") && !QFile::exists(session+"/sensors/fpga_frames.jsonl"),
          "new process recordings do not retain communication archives");
    for (const auto* path : {"session.json","sensors/sensor_summary.csv","sensors/navigation_status.csv",
        "sensors/waveform_features.csv","sensors/system_temperature_controller.csv","config/device_config.json",
        "logs/event_log.csv","calibration_snapshot.json","calibration_concentrations.jsonl"})
        check(QFileInfo(session+'/'+path).size()>0,path);
    QFile rawFile(session+"/raw/waveform.dat");check(rawFile.open(QIODevice::ReadOnly),"common waveform file exists");
    const auto index=SessionRawDat::scan(rawFile);check(index.success()&&index.records.size()>5,"generated harmonic records scan");
    QSet<quint16> savedChannels;
    int harmonicFrames = 0;
    for(const auto& record:index.records) {
        check(record.header.sourceId==SessionRawDat::kSourceWaveform,"generated record uses waveform source");
        check(rawFile.seek(qint64(record.payloadOffset)),"seek generated cycle");
        const auto bytes=rawFile.read(record.header.payloadSize);
        if (record.header.recordType == SessionRawDat::kRecordTypeAdc) {
            Session::AdcLayout adc;
            QVector<double> samples;
            check(Session::parseAdcHeader(bytes, bytes.size(), adc) && Session::decodeAdc(bytes, samples), "remote ADC codes decode");
            savedChannels.insert(adc.channel);
            continue;
        }
        ++harmonicFrames;
        Session::HarmonicLayout layout;
        check(Session::parseHarmonicLayout(bytes,record.header.payloadSize,layout),"generated cycle metadata decodes");
        savedChannels.insert(layout.channel);
        check(layout.storedPoints==layout.originalPoints&&!Session::harmonicSamples(bytes,6).isEmpty(),"generated full-resolution H1/H2 can normalize on demand");
    }
    check(savedChannels==QSet<quint16>({0x20,0x21,0x30,0x31}),"Sky records both ADC and both DLIA channels");
    QFile features(session+"/sensors/waveform_features.csv");check(features.open(QIODevice::ReadOnly),"generated feature file exists");
    check(features.readAll().trimmed().split('\n').size()==harmonicFrames+1,"one persisted normalized feature per generated harmonic cycle");
    operation({{"op","disconnect"}});operation({{"op","connect"},{"backend","auto"},{"locator","simulation://fpga"}});
    wait([&]{return status.value("ready").toBool();},"process reconnect keeps using the simulator backend");
    remote.close();child.process.write("quit\n");child.process.closeWriteChannel();
    check(child.process.waitForFinished(8000)&&child.process.exitStatus()==QProcess::NormalExit&&child.process.exitCode()==0,
          "standalone simulator exits normally and releases its worker");
}
}
int main(int argc,char** argv)
{
    QCoreApplication app(argc,argv);
    try { if(app.arguments().contains("--process"))processTest();else {trajectory();soundingProfile();
        const double realisticVariance=scanVariance(FpgaSimulatorDataMode::Realistic);
        check(scanVariance(FpgaSimulatorDataMode::Random)>10*realisticVariance, "random peaks have markedly higher variance");
        protocol();currentFirmwareContract();controls();selectiveControls();controllerMotorWatchdog();}
        std::cout<<"FPGA simulator test passed\n";return 0; }
    catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
