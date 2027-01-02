#include "SerialBaudRateCapabilities.h"
#include "FpgaUsbSimulator.h"
#include "Ai8TemperatureControllerProtocol.h"
#include "FpgaAdvancedParameters.h"
#include "FpgaControlConfig.h"
#include "FpgaRates.h"
#include "ground/devices/FpgaSimulatorTrajectory.h"
#include "FpgaVlp1.h"
#include "FpgaExtensions.h"
#include "EpsilonSettings.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QMap>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace VaporView::Ground::Devices
{
namespace
{
constexpr double pi = 3.14159265358979323846;
// Preserve the previous five-times-faster simulated travel speed as the route changes.
constexpr double navigationSpeedMps = 75.54431579521265;
constexpr double simulatedGroundHeightM = 15.0;

struct Waypoint { double latitude, longitude; };
#include "FpgaSimulatorWestLakeRoute.inc"

struct LocalPoint { double north, east; };
struct NavigationRoute
{
    std::array<LocalPoint, navigationWaypoints.size()> points{};
    std::array<LocalPoint, navigationWaypoints.size()> tangents{};
    std::array<double, navigationWaypoints.size() + 1> distance{};
    double latitudeScale = 0;
    double longitudeScale = 0;
    double speed = 0;
};

const NavigationRoute& navigationRoute()
{
    static const NavigationRoute route = [] {
        NavigationRoute result;
        const double latitude = navigationWaypoints.front().latitude * pi / 180.0;
        constexpr double a = 6378137.0, eccentricitySquared = 0.00669437999014;
        const double w = std::sqrt(1.0 - eccentricitySquared * std::sin(latitude) * std::sin(latitude));
        result.latitudeScale = a * (1.0 - eccentricitySquared) / (w * w * w);
        result.longitudeScale = a * std::cos(latitude) / w;
        for (std::size_t i = 0; i < result.points.size(); ++i) {
            result.points[i] = {
                (navigationWaypoints[i].latitude - navigationWaypoints.front().latitude) * pi / 180.0 * result.latitudeScale,
                (navigationWaypoints[i].longitude - navigationWaypoints.front().longitude) * pi / 180.0 * result.longitudeScale};
        }
        for (std::size_t i = 0; i < result.points.size(); ++i) {
            const auto& aPoint = result.points[i];
            const auto& bPoint = result.points[(i + 1) % result.points.size()];
            result.distance[i + 1] = result.distance[i] + std::hypot(bPoint.north - aPoint.north, bPoint.east - aPoint.east);
        }
        result.speed = navigationSpeedMps;
        for (std::size_t i = 0; i < result.points.size(); ++i) {
            const auto& previous = result.points[(i + result.points.size() - 1) % result.points.size()];
            const auto& current = result.points[i];
            const auto& next = result.points[(i + 1) % result.points.size()];
            const double beforeLength = std::hypot(current.north - previous.north, current.east - previous.east);
            const double afterLength = std::hypot(next.north - current.north, next.east - current.east);
            const double n = (current.north - previous.north) / beforeLength + (next.north - current.north) / afterLength;
            const double e = (current.east - previous.east) / beforeLength + (next.east - current.east) / afterLength;
            const double length = std::hypot(n, e);
            result.tangents[i] = {result.speed * n / length, result.speed * e / length};
        }
        return result;
    }();
    return route;
}

FpgaSimulatorNavigation navigationAt(double seconds)
{
    const auto& route = navigationRoute();
    const double loopSeconds = route.distance.back() / route.speed;
    double elapsed = std::fmod(seconds, loopSeconds);
    if (elapsed < 0) elapsed += loopSeconds;
    const double travelled = elapsed * route.speed;
    const auto upper = std::upper_bound(route.distance.begin(), route.distance.end(), travelled);
    const std::size_t index = std::min<std::size_t>(std::size_t(upper - route.distance.begin() - 1), route.points.size() - 1);
    const std::size_t next = (index + 1) % route.points.size();
    const double duration = (route.distance[index + 1] - route.distance[index]) / route.speed;
    const double u = (travelled - route.distance[index]) / (route.distance[index + 1] - route.distance[index]);
    const double u2 = u * u, u3 = u2 * u;
    const auto component = [&](double p0, double p1, double v0, double v1) {
        return std::array<double, 3>{
            (2*u3 - 3*u2 + 1)*p0 + (u3 - 2*u2 + u)*duration*v0 + (-2*u3 + 3*u2)*p1 + (u3 - u2)*duration*v1,
            ((6*u2 - 6*u)*p0 + (3*u2 - 4*u + 1)*duration*v0 + (-6*u2 + 6*u)*p1 + (3*u2 - 2*u)*duration*v1) / duration,
            ((12*u - 6)*p0 + (6*u - 4)*duration*v0 + (-12*u + 6)*p1 + (6*u - 2)*duration*v1) / (duration*duration)};
    };
    const auto north = component(route.points[index].north, route.points[next].north, route.tangents[index].north, route.tangents[next].north);
    const auto east = component(route.points[index].east, route.points[next].east, route.tangents[index].east, route.tangents[next].east);
    const double suStart = route.distance[suSouth] / route.speed;
    const double suEnd = route.distance[suNorth] / route.speed;
    double aboveGround = 0, velocityDown = 0, accelerationDown = 0;
    if (elapsed >= suStart && elapsed <= suEnd) {
        const double phase = 2 * pi * (elapsed - suStart) / (suEnd - suStart);
        const double rate = 2 * pi / (suEnd - suStart);
        aboveGround = 100 * (1 - std::cos(phase));
        velocityDown = -100 * rate * std::sin(phase);
        accelerationDown = -100 * rate * rate * std::cos(phase);
    }
    double heading = std::atan2(east[1], north[1]);
    if (heading < 0) heading += 2 * pi;
    const double horizontalSpeedSquared = north[1]*north[1] + east[1]*east[1];
    return {navigationWaypoints.front().latitude*pi/180.0 + north[0]/route.latitudeScale,
        navigationWaypoints.front().longitude*pi/180.0 + east[0]/route.longitudeScale,
        simulatedGroundHeightM + aboveGround, north[0], east[0], -aboveGround,
        {north[1], east[1], velocityDown}, {north[2], east[2], accelerationDown}, heading,
        (north[1]*east[2] - east[1]*north[2]) / horizontalSpeedSquared};
}

void put16(QByteArray &b, quint16 v) { b.append(char(v)); b.append(char(v >> 8)); }
void put32(QByteArray &b, quint32 v) { for (int i = 0; i < 4; ++i) b.append(char(v >> (i * 8))); }
quint32 word(const QByteArray &b, int offset) { return qFromLittleEndian<quint32>(b.constData() + offset); }
template<class T> void at(QByteArray &b, int offset, T value)
{
    // FDILink uses IEEE754 and little-endian integer/float storage.
    auto bits = QByteArray(reinterpret_cast<const char *>(&value), sizeof(T));
#if Q_BYTE_ORDER == Q_BIG_ENDIAN
    std::reverse(bits.begin(), bits.end());
#endif
    std::memcpy(b.data() + offset, bits.constData(), sizeof(T));
}
QByteArray scalar(quint32 v) { QByteArray b; put32(b, v); return b; }
void tlv(QByteArray &b, quint16 tag, quint8 type, const QByteArray &v)
{
    put16(b, tag); b.append(char(type)); b.append(char(v.size())); b.append(v);
    while (b.size() % 4) b.append(char(0));
}
bool readable(quint32 a, bool ai8Parameters, bool hcd2Scan, bool rd105)
{
    if (a % 4) return false;
    if (a <= 0x10 || (a >= 0x20 && a <= 0x40) || (a >= 0x48 && a <= 0x50) ||
        (a >= 0x110 && a <= 0x118) || (a >= 0x1000 && a <= 0x1068) || (a >= 0x1070 && a <= 0x1078)) return true;
    const auto base = a & ~255u, offset = a & 255;
    if (base == 0x2000 || base == 0x2100) return offset <= 0x48;
    if (base == 0x3000 || base == 0x3100) return offset <= 0x44;
    if (base == 0x4000 || base == 0x4100) return offset <= 0x3c;
    if (base == 0x5000 || base == 0x5100) return offset <= 0x5c;
    if (base == 0x6000) return offset <= 0x38;
    if (base == 0x6400) return offset <= 0x3c;
    if (base == 0x6200) return offset <= 0x7c || (offset==0x80 && (!ai8Parameters || hcd2Scan));
    if (base == 0x6300) return offset <= 0x40;
    if (base == 0x6500) return offset<=0x10 || offset==0x1c || offset==0x20 || (offset>=0x28 && offset<=0x40) || offset==0x48 || offset==0x5c || offset==0x60 || offset==0x64 || offset==0x68 || offset==0xfc;
    if (base == 0x6600) return offset <= 0x64 ||
        (ai8Parameters && (offset == 0x68 || offset == 0x6c || (offset>=0x80 && offset<=0xb4) || offset==0xfc)) ||
        (hcd2Scan && (offset == 0x68 || offset == 0x6c || offset == 0x98 || (offset>=0xa0 && offset<=0xbc) || offset==0xfc));
    if (base == 0x6a00 && rd105) return offset <= 0x4c || (offset>=0x80 && offset<=0x90) || offset>=0xc0;
    if (base == 0x6800 || base == 0x6900) return offset <= 0x3c;
    if (base == 0x6100) return true;
    if (base == 0x6700) return offset <= 0x48;
    if (base == 0x7000) return offset <= 12 || offset == 0x10 || offset == 0x14 || offset == 0x18 || offset == 0x34 ||
        (offset >= 0x1c && offset <= 0x30) || (offset >= 0x38 && offset <= 0x5c);
    return base == 0x8000 && offset <= 0x3c;
}

class Simulator final : public FpgaUsbSimulator
{
public:
    Simulator(QObject *parent, FpgaSimulatorStartup startup, FpgaSimulatorFirmware firmware, FpgaSimulatorDataMode mode)
        : FpgaUsbSimulator(parent), startup_(startup), mode_(mode), ai8Parameters_(firmware == FpgaSimulatorFirmware::HistoricalExtensions || firmware == FpgaSimulatorFirmware::SkySimulation),
          independentAdc_(firmware == FpgaSimulatorFirmware::IndependentAdc || firmware == FpgaSimulatorFirmware::SkySimulation),
          hcd2Scan_(firmware == FpgaSimulatorFirmware::SkySimulation || firmware == FpgaSimulatorFirmware::Hcd2Ai8Scan || firmware == FpgaSimulatorFirmware::Rd105Integrated || firmware==FpgaSimulatorFirmware::SosPps || independentAdc_ || firmware==FpgaSimulatorFirmware::SerialDac),
          rd105_(ai8Parameters_ || firmware == FpgaSimulatorFirmware::Rd105Integrated || firmware==FpgaSimulatorFirmware::SosPps || independentAdc_ || firmware==FpgaSimulatorFirmware::SerialDac),
          sosPps_(firmware==FpgaSimulatorFirmware::SosPps || independentAdc_ || firmware==FpgaSimulatorFirmware::SerialDac || firmware==FpgaSimulatorFirmware::SkySimulation),
          dacMinor_(independentAdc_ || firmware==FpgaSimulatorFirmware::SerialDac?6u:sosPps_?5u:3u)
    { initialize(); clock_.start(); }
    bool open(const QString &) override
    {
        close(); opened_ = true;
        diagnostic_.state = FpgaUsbTransportState::Open;
        diagnostic_.detail = QStringLiteral("FPGA protocol simulator (no physical USB)");
        diagnostic_.fields = {{"mode", "simulation"}, {"serial", "SIMULATED-GP01"},
            {"temperature_devices", "SIMULATED TEC103 fixtures"}};
        publishState(diagnostic_.state); return true;
    }
    void close() override
    {
        opened_ = false; incoming_.clear(); incomingOffset_ = 0; parser_ = FpgaVlp1::StreamParser{};
        diagnostic_ = {}; publishState(FpgaUsbTransportState::Offline);
    }
    bool isOpen() const override { return opened_; }
    void setScenario(bool stalled, bool partialFailure) override
    { stalled_ = stalled; partialFailure_ = partialFailure; }
    void injectFault(const QString& fault) override
    {
        if(fault=="legacy_extensions")extensions_=1;
        else if(fault=="tec103_lc1_disconnected")tec103Lc1Disconnected_=true;
        else if(fault=="tec103_lc1_reconnected")tec103Lc1Disconnected_=false;
        else if(fault=="ai8_verify_timeout" || fault=="ai8_verify_crc" || fault=="ai8_verify_frame")fault_=fault;
        else if(fault=="parameter_timeout" || fault=="parameter_mismatch" || fault=="epsilon_error" || fault=="epsilon_reboot_timeout" || fault=="epsilon_exit_stream" || fault=="epsilon_exit_timeout" ||
                fault=="epsilon_exit_overflow" || fault=="epsilon_exit_short" || fault=="epsilon_exit_silent" || fault=="epsilon_exit_twice" || fault=="tec103_timeout")fault_=fault;
        else if (fault == "missing_cycle") missingCycle_ = true;
        else if (fault == "latch_dlia") {
            for (quint32 base : {0x5000u,0x5100u}) regs_[base+12] |= 0x84;
        }
    }
    FpgaUsbDiagnostic diagnostic() const override { return diagnostic_; }
    QJsonObject discoverDevices() const override
    {
        return {{"devices", QJsonArray{QJsonObject{{"locator", "simulation://fpga"},
            {"label", "FPGA Protocol Simulator"}, {"backend", "simulator"},
            {"driver", "SIMULATED"}, {"available", true}}}}, {"error", ""}};
    }
    bool readDiagnostic(quint8 request, QByteArray &response) override
    {
        response.clear(); if (!opened_ || (request != 0xb0 && request != 0xb1)) return false;
        response = QByteArray(32, 0); response.replace(0, 4, QByteArrayLiteral("GP01")); return true;
    }
    qint64 read(QByteArray &out, qint64 maximum) override
    {
        out.clear(); if (!opened_) return -1;
        if (maximum <= 0) return 0;
        const auto elapsed = clock_.elapsed();
        completeExtensions(elapsed);
        updateBoard(elapsed);
        if (elapsed - lastCycleMs_ >= 100 && incoming_.size() - incomingOffset_ < 1024 * 1024) {
            lastCycleMs_ = elapsed; generate(elapsed);
        }
        // Deliberately split both headers and payloads across read calls.
        const qint64 available = incoming_.size() - incomingOffset_;
        const auto count = std::min({maximum, available, qint64(503)});
        out = QByteArray(incoming_.constData() + incomingOffset_, count);
        incomingOffset_ += count;
        if (incomingOffset_ >= incoming_.size()) {
            incoming_.clear();
            incomingOffset_ = 0;
        } else if (incomingOffset_ >= 65536) {
            incoming_.remove(0, incomingOffset_);
            incomingOffset_ = 0;
        }
        diagnostic_.bytesRead += count;
        return count;
    }
    qint64 write(const QByteArray &bytes) override
    {
        if (!opened_) return -1;
        updateBoard(clock_.elapsed());
        const auto frames = parser_.feed(reinterpret_cast<const std::uint8_t *>(bytes.constData()), bytes.size());
        for (const auto &frame : frames) respond(frame);
        diagnostic_.bytesWritten += bytes.size(); return bytes.size();
    }
private:
    struct UartState {
        QByteArray command, receive, response;
        QMap<QByteArray,qint64> parameters;
        qint64 lastFeedMs=0;
        double byteCredit=0;
        double temperatureC=32.8;
        qint64 thermalMs=0;
    };
    QByteArray tec103Response(UartState& uart,const QByteArray& bytes)
    {
        if(!bytes.endsWith('@'))return {};
        if(tec103Lc1Disconnected_ && &uart==&uart_[1])return {};
        if(fault_=="tec103_timeout") {fault_.clear();return {};}
        const auto command=bytes.chopped(1);
        const auto equal=command.indexOf('=');
        if(equal<1)return QByteArray("ERROR@\r\n\0",9);
        const auto key=command.left(equal),value=command.mid(equal+1);
        QByteArray reply;
        const auto field=[](const QByteArray& name,qint64 number) {
            return name+'='+QByteArray::number(number)+'@';
        };
        const auto now=clock_.elapsed();
        const double dt=std::max<qint64>(0,now-uart.thermalMs)/1000.0;
        uart.thermalMs=now;
        const bool enabled=uart.parameters.value("TC1:ENABLE")!=0;
        const double target=uart.parameters.value("TC1:TG")/100000.0;
        uart.temperatureC += (enabled ? target-uart.temperatureC : cabinC_-uart.temperatureC)
            * -std::expm1(-dt/(enabled ? 7.0 : 35.0));
        const double measured=uart.temperatureC + 0.005*std::sin(now*0.003);
        const double duty=enabled ? std::clamp(7*(target-measured)+2*(target-cabinC_),-100.,100.) : 0;
        uart.parameters["TC1:PWMDUTY"]=std::llround(duty*10000);
        uart.parameters["SINTERIORTEMP"]=std::llround(cabinC_+1.5);
        if(key=="DATADEMAND" && value=="1") {
            reply=field("TC1:TCADJTEMP",std::llround(measured*100000))
                +field("TC1:RESISTOR",std::llround(1e10*std::exp(3930*(1/(measured+273.15)-1/298.15))))
                +field("TC1:PWM",uart.parameters.value("TC1:PWMDUTY")/200)
                +"TC2:TCADJTEMP=0@TC2:RESISTOR=0@TC2:PWM=0@"
                +field("SINTERIORTEMP",uart.parameters.value("SINTERIORTEMP"));
        } else if(key=="INQUIRE" && value=="1") {
            for(auto i=uart.parameters.cbegin();i!=uart.parameters.cend();++i) {
                if(!i.key().startsWith("TC1:"))continue;
                reply+="OK"+field(i.key(),i.value());
                reply+=field("TC2:"+i.key().mid(4),0);reply.append('\0');
            }
            reply+="OKTEC=103@";
        } else if(value=="?" && uart.parameters.contains(key)) {
            reply=(key=="FPV"?"OK:":"OK")+field(key,uart.parameters.value(key));
        } else {
            const QList<QByteArray> writable={"TC1:TG","TC1:ENABLE","TC1:MODE","TC1:LIMITED",
                "TC1:KP","TC1:KI","TC1:KD","TC1:OVERTEMPUP","TC1:OVERTEMPLOWER",
                "TC1:SPEED","TC1:STARTUPDELAY","TC1:AUTOPID","OVERTTEMP"};
            bool valid=false;const auto number=value.toLongLong(&valid);
            if(!valid || !writable.contains(key))return QByteArray("ERROR@\r\n\0",9);
            uart.parameters[key]=number;
            if(key=="TC1:ENABLE")uart.parameters["TC1:PWMDUTY"]=number?(&uart==&uart_[0]?360000:-360000):0;
            reply="OK"+field(key,number);
        }
        reply.append("\r\n\0",3);return reply;
    }
    void updateUarts(qint64 now)
    {
        for(int channel=0;channel<2;++channel) {
            auto& uart=uart_[channel];const quint32 base=0x6800+quint32(channel)*0x100;
            const auto elapsed=qMax<qint64>(0,now-uart.lastFeedMs);uart.lastFeedMs=now;
            if(uart.response.isEmpty()) {uart.byteCredit=0;continue;}
            uart.byteCredit+=double(elapsed)*38400/10000;
            const int count=qMin(int(uart.byteCredit),int(uart.response.size()));
            uart.byteCredit-=count;
            for(int i=0;i<count;++i) {
                if(!(regs_.value(base+4)&regs_.value(4)&1))continue;
                ++regs_[base+0x2c];
                if(uart.receive.size()<256)uart.receive.append(uart.response[i]);
                else {++regs_[base+0x30];regs_[base+12]|=1;}
            }
            uart.response.remove(0,count);
        }
    }
    void initialize()
    {
        regs_.clear();
        uart_ = {};
        extensions_ = ai8Parameters_ ? 0x3f : rd105_ ? 0x3b : hcd2Scan_ ? 0x2b : 0x29;
        if(independentAdc_)extensions_|=FpgaExtensions::DliaNative|FpgaExtensions::EpsilonExtendedMailbox;
        regs_ = {{0x4000,0x00200101},{0x4100,0x00210101},{0x4018,0x00011800},{0x4118,0x00011800},
            {0x5000,0x00300101},{0x5100,0x00310101},{0x5024,0x00040101},{0x5124,0x00040101},
            {0x6600,0x00460200},{0x0004,0},{0x7000,0x00500102},{0x7004,1},{0x8004,1},{0x002c,0xffffffff},{0x0030,0xffffffff},
            {0x6610,19200},{0x6614,1},{0x661c,1},{0x662c,1000},{0x6660,200},{0x6664,1},{0x6310,0x77}};
        if(rd105_) {
            regs_[0x6a00]=0x004a0103;regs_[0x6a10]=19200;regs_[0x6a14]=2;regs_[0x6a1c]=1;regs_[0x6a2c]=1000;
        }
        for(quint32 base:{0x6800u,0x6900u}) {
            regs_[base]=base==0x6800?0x00480100:0x00490100;
            regs_[base+0x10]=115200;regs_[base+0x14]=0x108;regs_[base+0x3c]=256;
            auto& uart = uart_[(base-0x6800)/0x100];
            const bool first = base == 0x6800;
            uart.parameters = {{"TEC",103},{"FPV",4370},{"ADDRESS",1},
                {"TC1:TG",first?2500000:2620000},{"TC1:ENABLE",0},{"TC1:MODE",0},
                {"TC1:KP",first?200:100},{"TC1:KI",first?100:80},{"TC1:KD",0},
                {"TC1:LIMITED",18},{"TC1:RP",10000},{"TC1:BX",393000},
                {"TC1:PT1000RP",1000000},{"TC1:CHRATIO",100},{"TC1:SPEED",0},
                {"TC1:STEADYIOB",0},{"TC1:OVERTEMPUP",500000000},
                {"TC1:OVERTEMPLOWER",-300000000},{"TC1:FDEADV",0},{"TC1:BDEADV",0},
                {"TC1:NTCRP",10000000000LL},{"TC1:PTRP",1000000000},
                {"TC1:PTA",3908300},{"TC1:PTB",-5775000},{"TC1:PTC",-4183000},
                {"TC1:PIDPOL",0},{"TC1:POLYOMIAL",0},{"TC1:AUTOPID",0},
                {"TC1:STARTUPDELAY",3},{"TC1:PWMDUTY",0},{"CONTMODE",0},
                {"OVERTTEMP",1},{"ERRORCODE",0},{"SINTERIORTEMP",33}};
        }
        if(ai8Parameters_ || hcd2Scan_) {regs_[0x66fc]=ai8Parameters_?0x0f:0x0b;regs_[0x6698]=1;}
        regs_[0x6270]=2000;regs_[0x6278]=115200;
        for(int i=0;i<8;++i) {
            const auto value=quint16(std::lround(Sounding::zoneTargetsC[i]*10));
            ai8Measured_[i]=value;
            ai8Registers_[i]=ai8Registers_[0x600+i]=ai8Registers_[0x480+i]=value;
        }
        using namespace Ai8TemperatureControllerProtocol;
        const auto set = [&](Register reg, int offset, quint16 value) {
            ai8Registers_[quint16(reg) + offset] = value;
        };
        for (int i = 0; i < kChannelCount; ++i) {
            set(Register::ProportionalBandBase, i, encodeUnsignedTenths(10));
            set(Register::IntegralTimeBase, i, encodeUnsignedTenths(20));
            set(Register::DerivativeTimeBase, i, encodeSignedHundredths(5));
            set(Register::ChannelInputBase, i, encodeChannelInput(1, 0));
            set(Register::ChannelOutputBase, i, 1);
            set(Register::HighAlarmBase, i, encodeSignedTenths(80));
            set(Register::LowAlarmBase, i, encodeSignedTenths(-20));
        }
        for (int i = 0; i < kParameterGroupCount; ++i) {
            set(Register::InputTypeBase, i, 1);
            set(Register::ScaleHighBase, i, encodeSignedTenths(100));
            set(Register::FilterBase, i, 1);
            set(Register::DeviationHighAlarmBase, i, encodeSignedTenths(80));
            set(Register::DeviationLowAlarmBase, i, encodeSignedTenths(-20));
            set(Register::OutputHighBase, i, 100);
            set(Register::OutputHighThresholdBase, i, encodeSignedTenths(100));
            set(Register::SetpointLowLimitBase, i, encodeSignedTenths(-999));
            set(Register::SetpointHighLimitBase, i, encodeSignedTenths(3200));
        }
        set(Register::Address, 0, 1);
        set(Register::BaudRate, 0, encodeBaudRate(19200));
        set(Register::LocalInputChannelCount, 0, kChannelCount);
        set(Register::ExpansionInputChannelCount, 0, kChannelCount);
        set(Register::ControlChannelCount, 0, kChannelCount);
        set(Register::ControlCycle, 0, encodeUnsignedTenths(1));
        set(Register::DecimalPoint, 0, 1);
        for(quint16 channel:{1,2}) {
            const quint16 base=channel*0x1000;
            const quint32 target=(25+2*(channel-1))*100000;
            rd105Registers_[base]=quint16(target>>16);rd105Registers_[base+1]=quint16(target);
            rd105Registers_[base+0x10e]=90;
        }
        rd105Registers_[2]=2;rd105Registers_[9]=2;
        for(const auto& spec:FpgaRemote::sensorParameters())if(rd105_ || spec.source!=0x4a)regs_[spec.address]=spec.fallback;
        regs_[0x6700]=0x00470200;regs_[0x6710]=40;regs_[0x6714]=100;regs_[0x6718]=500000;
        regs_[0x671c]=1000000;regs_[0x6730]=4;regs_[0x6708]=2;
        regs_[0x6740]=100000000;regs_[0x6744]=2000;regs_[0x6748]=400;
        regs_[0x1000]=0x00020200;regs_[0x1028]=2000;regs_[0x1068]=100000000;
        regs_[0x6100]=0x00410106;regs_[0x6110]=19200;regs_[0x6114]=99;regs_[0x6118]=0;
        regs_[0x611c]=1000;regs_[0x6120]=3;regs_[0x614c]=0x48434432;
        regs_[0x6010] = 9600; regs_[0x6018] = 1000; regs_[0x6500] = 0x00450200; regs_[0x65fc] = 0x53444601;
        regs_[0x6200] = (ai8Parameters_ && !hcd2Scan_) ? 0x00420101 : FpgaRemote::NavigationSelectorApi;
        regs_[0x6210] = 921600; regs_[0x6510] = 460800;
        regs_[0x6314] = regs_[0x6414] = 1000;
        target_ = 250; measured_ = 235;
        const quint32 enabled = startup_ == FpgaSimulatorStartup::RunningDemo ? 1 : 0;
        regs_[4] = enabled;
        const FpgaControlConfig defaults;
        for (quint32 b : {0x6000u,0x6100u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u}) {
            regs_[b + 4] = enabled; regs_[b + 8] = enabled | (b==0x6500?2u:0u);
        }
        if(rd105_)regs_[0x6a04]=regs_[0x6a08]=enabled;
        for (int ch = 0; ch < 2; ++ch) {
            const quint32 offset = ch * 0x100;
            for (quint32 b : {0x2000u,0x3000u,0x4000u,0x5000u}) setControl(b + offset, enabled);
            const auto &w = defaults.wms[ch];
            const quint32 values[] = {w.scanMilliHz,quint32(w.scanAmplitude),quint32(w.bias),w.sineMilliHz,
                quint32(w.sineAmplitude),w.phase,w.updateRateHz};
            for (int i = 0; i < 7; ++i) regs_[0x2010 + offset + i * 4] = values[i];
            regs_[0x2040 + offset] = w.phaseMode; regs_[0x202c + offset] = w.updateRateHz;
            regs_[0x2048+offset]=FpgaRates::ceilDiv(FpgaRates::Clock,w.updateRateHz);
            if(independentAdc_)regs_[0x4000+offset]=ch?0x00210102:0x00200102;
            regs_[0x3000+offset]=FpgaRates::dacId(ch,dacMinor_);
            regs_[0x3040+offset]=FpgaRates::capacity(defaults.dac[ch].spiClockHz,dacMinor_);
            regs_[0x50e8+offset]=defaults.adcRateHz;
            const auto &dac = defaults.dac[ch];
            regs_[0x3010 + offset] = dac.deviceCtrl; regs_[0x3014 + offset] = dac.clearCode;
            regs_[0x301c + offset] = dac.maxCode; regs_[0x3024 + offset] = dac.spiClockHz;
            regs_[0x3034 + offset] = dac.gain; regs_[0x303c + offset] = FpgaRates::spiActual(dac.spiClockHz,w.updateRateHz,dacMinor_);
            regs_[0x4010 + offset] = regs_[0x4014 + offset] = defaults.adcRateHz;
            regs_[0x5010 + offset] = defaults.dlia[ch].referenceMilliHz;
            regs_[0x501c + offset] = regs_[0x504c + offset] = defaults.dlia[ch].outputRateHz;
            regs_[0x5020 + offset] = defaults.dlia[ch].mode; regs_[0x5050 + offset] = 100;
            regs_[0x5040+offset]=defaults.dlia[ch].fragmentPoints;
            regs_[0x5058+offset]=regs_[0x505c+offset]=1000;
        }
    }
    void setControl(quint32 base, quint32 value)
    {
        regs_[base + 4] = value & 1;
        regs_[base + 8] = (value & 1) | (base >= 0x4000 && base <= 0x4100 ? 0x12 : 2);
        if (value & 2) regs_[base + 12] = 0;
    }
    void setRegister(quint32 address, quint32 value)
    {
        const auto base = address & ~255u;
        if(address==FpgaRemote::NavigationSelector) {regs_[address]=value;regs_[0x6210]=value?115200:921600;return;}
        if(sosPps_ && (base==0x5000 || base==0x5100)) {
            const auto offset=address-base;
            if(offset==0x60) {sosWords_[(base-0x5000)/0x100]=0;regs_[base+0xf4]=(regs_[base+0xf4]&1)|16;}
            if(offset>=0x68 && offset<=0xdc) {
                auto& mask=sosWords_[(base-0x5000)/0x100];mask|=1u<<((offset-0x68)/4);
                regs_[base+0xf4]|=8;if(mask==0x3fffffffu)regs_[base+0xf4]|=32;
            }
            if(offset==0x58)regs_[base+0x60]=0;
        }
        if(base==0x6800 || base==0x6900) {
            auto& uart = uart_[(base-0x6800)/0x100];
            const auto offset = address-base;
            if(offset==4) {
                regs_[address]=value&1;
                if(!(value&1) || (value&10)) {
                    uart.command.clear();uart.receive.clear();uart.response.clear();
                }
                if(value&2)for(quint32 item:{0x0cu,0x28u,0x2cu,0x30u,0x34u,0x38u})regs_[base+item]=0;
            } else if(offset==12)regs_[address]&=~value;
            else if(offset==0x18) {
                ++regs_[base+0x28];
                uart.command.append(char(value&255));
                if((value&255)=='@') {
                    if(regs_[base+0x10]==38400 && regs_[base+0x14]==0x108)
                        uart.response.append(tec103Response(uart,uart.command));
                    uart.command.clear();uart.lastFeedMs=clock_.elapsed();uart.byteCredit=0;
                } else if(uart.command.size()>256)uart.command.clear();
            } else regs_[address]=value;
            updateUarts(clock_.elapsed());return;
        }
        if(base==0x6700) {
            if(address==0x6738) {lastHeartbeatMs_=clock_.elapsed();++regs_[address];}
            else if(address==0x670c)regs_[address]&=~value;
            else if(address==0x6704) {
                regs_[address]=value&1;
                if(!(value&1)) {motorBusy_=motorDone_=false;if(lastHeartbeatMs_>=0 && clock_.elapsed()-lastHeartbeatMs_<2000)motorFault_=false;}
                if(value&2) {regs_[0x6724]=regs_[0x6728]=regs_[0x670c]=0;}
            } else if(address==0x6714) {
                regs_[0x6718]=quint32((100000000ull+2ull*value-1)/(2ull*value));
                regs_[address]=100000000u/(2*regs_[0x6718]);
            } else if(address==0x672c) {
                if(value==1) {motorBusy_=true;motorDone_=false;motorStartedMs_=clock_.elapsed();motorSent_=0;motorTarget_=qint32(regs_[0x6710]);
                    regs_[0x6728]=quint32(std::abs(motorTarget_));++regs_[0x6734];}
                else if(value==2) {motorBusy_=motorDone_=false;}
                else {regs_[0x6724]=regs_[0x6728]=0;}
            } else regs_[address]=value;
            updateBoard(clock_.elapsed());return;
        }
        if(address==0x1078) {
            utcAnchored_=value==1;
            if(utcAnchored_) {anchorPps_=ppsSequence_;anchorUtc_=quint64(regs_[0x1070])*1000000;}
            return;
        }
        if(base==0x1000 && (address==0x1004 || address==0x1024 || address==0x1028)) {
            utcAnchored_=false;
            // Virtual PPS and the EPSILON clock share an integral-second epoch.
            timeEnabledMs_=((address==0x1004 ? value : regs_[0x1004])&1) ? (clock_.elapsed()/1000)*1000 : -1;
        }
        if(address==4 && !(value&1)) {regs_[0x6704]=0;motorBusy_=motorDone_=false;}
        if(address==0x6560) {
            regs_[0x6564]=value?6:2;
            ++regs_[0x6568];
            return;
        }
        if(address==0x6504) {
            regs_[address]=value&1;regs_[0x6508]=(value&1)|2;
            if(value&2) {regs_[0x650c]=0;regs_[0x651c]=regs_[0x6520]=0;}
            return;
        }
        if(address==0x6104) {
            regs_[address]=value&1;regs_[0x6108]=(value&1)?0x11:0;
            if(value&2) {regs_[0x610c]=0;regs_[0x6144]=regs_[0x6148]=regs_[0x6150]=regs_[0x6154]=0;}
            return;
        }
        if((address==0x2004 || address==0x2104) && (value&4))commitWms(base);
        if((address==0x3004 || address==0x3104) && (value&4))commitDac(base);
        if (address >= 0x2000 && address <= 0x5104 && (address & 255) == 4) setControl(base, value);
        else if (address >= 0x6000 && address <= 0x6a0c && (address & 255) == 12) regs_[address] &= ~value;
        else regs_[address] = value;
        if (address == 0x6680 || address == 0x6a80) {
            regs_[address + 12] = 0x10000;
            const int delayMs = address == 0x6680 && hcd2Scan_ && ai8Parameters_ ? 8 : 30;
            pendingParameters_[base] = {value, clock_.elapsed() + delayMs};
        }
        if(address==0x6244) {mailbox_.clear();regs_[0x626c]=0;}
        if(address==0x6268) {put32(mailbox_,value);++regs_[0x626c];}
        if(address==0x6260) {
            auto part=mailboxResponse_.mid(int(value),4).leftJustified(4,'\0');regs_[0x6264]=qFromLittleEndian<quint32>(part.constData());
        }
        if(address==0x6240) {regs_[0x624c]=0x10000;mailboxDue_=clock_.elapsed()+30;}
        if(address==0x6698)for(int i=0;i<(hcd2Scan_?8:6);++i)regs_[0x66a0+quint32(i*4)]=ai8Cache_[qBound(1,int(value),8)-1][i];
        if(address==0x103c)regs_[0x1040]=1;
    }
    void updateBoard(qint64 now)
    {
        updateUarts(now);
        if(!(regs_[4]&1)) {regs_[0x6704]=0;motorBusy_=motorDone_=false;}
        const bool alive=lastHeartbeatMs_>=0 && now-lastHeartbeatMs_<2000;
        if(!(regs_[0x6704]&1) && alive)motorFault_=false;
        if(motorBusy_) {
            const auto end=alive?now:qMin(now,lastHeartbeatMs_+2000);
            const int sent=qBound(0,int(qMax<qint64>(0,end-motorStartedMs_-10)*regs_[0x6714]/1000),std::abs(motorTarget_));
            regs_[0x6724]+=quint32((motorTarget_<0?-1:1)*(sent-motorSent_));motorSent_=sent;
            regs_[0x6728]=quint32(std::abs(motorTarget_)-sent);
            if(sent==std::abs(motorTarget_)) {motorBusy_=false;motorDone_=true;}
        }
        if(!alive && (regs_[0x6704]&1)) {motorFault_=true;motorBusy_=motorDone_=false;regs_[0x670c]|=1;}
        const bool enabled=(regs_[0x6704]&1) && (regs_[4]&1) && alive && !motorFault_;
        regs_[0x673c]=(enabled?1u:0u)|(motorBusy_?2u:0u)|(motorDone_?4u:0u)|(motorFault_?8u:0u)|
            (alive?32u:0u)|(motorTarget_<0?64u:0u)|(quint32(motorSent_)<<8);
        regs_[0x6708]=(regs_[0x6704]&1)|(motorBusy_?8u:2u)|(motorDone_?16u:0u)|(alive?32u:0u)|
            (enabled?64u:0u)|(regs_[0x670c]?128u:0u);
        const auto periods=timeEnabledMs_>=0?quint32((now-timeEnabledMs_)/1000):0u;
        ppsSequence_=periods;
        const bool calibrated=periods>=4;
        const bool serial=(regs_[0x6204]&1) && lastTagMs_>=0 && now-lastTagMs_<regs_[0x1028];
        if(!calibrated || !serial)utcAnchored_=false;
        regs_[0x1040]=serial;
        timeStatus_=(calibrated?1u:0u)|(utcAnchored_?2u:0u)|(periods?4u:0u)|
            (serial?8u:0u)|(qMin(3u,periods?periods-1:0u)<<8);
        regs_[0x1044]=timeStatus_;
    }
    quint32 readRegister(quint32 address)
    {
        if(sosPps_) {
            if(address==0x50f0 || address==0x51f0)return 0x534f5301;
            if(address==0x2084 || address==0x2184)return 0x50505301;
            if(address==0x50fc || address==0x51fc)return regs_.value(0x4014);
        }
        const auto base=address&~255u;
        if(base==0x6800 || base==0x6900) {
            updateUarts(clock_.elapsed());
            auto& uart=uart_[(base-0x6800)/0x100];
            if(address==base+8)return ((regs_.value(base+4)&regs_.value(4)&1)?1u:0u)|2u
                |(uart.receive.size()>=240?32u:0u)|(regs_.value(base+12)?192u:0u)
                |(!uart.receive.isEmpty()?512u:0u);
            if(address==base+0x1c) {
                if(uart.receive.isEmpty())return 0;
                const quint32 byte=quint8(uart.receive.front());uart.receive.remove(0,1);return byte;
            }
            if(address==base+0x24)return quint32(uart.receive.size());
        }
        if(address==0x1010) {
            const quint64 tick=quint64(clock_.elapsed())*100000;
            regs_[0x1014]=quint32(tick>>32);
            return quint32(tick);
        }
        if(address==0x1044) {
            const quint64 tick=quint64(qMax<qint64>(0,timeEnabledMs_)+qint64(ppsSequence_)*1000)*100000;
            const quint64 utc=utcAnchored_?anchorUtc_+quint64(ppsSequence_-anchorPps_)*1000000:0;
            regs_[0x1048]=timeStatus_&1?100000000:0;regs_[0x104c]=ppsSequence_;
            regs_[0x1050]=quint32(tick);regs_[0x1054]=quint32(tick>>32);
            regs_[0x1058]=quint32(utc);regs_[0x105c]=quint32(utc>>32);regs_[0x1060]=timeStatus_;
        }
        return regs_.value(address);
    }
    void completeExtensions(qint64 now)
    {
        const auto pending=pendingParameters_;
        for(auto it=pending.begin();it!=pending.end();++it) {
            if(now<it.value().second)continue;
            const quint32 base=it.key(),op=it.value().first,address=regs_[base+0x84];
            const bool rd=base==0x6a00;const int count=rd?int(regs_[base+0x88]):1;
            auto& instrument=rd?rd105Registers_:ai8Registers_;
            quint32 result=0;
            if(!(regs_[base+4]&1))result=5;
            else if(fault_=="parameter_timeout" || (rd && (regs_[0x6a14]!=rd105Address_ || rd105Baud_!=19200))
                || (!rd && (regs_[0x6614]!=ai8Address_ || ai8Baud_!=19200)))result=op==1?2:1;
            if(result==0 && op!=1) {
                if(rd)for(int i=0;i<count;++i) {
                    const auto word=regs_[base+0xc0+quint32((i/2)*4)];
                    const int shift=(i%2)*16;
                    instrument[quint16(address+i)]=quint16(((word>>shift)&255)*256+((word>>(shift+8))&255));
                }
                else instrument[quint16(address)]=quint16(regs_[base+0x88]);
                if(!rd && address==0x840) {ai8Address_=instrument.value(0x840);if(ai8Address_!=regs_[0x6614])result=2;}
                if(!rd && address==0x841) {ai8Baud_=Ai8TemperatureControllerProtocol::decodeBaudRate(instrument.value(0x841));if(ai8Baud_!=19200)result=2;}
                if(!rd && address<8)instrument[quint16(0x480+address)]=instrument.value(quint16(address));
                if(fault_=="parameter_mismatch") {instrument[quint16(address)]^=1;result=3;}
            }
            if(rd) {
                QByteArray data;
                for(int i=0;i<count;++i) {const auto value=instrument.value(quint16(address+i));data.append(char(value>>8));data.append(char(value));}
                data=data.leftJustified(32,'\0');
                for(int i=0;i<8;++i)regs_[base+0xe0+quint32(i*4)]=word(data,i*4);
            } else regs_[base+0x90]=instrument.value(quint16(address));
            regs_[base+0x8c]=0x20000|result|((result==1 || result==2)?0x10:0);
            if (!rd && op==2 && result==0 && fault_.startsWith("ai8_verify_")) {
                regs_[base+0x8c] = fault_=="ai8_verify_timeout" ? 0x20012 : fault_=="ai8_verify_crc" ? 0x20022 : 0x20052;
                regs_[base+0x90] = 0;
            }
            ++regs_[base+(rd?0x90:0x94)];pendingParameters_.remove(base);
            fault_.clear();
        }
        if(mailboxDue_ && now>=mailboxDue_) {
            mailboxDue_=0;quint32 code=0;mailboxResponse_.clear();
            const auto data=mailbox_.left(int(regs_[0x6244]));
            if(!(regs_[0x6204]&1))code=4;
            else if(regs_[0x6248]==FpgaExtensions::Reboot) {
                if(data!="#freboot\r\n")code=7;
                else if(fault_=="epsilon_error") {regs_[0x6250]+=20;code=6;fault_.clear();}
                else {
                    regs_[0x6250]+=23;epsilonConfig_=false;
                    if(fault_=="epsilon_reboot_timeout") {code=1;fault_.clear();}
                    else ++regs_[0x6220];
                }
            } else if(regs_[0x6248]==FpgaExtensions::RawExchange || regs_[0x6248]==FpgaExtensions::RawTransmit) {
                regs_[0x6250]+=quint32(data.size());
                if(regs_[0x6248]==FpgaExtensions::RawExchange)mailboxResponse_=data; // Binary loopback fixture.
            } else if(regs_[0x6248]==1) {
                if(!FpgaExtensions::rtcmFrame(data))code=3;
                else {regs_[0x627c]+=quint32(data.size());regs_[0x6250]+=quint32(data.size())+(regs_[0x6274]?0:8*quint32((data.size()+254)/255));}
            } else {
                const auto command=QString::fromLatin1(data).trimmed();const auto tokens=command.split(' ',Qt::SkipEmptyParts);
                mailboxResponse_="*#ERROR\r\n";
                if(fault_=="epsilon_error")fault_.clear();
                else if(command=="#fconfig") {epsilonConfig_=true;mailboxResponse_="*#OK\r\n";}
                else if(command=="#fdeconfig" && fault_.startsWith("epsilon_exit_")) {
                    code=1;mailboxResponse_=QByteArray(2048,'\0');
                    if(fault_=="epsilon_exit_overflow") code=2;
                    if(fault_=="epsilon_exit_short") mailboxResponse_.resize(128);
                    if(fault_=="epsilon_exit_stream" || fault_=="epsilon_exit_short" || fault_=="epsilon_exit_overflow") {epsilonConfig_=false;++regs_[0x6220];}
                    if(fault_=="epsilon_exit_silent" || fault_=="epsilon_exit_twice") mailboxResponse_.clear();
                    fault_=fault_=="epsilon_exit_twice" ? "epsilon_exit_silent" : "";
                }
                else if(command=="#fdeconfig") {epsilonConfig_=false;mailboxResponse_="*#OK\r\n";}
                else if(epsilonConfig_) {
                    if (command == "#fsave" || command == "#fimucal_level" || command == "#fimucal_acce" ||
                        command == "#fimucal_gyro") mailboxResponse_="*#OK\r\n";
                    else if(tokens.size()==3 && (tokens[0]=="#fparam" || tokens[0]=="#fdgnss") && tokens[1]=="get") {
                        const auto key=tokens[2];
                        auto& model=tokens[0]=="#fparam"?epsilonParameters_:epsilonDgnss_;
                        const bool known=tokens[0]=="#fparam"?bool(epsilonParameterDescriptor(key.toStdString())):bool(epsilonDgnssDescriptor(key.toStdString()));
                        const QString fallback=tokens[0]=="#fdgnss"?QStringLiteral("SIM"):key=="COMM_BAUD1"?"8":key=="COMM_STREAM_TYP1"?"1":key=="COMM_STREAM_TYP2"||key=="COMM_STREAM_TYP3"?"9":"0";
                        if(known)mailboxResponse_=(key+(tokens[0]=="#fparam"?" = ":" : ")+model.value(key,fallback)+"\r\n*#OK\r\n").toLatin1();
                    } else if(tokens.size()==4 && (tokens[0]=="#fparam" || tokens[0]=="#fdgnss") && tokens[1]=="set") {
                        const auto key=tokens[2].toStdString();
                        const auto* parameter=epsilonParameterDescriptor(key);const auto* dgnss=epsilonDgnssDescriptor(key);
                        if(tokens[0]=="#fparam"?parameter&&parameter->writable:dgnss&&dgnss->writable) {
                            auto& model=tokens[0]=="#fparam"?epsilonParameters_:epsilonDgnss_;model[tokens[2]]=tokens[3];mailboxResponse_="*#OK\r\n";
                        }
                    } else if(tokens.size()==3 && tokens[0]=="#fmsg") {
                        bool ok=false;const int id=tokens[1].toInt(&ok,16);if(ok){epsilonRates_[id]=tokens[2].toInt();mailboxResponse_="*#OK\r\n";}
                    } else if(command=="#fmsg") {
                        mailboxResponse_.clear();for(auto i=epsilonRates_.begin();i!=epsilonRates_.end();++i)
                            mailboxResponse_+=QStringLiteral("MSG_SIM [%1] %2 Hz\r\n").arg(i.key(),2,16,QLatin1Char('0')).arg(i.value()).toLatin1();
                        mailboxResponse_+="*#OK\r\n";
                    }
                }
                regs_[0x6250]+=quint32(data.size());
            }
            regs_[0x624c]=0x20000|code;regs_[0x625c]=quint32(mailboxResponse_.size());
            if(code)++regs_[0x6258];else ++regs_[0x6254];
        }
    }
    void commitDac(quint32 dac)
    {
        const auto spi=regs_.value(dac+0x24);
        activeSpi_[(dac-0x3000)/0x100]=spi;
        regs_[dac+0x40]=FpgaRates::capacity(spi,dacMinor_);
        regs_[dac+0x3c]=FpgaRates::spiActual(spi,regs_.value(dac-0x1000+0x2c),dacMinor_);
    }
    void commitWms(quint32 base)
    {
        const auto ticks=FpgaRates::ceilDiv(FpgaRates::Clock,regs_.value(base+0x28));
        regs_[base+0x48]=ticks;
        regs_[base+0x2c]=FpgaRates::Clock/ticks;
        regs_[base+0x103c]=FpgaRates::spiActual(activeSpi_[(base-0x2000)/0x100],regs_[base+0x2c],dacMinor_);
    }
    quint32 commit(quint16 source)
    {
        if (source == 0x20) {
            adcTicks_=qMax(51u,FpgaRates::ceilDiv(FpgaRates::Clock,regs_[0x4010]));
            const auto actual=FpgaRates::adcActual(regs_[0x4010],independentAdc_);
            if(actual!=regs_[0x4014])rawRemainder_[0]=rawRemainder_[1]=0;
            regs_[0x4014]=regs_[0x4110]=regs_[0x4114]=actual;
        }
        if (source >= 0x30 && source <= 0x31) {
            const auto base = 0x5000 + (source - 0x30) * 0x100;
            const auto input=regs_.value(0x4014), output=regs_.value(base+0x1c);
            const auto fragment=regs_.value(base+0x40);
            if(!output && (!(extensions_&FpgaExtensions::DliaNative) || fragment<FpgaRates::NativeMinFragment || fragment>256))return 7;
            if(output>input/8)return 7;
            if(sosPps_) {
                const auto order=regs_.value(base+0x60);
                if(order && ((regs_.value(base+0xf4)&0x38)!=0x38 || regs_.value(base+0xe0)!=input)) {
                    regs_[base+0xc]|=16;return 7;
                }
                if(!order && !FpgaRates::builtinSupported(input,regs_.value(base+0x58)))return 7;
                regs_[base+0x24]=order?(0x80000000u|order):FpgaRates::builtinProfile(input);
                regs_[base+0x64]=order;
                regs_[base+0xe8]=order?regs_.value(base+0xe0):qMax(input,1000000u);
                regs_[base+0xec]=order?regs_.value(base+0xe4):regs_.value(base+0x58);
                regs_[base+0xf4]=(regs_[base+0xf4]&~7u)|(order?1:0);++regs_[base+0xf8];
            }
            if(!output)nativeFragment_[source-0x30]=fragment;
            regs_[base+0x50]=output?FpgaRates::ceilDiv(input,output):1u;
            regs_[base+0x4c]=input/regs_[base+0x50];
            regs_[base+0x5c]=regs_[base+0x58];
        }
        if (source >= 0x10 && source <= 0x11) {
            const auto base = 0x2000 + (source - 0x10) * 0x100;
            const auto dac = base + 0x1000;
            const auto request=regs_.value(base+0x28);
            if(!request || request>FpgaRates::capacity(regs_.value(dac+0x24),dacMinor_))return 7;
            commitDac(dac);
            commitWms(base);
        }
        return 0;
    }
    void enqueue(FpgaVlp1::FrameType type, quint32 sequence, quint16 source, quint16 message,
                 const QByteArray &payload, quint64 ticks = 0, quint32 flags = 0, quint32 cycle = 0)
    {
        const auto first = reinterpret_cast<const std::uint8_t *>(payload.constData());
        const auto wire = FpgaVlp1::buildFrame(type, sequence, source, message,
            std::vector<std::uint8_t>(first, first + payload.size()), true, flags, ticks, cycle);
        incoming_.append(reinterpret_cast<const char *>(wire.data()), qsizetype(wire.size()));
    }
    quint32 sensorWriteStatus(quint32 address, quint32 value) const
    {
        if(address==0x7000 || (address>=0x7048 && address<=0x705c))return 6;
        const auto base=address&~255u;
        const auto offset=address&255u;
        const bool enabled=regs_.value(base+4)&1;
        if((address==0x2004 || address==0x2104) && (value&4)) {
            const auto request=regs_.value(base+0x28);
            if(!request || request>regs_.value(base+0x1040))return 7;
        }
        if(address==0x4110 || address==0x4014 || address==0x4114)return 6;
        if(address==0x4010 && (value<1000 || value>(sosPps_?FpgaRates::AdcMaxRequest:1000000u)))return 7;
        if(base==0x3000 || base==0x3100) {
            if(offset==0x24 && (!FpgaRates::validSpi(value) || (value>FpgaRates::SpiDefault && !FpgaRates::capacity(value,dacMinor_))))return 7;
            if(offset==4 && (value&4) && (regs_.value(base-0x1000+4)&1))return 8;
        }
        if(base==0x6500) {
            if(offset==0x60)return value==0 || value==2?0:7;
            if(offset==4)return value&~11u?7:0;
            if(offset==12)return 0;
            if(offset==0x10) {
                if(!isBaudRateSupported(lidarBaudCapabilities(),int(value)))return 7;
                return enabled?8:0;
            }
            if(offset==0x3c || offset==0x48)return value?0:7;
            return 6;
        }
        if(base==0x6100) {
            if(offset==4)return value&~11u?7:0;
            if(offset==12)return 0;
            if(offset!=0x10 && offset!=0x14 && offset!=0x18 && offset!=0x1c && offset!=0x20)return 6;
            if(enabled)return 8;
            if(offset==0x10 && (value<1200 || value>115200))return 7;
            if(offset==0x14 && value>64 && value!=99)return 7;
            if(offset==0x18 && value)return 7;
            if(offset==0x1c && (value<100 || value>3600000))return 7;
            if(offset==0x20 && (!value || value>3))return 7;
        }
        if(base==0x6700) {
            if(offset==4) {if(value&~3u)return 7;if((value&2) && (enabled || motorBusy_ || (value&1)))return 8;}
            else if(offset==0x10) {if(motorBusy_)return 8;const auto n=qint64(qint32(value));if(!n || std::abs(n)>FpgaRemote::MotorMaxPulses)return 7;}
            else if(offset==0x14) {if(motorBusy_)return 8;if(value<FpgaRemote::MotorMinFrequencyHz || value>FpgaRemote::MotorMaxFrequencyHz)return 7;}
            else if(offset==0x20) {if(value)return 7;}
            else if(offset==0x24) {if(motorBusy_)return 8;}
            else if(offset==0x2c) {if(value<1 || value>3)return 7;if(value!=2 && motorBusy_)return 8;
                if(value==1 && (!(regs_.value(4)&1) || !enabled || !(regs_.value(0x673c)&1)))return 11;}
            else if(offset==0x30) {if(enabled || motorBusy_)return 8;if(value!=4)return 7;}
            else if(offset==0x38) {if(value!=1)return 7;}
            else if(offset!=12)return 6;
        }
        if(base==0x1000 && offset>=0x44) {
            if(offset==0x70) {if(value<946684800)return 7;}
            else if(offset==0x74) {}
            else if(offset==0x78) {if(value!=1 && value!=2)return 7;
                if(value==1 && ((timeStatus_&9)!=9 || regs_.value(0x1074)!=ppsSequence_))return 7;}
            else return 6;
        }
        if(base==0x6800 || base==0x6900) {
            if(offset==4)return value&~11u?7:0;
            if(offset==12)return 0;
            if(offset==0x10)return enabled?8:(value<300 || value>6250000)?7:0;
            if(offset==0x14)return enabled?8:value!=0x108?7:0;
            if(offset==0x18)return !enabled || !(regs_.value(4)&1)?11:value>255?7:0;
            return 6;
        }
        if(hcd2Scan_ && base==0x6600) {
            if((offset>=0xa0 && offset<=0xbc) || offset==0xfc)return 6;
            if(offset==0x98 && (value<1 || value>8))return 7;
        }
        if(address==0x6668 && (enabled || value>1))return 7;
        if(address==0x666c && value>8)return 7;
        if(address==0x6a10 && (enabled || value!=19200))return 7;
        if(address==0x6a14 && (enabled || value!=2))return 7;
        if(address==0x6a1c && (enabled || value<1 || value>2))return 7;
        if(address==0x5058 || address==0x5158) {
            if(!FpgaExtensions::cutoff(value) || !FpgaRates::builtinSupported(regs_.value(0x4014),value))return 7;
        }
        if(address==0x6680 || address==0x6a80) {
            if(!enabled || pendingParameters_.contains(base))return 6;
            if(value<1 || value>2)return 13;
            if(base==0x6600) {
                const auto a=regs_.value(0x6684);
                if(!((a<=0x4df) || (a>=0x600&&a<=0x6ef) || (a>=0x800&&a<=0x85f)))return 7;
                if(value==2 && ((a>=0x480&&a<0x800) || (a>=0x842&&a<=0x843) || a==0x851 || (a>=0x853&&a<=0x855)))return 7;
            }
            if(base==0x6a00 && (regs_.value(0x6a88)<1 || regs_.value(0x6a88)>16))return 7;
            if(base==0x6a00) {
                const auto start=regs_.value(0x6a84),count=regs_.value(0x6a88);
                if(start>65535 || start+count>65536)return 7;
                if(value==2)for(quint32 word:{0u,1u,2u,3u,7u,8u,9u,12u})
                    if(start<=word && start+count>word)return 7;
            }
        }
        if(pendingParameters_.contains(base) && ((address&255)>=0x80))return 6;
        if(address==FpgaRemote::NavigationSelector)return enabled?8:value>1?7:0;
        if(base==0x6200 && (address&255)>=0x40) {
            if(regs_.value(FpgaRemote::NavigationSelector)==1)return 6;
            if(regs_.value(0x624c)&0x10000)return 6;
            if(address==0x6244 && (value<1 || value>1029))return 7;
            if(address==0x6248 && value>1 && (value==2 || value>FpgaExtensions::RawTransmit ||
                !(extensions_&FpgaExtensions::EpsilonExtendedMailbox)))return 7;
            if(address==0x6274 && value>1)return 7;
            if(address==0x6270 && (value<100 || value>10000))return 7;
            if(address==0x6278 && (value<9600 || value>6250000))return 7;
            if(address==0x6268 && regs_.value(0x626c)>=(regs_.value(0x6244)+3)/4)return 7;
            if(address==0x6240 && (value!=1 || !enabled || regs_.value(0x626c)!=(regs_.value(0x6244)+3)/4 || (regs_.value(0x6248)!=1 && regs_.value(0x6248)!=FpgaExtensions::RawTransmit && regs_.value(0x6274))))return 7;
        }
        if(address==0x6010 || address==0x6210 || address==0x6510) {
            const quint32 minimum=address==0x6010?1200:address==0x6210?9600:115200;
            const quint32 maximum=address==0x6010?19200:6250000;
            if(address==0x6510 ? !isBaudRateSupported(lidarBaudCapabilities(),int(value)) : value<minimum || value>maximum)return 7;
            if(enabled)return 7;
        }
        if(address==0x6018 || address==0x6314 || address==0x6414 || address==0x662c) {
            if(value<1 || value>3600000)return 7;
            if(enabled && (address==0x6414 || address==0x662c))return 7;
            const auto heater=regs_.value(0x641c);
            if(address==0x6414 && heater && value<(heater&1?12000u:1300u))return 7;
        }
        return 0;
    }
    void respond(const FpgaVlp1::Frame &f)
    {
        if (f.header.frameType != FpgaVlp1::FrameType::Command) return;
        const QByteArray p(reinterpret_cast<const char *>(f.payload.data()), qsizetype(f.payload.size()));
        quint32 status = 0; QByteArray result;
        const auto message = f.header.message;
        if (message == 0xfe) result = p;
        else if (message == 1) { for (quint32 v : {0xffffffffu,0x100u,100000000u,8192u,4096u,extensions_}) put32(result,v); }
        else if (message == 2 || message == 3) {
            if (p.size() < 8) status = 2;
            else {
                const quint32 address = word(p,0); const auto count = qFromLittleEndian<quint16>(p.constData()+4);
                if (!count || count > 1000 || p.size() != (message == 2 ? 8 : 8 + count * 4)) status = 2;
                for (int i = 0; !status && i < count; ++i)
                    if ((!readable(address + i * 4,ai8Parameters_,hcd2Scan_,rd105_) && !newRegister(address+i*4) && !(message==3 && address+i*4==0x44)) || address + quint64(i) * 4 > 0xffff) status = 5;
                if(!status && message==2)for(quint32 pop:{0x681cu,0x691cu})
                    if(address<=pop && address+quint32(count)*4>pop
                        && uart_[(pop-0x681c)/0x100].receive.isEmpty())status=11;
                if (!status && message == 2) {
                    put32(result,address); put16(result,count); put16(result,0);
                    for (int i = 0; i < count; ++i) put32(result,readRegister(address + i * 4));
                } else if (!status) {
                    for (int i = 0; i < count; ++i) {
                        const auto a = address + i * 4;
                        if (a >= 0x2000 && ((a & 255) == 0 || (a & 255) == 8)) { status = 6; break; }
                        status=sensorWriteStatus(a,word(p,8+i*4));if(status)break;
                    }
                    if (!status) for (int i = 0; i < count; ++i) setRegister(address + i * 4,word(p,8 + i * 4));
                }
            }
        } else if (message == 5) {
            if (p.size() != 8) status = 2;
            else if(f.header.source==0x41 || (f.header.source==0x48 || f.header.source==0x49))status=14;
            else {
                const quint64 mask = qFromLittleEndian<quint64>(p.constData());
                for (quint16 source : {0x10,0x11,0x12,0x13,0x20,0x21,0x30,0x31})
                    if (!status && (mask & (quint64(1) << source))) status=commit(source);
            }
        } else if (message == 4) {
            if (p.size() != 12 || !readable(word(p,0),ai8Parameters_,hcd2Scan_,rd105_)) status = 5;
            else {const auto a=word(p,0),v=(regs_.value(a)&~word(p,4))|(word(p,8)&word(p,4));
                status=sensorWriteStatus(a,v);if(!status)setRegister(a,v);}
        } else if (message == 0xa) {
            if (p.size() != 16) status = 2;
            else { regs_[0x2c]=word(p,0);regs_[0x30]=word(p,4);regs_[0x50]=word(p,12)&3;
                regs_[0x403c]=regs_[0x50]&1;regs_[0x413c]=(regs_[0x50]>>1)&1; }
        } else if (message == 6 || message == 7) {
            if (p.size() != 16) status = 2;
            else {
                const quint64 mask=qFromLittleEndian<quint64>(p.constData());
                for(int ch=0;ch<2;++ch) if(mask & ((quint64(1)<<(0x10+ch)) |
                    (quint64(1)<<(0x20+ch)) | (quint64(1)<<(0x30+ch))))
                    for(quint32 base:{0x2000u,0x4000u,0x5000u})setControl(base+ch*0x100,message==6);
            }
        } else if(message==8 || message==9) {
            if(p.size()!=8)status=2;
            else {const auto source=f.header.source;const quint32 base=source==2?0x1000:source<0x20?0x2000+(source-0x10)*0x100:source<0x30?0x4000+(source-0x20)*0x100:source<0x40?0x5000+(source-0x30)*0x100:0x6000+(source-0x40)*0x100;regs_[base+12]=0;if(message==8)regs_[base+4]=0;
                if(message==8 && source==0x46 && hcd2Scan_) {
                    ai8Cache_={};ai8GoodCounts_={};regs_[0x6668]=regs_[0x666c]=0;regs_[0x6698]=1;
                    for(int i=0;i<8;++i)regs_[0x66a0+quint32(i*4)]=0;
                }
            }
        } else if(message==12 || message==13) {
            if(p.size()!=8)status=2;
            else {const auto action=word(p,0),value=word(p,4);
                if(message==13) {if(action==1)setRegister(0x1004,value);else if(action==2){setRegister(0x1004,1);regs_[0x100c]=0;}else if(action==3)setRegister(0x1024,value);else if(action==4)setRegister(0x1028,value);else if(action==5)regs_[0x100c]&=~value;else status=7;}
                else if(f.header.source!=0x47)status=4;
                else {
                    quint32 address=0,setting=0;
                    if(action==1) {status=sensorWriteStatus(0x6710,value);if(!status) {setRegister(0x6710,value);address=0x672c;setting=1;}}
                    else if(action==2 || action==3) {address=0x672c;setting=action;}
                    else if(action==4) {address=0x6704;setting=value;if(value>1)status=7;}
                    else if(action==5) {address=0x6738;setting=1;if(value)status=7;}
                    else status=7;
                    if(!status) {status=sensorWriteStatus(address,setting);if(!status)setRegister(address,setting);}
                }
            }
        } else if (message == 0xb) {
            if (p.size() != 8) status = 2;
            else if(f.header.source==0x48 || f.header.source==0x49)status=4;
            else if(!FpgaExtensions::sensor(f.header.source))status=2;
            else if(!rd105_ && f.header.source==0x4a)status=4;
            else if (word(p,0) == 1 && word(p,4) <= 1) {
                const auto base = 0x6000 + (f.header.source - 0x40) * 0x100;
                regs_[base + 4] = word(p,4); regs_[base + 8] = word(p,4) | (base==0x6500?2u:0u);
                if(word(p,4))lastSensorMs_.remove(f.header.source);
            } else if((word(p,0)==16 || word(p,0)==2) && f.header.source==0x41)status=14;
            else if(word(p,0)==3 || word(p,0)==4 || word(p,0)==5) {const auto base=0x6000+(f.header.source-0x40)*0x100;if(word(p,0)==5)regs_[base+12]&=~word(p,4);else if(word(p,0)==4){regs_[base+4]=0;regs_[base+12]=0;}}
            else if((word(p,0)==32 || word(p,0)==33) && f.header.source==0x45)status=13;
            else if (word(p,0) == 17 && f.header.source == 0x46 && (regs_[0x6604] & 1)) {
                const qint32 microC = qint32(word(p,4));
                if (microC % 100000 || microC < -999000000 || microC > 2147400000) status = 14;
                else if(ai8Address_!=regs_[0x6614] || ai8Baud_!=19200) {regs_[0x664c]=0x10001;regs_[0x660c]|=0x20;}
                else {
                    const int channel=int(regs_.value(0x666c)?regs_.value(0x666c):regs_.value(0x661c));
                    target_ = qint16(microC / 100000);ai8Registers_[quint16(channel-1)]=ai8Registers_[quint16(0x480+channel-1)]=quint16(target_); ++regs_[0x6648]; regs_[0x664c] = 0x10000;
                    const auto raw = quint16(target_); regs_[0x6654] = (quint32(raw) << 16) | raw;
                }
            } else if(word(p,0)==17 && f.header.source==0x4a && (regs_[0x6a04]&1)) {
                const qint32 target=qint32(word(p,4));
                if(target<-400000000 || target>1000000000 || target%10)status=7;
                else if(rd105Address_!=regs_[0x6a14] || rd105Baud_!=19200)regs_[0x6a0c]|=0x20;
                else {const quint16 addr=quint16(regs_[0x6a1c]*0x1000);const quint32 raw=quint32(target/10);rd105Registers_[addr]=quint16(raw>>16);rd105Registers_[addr+1]=quint16(raw);regs_[0x6a40]=quint32(target);++regs_[0x6a48];}
            } else status = 14;
        } else status = 1;
        QByteArray response; put32(response,status); if (!status) response.append(result);
        enqueue(FpgaVlp1::FrameType::Response,f.header.sequence,f.header.source,message,response,quint64(clock_.elapsed())*100000);
    }
    void data(quint16 source, quint16 message, const QByteArray &payload, quint64 ticks)
    {
        quint32 flags = 3;
        if (partialFailure_ && (source == 0x40 || source == 0x44 || source == 0x45)) flags |= 1u<<4;
        if((source==0x4a && (rd105Address_!=regs_[0x6a14] || rd105Baud_!=19200)) ||
            (source==0x46 && (ai8Address_!=regs_[0x6614] || ai8Baud_!=19200)))flags|=1u<<4;
        if (source >= 0x30 && source <= 0x31 && regs_.value(0x500c+(source-0x30)*0x100)) flags |= 1u<<5;
        enqueue(FpgaVlp1::FrameType::Data,++sequence_,source,message,payload,ticks,flags,cycle_);
    }
    void epsilon(quint8 id, const QByteArray &payload, quint64 ticks)
    {
        QByteArray f; f.append('\xfc'); f.append(char(id)); f.append(char(payload.size())); f.append(char(sequence_));
        quint8 crc8 = 0; for (char v : f) { crc8 ^= quint8(v); for (int i=0;i<8;++i) crc8 = crc8&1 ? quint8((crc8>>1)^0x8c) : quint8(crc8>>1); }
        f.append(char(crc8)); quint16 crc16 = 0;
        for (char v : payload) { crc16 ^= quint16(quint8(v))<<8; for (int i=0;i<8;++i) crc16 = crc16&0x8000 ? quint16((crc16<<1)^0x1021) : quint16(crc16<<1); }
        f.append(char(crc16>>8)); f.append(char(crc16)); f.append(payload); f.append('\xfd'); data(0x42,0x1200,f,ticks);
    }
    void navigation(double seconds, const Sounding::Observation& air, quint64 ticks)
    {
        lastTagMs_=qint64(ticks/100000);
        const auto now=utcOriginMs_+lastTagMs_;
        regs_[0x1038]=quint32(now*1000);regs_[0x103c]=quint32((now*1000)>>32);
        const auto position = fpgaSimulatorNavigationAt(seconds);
        const double latitude=position.latitudeRadians, longitude=position.longitudeRadians, height=position.heightM;
        const double north=position.northM, east=position.eastM, down=position.downM;
        const auto& velocity=position.velocityNed;
        const auto& acceleration=position.accelerationNed;
        const auto attitude=simulatorAttitudeAt(seconds,position);
        const double roll=attitude.roll, pitch=attitude.pitch, yaw=attitude.yaw;
        const auto bodyVelocity=attitude.body(velocity), bodyAcceleration=attitude.body(acceleration);
        const auto imuAcceleration=attitude.body({acceleration[0],acceleration[1],acceleration[2]-9.7936});
        auto magnetic=attitude.body({335.8,-34.7,351.5});
        for (auto& axis : magnetic) axis += 0.8*Sounding::noise();
        const auto angularVelocity=attitude.angularVelocity;
        const double chr=std::cos(roll/2),shr=std::sin(roll/2),chp=std::cos(pitch/2),shp=std::sin(pitch/2),chy=std::cos(yaw/2),shy=std::sin(yaw/2);
        const std::array<double,4> quaternion{chr*chp*chy+shr*shp*shy,shr*chp*chy-chr*shp*shy,
            chr*shp*chy+shr*chp*shy,chr*chp*shy-shr*shp*chy};
        const auto vector=[&](QByteArray& packet,int offset,const auto& values) {
            for(int i=0;i<int(values.size());++i)at<float>(packet,offset+i*4,float(values[i]));
        };
        const double pressure = air.pressurePa + 12*Sounding::noise();
        const double pressureAltitude = 44330 * (1-std::pow(pressure/101325,1/5.255));
        const double temperature = air.cabinC + 5.5;
        const double canopy=simulatorCanopy(position);
        const float hacc=float(0.012+0.014*canopy), vacc=float(0.020+0.022*canopy);
        QByteArray identity(40,0);
        for(int i=0;i<4;++i)at<quint32>(identity,i*4,0x53494d31u+quint32(i));
        at<quint32>(identity,16,1);
        identity.replace(20,8,QByteArrayLiteral("EPSILON2")); at<quint32>(identity,28,1);
        identity.replace(32,3,QByteArrayLiteral("SIM")); epsilon(0x39,identity,ticks);
        QByteArray state(102,0); at<quint16>(state,2,0x6f); at<quint32>(state,6,quint32(now/1000));
        at<quint32>(state,10,quint32(now%1000)*1000); at<double>(state,14,latitude); at<double>(state,22,longitude);
        at<double>(state,30,height); vector(state,38,velocity); vector(state,50,bodyAcceleration);
        at<float>(state,62,9.7936f); vector(state,66,std::array<double,3>{roll,pitch,yaw}); vector(state,78,angularVelocity);
        at<float>(state,90,hacc*0.7071f); at<float>(state,94,hacc*0.7071f); at<float>(state,98,vacc); epsilon(0x50,state,ticks);
        QByteArray imu(56,0); vector(imu,0,angularVelocity); vector(imu,12,imuAcceleration); vector(imu,24,magnetic);
        at<float>(imu,36,float(temperature)); at<float>(imu,40,float(pressure)); at<float>(imu,44,float(temperature+0.2));
        at<quint64>(imu,48,ticks/100); epsilon(0x40,imu,ticks);
        QByteArray ahrs(48,0); vector(ahrs,0,angularVelocity); vector(ahrs,12,std::array<double,3>{roll,pitch,yaw});
        vector(ahrs,24,quaternion);
        at<quint64>(ahrs,40,ticks/100); epsilon(0x41,ahrs,ticks);
        QByteArray ins(72,0); vector(ins,0,bodyVelocity); vector(ins,12,bodyAcceleration);
        vector(ins,24,std::array<double,3>{north,east,down}); vector(ins,36,velocity); vector(ins,48,acceleration);
        at<float>(ins,60,float(pressureAltitude)); at<quint64>(ins,64,ticks/100); epsilon(0x42,ins,ticks);
        QByteArray filter(4,0); at<quint16>(filter,2,0x6f); epsilon(0x53,filter,ticks);
        QByteArray gnss(74,0); at<quint32>(gnss,0,quint32(now/1000)); at<quint32>(gnss,4,quint32(now%1000)*1000);
        at<double>(gnss,8,latitude); at<double>(gnss,16,longitude); at<double>(gnss,24,height);
        vector(gnss,32,velocity); at<float>(gnss,44,hacc*0.7071f); at<float>(gnss,48,hacc*0.7071f); at<float>(gnss,52,vacc);
        at<float>(gnss,56,float(yaw*180/pi)); at<float>(gnss,60,7.8f); at<float>(gnss,64,float(0.3+std::fmod(seconds,1.0)));
        at<quint16>(gnss,72,0x1b6); epsilon(0x59,gnss,ticks);
        QByteArray sats(9,0); at<float>(sats,0,float(0.58+0.34*canopy)); at<float>(sats,4,float(0.88+0.44*canopy)); sats[8]=char(25-std::lround(5*canopy)); epsilon(0x5a,sats,ticks);
        QByteArray llh(32,0); at<double>(llh,0,latitude); at<double>(llh,8,longitude); at<double>(llh,16,height);
        at<float>(llh,24,hacc); at<float>(llh,28,vacc); epsilon(0x5c,llh,ticks);
        QByteArray nedVelocity(12,0); vector(nedVelocity,0,velocity); epsilon(0x5f,nedVelocity,ticks);
        QByteArray euler(12,0); vector(euler,0,std::array<double,3>{roll,pitch,yaw}); epsilon(0x63,euler,ticks);
        epsilon(0x64,ahrs.mid(24,16),ticks); epsilon(0x51,gnss.left(8),ticks);
        // WGS84 ECEF, kept on the same simulated trajectory as LLH.
        const double n = 6378137.0/std::sqrt(1-0.00669437999014*std::pow(std::sin(latitude),2));
        QByteArray ecef(24,0); at<double>(ecef,0,(n+height)*std::cos(latitude)*std::cos(longitude));
        at<double>(ecef,8,(n+height)*std::cos(latitude)*std::sin(longitude));
        at<double>(ecef,16,(n*(1-0.00669437999014)+height)*std::sin(latitude)); epsilon(0x5d,ecef,ticks);
    }
    void waveform(int ch, bool raw, const Sounding::Observation& air, quint64 ticks, quint64 captured)
    {
        const quint32 offset = ch*0x100;
        const auto rate = regs_.value((raw ? 0x4014 : 0x504c)+offset);
        const auto scan=qMax(1u,regs_[0x2010+offset]);
        const bool native=!raw && regs_.value(0x5050+offset)==1;
        const bool exact=native || (raw && sosPps_);
        if(exact && (!captured || captured>FpgaRates::NativeCycleCapacity)) {++regs_[0x701c];return;}
        const auto total=exact?quint32(captured):quint32(qBound<quint64>(32,quint64(rate)*1000/scan,16384));
        const auto span=qMax(1u,total-1);
        const double peak = ch == 0 ? air.inSitu1368/Sounding::kSimulatedInSitu1368Slope : air.column816/Sounding::kSimulatedColumn816Slope;
        const bool random = mode_ == FpgaSimulatorDataMode::Random;
        const double center = 0.5 + (random ? 0.25 * Sounding::noise() : 0);
        const double sigma = (0.09 + 0.005*ch)*(0.65 + 0.35*air.pressurePa/101325);
        // An even-sized scan samples either side of the mathematical center. Keep the
        // measured peak calibrated even for a short scan.
        const double nearest = std::round(center*span)/span;
        const double sampledPeak = Sounding::secondHarmonic((nearest-center)/sigma);
        const double intensity = (200000 + ch * 8000) * (1 + (random ? 0.25 : 0.0002) * Sounding::noise());
        const double phase = regs_[0x2024+offset] * (2*pi/4294967296.0);
        const double ratio = double(regs_[0x201c+offset]) / qMax(1u,regs_[0x2010+offset]);
        const quint16 format = 0;
        const auto width = raw ? 4u : 8u;
        const auto perFragment = native ? nativeFragment_[ch] : 8160/width;
        const auto fragments = (total+perFragment-1)/perFragment;
        for (quint32 index=0; index<fragments; ++index) {
            if (missingCycle_ && index == 0) continue;
            const quint32 first=index*perFragment, count=qMin(perFragment,total-first);
            QByteArray p; put16(p,2); put16(p,raw?24:format); put32(p,rate); put32(p,total);
            if (raw) put32(p,0);
            put16(p,quint16(index)); put16(p,quint16(fragments)); put32(p,first); put32(p,count);
            if (!raw) put32(p,width); put32(p,0);
            for (quint32 i=0;i<count;++i) {
                const double u = double(first+i) / span;
                const double z = (u-center) / sigma;
                if (raw) {
                    const double scan = 2*u - 1 - peak*Sounding::absorption(z);
                    const double code = (qint32(regs_[0x2018+offset]) + qint32(regs_[0x2014+offset])*scan +
                        qint32(regs_[0x2020+offset])*std::sin(ratio*2*pi*u+phase)) / 256.0;
                    put32(p,quint32(qint32(std::llround(qBound(-8388608.0,code,8388607.0)))));
                }
                else {
                    const qint32 h1 = qint32(intensity * (0.94 + 0.12*u));
                    const qint32 h2 = qint32(std::lround(intensity * peak * Sounding::secondHarmonic(z) / sampledPeak));
                    put32(p,quint32(h1)); put32(p,quint32(h2));
                }
            }
            data(quint16((raw?0x20:0x30)+ch),raw?0x1000:0x1001,p,ticks);
        }
    }
    void generate(qint64 elapsedMs)
    {
        if (stalled_ || !(regs_[0x7004]&1) || !(regs_[0x8004]&1)) return;
        ++cycle_; const double t=elapsedMs/1000.; const quint64 ticks=quint64(elapsedMs)*100000;
        const auto position = fpgaSimulatorNavigationAt(t);
        const auto air = Sounding::observeAt(t, position.latitudeRadians*180/pi, position.longitudeRadians*180/pi, -position.downM, mode_);
        cabinC_=air.cabinC;
        const auto streamed = [&](quint16 source) { const auto bit=source%64;
            return (regs_[bit<32?0x2c:0x30] & (1u<<(bit%32))) != 0; };
        const auto enabled = [&](quint16 source) {
            if(!(regs_[0x6004+(source-0x40)*0x100]&1)||!streamed(source))return false;
            const quint32 poll=source==0x40?0x6018:source==0x41?0x611c:source==0x43?0x6314:source==0x44?0x6414:source==0x46?0x662c:source==0x4a?0x6a2c:0;
            const qint64 interval=poll?qMax(1u,regs_.value(poll,1000)):100;
            if(lastSensorMs_.contains(source)&&elapsedMs-lastSensorMs_.value(source)<interval)return false;
            lastSensorMs_[source]=elapsedMs;return true; };
        if(enabled(0x40)) {QByteArray p;put16(p,1);put16(p,1);tlv(p,0x12,7,scalar(quint32(std::lround(air.pressurePa*1000))));data(0x40,0x1100,p,ticks);}
        // Synthetic BMP390 trim with exact linear compensation: P = 150000 - ADC/128 Pa,
        // T = (ADC - 7340032)/65536 deg C (Bosch coefficient encoding).
        if(enabled(0x43)) {QByteArray p;put16(p,1);put16(p,3);tlv(p,0x100,11,QByteArray::fromHex("00700040000020004000003e490000000000000000"));
            tlv(p,0x101,3,scalar(quint32(std::lround((150000-air.pressurePa-22-5*Sounding::noise())*128))));tlv(p,0x102,3,scalar(quint32(std::lround(7340032+65536*(air.cabinC+1.2)))));data(0x43,0x1100,p,ticks);}
        if(enabled(0x42)) {
            if(regs_.value(FpgaRemote::NavigationSelector)==1)
            {
                const auto coordinate=[](double radians, int width) {
                    const double deg=std::abs(radians*180/pi);
                    return QByteArray::number(int(deg)).rightJustified(width,'0')
                        + QByteArray::number((deg-int(deg))*60,'f',7).rightJustified(10,'0');
                };
                const auto utc=QDateTime::currentDateTimeUtc().toString("hhmmss.zzz").toLatin1();
                const QByteArray sentence="GNGGA,"+utc+','+coordinate(position.latitudeRadians,2)+",N,"
                    +coordinate(position.longitudeRadians,3)+",E,4,24,0.72,"
                    +QByteArray::number(position.heightM-7.8,'f',3)+",M,7.8,M,"
                    +QByteArray::number(0.3+std::fmod(t,1.0),'f',2)+",";
                quint8 checksum=0;
                for (char c : sentence) checksum ^= quint8(c);
                data(0x42,0x1202,"$"+sentence+"*"+QByteArray::number(checksum,16).rightJustified(2,'0').toUpper()+"\r\n",ticks);
            }
            else if (!epsilonConfig_) navigation(t,air,ticks);
        }
        if(enabled(0x44)) {QByteArray p;put16(p,1);put16(p,3);tlv(p,0x10,7,scalar(quint32(std::lround(1000*air.cabinC))));
            tlv(p,0x11,3,scalar(quint32(std::lround(1000*air.cabinHumidityPct))));tlv(p,1,3,scalar(0));data(0x44,0x1100,p,ticks);}
        if(enabled(0x45) && regs_.value(0x6564)!=2) {QByteArray p;put16(p,1);put16(p,1);tlv(p,0x13,3,scalar(quint32(std::lround(1000*air.heightM))));data(0x45,0x1100,p,ticks);}
        if(enabled(0x41)) {
            if(regs_[0x6114]==99)regs_[0x6114]=0;
            QByteArray p;put16(p,1);put16(p,quint16(1+((regs_[0x6120]&1)?1:0)+((regs_[0x6120]&2)?1:0)));
            QByteArray value(4,0);at<float>(value,0,float(air.humidityPct));regs_[0x6124]=word(value,0);
            if(regs_[0x6120]&1)tlv(p,0x100,9,value);
            at<float>(value,0,float(air.temperatureC));regs_[0x6128]=word(value,0);
            if(regs_[0x6120]&2)tlv(p,0x101,9,value);
            tlv(p,2,3,scalar(0));regs_[0x6108]=0x11;++regs_[0x6144];regs_[0x6150]+=80;
            data(0x41,0x1100,p,ticks);
        }
        if(enabled(0x46)) {
          for(int ch=regs_[0x6668]?1:int(regs_[0x661c]);ch<=(regs_[0x6668]?8:int(regs_[0x661c]));++ch) {
            const quint32 channelCounter=++ai8GoodCounts_[ch-1];
            target_=qint16(ai8Registers_.value(quint16(ch-1),250));
            ai8Measured_[ch-1] += (target_-ai8Measured_[ch-1])*0.08;
            measured_ = ai8Measured_[ch-1] + 0.35*std::sin(t*0.4+ch);
            ai8Registers_[quint16(0x600+ch-1)]=quint16(std::lround(measured_));
            QByteArray p;put16(p,regs_[0x6668]?3:2);put16(p,regs_[0x6668]?14:13);
            const quint16 tags[]={0x460,0x461,0x462,0x463,0x464,0x465,0x466,0x467,1,2,4,0x14,0x15};
            const quint8 control = Ai8TemperatureControllerProtocol::simulatedControlByte(
                ai8Registers_.value(0x300 + ch - 1), ai8Registers_.value(0x845));
            const qint32 values[]={qint32(std::lround(measured_)),target_,target_,500,0,control,0, qint32(regs_[0x664c]),1,0,qint32(hcd2Scan_ && regs_[0x6668]?channelCounter:cycle_),target_*100000,qint32(measured_*100000)};
            for(int i=0;i<13;++i)tlv(p,tags[i],i<3||i>=11?7:3,scalar(quint32(values[i])));
            ai8Cache_[ch-1]={{3u,quint32(quint16(values[0]))|(quint32(quint16(target_))<<16),500u|(quint32(quint16(target_))<<16),quint32(control)<<8,quint32(ticks),quint32(ticks>>32),channelCounter,0u}};
            if(regs_.value(0x6698,1)==quint32(ch))for(int i=0;i<(hcd2Scan_?8:6);++i)regs_[0x66a0+quint32(i*4)]=ai8Cache_[ch-1][i];
            if(regs_[0x6668])tlv(p,0x468,3,scalar(quint32(ch)));
            data(0x46,0x1100,p,ticks);
          }
        }
        if(rd105_ && enabled(0x4a)) {
            for(quint16 channel:{1,2}) {
                const quint16 address=channel*0x1000;
                const qint32 target=qint32((quint32(rd105Registers_.value(address))<<16)|rd105Registers_.value(address+1))*10;
                double &measured = rd105MeasuredC_[channel-1];
                const bool enabled=rd105Registers_.value(address+0x100)!=0;
                measured += ((enabled ? target/1e6 : air.cabinC)-measured)*(enabled ? 0.08 : 0.02);
                const qint32 actual = qint32(std::llround((measured + 0.035*std::sin(t*0.4+channel))*1e6));
                const quint32 outputEnabled=rd105Registers_.value(address+0x100)!=0;
                const qint32 duty=outputEnabled?qint32(std::clamp(7*(target/1e6-measured)+2*(target/1e6-air.cabinC),-100.,100.)*20000):0;
                rd105Registers_[address+2]=quint16((actual/10)>>16);rd105Registers_[address+3]=quint16(actual/10);
                const quint64 dutyBits=quint64(qint64(duty));
                for(int i=0;i<4;++i)rd105Registers_[address+0x103+i]=quint16(dutyBits>>(48-16*i));
                regs_[0x6a24]=quint32(actual);regs_[0x6a4c]=channel;++regs_[0x6a44];
                // The production RD105 schema carries independent channel and output telemetry.
                QByteArray p;put16(p,2);put16(p,6);
                tlv(p,0x14,7,scalar(quint32(target)));tlv(p,0x15,7,scalar(quint32(actual)));tlv(p,2,3,scalar(0));
                tlv(p,0x480,3,scalar(channel));tlv(p,0x481,7,scalar(quint32(duty)));tlv(p,0x482,3,scalar(outputEnabled));
                data(0x4a,0x1100,p,ticks);
            }
        }
        for(int ch=0;ch<2;++ch) {
            const quint32 offset=ch*0x100;
            if (!(regs_[4]&1)) continue;
            if((regs_[0x2004+offset]&1)&&(regs_[0x3004+offset]&1))regs_[0x3028+offset]+=regs_[0x202c+offset]/10;
            if(!(regs_[0x4004+offset]&1)||!(regs_[0x2004+offset]&1))continue;
            // Advance the ADC clock once per scan, even if RAW upload is off.
            const bool independent=regs_.value(0x4014+offset)==FpgaRates::AdcIndependent;
            const auto scan=qMax(1u,regs_[0x2010+offset]);
            const quint64 denominator=quint64(scan)*(independent?768u*50u:adcTicks_);
            const quint64 samples=quint64(FpgaRates::Clock)*1000*(independent?767:1)+rawRemainder_[ch]%denominator;
            const auto captured=samples/denominator;
            rawRemainder_[ch]=samples%denominator;
            if((regs_[0x5004+offset]&1)&&regs_[0x5020+offset]&&streamed(quint16(0x30+ch)))waveform(ch,false,air,ticks,captured);
            if((regs_[0x403c+offset]&1)&&(regs_[0x50]&(1u<<ch))&&streamed(quint16(0x20+ch)))waveform(ch,true,air,ticks,captured);
        }
        missingCycle_ = false;
    }
    const FpgaSimulatorStartup startup_;
    const FpgaSimulatorDataMode mode_;
    std::array<double,2> rd105MeasuredC_{23.5, 26.25};
    const bool ai8Parameters_;
    const bool independentAdc_;
    const bool hcd2Scan_;
    const bool rd105_;
    const bool sosPps_;
    const quint32 dacMinor_;
    quint32 sosWords_[2]{};
    quint32 adcTicks_=100;
    quint32 activeSpi_[2]{FpgaRates::SpiDefault,FpgaRates::SpiDefault};
    quint32 nativeFragment_[2]{256,256};
    quint64 rawRemainder_[2]{};
    bool newRegister(quint32 address) const {
        const auto base=address&~255u,offset=address&255;
        return sosPps_ && !(address%4) && (((base==0x5000 || base==0x5100) && offset>=0x60)
            || ((base==0x2000 || base==0x2100) && offset>=0x4c && offset<=0x88));
    }
    quint32 extensions_=0x29;
    qint64 lastHeartbeatMs_=-1,motorStartedMs_=0,timeEnabledMs_=-1;
    bool motorBusy_=false,motorDone_=false,motorFault_=false,utcAnchored_=false;
    int motorTarget_=40,motorSent_=0;
    quint32 ppsSequence_=0,timeStatus_=0,anchorPps_=0;
    quint64 anchorUtc_=0;
    QString fault_;
    bool tec103Lc1Disconnected_=false;
    QMap<quint16,quint16> ai8Registers_,rd105Registers_;
    std::array<UartState,2> uart_{};
    std::array<double,8> ai8Measured_{};
    std::array<std::array<quint32,8>,8> ai8Cache_{};
    std::array<quint32,8> ai8GoodCounts_{};
    quint32 rd105Address_=2,rd105Baud_=19200,ai8Address_=1,ai8Baud_=19200;
    QMap<quint32,QPair<quint32,qint64>> pendingParameters_;
    QByteArray mailbox_,mailboxResponse_;
    qint64 mailboxDue_=0;
    QMap<QString,QString> epsilonParameters_,epsilonDgnss_;
    QMap<int,int> epsilonRates_;
    const qint64 utcOriginMs_=QDateTime::currentSecsSinceEpoch()*1000;
    qint64 lastTagMs_=-1;
    bool epsilonConfig_=false;
    bool opened_ = false;
    bool stalled_ = false, partialFailure_ = false, missingCycle_ = false;
    FpgaUsbDiagnostic diagnostic_;
    FpgaVlp1::StreamParser parser_;
    QMap<quint32,quint32> regs_;
    QMap<quint16,qint64> lastSensorMs_;
    QByteArray incoming_;
    qsizetype incomingOffset_ = 0;
    QElapsedTimer clock_;
    qint64 lastCycleMs_ = 0;
    double cabinC_=32.8;
    quint32 sequence_ = 0, cycle_ = 0;
    qint16 target_ = 250;
    double measured_ = 235;
};
}
FpgaSimulatorNavigation fpgaSimulatorNavigationAt(double seconds) { return navigationAt(seconds); }
double fpgaSimulatorNavigationLoopSeconds() { const auto& route = navigationRoute(); return route.distance.back() / route.speed; }
std::unique_ptr<FpgaUsbSimulator> makeFpgaUsbSimulator(QObject *parent, FpgaSimulatorStartup startup,
    FpgaSimulatorFirmware firmware, FpgaSimulatorDataMode mode)
{ return std::make_unique<Simulator>(parent, startup, firmware, mode); }
}
