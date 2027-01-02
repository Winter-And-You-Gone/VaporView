#include "FpgaDeviceController.h"
#include "FpgaUsbSimulator.h"
#include "FpgaVlp1.h"
#include "FpgaTelemetry.h"
#include "FpgaExtensions.h"
#include "FpgaDliaSos.h"
#include "FpgaRates.h"
#include "TelemetryCodec.h"
#include "ground/devices/EpsilonConfigurationService.h"
#include "ground/devices/FpgaInstrumentService.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <iostream>
#include <QtEndian>
#include <cmath>
#include <complex>
#include <stdexcept>

using namespace VaporView;
using namespace VaporView::Ground::Devices;
namespace {
bool waitFor(const std::function<bool()>& condition,int timeout=15000) {
    QElapsedTimer time;time.start();while(!condition() && time.elapsed()<timeout) {QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(1);}return condition();
}
QByteArray rtcm(int length) {
    QByteArray data(length+3,'\0');data[0]=char(0xd3);data[1]=char(length>>8);data[2]=char(length);
    quint32 crc=0;for(char b:data) {crc^=quint32(quint8(b))<<16;for(int i=0;i<8;++i){crc<<=1;if(crc&0x1000000)crc^=0x1864cfb;}}
    data.append(char(crc>>16));data.append(char(crc>>8));data.append(char(crc));return data;
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);int errors=0;
    const auto check=[&](bool ok,const char* text){if(!ok){std::cerr<<text<<std::endl;++errors;}};
    {
        const std::string first = "MSG_SIM [40] 50 Hz\r\n";
        const std::string both = first + "MSG_SIM [5A] 10 Hz\r\n";
        std::vector<std::string> sent;
        const auto configure = [&](std::string initial, std::string readback, bool fail = false) {
            sent.clear();
            int reads = 0;
            Ground::EpsilonDeviceOperation operation;
            operation.exchange = [&](const std::string& command, int interval) -> std::string {
                sent.push_back(command);
                check(interval == (command == "#fmsg\r\n" && reads == 0 ? 500 : 1500), "packet rate command spacing");
                if (command == "#fmsg\r\n") return (reads++ ? readback : initial) + "*#OK\r\n";
                if (fail && command == "#fmsg 5A 10\r\n") throw std::runtime_error("write timeout");
                return "*#OK\r\n";
            };
            return Ground::EpsilonConfigurationService::configurePacketRates(operation, 50, 50, {{0x40, 50}, {0x5a, 10}}, {}, {});
        };
        auto result = configure("MSG_SIM [41] 1 Hz\r\n", both);
        check(result.succeeded() && result.settings_snapshot.saved && result.settings_snapshot.restart_required &&
              result.settings_snapshot.readback_verified && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n",
              "#fmsg 40 50\r\n", "#fmsg 5A 10\r\n", "#fsave\r\n", "#fmsg\r\n", "#fdeconfig\r\n"}, "write all missing rates");
        result = configure(first + "MSG_SIM [5A] 1 Hz\r\n", both);
        check(result.succeeded() && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n", "#fmsg 5A 10\r\n",
              "#fsave\r\n", "#fmsg\r\n", "#fdeconfig\r\n"}, "only changed rate written");
        result = configure(both, "");
        check(result.succeeded() && !result.settings_snapshot.saved && !result.settings_snapshot.restart_required &&
              result.settings_snapshot.readback_verified && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n", "#fdeconfig\r\n"},
              "identical rates require neither flash save nor restart");
        result = configure(first, "MSG_SIM [5A] 10 Hz\r\n");
        check(!result.succeeded() && !result.settings_snapshot.readback_verified && sent.back() == "#fdeconfig\r\n",
              "readback also checks unchanged rates and exits on mismatch");
        result = configure(first, both, true);
        check(!result.succeeded() && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n", "#fmsg 5A 10\r\n", "#fdeconfig\r\n"},
              "ambiguous write exits without replay or save");
        result = configure("", "");
        check(result.succeeded() && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n", "#fmsg 40 50\r\n",
              "#fmsg 5A 10\r\n", "#fsave\r\n", "#fdeconfig\r\n"}, "empty list uses write acknowledgements without a second query");
    }
    {
        std::vector<std::string> sent;
        bool reject = false;
        FpgaEpsilon device([&](const std::string& command, int interval) -> std::string {
            sent.push_back(command);
            check(interval == (command == "#fmsg\r\n" ? 500 : 1500), "only the optional query has a short timeout");
            if (command == "#fmsg\r\n") throw std::runtime_error("mailbox timeout");
            if (command == "#fmsg 40 250\r\n") return "IMU [40] 250.0Hz\r\n";
            if (reject && command == "#fmsg 5A 10\r\n") return "*#ERROR\r\n";
            return "*#OK\r\n";
        });
        const std::map<uint8_t, int> rates{{0x40, 250}, {0x5a, 10}};
        auto result = device.configurePacketRates(rates);
        check(result.succeeded() && result.settings_snapshot.saved && result.settings_snapshot.restart_required &&
              result.settings_snapshot.readback_verified && sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n",
              "#fmsg 40 250\r\n", "#fmsg 5A 10\r\n", "#fsave\r\n", "#fdeconfig\r\n"},
              "silent D4G query falls back to per-rate acknowledgements and saves without querying again");
        sent.clear();
        reject = true;
        result = device.configurePacketRates(rates);
        check(!result.succeeded() && !result.settings_snapshot.saved && !result.settings_snapshot.restart_required &&
              sent == std::vector<std::string>{"#fconfig\r\n", "#fmsg\r\n", "#fmsg 40 250\r\n", "#fmsg 5A 10\r\n", "#fdeconfig\r\n"},
              "rejected rate after silent query exits without saving");
    }
    {
        const auto words=FpgaDliaSos::design(3,1000000,1250);
        check(words.size()==30 && words[0]==0x406d9806 && words[1]==0x300d0000 && words[2]==0x000080db,
            "SOS reference order-3 coefficient packing matches firmware handoff");
        for(int order=2;order<=8;++order)for(quint32 hz:{100u,1250u,10000u,499999u})
            check(FpgaDliaSos::design(order,1000000,hz).size()==30,"all supported orders produce stable complete banks");
        for(int order=2;order<=8;++order) {
            const auto bank=FpgaDliaSos::design(order,1000000,1250);
            const auto z=std::polar(1.0,-2*std::acos(-1.0)*1250/1000000);
            std::complex<double> gain=1;
            for(int section=0;section<4;++section) {
                double coefficient[5]{};
                for(int i=0;i<5;++i) {
                    quint64 raw=0;
                    for(int b=0;b<6;++b) {const int index=(section*5+i)*6+b;raw|=quint64((bank[index/4]>>(8*(index%4)))&255)<<(8*b);}
                    const qint64 value=(raw&(quint64(1)<<47))?qint64(raw)-(qint64(1)<<48):qint64(raw);
                    coefficient[i]=double(value)/FpgaDliaSos::One;
                }
                gain*=(coefficient[0]+coefficient[1]*z+coefficient[2]*z*z)/(1.0+coefficient[3]*z+coefficient[4]*z*z);
            }
            check(std::abs(std::abs(gain)-std::sqrt(0.5))<1e-6,"quantized filter has the requested Butterworth -3dB cutoff for every order");
        }
        check(FpgaDliaSos::design(1,1000000,1000).isEmpty() && FpgaDliaSos::design(4,1000,500).isEmpty(),"invalid order and Nyquist rejected");
        FpgaDeviceController modern(makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::SosPps));
        modern.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return modern.ready()&&!modern.busy();}),"SOS/PPS API discovery connects");
        const auto run=[&](QJsonObject request) {
            check(waitFor([&]{return !modern.busy();}),"modern controller idle");
            static int ticket=0;request["ticket"]=QString::number(++ticket);
            QJsonObject result;bool done=false;
            const auto observer=QObject::connect(&modern,&FpgaDeviceController::extensionCompleted,&app,[&](const QJsonObject& r){if(r.value("ticket")==request.value("ticket")){result=r;done=true;}});
            modern.executeOperation(request);check(waitFor([&]{return done;}),"modern operation finishes");QObject::disconnect(observer);return result;
        };
        auto result=run({{"op","dlia_sos"},{"channel",0},{"order",3},{"hz",1250}});
        check(result.value("channel").toInt(-1)==0 && result.value("words_q46").isArray(),"SOS recording identifies the channel and coefficient bank");
        check(result.value("ok").toBool() && result.value("verified").toBool() && modern.hardwareValues().value(0x5024)==0x80000003u,"SOS upload commits and checks active profile");
        modern.refresh();check(waitFor([&]{return !modern.busy();}) && modern.ready(),"custom profile survives version validation");
        modern.applyConfiguration(FpgaControlConfig{},"dlia");
        check(waitFor([&]{return !modern.busy();}) && modern.hardwareValues().value(0x5024)==0x80000003u,"ordinary DLIA settings preserve SOS");
        result=run({{"op","wms_trigger"},{"channel",0},{"mode",1},{"idle",-123456}});
        check(result.value("mode").toInt()==1 && result.value("idle_q31").toInt()==-123456,"PPS recording retains applied signed configuration");
        check(result.value("ok").toBool() && modern.hardwareValues().value(0x204c)==1 && qint32(modern.hardwareValues().value(0x2050))==-123456,"PPS mode and signed idle roundtrip");
        result=run({{"op","pps_snapshot"},{"channel",0}});
        check(result.contains("accepted") && result.contains("completed") && result.contains("aborted_count"),"PPS recording retains coherence counters");
        check(result.value("ok").toBool() && !result.value("window_valid").toBool(),"no-trigger snapshot cannot claim valid scan");
        result=run({{"op","dlia_cutoff"},{"channel",0},{"hz",1000}});
        check(result.value("ok").toBool() && modern.hardwareValues().value(0x5024)==0x00040101,"explicit builtin restoration at 1 MS/s");
        modern.disconnectDevice();
    }
    {
        auto bridge=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::SkySimulation);
        auto* device=bridge.get();
        FpgaDeviceController modern(std::move(bridge));
        modern.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return modern.ready()&&!modern.busy();}),"extended mailbox firmware");
        modern.setSensorEnabled(0x42,true);
        check(waitFor([&]{return !modern.busy();}),"enable extended mailbox");
        const auto exchange=[&](QJsonObject command) {
            QJsonObject reply;
            command["ticket"]="183";
            const auto observer=QObject::connect(&modern,&FpgaDeviceController::extensionCompleted,&app,[&](const auto& value){
                if(value.value("ticket")=="183")reply=value;
            });
            modern.executeOperation(command);
            check(waitFor([&]{return !reply.isEmpty();}),"extended mailbox completion");
            QObject::disconnect(observer);
            return reply;
        };
        Ground::EpsilonDeviceOperation reboot;reboot.exchange=makeFpgaEpsilonExchange(exchange);
        check(Ground::EpsilonConfigurationService::rebootDevice(reboot,{}).succeeded(),"reboot verifies navigation recovery");
        for(const auto& fault:{"epsilon_error","epsilon_reboot_timeout"}) {
            device->injectFault(fault);
            check(!Ground::EpsilonConfigurationService::rebootDevice(reboot,{}).succeeded(),"unverified restart fails without retry");
        }
        const auto payload=QString::fromLatin1(QByteArray::fromHex("000d79ff00").toBase64());
        QJsonObject raw{{"op","epsilon_mailbox"},{"kind",4},{"data",payload}};
        const auto received=exchange(raw);
        check(received.value("ok").toBool() && !received.value("verified").toBool() && received.value("data")==payload,"binary loopback");
        raw["target"]=1;check(!FpgaRemote::validateControl(raw),"no RX on RS422");
        raw["kind"]=5;const auto sent=exchange(raw);
        check(sent.value("ok").toBool() && !sent.value("verified").toBool() && sent.value("data").toString().isEmpty(),"TX only without ACK");
        raw["target"]=0;
        for(int kind:{0,1,2,3,6}) {raw["kind"]=kind;check(!FpgaRemote::validateControl(raw),"strict existing formats and reboot token");}
        modern.disconnectDevice();
    }
    for(bool independent:{false,true}) {
        FpgaDeviceController serial(makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,
            independent?FpgaSimulatorFirmware::IndependentAdc:FpgaSimulatorFirmware::SerialDac));
        serial.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        auto idle=[&]{return waitFor([&]{return serial.ready()&&!serial.busy();});};
        auto reg=[&](quint32 a){return serial.hardwareValues().value(a);};
        check(idle() && reg(0x303c)==16400000,"serial firmware defaults");
        FpgaControlConfig c;c.adcRateHz=2000000;
        for(int ch=0;ch<2;++ch) {
            c.dac[ch].spiClockHz=24600000;c.wms[ch].updateRateHz=1000000;
            c.dlia[ch].cutoffHz=5000;c.dlia[ch].outputRateHz=100000;
        }
        serial.applyConfiguration(c);check(idle(),"serial paired configuration");
        for(quint32 o:{0u,256u}) {
            check(reg(0x4014+o)==(independent?1997395:1960784) && reg(0x504c+o)==(independent?99869:98039)
                && reg(0x5024+o)==(independent?0x40104:0x40103) && reg(0x50e8+o)==reg(0x4014+o) && reg(0x2048+o)==100
                && reg(0x202c+o)==1000000 && reg(0x303c+o)==24600000 && reg(0x3040+o)==1000000
                && !reg(0x3004+o) && !reg(0x2004+o),"dual 1 MHz readback without enabling outputs");
        }
        c.wms[0].updateRateHz=884956;c.dac[1].spiClockHz=10000000;
        c.wms[1].updateRateHz=300000;
        serial.applyConfiguration(c,"wms");check(idle() && reg(0x303c)==22222222 && reg(0x313c)==9840000,"serial clock fallback and legacy divisor");
        if(independent) {
            c.adcRateHz=1997394;serial.applyConfiguration(c,"adc");
            check(idle() && reg(0x4014)==1960784 && reg(0x5124)==0x40103,"legacy bin below threshold");
            c.adcRateHz=1997395;serial.applyConfiguration(c,"adc");
            check(idle() && reg(0x4114)==1997395 && reg(0x5024)==0x40104,"independent bin threshold");
            serial.refresh();check(idle(),"independent profile accepted on refresh");
            check(serial.extensions()&FpgaExtensions::DliaNative,"native firmware advertised");
            c.dlia[0].outputRateHz=c.dlia[1].outputRateHz=0;
            c.dlia[1].fragmentPoints=128;
            auto bad=c;bad.dlia[1].fragmentPoints=127;
            serial.applyConfiguration(bad,"dlia");
            check(idle() && reg(0x501c)==100000,"reject undersized native fragment before applying either lane");
            serial.applyConfiguration(c,"dlia");
            check(idle() && !reg(0x501c) && reg(0x5050)==1 && reg(0x514c)==1997395,"native commit");
            c.adcRateHz=1000000;serial.applyConfiguration(c,"adc");
            check(idle() && reg(0x504c)==1000000 && reg(0x514c)==1000000,"both native rates follow ADC only");
            c.adcRateHz=2000000;serial.applyConfiguration(c,"adc");
            check(idle() && reg(0x504c)==1997395 && reg(0x5150)==1,"follow actual independent ADC, not request");
            bad=c;bad.wms[0].scanMilliHz=50000;
            serial.applyConfiguration(bad,"wms");
            check(idle() && reg(0x2010)==100000,"reject scans above native frame capacity");
            const auto checkNativeCycles=[&](quint32 rate) {
                QHash<quint64,quint32> harmonics;
                QSet<quint16> lanes;QSet<quint32> lengths;
                QObject receiver;
                QObject::connect(&serial,&FpgaDeviceController::harmonicCycleReady,&receiver,[&](quint64,const FpgaWave::CompletedStream& wave){
                    check(wave.complete && wave.rate==rate && wave.dliaPoints.size()==wave.totalPoints
                        && wave.pointBytes.size()==8*wave.totalPoints
                        && (rate==1000000 ? wave.totalPoints==(wave.source==0x30?10000:20000) : (wave.totalPoints==19973 || wave.totalPoints==19974))
                        && wave.fragmentPointCounts.value(0)==(wave.source==0x30?256:128),"full native H1/H2 reassembly");
                    harmonics[(quint64(wave.cycleId)<<1)|(wave.source&1)]=wave.totalPoints;
                });
                QObject::connect(&serial,&FpgaDeviceController::adcCycleReady,&receiver,[&](quint64,const FpgaWave::CompletedStream& wave){
                    const auto key=(quint64(wave.cycleId)<<1)|(wave.source&1);
                    check(wave.complete && wave.rate==rate && wave.totalPoints==harmonics.value(key),"same ADC and H1/H2 count by channel and cycle");
                    lanes.insert(wave.source);lengths.insert(wave.totalPoints);
                });
                serial.setAcquisition(true,false,c);check(idle(),"start independent simulator");
                check(waitFor([&]{return harmonics.size()>=2;}),"native H1/H2 without RAW upload");
                serial.setRawEnabled(true);check(waitFor([&]{return lanes.size()==2 && lengths.size()==2 && !serial.busy();},5000),"both native cycle lengths on dual ADC");
                serial.setAcquisition(false);check(idle(),"stop independent simulator");
            };
            checkNativeCycles(1997395);
            for(int ch=0;ch<2;++ch) {
                serial.setWaveform(ch,false);check(idle(),"stop simulated scans before changing WMS");
            }
            c.adcRateHz=1000000;c.wms[1].scanMilliHz=50000;
            serial.applyConfiguration(c);
            check(idle() && reg(0x504c)==1000000 && reg(0x2110)==50000,"independent 100 and 50 Hz scans");
            checkNativeCycles(1000000);
        }
        serial.disconnectDevice();
    }
    {
        check(!FpgaRates::legacyCapacity(0) && !FpgaRates::legacyCapacity(0x80000000u)
            && !FpgaRates::spiActual(0,1) && !FpgaRates::spiActual(0xffffffffu,1),"invalid SPI cannot overflow a divisor");
        FpgaDeviceController fast(makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::SosPps));
        fast.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        auto idle=[&]{return waitFor([&]{return fast.ready()&&!fast.busy();});};
        auto reg=[&](quint32 a){return fast.hardwareValues().value(a);};
        check(idle(),"fast firmware handshake");
        FpgaControlConfig c;c.adcRateHz=2000000;
        for(int ch=0;ch<2;++ch) {
            c.dac[ch].spiClockHz=22222223;c.wms[ch].updateRateHz=884956;
            c.dlia[ch].cutoffHz=5000;c.dlia[ch].outputRateHz=100000;
        }
        fast.applyConfiguration(c);check(idle(),"dual fast configuration completed");
        for(quint32 o:{0u,256u}) {
            check(reg(0x4014+o)==1960784 && !reg(0x401c+o) && reg(0x5024+o)==0x40103
                && reg(0x50fc+o)==1960784 && reg(0x50e8+o)==1960784 && reg(0x505c+o)==5000
                && reg(0x5050+o)==20 && reg(0x504c+o)==98039,"quantized ADC and DLIA readback");
            check(reg(0x3024+o)==22222223 && reg(0x303c+o)==22222222 && reg(0x3040+o)==884956
                && reg(0x2028+o)==884956 && reg(0x202c+o)==884955 && reg(0x2048+o)==113,"DDR transport and WMS readback");
            check(!reg(0x2004+o) && !reg(0x3004+o) && !reg(0x4004+o) && !reg(0x5004+o),"applying rates never enables outputs or sampling");
        }
        check(reg(0x4010)==2000000 && reg(0x4110)==1960784,"shared ADC request and read-only peer");
        fast.refresh();check(idle(),"fast profile accepted during periodic version check");
        auto draft=c;draft.adcRateHz=1000000;draft.dlia[1].outputRateHz=12345;
        fast.applyConfiguration(draft,"adc");
        check(idle() && reg(0x5024)==0x40101 && reg(0x5124)==0x40101 && reg(0x514c)==100000,"ADC only rebinds both filters without applying draft DLIA edits");
        fast.applyConfiguration(c,"adc");check(idle() && reg(0x504c)==98039 && reg(0x514c)==98039,"ADC only restores both high-rate decimators");
        draft=c;draft.wms[0].updateRateHz=884955;draft.wms[1].updateRateHz=500000;
        fast.applyConfiguration(draft,"wms");check(idle() && reg(0x2048)==114 && reg(0x202c)==877192 && reg(0x313c)==16666666,"round-up divider and low-rate DDR fallback");
        draft=c;draft.dac[0].spiClockHz=20000000;draft.wms[0].updateRateHz=800000;
        fast.applyConfiguration(draft,"wms");check(idle() && reg(0x3040)==800000 && reg(0x303c)==20000000,"20 MHz fast serializer");
        fast.applyConfiguration(c,"wms");check(idle() && reg(0x2048)==113,"restore DDR");
        int writes=0;
        QObject::connect(&fast,&FpgaDeviceController::rawCommand,&app,[&](quint64,const QByteArray& bytes) {
            FpgaVlp1::StreamParser parser;
            for(const auto& f:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),size_t(bytes.size())))
                if(f.header.message==3 || f.header.message==5)++writes;
        });
        draft=c;draft.dac[1].spiClockHz=24600000;draft.wms[1].updateRateHz=1000000;fast.applyConfiguration(draft,"wms");
        draft=c;draft.dac[1].spiClockHz=22222222;fast.applyConfiguration(draft,"wms");
        draft=c;draft.wms[0].updateRateHz=884957;fast.applyConfiguration(draft,"wms");
        draft=c;draft.adcRateHz=1500000;fast.applyConfiguration(draft,"adc");
        draft=c;draft.adcExpectedPoints[0]=20000;fast.applyConfiguration(draft,"adc");
        draft=c;draft.dlia[0].outputRateHz=0;fast.applyConfiguration(draft,"dlia");
        draft=c;draft.dlia[0].outputRateHz=245099;fast.applyConfiguration(draft,"dlia");
        check(idle() && !writes,"unsupported rates, fixed points and builtin intermediate profiles rejected before writes");
        QSet<quint16> lanes;
        QObject::connect(&fast,&FpgaDeviceController::adcCycleReady,&app,[&](quint64,const FpgaWave::CompletedStream& wave){
            if(wave.complete && wave.rate==1960784 && (wave.totalPoints==19607 || wave.totalPoints==19608))lanes.insert(wave.source);
        });
        fast.setAcquisition(true,true,c);check(idle() && reg(0x3004)==1,"explicit linked simulator start");
        fast.setRawEnabled(true);check(waitFor([&]{return lanes.size()==2 && !fast.busy();},5000),"both full 100 Hz RAW cycles exceed 16384 points");
        fast.setAcquisition(false);check(idle() && reg(0x2004) && reg(0x3004),"sampling stop retains live WMS and DAC");
        writes=0;fast.applyConfiguration(c,"wms");check(idle() && !writes,"no DDR reinitialization on live outputs");
        fast.setAcquisition(true,true,c);check(idle() && reg(0x4104) && reg(0x5104),"linked restart reuses the applied DDR settings");
        fast.disconnectDevice();
        Ai8TemperatureControllerProtocol::LiveData live,parsed;live.sampleTicksValid=true;live.sampleTicks[4]=1234567890123;
        check(TelemetryCodec::parseAi8TemperatureControllerStatus(TelemetryCodec::serializeAi8TemperatureControllerStatus(live),parsed)
            && parsed.sampleTicksValid && parsed.sampleTicks==live.sampleTicks,"AI8 per-channel sample identities survive remote telemetry");
    }
    auto simulator=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::HistoricalExtensions);auto* transport=simulator.get();
    FpgaDeviceController controller(std::move(simulator));
    QVector<FpgaSensor::Reading> readings;
    TemperatureControllerData temperature;int temperatureUpdates=0;
    QVector<FpgaVlp1::Frame> commands;
    QObject::connect(&controller,&FpgaDeviceController::temperatureDataUpdated,&app,[&](const TemperatureControllerData& data){temperature=data;++temperatureUpdates;});
    QObject::connect(&controller,&FpgaDeviceController::rawCommand,&app,[&](quint64,const QByteArray& bytes) {
        FpgaVlp1::StreamParser parser;
        for(const auto& command:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),size_t(bytes.size())))commands.append(command);
    });
    QObject::connect(&controller,&FpgaDeviceController::measurementUpdated,&app,[&](const FpgaSensor::AdaptedMeasurements& m){readings.append(m.reading);});
    controller.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
    check(waitFor([&]{return controller.ready()&&!controller.busy();}),"new firmware handshake");
    check(controller.extensions()==0x3f,"GET_CAPABILITIES extension bits");
    const auto call=[&](const QJsonObject& request) {
        check(waitFor([&]{return !controller.busy();}),"extension waits for the current UART poll");
        static quint64 nextTicket=0;const auto ticket=QString::number(++nextTicket);
        auto operation=request;operation["ticket"]=ticket;
        bool finished=false;QJsonObject result;
        const auto observer=QObject::connect(&controller,&FpgaDeviceController::extensionCompleted,&app,[&](const QJsonObject& value){if(value.value("ticket").toString()==ticket){result=value;finished=true;}});
        controller.executeOperation(operation);
        check(waitFor([&]{return finished;}),"extension completed without hanging");QObject::disconnect(observer);
        return result;
    };
    const auto param=[&](int source,int action,int address,int count,const QByteArray& data=QByteArray{}) {
        return call(QJsonObject{{"op","instrument"},{"source",source},{"action",action},{"address",address},{"count",count},{"data",QString::fromLatin1(data.toBase64())}});
    };
    const auto writes=[&] {
        int count=0;for(const auto& command:commands)if(command.header.message==3)++count;return count;
    };
    const int beforeLegacy=writes();
    auto result=param(0x4a,2,0x1100,1,QByteArray::fromHex("0001"));
    check(!result.value("ok").toBool(),"legacy 6A instrument writes are rejected");
    result=call({{"op","device_temperature"},{"source",0x4a},{"celsius",26.12345}});
    check(!result.value("ok").toBool() && writes()==beforeLegacy,
        "legacy temperature requests send zero register writes");
    controller.setSensorEnabled(0x4a,true);
    check(waitFor([&]{return controller.temperatureConnected() && temperature.valid && std::isfinite(temperature.channels[0].measured_temperature_c) && std::isfinite(temperature.channels[1].measured_temperature_c);}),"both physical TEC103 instruments identify and deliver typed data");
    check(temperatureUpdates>0 && std::isfinite(temperature.channels[0].measured_temperature_c)
        && std::isfinite(temperature.channels[1].measured_temperature_c),"both GPIO channels survive typed temperature delivery");
    check(std::abs(temperature.channels[0].target_temperature_c-25.0)<1e-8
        && std::abs(temperature.channels[1].target_temperature_c-26.2)<1e-8,
        "two physical TC1 targets remain independent");
    bool legacyReading=false;for(const auto& reading:readings)legacyReading|=reading.source==0x4a;
    check(!legacyReading,"live GPIO temperatures do not fabricate legacy 6A measurement frames");
    check(!(controller.hardwareValues().value(0x6604)&1),"TEC103 GPIO connection does not enable AI8");
    check(waitFor([&]{return controller.busy();}),"native periodic polling owns the local controller");
    const int queuedCommandStart=commands.size();const QString queuedTicket=QStringLiteral("1000000");
    QJsonObject queuedReply;bool queuedFinished=false;
    const auto queuedObserver=QObject::connect(&controller,&FpgaDeviceController::extensionCompleted,&app,
        [&](const QJsonObject& response) {
            if(response.value("ticket").toString()==queuedTicket){queuedReply=response;queuedFinished=true;}
        });
    controller.executeOperation({{"op","uart_exchange"},{"channel",1},{"ticket",queuedTicket},
        {"data",QString::fromLatin1(QByteArray("TEC=?@").toBase64())},
        {"timeout_ms",1200},{"max_rx",2048},{"quiet_ms",30}});
    check(waitFor([&]{return queuedFinished;}),"local native request waits for the internal poll to yield");
    QObject::disconnect(queuedObserver);
    check(queuedReply.value("ok").toBool() && QByteArray::fromBase64(queuedReply.value("data").toString().toLatin1()).contains("TEC=103@"),
        "local request receives its own native identity response");
    QByteArray queuedTx;
    for(int i=queuedCommandStart;i<commands.size();++i) {
        const auto& command=commands[i];
        if(command.header.message==3 && command.payload.size()>=12
            && qFromLittleEndian<quint32>(command.payload.data())==0x6818)
            queuedTx.append(char(qFromLittleEndian<quint32>(command.payload.data()+8)));
    }
    check(queuedTx.count("TEC=?@")==1,"local deferred identity request reaches the physical UART exactly once");
    check(waitFor([&]{return !controller.busy();}),"temperature polling yields before AI8 action");
    controller.setSensorEnabled(0x46,true);check(waitFor([&]{return !controller.busy();}),"enable AI8");
    check(controller.hardwareValues().value(0x6668)==1,"AI8 enable applies and verifies eight-channel scanning by default");
    check(waitFor([&]{QSet<quint32> channels;for(const auto& r:readings)if(r.source==0x46 && r.schema==3 && r.ai8Channel)channels.insert(*r.ai8Channel);return channels.size()==8;}),"all 8 AI8 channels survive presentation coalescing");
    {
        FpgaSensor::FpgaSensorAdapter adapter;FpgaSensor::Reading first,second;
        for(const auto& r:readings)if(r.ai8Channel==1)first=r;else if(r.ai8Channel==2)second=r;
        adapter.accept(first);adapter.accept(second);second.ai8DeviceStatus=0;second.validity.deviceOnline=second.validity.measurement=false;
        const auto transient=adapter.accept(second);
        check(transient.ai8Live && std::isfinite(transient.ai8Live->measuredC[1]),"a single failed scan preserves the last PV");
        const auto failed=adapter.accept(second);
        check(failed.ai8Live && std::isfinite(failed.ai8Live->measuredC[0]) && std::isnan(failed.ai8Live->measuredC[1]),"failed scan channel invalidates only its own PV");
        auto malformed=first.rawPayload;qToLittleEndian<quint32>(9,malformed.data()+malformed.size()-4);
        check(!FpgaSensor::FpgaSensorDecoder::decode(malformed,0x46).validity.measurement,"out-of-range scan channel cannot become valid");
        FpgaSensor::Reading remote;const auto json=FpgaRemote::encodeSensor(first,100);
        check(FpgaRemote::parseSensor(json,remote) && remote.ai8Channel==first.ai8Channel,"schema 3 channel survives remote telemetry");
    }
    result=call({{"op","ai8_cache"},{"channel",8}});check(result.value("ok").toBool() && result.value("channel").toInt()==8 && (result.value("status").toInt()&3)==3,"AI8 cached channel quality is read back independently");
    result=param(0x46,2,7,1,QByteArray::fromHex("013b"));check(result.value("ok").toBool(),"AI8 channel 8 parameter write/readback");
    result=call({{"op","device_temperature"},{"source",0x46},{"channel",8},{"celsius",31.6}});
    check(result.value("ok").toBool(),"AI8 targeted setpoint while scanning");
    result=param(0x46,1,7,1);check(QByteArray::fromBase64(result.value("data").toString().toLatin1())==QByteArray::fromHex("013c"),"AI8 target channel remains channel 8");
    result=param(0x46,1,0,1);check(QByteArray::fromBase64(result.value("data").toString().toLatin1())==QByteArray::fromHex("0118"),"other AI8 channels are unchanged");
    Ai8TemperatureControllerProtocol::Selection selected;selected.channel=8;
    int readAttempts=0;
    auto page=readFpgaAi8Page([&](const QJsonObject& request) {
        if (request.value("address").toInt()==7 && ++readAttempts<=2)
            return QJsonObject{{"ok",false},{"retryable_read",true}};
        return call(request);
    },Ai8TemperatureControllerProtocol::Page::Channel,selected);
    check(readAttempts==3 && page.success && page.data.channel.setpointC==31.6,
        "AI8 parameter page recovers from two transient register read failures");
    {
        using namespace Ai8TemperatureControllerProtocol;
        int freshSvReads=0;
        const auto afterWrite=readFpgaAi8Page([&](const QJsonObject& request) {
            if (request.value("op")=="ai8_cache")
                return QJsonObject{{"ok",true},{"verified",true},{"status",3},{"pv_sp",280<<16},
                                   {"sv_op",280<<16},{"alarm_control_host",0}};
            if (request.value("address").toInt()==0x487) ++freshSvReads;
            return call(request);
        },Page::Channel,selected);
        check(afterWrite.success && freshSvReads==1 && afterWrite.data.channel.displayedSetpointC==31.6,
              "a stale SP snapshot forces live SV readback for the same channel");
        PageData change;
        change.selection.channel=5;
        change.writeFields=writeFieldBit(WriteField::WorkMode);
        change.channel.workMode=1;
        int verifyDiagnostics=0;
        const auto observer=QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,&app,
            [&](const LogRecord& record) {
                if (record.fields.value("write_verify").toBool() && record.level==LogLevel::Info &&
                    record.fields.value("address").toInt()==0x304) ++verifyDiagnostics;
            });
        for (const QString fault : {"ai8_verify_timeout", "ai8_verify_crc", "ai8_verify_frame",
                                    "parameter_timeout", "parameter_mismatch"}) {
            int issued=0, reads=0;
            transport->injectFault(fault);
            const auto reply=writeFpgaAi8Page([&](const QJsonObject& request) {
                if (request.value("action").toInt()==2) ++issued;
                else if (++reads==1) check(request.value("action").toInt()==1 && request.value("address").toInt()==0x304,
                    "first recovery request reads the written register directly");
                return call(request);
            },change);
            check(issued==1,"AI8 verification never repeats the auto-tune command");
            if (fault.startsWith("ai8_verify_"))
                check(reply.success && reads>0 && reply.data.channel.workMode==1,"AI8 read-only verification recovers");
            else
                check(!reply.success && reads==0 && reply.message.contains("CH5 At [0x0304]"),
                    "write acknowledgement timeout and explicit mismatch are terminal");
        }
        QObject::disconnect(observer);
        check(verifyDiagnostics==3,"each transient write verification is logged as a diagnostic");
        for (bool mismatch : {true,false}) {
            int writesIssued=0, reads=0;
            const auto reply=writeFpgaAi8Page([&](const QJsonObject& request) {
                if (request.value("action").toInt()==2) {
                    ++writesIssued;
                    return QJsonObject{{"ok",false},{"retryable_verify",true},{"detail","0x00020052"}};
                }
                ++reads;
                if (mismatch) return QJsonObject{{"ok",true},{"verified",true},{"data","AAA="}};
                return QJsonObject{{"ok",false},{"retryable_read",true},{"detail","CRC"}};
            },change);
            check(!reply.success && writesIssued==1 && reads==(mismatch?1:4) && reply.message.contains("0x00020052") &&
                  reply.message.contains(mismatch?QStringLiteral("补读原始值=0"):QStringLiteral("CRC")),
                  "mismatch or exhausted reads retain the original write context");
        }
    }
    const auto snapshot=sendFpgaTemperatureCommand(call,CommandId::QueryDeviceStatus,{});
    check(snapshot.status==LocalTemperatureCommandStatus::Confirmed && snapshot.latestData.valid,"TEC103 full query uses native GPIO protocol");
    check(std::isfinite(snapshot.latestData.channels[0].target_temperature_c)
        && std::isfinite(snapshot.latestData.channels[1].target_temperature_c),"status query reads both physical internal TC1 channels");
    auto signedOutput=snapshot.latestData;signedOutput.channels[1].output_percent=-18.0;
    TemperatureControllerData remoteTemperature;
    check(TelemetryCodec::parseTemperatureControllerStatus(TelemetryCodec::serializeTemperatureControllerStatus(signedOutput),remoteTemperature)
        && remoteTemperature.channels[1].output_percent==-18.0,"typed remote temperature telemetry preserves signed output");
    TemperatureControllerCommand secondChannel;secondChannel.channel=2;
    const auto dualSnapshot=sendFpgaTemperatureCommand(call,CommandId::QueryDeviceStatus,secondChannel);
    check(dualSnapshot.status==LocalTemperatureCommandStatus::Confirmed
        && std::isfinite(dualSnapshot.latestData.channels[0].target_temperature_c)
        && std::isfinite(dualSnapshot.latestData.channels[1].target_temperature_c),"status query preserves both physical channels for either UI selection");
    check(waitFor([&]{return !controller.busy();}),"temperature polling yields before EPSILON action");
    controller.setSensorEnabled(0x42,true);check(waitFor([&]{return !controller.busy();}),"enable EPSILON");
    check(!call({{"op","epsilon_mailbox"},{"kind",5},{"data","eQ0K"}}).value("ok").toBool(),"legacy firmware rejects raw mailbox");
    bool paused=false;int warnings=0;
    const auto pauseObserver=QObject::connect(&controller,&FpgaDeviceController::epsilonConfigurationPaused,&app,[&](bool active){paused=active;});
    const auto warningObserver=QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,&app,[&](const LogRecord& r){
        if(r.fields.value("message_id").toUInt()==0x1402 && r.fields.value("source_id").toUInt()==0x42) ++warnings;
    });
    auto* session=controller.findChild<FpgaDeviceSession*>();
    const auto fault=[&](quint32 mask){
        QByteArray payload(32,0);payload[0]=1;payload[4]=0x62;payload[8]=payload[12]=char(mask);
        emit session->frameReceived(0x11,910,0x42,0x1402,100000000000ULL,1,payload);
    };
    QVector<QVariantMap> traces;
    const auto traceObserver=QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,&app,
        [&](const LogRecord& record) {
            if(record.fields.value("event")=="epsilon_mailbox_trace") traces.append(record.fields);
        });
    const auto mailbox=[&](int kind,const QByteArray& data,int target=0) {
        bool started = false;
        const auto observer = QObject::connect(&controller, &FpgaDeviceController::connectionChanged, &app,
            [&](bool, bool busy, const QString&, bool forwardingRtcm) {
                if (busy) started = true;
                check(forwardingRtcm == (busy && kind == 1), "only active RTCM transfers carry the forwarding flag");
            });
        auto reply = call(QJsonObject{{"op","epsilon_mailbox"},{"kind",kind},{"target",target},{"data",QString::fromLatin1(data.toBase64())}});
        QObject::disconnect(observer);
        check(started, "mailbox keeps the controller busy during transfer");
        return reply;
    };
    controller.executeOperation({{"op","time"},{"action",1},{"value",1}});
    check(waitFor([&]{return !controller.busy() && (controller.hardwareValues().value(0x1060)&15)==15;},17000),
          "simulated PPS + FDILink auto-anchor and read back UTC without a manual command");
    fault(1);check(warnings==1,"timeout outside a confirmed pause remains visible");
    const auto pauseTimeout=[&] {
        check(paused,"acknowledged configuration pauses navigation");
        QElapsedTimer delay;delay.start();waitFor([&]{return delay.elapsed()>2150;});
        fault(1);
    };
    result=mailbox(0,"#fconfig\r\n");pauseTimeout();
    check(warnings==1,"expected navigation silence does not raise an immediate timeout");
    fault(3);check(warnings==2,"mixed errors are never suppressed");
    transport->injectFault("epsilon_exit_stream");result=mailbox(0,"#fdeconfig\r\n");
    check(!paused && warnings==2,"stream recovery retires the deferred timeout");
    readings.clear();
    check(waitFor([&]{for(const auto& reading:readings)if(reading.source==0x42)return true;return false;}),"navigation resumes");
    result=mailbox(0,"#fconfig\r\n");pauseTimeout();check(result.value("ok").toBool() && !result.value("verified").toBool(),"mailbox transport completion is not device verification");
    transport->injectFault("epsilon_error");result=mailbox(0,"#fparam get GNSS_L_IMU_ANT1_X\r\n");
    check(result.value("ok").toBool() && QByteArray::fromBase64(result.value("data").toString().toLatin1()).contains("ERROR"),"device ASCII error preserved through transport");
    transport->injectFault("epsilon_exit_timeout");result=mailbox(0,"#fdeconfig\r\n");
    check(!result.value("ok").toBool() && result.value("detail").toString().contains("0x00020001"),
          "a full mailbox without new valid navigation frames cannot confirm exit");
    check(!paused && warnings==3,"failed exit releases the real timeout");
    QObject::disconnect(pauseObserver);QObject::disconnect(warningObserver);
    transport->injectFault("epsilon_error");result=mailbox(0,"#fdeconfig\r\n");
    check(!result.value("exit_retried").toBool() && !result.value("navigation_resumed").toBool() &&
          QByteArray::fromBase64(result.value("data").toString().toLatin1()).contains("*#ERROR"),
          "an explicit exit rejection is preserved without retry");
    const auto rejected=traces.value(traces.size()-1);
    check(rejected.value("command")=="#fdeconfig" && rejected.value("tx_hex")=="23666465636f6e6669670d0a" &&
          rejected.value("rx_hex")=="2a234552524f520d0a" && rejected.value("tx_delta")==12 &&
          rejected.value("rx_bytes")==9 && rejected.value("status")==0x20000 &&
          rejected.value("reply")=="error" && rejected.contains("elapsed_ms") && rejected.contains("ticket"),
          "EPSILON trace separates successful transport from device error and preserves CRLF");
    transport->injectFault("epsilon_exit_silent");result=mailbox(0,"#fdeconfig\r\n");
    check(result.value("ok").toBool() && result.value("exit_retried").toBool() &&
          QByteArray::fromBase64(result.value("data").toString().toLatin1()).trimmed()=="*#OK",
          "one silent exit recovers with a single exit-only retry");
    const auto first=traces.value(traces.size()-2),second=traces.value(traces.size()-1);
    check(first.value("attempt")==1 && first.value("outcome")=="retry" && second.value("attempt")==2 &&
          second.value("ticket")==first.value("ticket") && second.value("reply")=="ok",
          "both attempts retain separate EPSILON diagnostics with a common ticket");
    mailbox(0,"#fconfig\r\n");
    transport->injectFault("epsilon_exit_twice");result=mailbox(0,"#fdeconfig\r\n");
    check(!result.value("ok").toBool() && result.value("exit_retried").toBool(),
          "two silent exits stop without claiming recovery or a third attempt");
    transport->injectFault("epsilon_exit_short");result=mailbox(0,"#fdeconfig\r\n");
    check(result.value("ok").toBool() && result.value("navigation_resumed").toBool() &&
          !result.value("exit_retried").toBool(),"fresh frames confirm exit before the mailbox fills");
    mailbox(0,"#fconfig\r\n");
    transport->injectFault("epsilon_exit_overflow");result=mailbox(0,"#fdeconfig\r\n");
    check(result.value("ok").toBool() && result.value("navigation_resumed").toBool() &&
          result.value("status").toInt()==0x20002,"fresh frames confirm exit after RX overflow");
    mailbox(0,"#fconfig\r\n");
    transport->injectFault("epsilon_exit_stream");result=mailbox(0,"#fdeconfig\r\n");
    check(result.value("ok").toBool() && result.value("navigation_resumed").toBool() &&
          result.value("status").toInt()==0x20001 && !result.value("verified").toBool(),
          "resumed navigation confirms exit without claiming an ASCII acknowledgement");
    Ground::EpsilonDeviceOperation operation;operation.exchange=[&](const std::string& command,int) {
        const auto r=mailbox(0,QByteArray::fromStdString(command));return QByteArray::fromBase64(r.value("data").toString().toLatin1()).toStdString();
    };
    EpsilonSettingsOperation settings;settings.group=EpsilonSettingsGroup::Installation;settings.values={{"GNSS_L_IMU_ANT1_X",1.25}};
    auto epsilon=Ground::EpsilonConfigurationService::applySettings(operation,settings,{});
    check(epsilon.succeeded() && epsilon.settings_snapshot.readback_verified,"EPSILON existing setting parser verifies actual mailbox readback");
    epsilon=Ground::EpsilonConfigurationService::configurePacketRates(operation,50,50,{{0x40,50},{0x5a,10}},QString(),{});
    check(epsilon.succeeded() && epsilon.settings_snapshot.readback_verified && epsilon.settings_snapshot.restart_required,"EPSILON packet rates preserve command case and verify the actual fmsg list");
    mailbox(0,"#fconfig\r\n");
    mailbox(0,"#fdgnss get RTCM_TYPE\r\n");
    const auto hidden=traces.value(traces.size()-1);
    check(hidden.value("redacted").toBool() && !hidden.contains("rx_hex") && !hidden.contains("rx_text") &&
          !hidden.contains("tx_hex") && hidden.value("command")=="#fdgnss", "DGNSS diagnostics omit command arguments and response contents");
    mailbox(0,"#fdeconfig\r\n");
    const auto beforeRtcm=traces.size();
    const auto frame=rtcm(1023);check(FpgaExtensions::rtcmFrame(frame),"maximum RTCM3 CRC24Q fixture");
    result=mailbox(1,frame);check(result.value("ok").toBool() && result.value("rtcm_bytes").toInt()==1029,"RTCM whole frame mailbox with FDILink fragmentation");
    auto invalid=frame;invalid[9]^=1;check(!FpgaRemote::validateControl({{"op","epsilon_mailbox"},{"kind",1},{"data",QString::fromLatin1(invalid.toBase64())}}),"invalid RTCM rejected before writes");
    result=mailbox(1,frame,1);check(result.value("ok").toBool() && result.value("rtcm_bytes").toInt()==2058,"external RS422 target accepts raw full RTCM");
    check(traces.size()==beforeRtcm,"RTCM does not flood the ASCII command trace");
    QObject::disconnect(traceObserver);
    result=call({{"op","dlia_cutoff"},{"channel",0},{"hz",250}});check(result.value("ok").toBool() && controller.hardwareValues().value(0x505c)==250,"DLIA cutoff shadow and active readback");
    check(!FpgaRemote::validateControl({{"op","dlia_cutoff"},{"channel",0},{"hz",123}}),"unsupported cutoff rejected");
    result=param(0x4a,3,0,1,QByteArray::fromHex("0001"));check(!result.value("ok").toBool(),"unsupported factory reset is rejected");
    check(controller.temperatureConnected() && controller.hardwareValues().value(0x6804)==1
        && controller.hardwareValues().value(0x6904)==1,"rejected factory reset preserves GPIO temperature polling");
    for(const auto& command:commands)if(command.header.message==3 && command.payload.size()>=8) {
        const auto address=qFromLittleEndian<quint32>(command.payload.data());
        check(address<0x6a00 || address>=0x6b00,"field integration never writes the legacy 6A page");
    }
    controller.disconnectDevice();
    {
        auto scanSimulator=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::Hcd2Ai8Scan);
        auto* scanTransport=scanSimulator.get();check(scanTransport->open(),"scan-only HCD2 fixture opens");
        FpgaVlp1::StreamParser parser;quint32 sequence=10000;
        const auto wireExchange=[&](const std::vector<std::uint8_t>& request) {
            const auto expected=qFromLittleEndian<quint32>(request.data()+12);
            scanTransport->write(QByteArray(reinterpret_cast<const char*>(request.data()),qsizetype(request.size())));
            std::vector<std::uint8_t> payload;bool received=false;
            check(waitFor([&] {QByteArray part;scanTransport->read(part,16384);
                for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(part.constData()),part.size()))
                    if(frame.header.frameType==FpgaVlp1::FrameType::Response&&frame.header.sequence==expected){payload=frame.payload;received=true;}
                return received;}),"scan-only register request completes");
            return payload;
        };
        const auto wireWord=[&](const std::vector<std::uint8_t>& payload,int offset=0) {
            check(payload.size()>=std::size_t(offset+4),"scan-only response has a complete word");
            return payload.size()>=std::size_t(offset+4)?qFromLittleEndian<quint32>(payload.data()+offset):0u;
        };
        check(wireWord(wireExchange(FpgaVlp1::buildGetCapabilities(++sequence)),24)==0x2b,
            "scan-only firmware adds only AI8 scan to the HCD2 capability word");
        check(wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x66fc,1)),12)==0x0b,
            "scan-only cache features exclude generic parameter transactions");
        check(wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x6684,1)))==5 &&
            wireWord(wireExchange(FpgaVlp1::buildWriteReg(++sequence,0x6680,{1})))==5 &&
            wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x6a84,1)))==5,
            "scan-only firmware does not expose withdrawn AI8 or RD105 parameter registers");
        check(wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x66b8,2)),12)==0 &&
            wireWord(wireExchange(FpgaVlp1::buildWriteReg(++sequence,0x66b8,{1})))==6,
            "new per-channel counters start at zero and are read-only");
        scanTransport->close();
        FpgaDeviceController scanController(std::move(scanSimulator));
        QVector<FpgaSensor::Reading> scanReadings;
        QObject::connect(&scanController,&FpgaDeviceController::measurementUpdated,&app,
            [&](const FpgaSensor::AdaptedMeasurements& m){scanReadings.append(m.reading);});
        scanController.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return scanController.ready()&&!scanController.busy();}),"scan-only HCD2 handshake succeeds");
        check(scanController.extensions()==0x2b && scanController.hardwareValues().value(0x6800)==0x00480100 &&
            !scanController.hardwareValues().contains(0x6684) && !scanController.hardwareValues().contains(0x6a84),
            "scan capability keeps LC identification and avoids unsupported parameter reads");
        const auto scanCall=[&](const QJsonObject& request) {
            check(waitFor([&]{return !scanController.busy();}),"scan-only operation waits for the current poll");
            static quint64 nextTicket=0;const auto ticket=QString::number(++nextTicket);
            auto operation=request;operation["ticket"]=ticket;
            bool finished=false;QJsonObject response;
            const auto observer=QObject::connect(&scanController,&FpgaDeviceController::extensionCompleted,&app,
                [&](const QJsonObject& value){if(value.value("ticket").toString()==ticket){response=value;finished=true;}});
            scanController.executeOperation(operation);check(waitFor([&]{return finished;}),"scan-only operation completes");
            QObject::disconnect(observer);return response;
        };
        scanController.setSensorEnabled(0x46,true);
        check(waitFor([&]{return !scanController.busy();}) && scanController.hardwareValues().value(0x6668)==1,
            "0x2b firmware configures eight-channel scanning without legacy parameter capabilities");
        check(waitFor([&]{QSet<quint32> channels;for(const auto& r:scanReadings)
            if(r.source==0x46&&r.schema==3&&r.ai8Channel&&r.ai8SampleCounter.value_or(0)>0)channels.insert(*r.ai8Channel);
            return channels.size()==8;}),"scan-only firmware delivers all eight channel-tagged snapshots with counters");
        check(!scanCall({{"op","instrument"},{"source",0x46},{"action",1},{"address",0},{"count",1},{"data",""}}).value("ok").toBool() &&
            !scanCall({{"op","instrument"},{"source",0x4a},{"action",1},{"address",0x1000},{"count",1},{"data",""}}).value("ok").toBool(),
            "scan-only controller rejects withdrawn AI8 parameter transactions and the legacy 6A path");
        const auto targeted=scanCall({{"op","device_temperature"},{"source",0x46},{"channel",8},{"celsius",31.6}});
        check(targeted.value("ok").toBool() && targeted.value("verified").toBool(),
            "scan-only capability permits the existing targeted setpoint with independent confirmation");
        check(waitFor([&]{for(const auto& r:scanReadings)
            if(r.ai8Channel==8 && r.ai8SpRaw==316)return true;return false;}),"targeted scan-channel setpoint appears in its own snapshot");
        const auto cache=scanCall({{"op","ai8_cache"},{"channel",8}});
        check(cache.value("ok").toBool() && (cache.value("status").toInt()&3)==3 &&
            (quint32(cache.value("pv_sp").toDouble())>>16)==316,
            "scan-only cached channel preserves its quality and targeted setpoint");
        scanController.setSensorEnabled(0x46,false);check(waitFor([&]{return !scanController.busy();}),"scan-only channel disables");
        scanController.connectSensor({{"op","sensor"},{"source",0x4a},{"enabled",true}});
        check(waitFor([&]{return scanController.temperatureConnected();}),
            "0x2b firmware supports TEC103 through raw LC bridges without the legacy RD105 capability");
        scanController.disconnectDevice();
        check(scanTransport->open(),"scan-only transport reopens for retained diagnostic counters");
        parser=FpgaVlp1::StreamParser{};
        check(wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x66b8,2)),12)>0 &&
            wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x66bc,1)),12)==0,
            "disabling and reconnecting retain per-channel success and failure counters");
        std::vector<std::uint8_t> resetPayload(8,0);
        check(wireWord(wireExchange(FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command,++sequence,0x46,8,resetPayload)))==0 &&
            wireWord(wireExchange(FpgaVlp1::buildReadReg(++sequence,0x66b8,2)),12)==0,
            "AI8 module reset clears the new cached counters");
        scanTransport->close();
    }
    {
        FpgaDeviceController production(makeFpgaUsbSimulator());
        TemperatureControllerData productionData;
        QObject::connect(&production,&FpgaDeviceController::temperatureDataUpdated,&app,
            [&](const TemperatureControllerData& value){productionData=value;});
        production.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return production.ready()&&!production.busy();}),"production profile handshakes");
        check(production.extensions()==0x3b && production.hardwareValues().value(0x6a00)==0x004a0103
            && production.hardwareValues().value(0x6800)==0x00480100 && production.hardwareValues().value(0x6900)==0x00490100,
            "legacy 6A and raw LC bridges retain their distinct FPGA identities");
        const auto relayCall=[&](const QJsonObject& request) {
            check(waitFor([&]{return !production.busy();}),"production operation waits for the current GPIO poll");
            static quint64 nextTicket=0;const auto ticket=QString::number(++nextTicket);
            auto operation=request;operation["ticket"]=ticket;
            bool done=false;QJsonObject reply;
            const auto observer=QObject::connect(&production,&FpgaDeviceController::extensionCompleted,&app,
                [&](const QJsonObject& value){if(value.value("ticket").toString()==ticket){reply=value;done=true;}});
            production.executeOperation(operation);check(waitFor([&]{return done;}),"production transaction finishes");
            QObject::disconnect(observer);return reply;
        };
        production.connectSensor({{"op","sensor"},{"source",0x4a},{"enabled",true}});
        check(waitFor([&]{return production.temperatureConnected() && productionData.valid && std::isfinite(productionData.channels[0].measured_temperature_c) && std::isfinite(productionData.channels[1].measured_temperature_c);}),
            "production GPIO connection identifies both independent TEC103 instruments");
        check(production.hardwareValues().value(0x6804)==1 && production.hardwareValues().value(0x6904)==1
            && production.hardwareValues().value(0x6810)==38400 && production.hardwareValues().value(0x6910)==38400
            && production.hardwareValues().value(0x6a04)==0,"GPIO connection enables only the two native UART bridges");
        TemperatureControllerCommand target;target.channel=2;target.target_temperature_c=-12.34567;
        auto command=sendFpgaTemperatureCommand(relayCall,CommandId::SetTemperatureTarget,target);
        check(command.status==LocalTemperatureCommandStatus::Confirmed,"TEC103 physical channel two negative setpoint is verified");
        TemperatureControllerCommand query;query.channel=2;
        const auto full=sendFpgaTemperatureCommand(relayCall,CommandId::QueryDeviceStatus,query);
        check(full.status==LocalTemperatureCommandStatus::Confirmed && std::abs(full.latestData.channels[1].target_temperature_c+12.34567)<1e-8
            && std::abs(full.latestData.channels[0].target_temperature_c-25.0)<1e-8
            && full.latestData.device_address==1 && full.latestData.rs485_baud_index==-1,
            "TEC103 query preserves both physical TC1 channels and does not invent shared RS485 settings");
        int forbiddenCalls=0;
        const auto forbidden=[&](const QJsonObject&){++forbiddenCalls;return QJsonObject{};};
        for(auto id:{CommandId::SetTemperatureDeviceAddress,CommandId::SetTemperatureRs485Baud,CommandId::RestoreTemperatureFactoryDefaults})
            check(sendFpgaTemperatureCommand(forbidden,id,{}).status==LocalTemperatureCommandStatus::Rejected,
                "unsupported GPIO communication maintenance is rejected before transport");
        check(forbiddenCalls==0,"TEC103 maintenance never sends a destructive transaction");
        production.disconnectDevice();
    }
    auto old=makeFpgaUsbSimulator(nullptr,FpgaSimulatorStartup::Idle,FpgaSimulatorFirmware::CurrentHcd2);old->injectFault("legacy_extensions");FpgaDeviceController legacy(std::move(old));
    legacy.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
    check(waitFor([&]{return legacy.ready()&&!legacy.busy();}),"legacy extension word remains compatible");
    check(legacy.hardwareValues().value(0x6800)==0x00480100 && !legacy.hardwareValues().contains(0x6a84)
        && !legacy.hardwareValues().contains(0x5058),"reduced extension capabilities retain read-only LC identification without accessing RD105 parameters or DLIA cutoff registers");
    legacy.disconnectDevice();
    {
        auto partialSimulator=makeFpgaUsbSimulator();auto* partialTransport=partialSimulator.get();
        FpgaDeviceController partial(std::move(partialSimulator));TemperatureControllerData partialData;
        QString partialDetail;QVector<LogRecord> partialLogs;
        QObject::connect(&partial,&FpgaDeviceController::temperatureDataUpdated,&app,
            [&](const TemperatureControllerData& value){partialData=value;});
        QObject::connect(&partial,&FpgaDeviceController::temperatureConnectionChanged,&app,
            [&](bool,const QString& detail){partialDetail=detail;});
        QObject::connect(&partial,&FpgaDeviceController::logRecordGenerated,&app,
            [&](const LogRecord& value){partialLogs.append(value);});
        partial.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return partial.ready()&&!partial.busy();}),"partial-wiring fixture connects");
        partialTransport->injectFault("tec103_lc1_disconnected");
        partial.connectSensor({{"op","sensor"},{"source",0x4a},{"enabled",true}});
        check(waitFor([&]{return partial.temperatureConnected() && partialData.valid
            && std::isfinite(partialData.channels[0].measured_temperature_c)
            && std::isnan(partialData.channels[1].measured_temperature_c);}),
            "one connected TEC103 remains usable while the second signal wire is absent");
        check(waitFor([&] {bool partialSucceeded=false;for(const auto& record:partialLogs)
            partialSucceeded|=record.fields.value("reason_code")=="TEC103_PARTIAL_CONNECTION"
                && record.fields.value("result")=="succeeded";
        return partialSucceeded;}),"the available instrument completes the connection with an explicit partial result");
        check(partialDetail.contains(QStringLiteral("LC0：已连接 TEC103"))
            && partialDetail.contains(QStringLiteral("LC1：通信无有效应答，输出状态未知"))
            && partialData.device_address==-1 && partialData.controller_mode==-1 && partialData.overtemp_output_mode==-1,
            "partial connection keeps the unresponsive port's output and shared metadata unknown while polling");
        partialTransport->injectFault("tec103_lc1_reconnected");
        check(waitFor([&]{return partial.temperatureConnected() && partialData.valid
            &&std::isfinite(partialData.channels[1].measured_temperature_c)
            &&partialDetail.contains(QStringLiteral("双 TEC103 已连接"));}),
            "reconnecting the missing signal restores both ports without reopening the available instrument");
        check(partialData.device_address==1 && partialData.controller_mode==0,
            "shared metadata becomes known only after both instruments reply consistently");
        partial.disconnectDevice();
    }
    {
        auto motorSimulator=makeFpgaUsbSimulator();auto* motorTransport=motorSimulator.get();
        FpgaDeviceController motorController(std::move(motorSimulator));QObject receiver;
        QByteArray tx;int heartbeats=0;bool queryFailed=false;
        QObject::connect(&motorController,&FpgaDeviceController::rawCommand,&receiver,[&](quint64,const QByteArray& bytes) {
            FpgaVlp1::StreamParser parser;
            for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),size_t(bytes.size()))) {
                if(frame.header.message==12 && frame.header.source==0x47 && frame.payload.size()>=8
                    &&qFromLittleEndian<quint32>(frame.payload.data())==5)++heartbeats;
                if(frame.header.message==3 && frame.payload.size()>=12
                    &&qFromLittleEndian<quint32>(frame.payload.data())==0x6818)
                    tx.append(char(qFromLittleEndian<quint32>(frame.payload.data()+8)));
            }
        });
        QObject::connect(&motorController,&FpgaDeviceController::extensionCompleted,&receiver,[&](const QJsonObject& result) {
            if(result.value("ticket").toString()=="1")queryFailed=!result.value("ok").toBool();
        });
        motorController.connectDevice({},"simulator",FpgaDeviceController::ConnectMode::PreserveRunningModules);
        check(waitFor([&]{return motorController.ready()&&!motorController.busy();}),"motor isolation fixture connects");
        const auto operate=[&](const QJsonObject& request) {
            check(waitFor([&]{return !motorController.busy();}),"motor fixture waits before its next action");
            motorController.executeOperation(request);
            check(waitFor([&]{return !motorController.busy();}),"motor fixture action completes");
        };
        operate({{"op","motor"},{"action",4},{"value",1}});
        // Configure via the same public sensor path; keep a real owner heartbeat
        // flowing while the independently identified instrument stops replying.
        QTimer heartbeat;heartbeat.setInterval(50);
        QObject::connect(&heartbeat,&QTimer::timeout,&receiver,[&] {
            motorController.executeOperation({{"op","motor_heartbeat"}});
        });heartbeat.start();
        motorController.connectSensor({{"op","sensor"},{"source",0x4a},{"enabled",true}});
        check(waitFor([&]{return motorController.temperatureConnected();}),"motor fixture identifies both TEC103 instruments");
        check(waitFor([&]{return !motorController.busy();}),"motor fixture obtains a UART transaction slot");
        const int beforeTimeout=heartbeats;tx.clear();motorTransport->injectFault("tec103_timeout");
        motorController.executeOperation({{"op","uart_exchange"},{"channel",1},{"ticket","1"},
            {"data",QString::fromLatin1(QByteArray("TEC=?@").toBase64())},
            {"timeout_ms",200},{"max_rx",2048},{"quiet_ms",20}});
        check(waitFor([&]{return queryFailed;}),"a nonresponding TEC103 query fails without retry");
        const int afterTimeout=heartbeats;
        check(waitFor([&]{return heartbeats>afterTimeout+2;}),"owner heartbeats continue after a device-level UART timeout");
        check(heartbeats>beforeTimeout && tx.count("TEC=?@")==1,"UART timeout neither revokes motor ownership nor retransmits the instrument query");
        operate({{"op","motor"},{"action",4},{"value",0}});heartbeat.stop();motorController.disconnectDevice();
    }
    std::cout<<"FPGA extension failures: "<<errors<<std::endl;return errors?1:0;
}
