#include "FpgaDeviceController.h"
#include "ppk/ObservationStore.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QPointer>
#include <QTemporaryDir>
#include <QFile>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>

using namespace VaporView;
using namespace VaporView::Ground::Devices;
namespace {
void require(bool ok,const char *message) { if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);} }
void append16(std::vector<std::uint8_t>& b,quint16 v){b.push_back(v&255);b.push_back(v>>8);}
void append32(std::vector<std::uint8_t>& b,quint32 v){for(int i=0;i<4;++i)b.push_back((v>>(i*8))&255);}
quint32 word(const std::vector<std::uint8_t>& b,int i){require(i+4<=int(b.size()),"complete command payload");return qFromLittleEndian<quint32>(b.data()+i);}
quint16 half(const std::vector<std::uint8_t>& b,int i){require(i+2<=int(b.size()),"complete command count");return qFromLittleEndian<quint16>(b.data()+i);}
void waitUntil(const std::function<bool()>& done,const char *message,int timeout=12000){
    QElapsedTimer clock;clock.start();while(!done()&&clock.elapsed()<timeout){QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}require(done(),message);
}
struct Command { quint16 message=0,source=0;quint32 address=0,value=0;quint16 count=0; };
// Model the documented readable register map, including sparse system and
// stream pages. Unmapped addresses and the write-only watchdog are rejected.
bool readable(quint32 address){
    if(address%4)return false;
    if(address<=0x10||(address>=0x20&&address<=0x40)||(address>=0x48&&address<=0x50)||(address>=0x110&&address<=0x118))return true;
    if(address>=0x1000&&address<=0x1068)return true;
    const auto base=address&~255u,offset=address&255;
    if(base==0x2000||base==0x2100)return offset<=0x48;
    if(base==0x3000||base==0x3100)return offset<=0x44;
    if(base==0x4000||base==0x4100)return offset<=0x3c;
    if(base==0x5000||base==0x5100)return offset<=0x54;
    if(base==0x6000)return offset<=0x38;
    if(base==0x6200||base==0x6400)return offset<=0x3c;
    if(base==0x6300)return offset<=0x40;
    if(base==0x6500)return offset<=0x10 || offset==0x1c || offset==0x20 || (offset>=0x28 && offset<=0x40) || offset==0x48 || offset==0x5c;
    if(base==0x6600)return offset<=0x64;
    if(base==0x6100)return offset<=0x5c;
    if(base==0x6700)return offset<=0x48;
    if(base==0x6800||base==0x6900)return offset<=0x14||(offset>=0x20&&offset<=0x3c);
    if(base==0x7000)return offset<=12||offset==0x10||offset==0x14||offset==0x18||offset==0x34||(offset>=0x1c&&offset<=0x30)||(offset>=0x38&&offset<=0x5c);
    if(base==0x8000)return offset<=0x3c;
    return false;
}
class ScriptedTransport final : public FpgaUsbTransport {
public:
    bool opened=false,closed=false,strict=true;
    bool holdResponses=false;
    bool rangeStartTimeout=false,rangeStopFailure=false;
    quint64 responseTick=0;
    quint32 failWriteAddress=0xffffffff;
    quint32 failWriteValue=0xffffffff;
    quint32 rejectMotorAction=0xffffffff,rejectMotorStatus=11;
    bool dropMotorHeartbeatResponse=false;
    bool failTemperature=false,confirmTemperature=true;
    quint32 ignoreWriteAddress=0xffffffff;
    QMap<quint32,quint32> regs;
    QMap<quint32,int> pendingReads;
    QVector<Command> commands;
    QByteArray incoming;
    ScriptedTransport(){
        regs={{0x4000,0x00200101},{0x4100,0x00210101},{0x4018,0x00011800},{0x4118,0x00011800},
            {0x5000,0x00300101},{0x5100,0x00310101},{0x5024,0x00040101},{0x5124,0x00040101},{0x6600,0x00460200},{0x6500,0x00450200},
            {0x4010,1000000},{0x4014,1000000},{0x4114,1000000},{0x504c,10000},{0x514c,10000},
            {0x5050,100},{0x5150,100},{0x6614,1},{0x661c,1},{0x662c,1000},
            {0x6010,4800},{0x6018,500},{0x6210,460800},{0x6510,115200},{0x6314,250},{0x6414,2000}};
        regs[0x8004]=1;regs[0x8014]=1;regs[0x7004]=1;regs[0x2c]=regs[0x30]=0xffffffff;
        regs[0]=0x00010101;
        regs[0x7000]=0x00500102;regs[0x701c]=9;regs[0x802c]=7;regs[0x8034]=3;
        regs[0x6100]=0x00410106;regs[0x614c]=0x48434432;regs[0x6110]=19200;regs[0x6114]=99;regs[0x6118]=0;
        regs[0x1000]=0x00020200;regs[0x6700]=0x00470200;regs[0x6730]=4;regs[0x6744]=2000;
        regs[0x6800]=0x00480100;regs[0x6900]=0x00490100;
        for(quint32 b:{0x2000u,0x2100u,0x3000u,0x3100u,0x4000u,0x4100u,0x5000u,0x5100u})regs[b+8]=2;
    }
    bool open(const QString&) override {opened=true;closed=false;return true;}
    void close() override {opened=false;closed=true;incoming.clear();}
    bool isOpen() const override{return opened;}
    qint64 read(QByteArray& out,qint64 max) override{if(holdResponses)return 0;const auto n=qMin<qint64>(max,incoming.size());out=incoming.left(n);incoming.remove(0,n);return n;}
    FpgaUsbDiagnostic diagnostic() const override{return {};}
    qint64 write(const QByteArray& bytes) override {
        FpgaVlp1::StreamParser parser;const auto frames=parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size());
        require(frames.size()==1,"exactly one valid VLP command per mock write");const auto &f=frames.front();
        require(f.header.frameType==FpgaVlp1::FrameType::Command,"only commands sent to hardware");
        Command command;command.message=f.header.message;command.source=f.header.source;
        if(command.message==2||command.message==3){command.address=word(f.payload,0);command.count=half(f.payload,4);if(command.message==3)command.value=word(f.payload,8);}
        else if(command.message==0xb||command.message==0xc){command.address=word(f.payload,0);command.value=word(f.payload,4);}
        commands.append(command);
        quint32 status=0;
        if(command.message==2&&strict){for(int i=0;i<command.count;++i)if(!readable(command.address+4*i)
            && !(regs.value(0x54)==0x52534d01 && command.address>=0x54 && command.address+4*i<=0x5c)
            && !(regs.contains(0x65fc) && (command.address==0x65fc || (command.address>=0x6560 && command.address+4*i<=0x657c)))
            && !(regs.contains(0x7060) && command.address>=0x7060 && command.address+4*i<=0x70f8))status=5;}
        if(command.message==3&&command.address==failWriteAddress&&(failWriteValue==0xffffffff||command.value==failWriteValue))status=7;
        if(command.message==3 && (command.address==0x6010 || command.address==0x6210 || command.address==0x6414 || command.address==0x662c)
            && (regs.value((command.address&~255u)+4)&1))status=7;
        if(command.message==0xb&&command.address==17&&failTemperature)status=14;
        if(command.message==12&&command.source==0x47&&command.address==rejectMotorAction)status=rejectMotorStatus;
        std::vector<std::uint8_t> response;append32(response,status);
        if(!status){
            if(command.message==0xfe)response.insert(response.end(),f.payload.begin(),f.payload.end());
            else if(command.message==1){for(quint32 v:{0xffffffffu,0x100u,100000000u,8192u,4096u,0u})append32(response,v);}
            else if(command.message==2){
                append32(response,command.address);append16(response,command.count);append16(response,0);
                for(int i=0;i<command.count;++i){const auto a=command.address+4*i;quint32 v=regs.value(a);if(pendingReads.value(a)>0){--pendingReads[a];v|=4;}append32(response,v);}
            } else if(command.message==3){
                for(int i=0;i<command.count;++i){const auto a=command.address+4*i;if(a==ignoreWriteAddress)continue;const auto value=word(f.payload,8+i*4);regs[a]=(a>=0x6000&&a<=0x660c&&(a&255)==12)?regs.value(a)&~value:value;
                    if(a==0x1078) {
                        if (value==1) {
                            const quint64 us=quint64(regs[0x1070])*1000000;
                            regs[0x1058]=quint32(us);regs[0x105c]=quint32(us>>32);regs[0x1060]|=2;
                        } else regs[0x1060]&=~2u;
                    }
                    if(a==0x6560) {
                        regs[0x6564]=value?6:2;
                        regs[0x6568]+=2; // a concurrent independent protection STOP
                        ++regs[0x657c];
                        if(value) {
                            ++regs[0x6578];regs[0x656c]=0x62f;
                            if(rangeStartTimeout) {regs[0x6570]=5;regs[0x656c]=0x348;regs[0x6504]=0;}
                        } else {
                            ++regs[0x657c];regs[0x656c]=rangeStopFailure?0x708:0x348;
                            if(rangeStopFailure)regs[0x6570]=2;
                        }
                    }
                    if(a==0x50&&value==0)regs[0x7020]=regs[0x7024]=0;
                    if((a&255)==4&&a>=0x2000&&a<=0x5104){const auto b=a&~255u;regs[b+8]=(value&1)|2;if(b==0x4000||b==0x4100)regs[b+8]|=0x10;
                        if(value&2){regs[b+0xc]=0;regs[b+4]=value&1;}
                    }
                }
            } else if(command.message==5){
                const quint32 base=command.source>=0x30?0x5000+(command.source-0x30)*0x100:
                    command.source>=0x20?0x4000+(command.source-0x20)*0x100:
                    command.source>=0x12?0x3000+(command.source-0x12)*0x100:0x2000+(command.source-0x10)*0x100;
                pendingReads[base+8]=2;
                if(base==0x4000){regs[0x4014]=regs[0x4114]=regs[0x4010];}
                if(base==0x5000||base==0x5100){regs[base+0x4c]=regs[base+0x1c];regs[base+0x50]=regs[0x4014]/qMax(1u,regs[base+0x1c]);}
                if(base==0x2000||base==0x2100)regs[base+0x2c]=regs[base+0x28];
                if(base==0x3000||base==0x3100)regs[base+0x3c]=16666666;
            } else if(command.message==0xb){
                if(command.address==17&&confirmTemperature){++regs[0x6648];regs[0x664c]=0x10000;const auto raw=quint16(qint32(command.value)/100000);regs[0x6654]=(quint32(raw)<<16)|raw;regs[0x6658]=quint32(raw)<<16;}
                else if(command.address==1){const auto base=0x6000+(command.source-0x40)*0x100;regs[base+4]=command.value;regs[base+8]=(regs.value(base+8)&~9u)|(command.value&1);if(base==0x6000&&!command.value)regs[base+8]|=8;if(base==0x6500)regs[base+8]=(command.value&1)|2;}
            } else if(command.message==0xc && command.source==0x47) {
                if(command.address==5)++regs[0x6738];
                if(command.address==4)regs[0x6704]=command.value;
            }
        }
        const auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Response,f.header.sequence,f.header.source,f.header.message,response,true,3,responseTick);
        if(!(dropMotorHeartbeatResponse && command.message==12 && command.source==0x47 && command.address==5))
            incoming.append(reinterpret_cast<const char*>(wire.data()),wire.size());
        return bytes.size();
    }
    void clear(){commands.clear();}
    QVector<Command> writes() const {QVector<Command> out;for(const auto &c:commands)if(c.message==3)out.append(c);return out;}
};
struct Fixture {
    ScriptedTransport *transport;
    FpgaDeviceController controller;
    QStringList diagnostics;
    QVector<LogRecord> records;
    Fixture():transport(new ScriptedTransport),controller(std::unique_ptr<FpgaUsbTransport>(transport)){
        QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,&controller,[this](const LogRecord &r){
            if(r.fields.value("event")=="fpga_operation_diagnostic" &&
                !(r.level==LogLevel::Warning && r.message.contains(QStringLiteral("不支持 SDFM300 启停"))))
                diagnostics.append(r.message);
            records.append(r);
        });
    }
    void connect(){controller.connectDevice({},"auto");waitUntil([this]{return !controller.busy();},"connection completed");require(controller.ready(),"strict register handshake succeeds");}
    void finish(){waitUntil([this]{return !controller.busy();},"operation completes");}
};
bool inPage(quint32 a,quint32 base){return a>=base&&a<base+0x200;}
void guardedRangefinder(){
    Fixture f;
    auto& regs=f.transport->regs;
    regs[0x65fc]=0x53444601;regs[0x656c]=0x348;regs[0x657c]=9;
    f.connect();
    require(f.controller.hardwareValues().value(0x657c)==11,"protective STOP does not invalidate command count");
    regs[0x656c]=0x208;
    QTimer::singleShot(100,&f.controller,[&] {
        require(!regs.value(0x6578),"no START before quiet standby");regs[0x656c]=0x349;
    });
    f.controller.setSensorEnabled(0x45,true);f.finish();
    require(f.controller.hardwareValues().value(0x656c)==0x62f && regs.value(0x6578)==1,"one START after guard becomes ready");
    f.controller.refresh();f.finish();
    require(regs.value(0x6578)==1 && regs.value(0x657c)==12,"status synchronization sends no command");
    f.controller.setSensorEnabled(0x45,false);f.finish();
    require(!regs.value(0x6504) && regs.value(0x657c)==14 && f.controller.hardwareValues().value(0x656c)==0x348,"STOP followed by receive gate and standby");
    f.transport->rangeStartTimeout=true;
    f.controller.setSensorEnabled(0x45,true);f.finish();
    require(regs.value(0x6578)==2 && f.controller.hardwareValues().value(0x6570)==5 && f.diagnostics.last().contains(QStringLiteral("最近错误 5")),"START timeout reported without replay");
    f.transport->rangeStopFailure=true;
    require(!f.controller.disconnectDevice().isEmpty() && f.transport->closed,"unconfirmed shutdown fails but releases transport");
    Fixture reconnect;
    reconnect.transport->regs[0x65fc]=0x53444601;reconnect.transport->regs[0x656c]=0x349;reconnect.transport->regs[0x6504]=1;
    reconnect.connect();
    require(!reconnect.transport->regs.value(0x6578),"reconnect never replays a stale receive enable as START");
    require(reconnect.controller.disconnectDevice().isEmpty() && !reconnect.transport->regs.value(0x6504),"verified disconnect");
}
void dliaFaultEvidence(){
    Fixture f;
    constexpr quint64 now=1000000000000ULL;
    f.transport->responseTick=now;
    f.connect();
    auto& regs=f.transport->regs;
    regs[0x512c]=8010;
    f.controller.refresh();f.finish();
    const auto fault=[&](quint64 tick){
        std::vector<std::uint8_t> payload;
        for(quint32 value:{1u,0x51u,128u,128u,147u,0u,0u,0u})append32(payload,value);
        const auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType(0x11),900,0x31,0x1402,payload,true,3,tick);
        f.transport->incoming.append(reinterpret_cast<const char*>(wire.data()),wire.size());
        waitUntil([&]{return !f.records.isEmpty() && f.records.last().fields.value("tick")==QString::number(tick);},"DLIA warning arrives before refresh");
        require(f.records.last().message.contains(QStringLiteral("DLIA1")),"DLIA warning names the channel");
        f.controller.refresh();f.finish();
        const auto fields=f.records.last().fields;
        require(fields.value("event")=="fpga_dlia_readback" && fields.value("error_tick")==QString::number(tick)
            && fields.value("channel").toInt()==1,"next regular read links to the original fault");
        return fields.value("deltas").toMap();
    };
    regs[0x512c]+=7;regs[0x5134]+=2;regs[0x502c]=100;
    const auto delta=fault(now+1);
    require(delta.value("input_sat").toInt()==7 && delta.value("filter_sat").toInt()==2
        && delta.value("mixer_sat").toInt()==0,"per-channel DLIA increments exclude historical counts");
    regs[0x512c]=1;
    require(!fault(now+2).contains("input_sat"),"reset does not fabricate a saturation delta");
    const auto count=f.records.size();
    f.controller.refresh();f.finish();
    require(f.records.size()==count,"sticky history cannot repeat a readback log");
}
void localAcquisitionHandoff(){
    QTemporaryDir dir;
    require(dir.isValid(),"isolated handoff directory");
    const auto path=dir.filePath("resume");
    Fixture old;
    old.controller.setLocalHandoffPath(path);
    old.connect();old.transport->regs[0x4104]=1;
    require(old.controller.disconnectForShutdown("Ground",true).isEmpty() && !old.transport->regs[0x4104]
        && !QFile::exists(path) && !old.transport->regs.contains(0x58),"legacy firmware stops without writing unsupported registers");
    Fixture f;
    auto& regs=f.transport->regs;
    f.controller.setLocalHandoffPath(path);
    regs[0x54]=0x52534d01;regs[4]=1;
    f.connect();
    const auto arm=[&]{
        regs[0x4004]=regs[0x5004]=regs[0x403c]=1;regs[0x50]=5;
        regs[0x2004]=1;regs[0x3004]=0;regs[0x4010]=1997395;
        require(f.controller.hardwareValues().value(0x54)==0x52534d01,"resume capability");
        require(f.controller.disconnectForShutdown("Ground",true).isEmpty(),"local shutdown confirmed");
        require(!regs[0x4004]&&!regs[0x5004]&&!regs[0x403c],"local shutdown stops ADC, DLIA and RAW");
        require(regs[0x50]==4,"local stop preserves unrelated bits");
        require(QFile::exists(path),"saved resume ticket");
    };
    arm();f.connect();
    require(!QFile::exists(path)&&regs[0x4004]&&regs[0x5004]&&regs[0x403c]&&regs[0x50]==5
        &&!regs[0x4104]&&!regs[0x5104]&&!regs[0x413c]&&!regs[0x58]&&!regs[0x5c],"one-shot asymmetric acquisition restore");
    require(regs[0x2004]&&!regs[0x3004]&&regs[0x4010]==1997395,"no output or rate changes");
    arm();regs[0x58]=regs[0x5c]=0;f.connect();
    require(!QFile::exists(path)&&!regs[0x4004]&&!regs[0x5004]&&regs[0x50]==4,"reset or changed board rejected");
    arm();f.transport->ignoreWriteAddress=0x4004;f.connect();
    require(!regs[0x5004]&&!regs[0x403c]&&regs[0x50]==4,"partial restore rolled back");
    regs[0x4104]=1;f.controller.disconnectDevice();
    require(regs[0x4104]&&!QFile::exists(path),"ordinary disconnect is not local exit");
}

void connectionEventTimeFilter(){
    Fixture f;
    for(quint32 a=0x7048;a<=0x705c;a+=4)f.transport->regs[a]=100;
    f.transport->regs[0x6604]=0; // Time filtering is independent of enabled-sensor startup grace.
    const auto event=[](quint16 message,quint64 tick,quint32 count=4) {
        std::vector<std::uint8_t> payload;
        const bool status=message==0x1400;
        for(quint32 value:std::vector<quint32>{1,status?0u:0x66u,status?0u:0x44u,status?0u:4u,0,0,status?count:0u,0})append32(payload,value);
        const auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType(status?0x12:0x11),900,status?1:0x46,message,payload,true,3,tick);
        return QByteArray(reinterpret_cast<const char*>(wire.data()),wire.size());
    };
    const auto count=[&] {int n=0;for(const auto& r:f.records)if(r.fields.value("event")=="fpga_firmware_event")++n;return n;};
    constexpr quint64 currentTick=1000000000000ULL;
    f.transport->regs[0x701c]=4020000000u;
    f.transport->responseTick=currentTick;
    f.transport->holdResponses=true;
    f.controller.connectDevice({},"auto");
    // Backlog and a new handshake-time fault both arrive before the PING reply.
    f.transport->incoming.prepend(event(0x1402,1)+event(0x1402,currentTick)+event(0x1400,currentTick-1,4019982100u));
    f.transport->holdResponses=false;f.finish();
    require(f.controller.ready() && count()==1,"old backlog filtered while new handshake error survives");
    f.transport->incoming.append(event(0x1402,2)+event(0x1400,currentTick,4020000000u)+event(0x1402,currentTick+1));
    waitUntil([&]{return count()>=2;},"current error after handshake remains visible");
    require(count()==2,"late old event and first historical drop total produce no warnings");
    require(!f.controller.hardwareValues().contains(0x7060),"old STREAM 1.02 handles absent optional monitor");
    f.transport->regs[0x706c]=2065;f.transport->regs[0x70c8]=17;
    f.transport->regs[0x7060]=0x10001;f.transport->regs[0x7080]=5;f.transport->regs[0x70f8]=6;
    f.controller.refresh();f.finish();
    require(!f.controller.hardwareValues().contains(0x7080) && f.controller.hardwareValues().contains(0x7078),"exclude torn snapshot only");
    require(f.records.last().fields.value("event")=="fpga_drop_baseline"
        && f.records.last().fields.value("upload_monitor_cache").toMap().value("0x0000706c").toUInt()==2065
        && f.records.last().level==LogLevel::Info && count()==2,"first P2 count logged as baseline only");
    f.transport->regs[0x7070]=9;f.transport->regs[0x1030]=2;
    f.controller.refresh();f.finish();
    require(f.records.last().fields.value("event")=="fpga_sync_throttled"
        && f.records.last().fields.value("suppressed_delta").toUInt()==9
        && f.records.last().fields.value("time_cache").toMap().value("0x00001030").toUInt()==2
        && f.records.last().level==LogLevel::Info && count()==2,"sync throttling is not a loss warning");
    f.transport->regs[0x70c8]+=2;f.transport->regs[0x70d4]=1;
    f.transport->regs[0x7080]=6;f.transport->regs[0x70b0]=450000;f.transport->regs[0x7078]=1;
    f.transport->regs[0x7068]=4;f.transport->regs[0x7070]=12;
    f.transport->regs[0x6930]=244;
    f.transport->regs[0x7048]+=5; f.transport->regs[0x704c]+=2; f.transport->regs[0x7050]+=1;
    f.transport->regs[0x7054]+=10000; f.transport->regs[0x7058]+=20000; f.transport->regs[0x705c]+=3;
    f.controller.refresh(); f.finish();
    f.transport->incoming.append(event(0x1400,currentTick+2,4020000100u)+event(0x1400,currentTick+3,4020030255u));
    waitUntil([&]{return count()>=3;},"new drop increment produces warning");
    require(count()==3,"several increments coalesce into one warning");
    require(f.controller.hardwareValues().value(0x70b0)==450000,"stable FLAG A snapshot retained");
    const auto summary=std::find_if(f.records.cbegin(),f.records.cend(),[](const LogRecord& r){return r.fields.contains("producer_delta");});
    require(summary!=f.records.cend() && summary->fields.value("producer_delta").toUInt()==30255
        && summary->fields.value("receive_timing").toMap().value("read_calls").toInt()>0
        && summary->fields.value("receive_timing").toMap().value("captured_utc_ms").toLongLong()<QDateTime::currentMSecsSinceEpoch()-3000
        && summary->message.contains(QStringLiteral("LC1 接收缓冲区溢出 244 字节"))
        && summary->message.contains(QStringLiteral("FPGA gate 丢弃汇总 +5"))
        && summary->message.contains(QStringLiteral("FPGA forced-clear +2"))
        && summary->message.contains(QStringLiteral("packetizer 格式错误 +1"))
        && summary->message.contains(QStringLiteral("RAW0 组帧丢弃 10000 个采样点"))
        && summary->message.contains(QStringLiteral("RAW1 组帧丢弃 20000 个采样点"))
        && summary->fields.value("source_deltas").toMap().value("0x0000705c").toUInt()==3
        && summary->fields.value("source_deltas").toMap().value("0x000070c8").toUInt()==2
        && summary->fields.value("source_deltas").toMap().value("0x000070d4").toUInt()==1
        && summary->message.contains(QStringLiteral("EPSILON/BT982 FIFO +2"))
        && summary->fields.value("upload_monitor_cache").toMap().value("0x000070b0").toUInt()==450000
        && summary->fields.value("source_deltas").toMap().value("0x00007068").toUInt()==4
        && !summary->fields.value("source_deltas").toMap().contains("0x00007070")
        && summary->fields.value("upload_monitor_cache").toMap().value("0x00007070").toUInt()==12
        && summary->fields.value("source_deltas").toMap().value("0x00007078").toUInt()==1
        && summary->message.contains(QStringLiteral("4020030255")),"source delta and full integer totals are retained");
    f.transport->incoming.append(event(0x1400,currentTick+4,4020030256u));
    waitUntil([&]{return f.transport->incoming.isEmpty();},"second incident arrives during warning cooldown");
    f.controller.disconnectDevice();
    require(f.records.last().fields.value("producer_delta").toUInt()==1 && f.records.last().fields.contains("receive_timing"),
        "disconnect preserves the final incident even during cooldown");
    f.transport->responseTick=0;f.transport->clear();f.transport->regs[0x7000]=0x00500101;f.connect();
    for(const auto& cmd:f.transport->commands)
        require(cmd.message!=2 || cmd.address>0x705c || cmd.address+cmd.count*4<=0x7048,"legacy STREAM skips extended drop registers");
    require(!f.controller.hardwareValues().contains(0x7048),"legacy connection has no stale gate total");
    f.transport->incoming.append(event(0x1400,5,200)+event(0x1402,6));
    waitUntil([&]{return count()>=5;},"reconnect accepts new device clock epoch");
    require(count()==5,"reconnect resets cumulative drop baseline");
}
void startupWarningGrace(){
    for(int scenario=0;scenario<6;++scenario) {
        const quint16 source=scenario>=3?0x46:0x45;
        Fixture f;f.transport->regs[0x6504]=source==0x45;f.transport->regs[0x6604]=source==0x46;
        f.controller.setOperationLogContext(1,QStringLiteral("startup-operation"),QStringLiteral("startup-session"));
        f.connect();f.controller.clearOperationLogContext(1);
        auto* session=f.controller.findChild<FpgaDeviceSession*>();
        const auto errors=[&] {int n=0;for(const auto& r:f.records)
            if((r.fields.value("event")=="fpga_firmware_event" && r.fields.value("source_id").toUInt()==source)
                || (r.fields.value("fpga_source").toUInt()==source && r.fields.value("reason_code")=="STARTUP_UNHEALTHY")) {
                require(r.level==LogLevel::Warning,"persistent startup problems use warning severity");++n;
            }return n;};
        const auto injectError=[&] {
            std::vector<std::uint8_t> payload;for(quint32 v:{1u,quint32(source+0x20),0x40u,0x40u,0u,0u,0u,0u})append32(payload,v);
            const auto bytes=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Event,900,source,0x1402,payload,true,3,1);
            session->ingestReplayBytes(QByteArray(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
        };
        if(scenario!=2)injectError();
        QTimer samples;samples.setInterval(25);
        QObject::connect(&samples,&QTimer::timeout,&f.controller,[&] {
            FpgaSensor::Reading r;r.source=0x45;r.kind=FpgaSensor::SensorKind::Sdfm300;r.timestamp=2;
            r.validity.structure=true;r.validity.measurement=scenario==0;r.distanceMm=1000;
            if(scenario>=3) {
                r.source=source;r.kind=FpgaSensor::SensorKind::Ai8;r.schema=2;r.validity.measurement=true;
                r.ai8DeviceStatus=1;r.ai8DeviceError=0x40;r.ai8PvRaw=250;r.ai8SpRaw=250;r.ai8SvRaw=250;
                r.ai8OpRaw=0;r.ai8Alarm=scenario==3?1:0;r.ai8Control=0;
                r.ai8Host=scenario==4?0x200:scenario==5?0x100:0;r.ai8SetResult=0;r.ai8SampleCounter=1;
            }
            emit session->sensorReadingReceived(r);
        });
        samples.start();
        QElapsedTimer elapsed;elapsed.start();
        while(elapsed.elapsed()<2000){QCoreApplication::processEvents();QThread::msleep(1);}
        require(errors()==0,"startup errors are quiet during the grace period");
        while(elapsed.elapsed()<3300){QCoreApplication::processEvents();QThread::msleep(1);}
        require(errors()==(scenario==0 || scenario==4 ? 0 : 1),"recovered startup is quiet; persistent error or invalid data warns once");
        if(scenario>=3)for(const auto& record:f.records)if(record.fields.value("source_id").toUInt()==source) {
            require(record.fields.value("ai8_input_error").toBool()==(scenario==3)
                && record.fields.value("ai8_global_alarm").toBool()==(scenario==4)
                && record.fields.value("ai8_system_fault").toBool()==(scenario==5),
                "startup warning distinguishes channel input, instrument global alarm and system fault");

        }
        if(scenario!=0)for(const auto& record:f.records)
            if((record.fields.value("event")=="fpga_firmware_event" && record.fields.value("source_id").toUInt()==source)
               || (record.fields.value("fpga_source").toUInt()==source && record.fields.value("reason_code")=="STARTUP_UNHEALTHY"))
            {
                require(record.correlation_id==QStringLiteral("startup-operation") && record.session_id==QStringLiteral("startup-session"),
                        "deferred startup warning retains originating operation context");
                require(record.source_location.file.endsWith(QStringLiteral("FpgaDeviceController.cpp")) &&
                        record.source_location.function.contains(QStringLiteral("checkStartupWarnings")) && record.source_location.line>0,
                        "deferred warning identifies its actual emitting call site");
            }
        if(scenario==0){injectError();require(errors()==1,"new faults after grace are reported immediately");
            require(f.records.constLast().correlation_id.isEmpty() && f.records.constLast().session_id.isEmpty(),"independent post-grace fault does not inherit startup context");}
        const int warningsBeforeDisconnect=errors();
        samples.stop();f.controller.disconnectDevice();
        QCoreApplication::processEvents();require(errors()==warningsBeforeDisconnect,"disconnect does not publish deferred startup errors");
    }
    Fixture disconnected;disconnected.transport->regs[0x6504]=1;
    disconnected.controller.setOperationLogContext(10,QStringLiteral("cancelled-start"),QStringLiteral("old-session"));
    disconnected.connect();disconnected.controller.clearOperationLogContext(10);
    disconnected.controller.disconnectDevice();
    const auto count=disconnected.records.size();
    QElapsedTimer elapsed;elapsed.start();
    while(elapsed.elapsed()<3300){QCoreApplication::processEvents();QThread::msleep(1);}
    require(disconnected.records.size()==count,"disconnect cancels startup grace without delayed warnings");
    disconnected.controller.setOperationLogContext(11,QStringLiteral("new-start"),QStringLiteral("new-session"));
    disconnected.connect();disconnected.controller.clearOperationLogContext(11);
    elapsed.restart();while(elapsed.elapsed()<3300){QCoreApplication::processEvents();QThread::msleep(1);}
    bool newWarning=false;
    for(const auto& record:disconnected.records)if(record.fields.value("fpga_source").toUInt()==0x45 && record.fields.value("reason_code")=="STARTUP_UNHEALTHY") {
        newWarning=true;
        require(record.correlation_id==QStringLiteral("new-start") && record.session_id==QStringLiteral("new-session"),"reconnected source uses new context after cancellation");
    }
    require(newWarning,"reconnected source emits startup diagnostic");
}
void ptbStartupWarningGrace(){
    for(bool recovers:{true,false}) {
        Fixture f;f.transport->regs[0x6004]=1;f.transport->regs[0x6018]=500;
        f.connect();
        auto* session=f.controller.findChild<FpgaDeviceSession*>();
        const auto warnings=[&] {int count=0;for(const auto& record:f.records)
            if(record.fields.value("fpga_source").toUInt()==0x40
                && record.fields.value("reason_code")=="STARTUP_UNHEALTHY")++count;return count;};
        QElapsedTimer elapsed;elapsed.start();
        QTimer samples;samples.setInterval(25);
        QObject::connect(&samples,&QTimer::timeout,&f.controller,[&] {
            if(!recovers || elapsed.elapsed()<4000)return;
            FpgaSensor::Reading reading;reading.source=0x40;reading.kind=FpgaSensor::SensorKind::Ptb210;
            reading.timestamp=quint64(elapsed.elapsed())*100000;reading.flags=1;reading.pressureMilliPa=101325000;
            reading.validity.structure=reading.validity.crc=reading.validity.deviceOnline=reading.validity.measurement=true;
            emit session->sensorReadingReceived(reading);
        });
        samples.start();
        while(elapsed.elapsed()<4300){QCoreApplication::processEvents();QThread::msleep(1);}
        require(warnings()==0,"PTB FORM0/RESET settling and first poll do not trigger a premature three-second warning");
        while(elapsed.elapsed()<5300){QCoreApplication::processEvents();QThread::msleep(1);}
        require(warnings()==(recovers?0:1),"PTB recovery is quiet while persistent missing data warns after its startup window");
        if(!recovers)for(const auto& record:f.records)if(record.fields.value("reason_code")=="STARTUP_UNHEALTHY")
            require(record.fields.value("startup_grace_ms").toLongLong()==5000
                && record.message.contains(QStringLiteral("5 秒")),"PTB diagnostic reports its actual five-second startup grace");
        samples.stop();f.controller.disconnectDevice();
    }
}
void currentFirmwareSafety(){
    {
        Fixture lc;lc.transport->regs[0x6804]=1;lc.transport->regs[0x6a04]=1;lc.connect();
        require(lc.transport->regs.value(0x6804)==1,"local generic recovery preserves independently enabled raw UARTs");
        lc.controller.connectDevice({},"auto",FpgaDeviceController::ConnectMode::RecoverEnabledModules,0);lc.finish();
        require(lc.controller.hardwareValues().value(0x6800)==0x00480100
            && lc.transport->regs.value(0x6804)==0,"full recovery closes stale unrequested LC0");
        for(const auto& command:lc.transport->commands)
            require(!(command.message==3 && command.address>=0x6800 && command.address<0x6a00 && !(command.address==0x6804 && command.value==0))
                && !(command.message==3 && command.address>=0x6a00 && command.address<0x6b00)
                && !(command.message==0xb && (command.source==0x48 || command.source==0x4a)),
                "general recovery only disables the stale UART and never starts legacy 6A");
        require(lc.transport->regs.value(0x6a04)==1 && !lc.controller.temperatureConnected(),
            "legacy hardware enable does not count as a verified GPIO temperature connection");
        int legacyMeasurements=0;
        QObject::connect(&lc.controller,&FpgaDeviceController::measurementUpdated,&lc.controller,
            [&](const FpgaSensor::AdaptedMeasurements& value){if(value.reading.source==0x4a)++legacyMeasurements;});
        FpgaSensor::Reading legacy;legacy.source=0x4a;legacy.kind=FpgaSensor::SensorKind::Rd105;
        legacy.validity.structure=legacy.validity.crc=legacy.validity.deviceOnline=legacy.validity.measurement=true;
        auto* session=lc.controller.findChild<FpgaDeviceSession*>();emit session->sensorReadingReceived(legacy);
        QCoreApplication::processEvents();
        require(legacyMeasurements==0,"live legacy 6A samples cannot replace native GPIO temperature data");
        lc.controller.disconnectDevice();
        for(const auto& record:lc.records)
            require(record.fields.value("fpga_source").toUInt()!=0x48 && record.fields.value("fpga_source").toUInt()!=0x4a,
                "general USB recovery does not claim that an unqueried UART instrument has connected");
    }
    Fixture f;f.connect();
    int latch=-1,snapshot=-1;
    for(int i=0;i<f.transport->commands.size();++i) {
        const auto& command=f.transport->commands[i];
        if(command.message==2 && command.address==0x1044)latch=i;
        if(command.message==2 && command.address==0x1048 && command.count==9)snapshot=i;
        if(command.message==2)for(int wordIndex=0;wordIndex<command.count;++wordIndex)
            require(command.address+4*wordIndex!=0x681c && command.address+4*wordIndex!=0x691c,"readback never pops LC receive FIFOs");
    }
    require(latch>=0 && snapshot==latch+1,"PPS atomic snapshot trigger precedes one complete snapshot read");
    f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});f.finish();
    require(f.transport->regs.value(0x6704)==1 && f.transport->regs.value(0x6738)==1,"motor enable follows one real heartbeat");
    const auto initial=f.transport->regs.value(0x6738);
    QElapsedTimer elapsed;elapsed.start();while(elapsed.elapsed()<650){QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
    require(f.transport->regs.value(0x6738)==initial,"worker does not fabricate heartbeats when controlling host is absent");
    f.transport->holdResponses=true;
    f.controller.executeOperation({{"op","motor_config"},{"frequency",100}});
    require(f.controller.busy(),"ordinary motor configuration is waiting for a register read");
    // Start a new explicit enable after the cancelled configuration, then hold
    // an unrelated read. Owner heartbeats and STOP bypass the pending read.
    f.transport->holdResponses=false;f.finish();
    f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});f.finish();
    f.transport->holdResponses=true;f.controller.refresh();
    const auto before=f.transport->commands.size();
    f.controller.executeOperation({{"op","motor_heartbeat"}});
    require(f.transport->commands.size()==before+1 && f.transport->commands.back().message==12 && f.transport->commands.back().address==5,"live owner heartbeat bypasses pending ordinary read");
    f.controller.executeOperation({{"op","motor"},{"action",2},{"value",0}});
    require(f.transport->commands.back().message==12 && f.transport->commands.back().address==2,"STOP bypasses pending read without waiting for its timeout");
    f.transport->holdResponses=false;f.finish();
    f.transport->clear();f.controller.executeOperation({{"op","motor_heartbeat"}});
    require(f.transport->commands.size()==1,"normal STOP retains the live owner's holding heartbeat");
    f.controller.executeOperation({{"op","motor"},{"action",4},{"value",0}});f.finish();
    f.transport->clear();f.controller.executeOperation({{"op","motor_heartbeat"}});
    require(f.transport->commands.isEmpty(),"disabled ownership cannot emit late heartbeats");
    Fixture incompatible;incompatible.transport->regs[0x6100]=0x00410101;
    incompatible.controller.connectDevice({},"auto");incompatible.finish();
    require(!incompatible.controller.ready() && incompatible.transport->writes().isEmpty(),"old humidity model is read-only and never receives HC2A configuration");
}
void motorPresets(){
    const auto verifyMove = [](int frequency, int pulses, bool ignoreFrequency) {
        Fixture f;f.connect();
        f.transport->clear();
        if(ignoreFrequency)f.transport->ignoreWriteAddress=0x6714;
        f.controller.executeOperation({{"op","motor"},{"action",1},{"value",pulses},{"frequency",frequency}});
        f.finish();
        int configure=-1, readback=-1, enable=-1, move=-1;
        for(int i=0;i<f.transport->commands.size();++i) {
            const auto &command=f.transport->commands[i];
            if(command.message==3 && command.address==0x6714)configure=i;
            if(command.message==2 && command.address==0x6714 && readback<0)readback=i;
            if(command.message==12 && command.source==0x47 && command.address==4 && command.value==1)enable=i;
            if(command.message==12 && command.source==0x47 && command.address==1) {
                require(move<0 && qint32(command.value)==pulses,"preset sends the signed pulse count exactly once");
                move=i;
            }
        }
        require(configure>=0 && configure<readback,"preset writes and reads back its own frequency");
        if(ignoreFrequency)require(enable<0 && move<0,"frequency mismatch prevents both enable and move");
        else require(readback<enable && enable<move && int(f.transport->regs.value(0x6714))==frequency,
                     "preset enables and moves only after its frequency is confirmed");
    };
    verifyMove(1000,10000,false);
    verifyMove(125,-2000,false);
    verifyMove(250,2000,true);
}
void motorRejectionOwnership(){
    const auto actionCount=[](const Fixture& f,quint32 action) {
        int count=0;
        for(const auto& command:f.transport->commands)
            count+=command.message==12 && command.source==0x47 && command.address==action;
        return count;
    };
    for(quint32 status:{11u,12u}) {
        Fixture f;f.connect();
        f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});f.finish();
        f.transport->clear();f.transport->rejectMotorAction=1;f.transport->rejectMotorStatus=status;
        f.controller.executeOperation({{"op","motor"},{"action",1},{"value",5000}});f.finish();
        require(actionCount(f,1)==1,"a rejected MOVE is sent once without retry");
        require(actionCount(f,4)==0 && f.transport->writes().isEmpty(),"rejection never automatically re-enables or rewrites motor configuration");
        const auto heartbeats=f.transport->regs.value(0x6738);
        f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->regs.value(0x6738)==heartbeats+(status==11?1u:0u),
            "confirmed NOT_READY preserves existing ownership; unknown failures revoke it");
        if(status==11) {
            require(f.diagnostics.back().contains(QStringLiteral("MOVE（action=1）"))
                && f.diagnostics.back().contains(QStringLiteral("NOT_READY")),"MOVE rejection identifies its action without guessing the instantaneous cause");
            waitUntil([&]{return f.transport->incoming.isEmpty();},"preserved owner's heartbeat acknowledgement completes");
        }
    }
    {
        Fixture f;f.connect();f.transport->holdResponses=true;
        f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});
        const auto pending=f.transport->commands.size();
        f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->commands.size()==pending,"unconfirmed enable does not grant heartbeat ownership");
        f.transport->holdResponses=false;f.finish();
        f.transport->clear();f.transport->rejectMotorAction=1;
        f.transport->dropMotorHeartbeatResponse=true;f.transport->holdResponses=true;
        f.controller.executeOperation({{"op","motor"},{"action",1},{"value",5000}});
        f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(actionCount(f,1)==1 && actionCount(f,5)==1,"a real owner heartbeat is already in flight when MOVE is rejected");
        f.transport->holdResponses=false;f.finish();
        const auto sent=f.transport->commands.size();
        f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->commands.size()==sent,"MOVE rejection retains in-flight heartbeat tracking and does not duplicate it");
        waitUntil([&] {
            for(const auto& record:f.records)if(record.message.contains(QStringLiteral("DM422 安全命令超时")))return true;
            return false;
        },"the preserved heartbeat still expires and reports its own timeout",1500);
        f.transport->clear();f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->commands.isEmpty(),"timed out in-flight heartbeat revokes the preserved ownership");
    }
    {
        Fixture f;f.connect();f.transport->rejectMotorAction=4;
        f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});f.finish();
        require(f.transport->regs.value(0x6704)==0,"rejected enable remains disabled");
        f.transport->clear();f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->commands.isEmpty(),"rejected enable never grants heartbeat ownership");
    }
    for(int failure=0;failure<3;++failure) {
        Fixture f;f.connect();
        f.controller.executeOperation({{"op","motor"},{"action",4},{"value",1}});f.finish();
        f.transport->clear();f.transport->holdResponses=true;
        auto* session=f.controller.findChild<FpgaDeviceSession*>();
        quint32 sequence=0;
        const auto sentConnection=QObject::connect(session,&FpgaDeviceSession::commandSent,&f.controller,[&](const QByteArray& bytes) {
            sequence=qFromLittleEndian<quint32>(bytes.constData()+12);
        });
        f.controller.executeOperation({{"op","motor"},{"action",1},{"value",5000}});
        require(sequence && actionCount(f,1)==1,"uncertain MOVE is on the wire once");
        if(failure==0)emit session->commandTimedOut(sequence,12);
        else if(failure==1)emit session->errorOccurred(QStringLiteral("USB transport failed"));
        else emit session->commandCompleted(sequence,12,false,11,QByteArray(8,'\0'));
        require(!f.controller.busy(),"uncertain MOVE failure aborts the operation");
        f.transport->clear();f.controller.executeOperation({{"op","motor_heartbeat"}});
        require(f.transport->commands.isEmpty(),"timeout, transport error or malformed rejection cannot preserve heartbeat ownership");
        QObject::disconnect(sentConnection);
    }
}
void advancedDataPaths(){
    Fixture f;f.connect();f.transport->clear();
    f.controller.connectSensor({{"op","sensor"},{"source",0x41},{"enabled",true},{"baud",19200},{"poll_ms",500},{"parameters",QJsonObject{{"address",99}}}});f.finish();
    require(f.transport->regs.value(0x6114)==99 && f.transport->regs.value(0x6118)==0 && f.transport->regs.value(0x611c)==500 && (f.transport->regs.value(0x6104)&1),"HC2A discovery / 8N1 parameters applied before enable");
    f.transport->regs[0x6140]=0x447d5000;
    f.controller.executeOperation({{"op","sensor_action"},{"source",0x41},{"action",16},{"value",double(0x447d5000)}});f.finish();
    require(f.transport->regs.value(0x6148)==0,"HC2A rejects historical pressure compensation before any write");
    FpgaControlConfig config;config.dlia[0].mode=6;config.dlia[1].mode=7;config.adcCnvTicks=3;config.adcBusyTimeoutTicks=200;config.adcExpectedPoints[1]=10000;config.dlia[1].fragmentPoints=128;
    f.controller.applyConfiguration(config,"acquisition");f.finish();require(f.transport->regs.value(0x4030)==3 && f.transport->regs.value(0x4034)==200 && f.transport->regs.value(0x411c)==10000,"ADC timing and cycle checks written");
    f.controller.applyConfiguration(config,"dlia");f.finish();require(f.transport->regs.value(0x5020)==6 && f.transport->regs.value(0x5120)==7 && f.transport->regs.value(0x5140)==128,"LPF bypass and fragment size applied");
    int epochs=0;Ppk::RawSatelliteEpoch decoded;
    QObject::connect(&f.controller,&FpgaDeviceController::observationEpochReceived,&f.controller,[&](const QByteArray& bytes){require(Ppk::decodeEpoch(bytes,decoded),"observation epoch encoding valid");++epochs;});
    auto inject=[&](quint8 type,quint16 source,quint16 message,const std::vector<std::uint8_t>& payload) {const auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType(type),100+epochs,source,message,payload,true,3,123);f.transport->incoming.append(reinterpret_cast<const char*>(wire.data()),wire.size());};
    Ppk::RawSatellitePacket packet;packet.epoch.unixSeconds=1700000000;packet.epoch.nanoseconds=100;packet.epoch.receiver=1;packet.totalPackets=2;packet.packetNumber=0;
    Ppk::RawSatelliteObservation observation;observation.system=1;observation.prn=7;observation.frequency=0;observation.pseudoRangeM=23456789;packet.epoch.observations.push_back(observation);
    inject(0x10,0x42,0x1200,Ppk::encodeRawSatelliteFrame(packet,1));packet.packetNumber=1;packet.epoch.observations[0].prn=8;inject(0x10,0x42,0x1200,Ppk::encodeRawSatelliteFrame(packet,2));
    waitUntil([&]{return epochs==1;},"FPGA raw observations assembled independently of presentation");require(decoded.observations.size()==2,"both raw satellite packets preserved");
    inject(0x10,0x42,0x1200,Ppk::encodeRawSatelliteFrame(packet,3));
    waitUntil([&]{for(const auto& record:f.records)if(record.fields.value("observation_event")=="epsilon_raw_satellite_packet_duplicate")return true;return false;},"reconnect retains observation diagnostics and rejects duplicate epochs");
    std::vector<std::uint8_t> event;for(quint32 word:{1u,0x60u,2u,2u,0u,0u,0u,0u})append32(event,word);inject(0x11,0x40,0x1402,event);
    waitUntil([&]{for(const auto& record:f.records)if(record.fields.value("event")=="fpga_firmware_event")return true;return false;},"firmware error event produces a visible log");
    f.controller.executeOperation({{"op","time_tag"},{"low",4294967295.0},{"high",123}});f.finish();
    require(!f.transport->regs.value(0x1038) && !f.transport->regs.value(0x103c),"PPS status does not allow manual GNSS tag writes");
    f.controller.executeOperation({{"op","motor_config"},{"frequency",100}});f.finish();
    require(f.transport->regs.value(0x6704)==0 && f.transport->regs.value(0x6714)==100 && f.transport->regs.value(0x6730)==4,"DM422 frequency configured with fixed polarity and disabled drive");
    for(qint32 pulses:{-10000,10000}) {
        f.transport->clear();f.controller.executeOperation({{"op","motor"},{"action",1},{"value",pulses}});f.finish();
        int moves=0;
        for(const auto& command:f.transport->commands)if(command.message==12&&command.source==0x47&&command.address==1) {
            ++moves;require(qint32(command.value)==pulses,"DM422 signed 10000-pulse request reaches VLP unchanged");
        }
        require(moves==1,"a finite DM422 move is transmitted once");
    }
    for(double pulses:{0.0,-10001.0,10001.0,1.5}) {
        f.transport->clear();f.controller.executeOperation({{"op","motor"},{"action",1},{"value",pulses}});
        require(f.transport->commands.isEmpty(),"invalid DM422 pulse counts are rejected before USB transmission");
    }
    f.controller.executeOperation({{"op","stream_config"},{"mode",1},{"high_water",2048},{"burst",16}});f.finish();
    require(f.transport->regs.value(0x7010)==1 && f.transport->regs.value(0x7018)==2048 && f.transport->regs.value(0x7034)==16,"upload tuning has verified hardware readbacks");
    f.controller.executeOperation({{"op","watchdog"},{"value",30000}});f.finish();f.transport->clear();
    waitUntil([&]{return !f.transport->writes().isEmpty();},"confirmed watchdog feeds periodically",2000);
    require(f.transport->writes().first().address==0x44,"watchdog heartbeat targets the write-only feed register");
    f.controller.executeOperation({{"op","watchdog"},{"value",0}});f.finish();
    Fixture rejected;rejected.connect();rejected.transport->failWriteAddress=0x40;
    rejected.controller.executeOperation({{"op","watchdog"},{"value",30000}});rejected.finish();
    QElapsedTimer elapsed;elapsed.start();while(elapsed.elapsed()<1150){QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
    for(const auto& command:rejected.transport->writes())require(command.address!=0x44,"failed watchdog setup never starts feeding");
}
void connectionResultLogs(){
    const auto count=[](const Fixture& f,quint16 source,const QString& result) {
        int n=0;for(const auto& r:f.records)if(r.fields.value("event")=="fpga_device_connection_result"
            &&r.fields.value("fpga_source").toUInt()==source&&r.fields.value("result")==result)++n;return n;
    };
    Fixture f;
    for(quint16 source:{0x40,0x45,0x46})f.transport->regs[0x6004+(source-0x40)*0x100]=1;
    f.controller.setOperationLogContext(1, QStringLiteral("connect-original"), QStringLiteral("active-session"));
    f.connect();
    f.controller.clearOperationLogContext(1);
    f.controller.setOperationLogContext(2, QStringLiteral("unrelated-next-operation"), {});
    for(quint16 source:{0x40,0x45,0x46})require(count(f,source,"waiting")==1,"each recovered sensor logs confirmed enable separately");
    require(count(f,0x45,"succeeded")==0,"CONTROL readback alone never reports sensor connection success");
    auto *session=f.controller.findChild<FpgaDeviceSession*>();
    FpgaSensor::Reading ai8;ai8.source=0x46;ai8.kind=FpgaSensor::SensorKind::Ai8;ai8.schema=2;
    ai8.validity.structure=ai8.validity.crc=ai8.validity.deviceOnline=ai8.validity.measurement=true;
    ai8.ai8DeviceStatus=3;ai8.ai8DeviceError=0;ai8.ai8PvRaw=250;ai8.ai8SpRaw=250;ai8.ai8SvRaw=250;
    ai8.ai8OpRaw=0;ai8.ai8Alarm=0;ai8.ai8Control=0;ai8.ai8Host=0;ai8.ai8SetResult=0;ai8.ai8SampleCounter=1;
    emit session->sensorReadingReceived(ai8);
    const auto feed=[&](quint32 flags) {
        const auto payload=QByteArray::fromHex("0100010013000304c0d40100");
        const auto frame=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,1,0x45,0x1100,
            std::vector<std::uint8_t>(payload.begin(),payload.end()),true,flags,100000000);
        session->ingestReplayBytes(QByteArray(reinterpret_cast<const char*>(frame.data()),frame.size()));
    };
    feed(1u<<4);QCoreApplication::processEvents();
    require(count(f,0x45,"succeeded")==0,"invalid sensor data cannot produce success");
    feed(0);waitUntil([&]{return count(f,0x45,"succeeded")==1;},"first valid sample reports connection success");
    Fixture unpolled;unpolled.transport->regs[0x6204]=unpolled.transport->regs[0x6504]=1;
    QElapsedTimer unpolledWait;unpolledWait.start();unpolled.connect();
    Fixture inputFault;inputFault.transport->regs[0x6604]=1;inputFault.connect();
    Fixture systemFault;systemFault.transport->regs[0x6604]=1;systemFault.connect();
    QTimer faultSamples;faultSamples.setInterval(25);
    QObject::connect(&faultSamples,&QTimer::timeout,&f.controller,[&] {
        auto reading=ai8;reading.ai8DeviceStatus=1;reading.ai8PvRaw=9110;reading.ai8Alarm=1;reading.ai8Host=0x214;
        emit inputFault.controller.findChild<FpgaDeviceSession*>()->sensorReadingReceived(reading);
        reading.ai8Alarm=0;reading.ai8Host=0x100;
        emit systemFault.controller.findChild<FpgaDeviceSession*>()->sensorReadingReceived(reading);
    });
    faultSamples.start();
    feed(0);waitUntil([&]{return count(f,0x40,"failed")==1
        &&count(unpolled,0x42,"failed")==1&&count(unpolled,0x45,"failed")==1
        &&count(inputFault,0x46,"succeeded")==1&&count(systemFault,0x46,"succeeded")==1
        &&std::any_of(f.records.cbegin(),f.records.cend(),[](const auto& r){return r.fields.value("reason_code")=="AI8_WAITING_FOR_REPLY";});},
        "silent AI8 keeps polling while communicating instruments connect despite faults",11000);
    faultSamples.stop();
    require(unpolledWait.elapsed()>=7800 && unpolledWait.elapsed()<11000,
        "sensors without polling registers use the eight-second default, not the system identity as milliseconds");
    require(count(f,0x46,"succeeded")==0,"a transport-error sample cannot confirm AI8 communication");
    ai8.ai8DeviceStatus=1;emit session->sensorReadingReceived(ai8);
    waitUntil([&]{return count(f,0x46,"succeeded")==1;},"late AI8 reply confirms the original connection");
    bool inputReason=false,systemReason=false;
    for(const auto& record:inputFault.records)inputReason|=record.fields.value("reason_code")=="AI8_REPLY"
        && record.fields.value("ai8_input_error").toBool() && record.fields.value("ai8_global_alarm").toBool();
    for(const auto& record:systemFault.records)systemReason|=record.fields.value("reason_code")=="AI8_REPLY"
        && record.fields.value("ai8_system_fault").toBool();
    require(inputReason && systemReason,"AI8 connection reports preserve input and system fault diagnostics");
    require(count(f,0x45,"succeeded")==1&&count(f,0x45,"failed")==0,"continuous samples never spam connection logs");
    for (const auto& record : f.records) {
        if (record.fields.value("event") == "fpga_device_connection_result" &&
            (record.fields.value("reason_code") == "VALID_SAMPLE" || record.fields.value("reason_code") == "NO_VALID_SAMPLE"
                || record.fields.value("reason_code") == "AI8_REPLY" || record.fields.value("reason_code") == "AI8_WAITING_FOR_REPLY"))
            require(record.correlation_id == QStringLiteral("connect-original") && record.session_id == QStringLiteral("active-session"),
                    "delayed sensor results keep original per-source context instead of later operation context");
    }
    f.controller.clearOperationLogContext(2);
    f.controller.refresh();f.finish();
    require(count(f,0x40,"failed")==1,"periodic or manual reads do not repeat failed results");
    Fixture failed;
    for(quint16 source:{0x40,0x42,0x43,0x44,0x45,0x46})failed.transport->regs[0x6004+(source-0x40)*0x100]=1;
    failed.transport->failWriteAddress=0x4004;failed.transport->failWriteValue=0;
    failed.controller.connectDevice({},"auto");failed.finish();
    for(quint16 source:{0x40,0x42,0x43,0x44,0x45,0x46}) {
        require(count(failed,source,"failed")==1&&count(failed,source,"succeeded")==0,"aborted recovery logs every affected device and no false success");
    }
    for (int scenario=0;scenario<5;++scenario) {
        Fixture cancelled;cancelled.connect();
        if (scenario!=4)
            cancelled.controller.setOperationLogContext(10,QStringLiteral("original-connect"),QStringLiteral("original-session"));
        cancelled.controller.connectSensor({{"op","sensor"},{"source",0x45},{"enabled",true}});cancelled.finish();
        require(count(cancelled,0x45,"waiting")==1,"sensor waits for a valid sample before cancellation");
        cancelled.controller.clearOperationLogContext(10);
        cancelled.controller.setOperationLogContext(11,QStringLiteral("later-operation"),QStringLiteral("later-session"));
        if (scenario==0 || scenario==4) cancelled.controller.disconnectDevice();
        else if (scenario==1) { cancelled.controller.connectDevice({},"auto");cancelled.finish(); }
        else if (scenario==2) { cancelled.controller.setSensorEnabled(0x45,false);cancelled.finish(); }
        else { cancelled.controller.connectSensor({{"op","sensor"},{"source",0x45},{"enabled",true}});cancelled.finish(); }
        const QString reason=scenario==2?QStringLiteral("SENSOR_DISABLED"):
            scenario==3?QStringLiteral("SUPERSEDED"):QStringLiteral("DISCONNECTED");
        int cancellations=0;
        for (const auto& record:cancelled.records) {
            if (record.fields.value("event")!="fpga_device_connection_result" ||
                record.fields.value("fpga_source").toUInt()!=0x45 || record.fields.value("result")!="cancelled") continue;
            ++cancellations;
            require(record.fields.value("reason_code")==reason,"connection cancellation identifies its cause");
            require(record.correlation_id==(scenario==4?QString():QStringLiteral("original-connect")) &&
                    record.session_id==(scenario==4?QString():QStringLiteral("original-session")),
                    "connection cancellation retains its own context and never inherits the later operation");
        }
        require(cancellations==1,"each interrupted connection has one cancellation result");
        require(count(cancelled,0x45,"succeeded")==0&&count(cancelled,0x45,"failed")==0,
                "cancellation is not reported as connection success or failure");
        cancelled.controller.clearOperationLogContext(11);
    }
}
int indexOfWrite(const QVector<Command>& commands,quint32 address,quint32 value){for(int i=0;i<commands.size();++i)if(commands[i].message==3&&commands[i].address==address&&commands[i].value==value)return i;return -1;}
void sensorRates(){
    Fixture f;f.connect();
    double rate=-1;int presentations=0;
    QObject::connect(&f.controller,&FpgaDeviceController::measurementUpdated,[&](const FpgaSensor::AdaptedMeasurements& m) {
        if(m.reading.source==0x45){rate=m.sampleRateHz;++presentations;}
    });
    QByteArray burst;
    const auto payload=QByteArray::fromHex("0100010013000304c0d40100");
    for(int i=0;i<=1000;++i){
        const auto frame=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,i+1,0x45,0x1100,
            std::vector<std::uint8_t>(payload.begin(),payload.end()),true,1,quint64(i)*100000);
        burst.append(reinterpret_cast<const char*>(frame.data()),frame.size());
    }
    f.controller.findChild<FpgaDeviceSession*>()->ingestReplayBytes(burst);
    waitUntil([&]{return presentations>0;},"coalesced sensor presentation arrives");
    require(rate==1000.0&&presentations==1,"one presentation retains the rate of all 1001 raw sensor frames");
    waitUntil([&]{return rate==0.0;},"stalled sensor data clears the frequency",6500);
    f.controller.disconnectDevice();
}
void ai8ScanPresentation(){
    Fixture f;f.connect();
    auto* session=f.controller.findChild<FpgaDeviceSession*>();
    QVector<FpgaSensor::AdaptedMeasurements> presentations;
    QObject::connect(&f.controller,&FpgaDeviceController::measurementUpdated,&f.controller,
        [&](const auto& value){if(value.reading.source==0x46)presentations.append(value);});
    const auto feed=[&](int channel,int pv,quint32 alarm,quint64 timestamp,bool online=true) {
        FpgaSensor::Reading reading;reading.source=0x46;reading.kind=FpgaSensor::SensorKind::Ai8;reading.schema=3;
        reading.validity.structure=reading.validity.crc=reading.validity.deviceOnline=reading.validity.measurement=true;
        reading.validity.deviceOnline=online;
        reading.timestamp=timestamp;reading.ai8Channel=channel;reading.ai8DeviceStatus=online?1:2;reading.ai8DeviceError=0;
        reading.ai8PvRaw=pv;reading.ai8SpRaw=300;reading.ai8SvRaw=300;reading.ai8OpRaw=0;
        reading.ai8Alarm=alarm;reading.ai8Control=0;reading.ai8Host=alarm?0x200:0;
        reading.ai8SetResult=0;reading.ai8SampleCounter=quint32(timestamp);
        emit session->sensorReadingReceived(reading);
    };
    feed(1,0,0,0,false);
    feed(8,280,0,1);
    waitUntil([&]{return presentations.size()>=2;},"offline CH1 and responding CH8 are both delivered");
    bool offline=false,rawEight=false;
    for (const auto& value : presentations) {
        if (value.ai8Live) {
            require(!value.ai8Live->valid && !value.ai8Live->mainStatusValid &&
                    std::isnan(value.ai8Live->measuredC[7]), "hidden reply cannot make a scan online");
            offline=true;
        }
        if (value.ai8 && value.ai8->channel==8 && value.ai8->measuredC==28) rawEight=true;
    }
    require(offline && rawEight,"offline presentation preserves the raw eighth channel");
    presentations.clear();
    feed(8,280,0,1);feed(1,9110,1,2);
    waitUntil([&]{return presentations.size()>=2;},"both scan channels retain their individual presentation events");
    int aggregates=0;
    for(const auto& value:presentations)if(value.ai8Live) {
        ++aggregates;
        require(value.ai8Live->measuredC[7]==28 && std::isnan(value.ai8Live->measuredC[0])
            && value.ai8Live->controlStates[0]!=Ai8TemperatureControllerProtocol::ChannelControlState::Unknown
            && Ai8TemperatureControllerProtocol::decodeChannelAlarmStatus(value.ai8Live->alarmStatusRegisters[0],1)==1,
            "reverse channel arrival publishes the newest aggregate without rolling back the latest input alarm");
    }
    require(aggregates==1,"one coalescing interval publishes a scan aggregate only once");

    presentations.clear();
    feed(2,260,0,10);
    feed(2,0,0,11,false);
    waitUntil([&] {
        for (const auto& entry : presentations)
            if (entry.ai8Live && entry.ai8Live->mainStatusValid && entry.ai8Live->measuredC[1]==26 &&
                entry.ai8Live->measuredC[7]==28) return true;
        return false;
    }, "one offline frame retains both channels in the live presentation");
    QElapsedTimer streaming;streaming.start();
    QTimer channelOne;channelOne.setInterval(25);
    QObject::connect(&channelOne,&QTimer::timeout,&f.controller,[&] {
        feed(1,250,0,1000+quint64(streaming.elapsed())*100000);
    });
    channelOne.start();
    while(streaming.elapsed()<5300){QCoreApplication::processEvents();QThread::msleep(1);}
    channelOne.stop();
    bool expiredChannelTwo=false,activeChannelOne=false;
    const Ai8TemperatureControllerProtocol::LiveData* lastAggregate=nullptr;
    for(const auto& value:presentations)if(value.ai8Live) {
        lastAggregate=&*value.ai8Live;
        activeChannelOne|=value.ai8Live->measuredC[0]==25;
        if(!activeChannelOne)continue;
        require(value.ai8Live->valid && value.ai8Live->measuredC[0]==25,
            "an expired channel cannot clear or roll back the active scan channel");
        if(std::isnan(value.ai8Live->measuredC[1])) {
            expiredChannelTwo=true;
            require(std::isnan(value.ai8Live->setpointsC[1])
                && value.ai8Live->controlStates[1]==Ai8TemperatureControllerProtocol::ChannelControlState::Unknown,
                "channel expiry also clears its target and diagnostic metadata");
        }
    }
    require(expiredChannelTwo && lastAggregate && lastAggregate->valid && lastAggregate->measuredC[0]==25
        && std::isnan(lastAggregate->measuredC[1]),
        "CH1 continuous updates remain visible after stopped CH2 expires at five seconds");
    presentations.clear();
    emit session->registerReadCompleted(0, 0x662c, {500});
    emit session->registerReadCompleted(0, 0x6660, {300, 1});
    feed(1,250,0,1000000000ULL);
    feed(2,260,0,2000000000ULL);
    waitUntil([&] {
        for (const auto& value : presentations)
            if (value.ai8Live && value.ai8Live->measuredC[0] == 25 && value.ai8Live->measuredC[1] == 26) return true;
        return false;
    }, "AI8 timing readback keeps CH1 through a ten-second gap");
    presentations.clear();
    feed(3,270,0,2440100000ULL);
    waitUntil([&] {
        for (const auto& value : presentations)
            if (value.ai8Live && std::isnan(value.ai8Live->measuredC[0]) && value.ai8Live->measuredC[1] == 26) return true;
        return false;
    }, "AI8 timing readback expires CH1 beyond 14.4 seconds");
    feed(6,250,0,99);
    for (quint32 flags : {1u,2u,3u}) {
        std::vector<std::uint8_t> payload;
        for (quint32 word : {1u,0x66u,0x40u|flags,flags,3209u,0u,0u,0u}) append32(payload,word);
        const auto bytes=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Event,900+flags,0x46,0x1402,payload,true,3,flags+1);
        const auto before=f.records.size();
        session->ingestReplayBytes(QByteArray(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
        waitUntil([&]{return f.records.size()>before;},"AI8 module communication warning");
        const auto& r=f.records.back();
        require(r.level==LogLevel::Warning && !r.fields.contains("ai8_channel") && !r.message.contains("CH6")
            && r.fields.value("ai8_timeout").toBool()==bool(flags&1)
            && r.fields.value("ai8_response_error").toBool()==bool(flags&2),
            "AI8 communications must not blame the last healthy channel or decode accumulated bits as new");
    }
    f.controller.disconnectDevice();
}
void connectionAndVersions(){
    Fixture f;f.transport->regs[0x50]=3;f.transport->regs[0x403c]=f.transport->regs[0x413c]=1;f.connect();for(const auto &c:f.transport->writes())require(c.address<0x2000||c.address>=0x4000,"connection recovery never changes WMS/DAC outputs");
    require(f.controller.hardwareValues().value(0x50)==3&&f.controller.hardwareValues().value(0x701c)==9&&f.controller.hardwareValues().value(0x802c)==7&&f.controller.hardwareValues().value(0x8034)==3,"connection snapshots existing RAW mask, drop, USB queue and stall evidence");
    require(f.transport->regs.value(0x50)==3&&f.transport->regs.value(0x403c)==1,"connection never disables preexisting RAW streaming");
    for(quint32 address:{0x2cu,0x30u,0x34u,0x7004u,0x8004u,0x7020u,0x7024u,0x7028u,0x702cu,0x6104u,0x6704u,0x1004u})require(f.controller.hardwareValues().contains(address),"connection reads all documented upload controls and diagnostic state without starting modules");
    for(quint32 address:{0x6010u,0x6018u,0x6210u,0x6510u,0x6314u,0x6414u})
        require(f.controller.hardwareValues().contains(address)&&f.controller.hardwareValues().value(address)==f.transport->regs.value(address),
            "connection reads actual sensor baud and polling values, including non-default settings");
    f.controller.disconnectDevice();require(f.transport->closed&&!f.controller.ready(),"disconnect closes unique transport");
    Fixture wrong;wrong.transport->regs[0x5024]=0x00020101;wrong.controller.connectDevice({},"auto");wrong.finish();require(!wrong.controller.ready(),"wrong filter version forbids readiness");
    wrong.controller.setDac(0,true);wrong.controller.applyConfiguration({});require(wrong.transport->writes().isEmpty(),"version mismatch forbids all writes");
    Fixture disabled;disabled.transport->regs[0x8004]=0;disabled.controller.connectDevice({},"auto");disabled.finish();
    require(!disabled.controller.ready()&&disabled.transport->writes().isEmpty(),"disabled USB transmitter fails ready condition without blind recovery writes");
}
void connectionRecovery(){
    {
        Fixture old;
        old.transport->regs[0x6500]=0x00450100;
        old.controller.connectDevice({},"auto");old.finish();
        require(!old.controller.ready(),"old TFA module version cannot enable new SDFM300 control");
        for(const auto &command:old.transport->commands)
            require(command.message!=0xb,"model version mismatch prevents sensor commands");
    }
    Fixture f;
    const QMap<quint32,quint32> saved{{0x2004,1},{0x2104,1},{0x3004,1},{0x3104,0},
        {0x4004,1},{0x4104,0},{0x5004,1},{0x5104,0},{0x403c,1},{0x413c,0},{0x50,1},
        {0x6004,1},{0x6204,0},{0x6304,1},{0x6404,1},{0x6504,1},{0x6604,0},
        {0x501c,20000},{0x511c,10000}};
    for(auto it=saved.cbegin();it!=saved.cend();++it)f.transport->regs[it.key()]=it.value();
    f.transport->regs[0x600c]=5;f.transport->regs[0x630c]=7;f.transport->regs[0x500c]=0x84;
    bool evidence=false;
    QObject::connect(&f.controller,&FpgaDeviceController::snapshot,[&](quint64,const QJsonObject &o){
        evidence|=o.value("hardware_registers").toObject().value("0x0000600c").toInt()==5;
    });
    f.connect();require(evidence,"connection preserves pre-recovery error evidence");
    for(auto it=saved.cbegin();it!=saved.cend();++it)require(f.transport->regs.value(it.key())==it.value(),"recovery preserves device parameters, outputs, RAW and asymmetric enable states");
    require(f.transport->regs.value(0x600c)==0&&f.transport->regs.value(0x630c)==0&&f.transport->regs.value(0x500c)==0,"connection clears sensor history and DLIA partial errors");
    require(indexOfWrite(f.transport->commands,0x4004,2)>indexOfWrite(f.transport->commands,0x5104,0),"connection drains both channels before shared PHY reset");
    int ptbStops=0,ptbStarts=0;
    for(const auto &c:f.transport->commands)if(c.message==0xb){
        require(c.source==0x40||c.source==0x43||c.source==0x44||c.source==0x45,"disabled sensors are never started");
        if(c.source==0x40){ptbStops+=c.value==0;ptbStarts+=c.value==1;}
    }
    bool sdfmStopped=false;int sdfmStatusReads=0;
    for(const auto &c:f.transport->commands){
        if(c.message==0xb&&c.source==0x45&&c.value==0){sdfmStopped=true;sdfmStatusReads=0;}
        if(sdfmStopped&&c.message==2&&c.address==0x6508)++sdfmStatusReads;
        if(c.message==0xb&&c.source==0x45&&c.value==1)
            require(sdfmStopped&&sdfmStatusReads>=1,"SDFM300 restart verifies the receive gate without serial commands");
    }
    require(ptbStops==1&&ptbStarts==1,"enabled PTB restarts exactly once per connection");
    f.transport->clear();f.controller.refresh();f.finish();require(f.transport->writes().isEmpty(),"manual refresh never repeats connection reset");
    Fixture failed;failed.transport->failWriteAddress=0x4004;failed.controller.connectDevice({},"auto");failed.finish();
    require(!failed.controller.ready(),"recovery failure cannot report ready");
    failed.controller.refresh();failed.finish();require(!failed.controller.ready(),"readback cannot bypass failed connection recovery");
    for(const auto &c:failed.transport->commands)require(c.message!=0xb,"recovery failure aborts before restarting sensors");
}
void selectiveConnection(){
    Fixture f;
    const QMap<quint32,quint32> untouched{{0x2004,1},{0x3004,1},{0x4004,1},{0x5004,1},
        {0x6004,1},{0x6104,0},{0x6304,1},{0x6404,0},{0x6504,0},{0x6604,1},
        {0x600c,5},{0x630c,7},{0x500c,0x84},{0x50,1}};
    for(auto it=untouched.cbegin();it!=untouched.cend();++it)f.transport->regs[it.key()]=it.value();
    f.controller.connectDevice({},"auto",FpgaDeviceController::ConnectMode::PreserveRunningModules);f.finish();
    require(f.controller.ready(),"selective connection still verifies capabilities and module versions");
    require(!f.transport->commands.isEmpty(),"selective handshake reaches the USB transport");
    for(const auto &c:f.transport->commands)
        require(c.message==0xfe||c.message==1||c.message==2,"selective handshake sends only ping, capability and register reads");
    for(auto it=untouched.cbegin();it!=untouched.cend();++it)
        require(f.transport->regs.value(it.key())==it.value(),"selective handshake preserves existing enable states and diagnostic evidence");
    f.transport->clear();
    f.controller.connectSensor({{"op","sensor"},{"source",0x42},{"enabled",true},{"baud",921600}});f.finish();
    require(f.transport->regs.value(0x6204)&1,"requested sensor is enabled after its configuration readback");
    require(f.transport->regs.value(0x6210)==921600,"requested sensor receives its staged parameters");
    for(const auto &c:f.transport->commands) {
        require(c.message!=2 || c.address!=0x1044,"connecting a sensor does not latch an unrelated PPS snapshot");
        if(c.message==0xb)require(c.source==0x42,"selective connection never starts or stops another sensor");
        if(c.message==3)require((c.address>=0x6200&&c.address<0x6300)||c.address==0x2c||c.address==0x30||c.address==0x7004||c.address==0x8004,
            "only the target and shared upload controls may be written");
    }
    for(auto it=untouched.cbegin();it!=untouched.cend();++it)
        require(f.transport->regs.value(it.key())==it.value(),"connecting one sensor preserves other running and stopped modules");
    f.transport->clear();
    f.transport->regs[0x6310]=0x76;
    f.controller.connectSensor({{"op","sensor"},{"source",0x43},{"enabled",true}});f.finish();
    QVector<quint32> bmpActions;
    for (const auto& c:f.transport->commands) {
        if (c.message==0xb) { require(c.source==0x43,"calibration restart targets BMP390 only"); bmpActions.append(c.value); }
        require(c.message!=3,"BMP390 calibration restart preserves sensor parameters and shared controls");
    }
    require(bmpActions==QVector<quint32>{0,1} && f.transport->regs.value(0x6310)==0x76,
        "reattaching to a running BMP390 requests calibration once at its existing address");
    f.transport->clear();
    f.controller.connectSensor({{"op","sensor"},{"source",0x45},{"enabled",true}});
    f.finish();
    for(const auto& command:f.transport->commands)
        require(command.message!=2 || command.address!=0x1044,"plain enable also skips the full-board scan");
    const auto hasResult=[&](int source,const QString& result) {
        return std::any_of(f.records.cbegin(),f.records.cend(),[&](const auto& record) {
            return record.fields.value("fpga_source").toInt()==source && record.fields.value("result")==result;
        });
    };
    const auto payload=QByteArray::fromHex("0100010013000304c0d40100");
    const auto frame=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,1,0x45,0x1100,
        std::vector<std::uint8_t>(payload.begin(),payload.end()),true,0,100000000);
    f.controller.findChild<FpgaDeviceSession*>()->ingestReplayBytes(
        QByteArray(reinterpret_cast<const char*>(frame.data()),frame.size()));
    waitUntil([&]{return hasResult(0x45,"succeeded");},"later channel comes online while earlier channels have no data");
    for(int source:{0x42,0x43})
        require(hasResult(source,"waiting") && !hasResult(source,"succeeded") && !hasResult(source,"failed"),
            "each silent channel keeps its independent first-sample deadline");
    Fixture wrong;wrong.transport->regs[0x5024]=0;
    wrong.controller.connectDevice({},"auto",FpgaDeviceController::ConnectMode::PreserveRunningModules);wrong.finish();
    require(!wrong.controller.ready()&&wrong.transport->writes().isEmpty(),"selective handshake cannot bypass version checks");
}
void automaticUtcAnchor(){
    Fixture f;auto& r=f.transport->regs;
    r[0x1004]=1;r[0x1068]=100000000;r[0x1048]=99999366;r[0x1060]=0x30d;r[0x6204]=1;
    f.connect();
    auto* session=f.controller.findChild<FpgaDeviceSession*>();
    QTimer* timer=nullptr;
    for(auto* t:f.controller.findChildren<QTimer*>())if(t->interval()==2000)timer=t;
    require(timer && session,"pairing uses the normal status timer and session");timer->stop();
    int reads=0;
    QObject::connect(&f.controller,&FpgaDeviceController::hardwareValuesChanged,&f.controller,[&]{++reads;});
    const auto poll=[&](quint32 seq,int residual=0, int jump=0,bool sample=true) {
        const quint64 tick=quint64(seq)*r[0x1048];
        r[0x1010]=quint32(tick);r[0x1014]=quint32(tick>>32);
        r[0x1050]=quint32(tick);r[0x1054]=quint32(tick>>32);r[0x104c]=seq;
        const quint64 utc=quint64(1700000000+seq)*1000000;
        if(r[0x1060]&2) {r[0x1058]=quint32(utc);r[0x105c]=quint32(utc>>32);}
        if(sample) {
            FpgaSensor::Reading packet;packet.kind=FpgaSensor::SensorKind::Epsilon;
            packet.source=0x42;packet.flags=5;packet.epsilonMessageId=0x50;
            packet.validity.structure=packet.validity.measurement=true;
            // Alternate sides of the PPS. Blindly rounding the UTC packet would be wrong.
            const int sign=(seq%4==0 ? 1 : -1);
            packet.timestamp=tick+sign*75000000;
            const quint64 timestamp=utc+sign*750005+residual+jump*1000000;
            packet.epsilonData=QByteArray(102,0);packet.epsilonData[2]=0x28; // UTC initialized, 2D is sufficient
            qToLittleEndian<quint32>(timestamp/1000000,packet.epsilonData.data()+6);
            qToLittleEndian<quint32>(timestamp%1000000,packet.epsilonData.data()+10);
            emit session->sensorReadingReceived(packet);
        }
        f.transport->clear();const auto before=reads;
        QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection);
        waitUntil([&]{return reads>before;},"auto UTC poll completes");
        return f.transport->writes();
    };
    require(poll(50,300000).isEmpty() && poll(52,300000).isEmpty() && poll(54,300000).isEmpty(),"ambiguous phase never anchors");
    require(poll(56).isEmpty() && poll(56).isEmpty() && poll(58).isEmpty(),"one edge cannot count twice");
    auto w=poll(60);
    require(w.size()==3 && w[0].address==0x1070 && w[0].value==1700000060 && w[1].address==0x1074 && w[1].value==60 &&
        w[2].address==0x1078 && w[2].value==1 && (f.controller.hardwareValues().value(0x1060)&2),"anchor commit and atomic verification");
    require(poll(62).isEmpty(),"confirmed anchor is not rewritten");
    w=poll(64,0,1);require(w.size()==1 && w[0].address==0x1078 && w[0].value==2 && !(r[0x1060]&2),"jump revokes our anchor");
    require(poll(66).isEmpty() && poll(68).isEmpty(),"fresh samples after a jump");
    f.transport->failWriteAddress=0x1078;
    require(poll(70).size()==3 && !(r[0x1060]&2) && f.controller.ready(),"sequence race reads back without retry");
    f.transport->failWriteAddress=0xffffffff;
    require(poll(72).isEmpty() && poll(74).isEmpty() && poll(76).size()==3,"requalify after a race");
    w=poll(78,0,0,false);require(w.size()==1 && w[0].value==2,"stale samples cannot sustain an anchor");
    r[0x1060]=0x305;
    require(poll(80).isEmpty() && poll(82).isEmpty() && poll(84).isEmpty(),"stale serial tag blocks commit");
    r[0x1060]=0x30d;
    f.transport->ignoreWriteAddress=0x1070; // stale staging register despite a successful write response
    require(poll(86).isEmpty() && poll(88).isEmpty(),"recovery restarts qualification");
    w=poll(90);
    require(w.size()==4 && w.last().address==0x1078 && w.last().value==2 && !(r[0x1060]&2),
        "wrong UTC readback revokes the commit even when the valid bit was set");
    r[0x1060]=0x30f;
    require(poll(92,0,1).isEmpty(),"foreign anchor is not overwritten or revoked");
}
void utcHoldover(){
    Fixture f;auto& r=f.transport->regs;
    r[0x1004]=1;r[0x1068]=100000000;r[0x6204]=1;
    f.connect();
    auto* session=f.controller.findChild<FpgaDeviceSession*>();
    QTimer* timer=nullptr;
    for(auto* t:f.controller.findChildren<QTimer*>())if(t->interval()==2000)timer=t;
    require(timer && session,"holdover uses real status polling");timer->stop();
    QJsonObject clock,recorded;
    QObject::connect(&f.controller,&FpgaDeviceController::utcPairingProgress,&f.controller,
        [&](int,qint64,const QJsonObject& value){clock=value;});
    QObject::connect(&f.controller,&FpgaDeviceController::snapshot,&f.controller,[&](quint64,const QJsonObject& event){
        if(event["status_refresh"].toBool())recorded=event["utc_clock"].toObject();
    });
    constexpr quint64 start=(1ULL<<54)+17, epoch=1700000000000000ULL, hz=99999437;
    const auto reg64=[&](int addr,quint64 value){r[addr]=quint32(value);r[addr+4]=quint32(value>>32);};
    const auto poll=[&](int second,quint32 period=99999437,int filter=0x3f,int jump=0,int satellites=-1){
        const quint64 tick=start+second*hz+(period==100012611 ? (second-10)*13174 : 0);
        const quint64 utc=epoch+(second+jump)*1000000LL;
        reg64(0x1010,tick);
        if (period) {
            r[0x1060]=0x30d|(r[0x1060]&2);r[0x1048]=period;r[0x104c]=second;
            reg64(0x1050,tick);reg64(0x1058,utc);
            FpgaSensor::Reading packet;packet.kind=FpgaSensor::SensorKind::Epsilon;
            packet.source=0x42;packet.flags=5;packet.epsilonMessageId=0x50;
            packet.validity.structure=packet.validity.measurement=true;packet.timestamp=tick;
            packet.epsilonData=QByteArray(102,0);packet.epsilonData[2]=char(filter);
            qToLittleEndian<quint32>(utc/1000000,packet.epsilonData.data()+6);
            emit session->sensorReadingReceived(packet);
            if (filter==0x1d) { // 0x59 time_valid also stayed set after antenna loss
                packet.epsilonMessageId=0x59;packet.epsilonData=QByteArray(74,0);
                qToLittleEndian<quint32>(utc/1000000,packet.epsilonData.data());packet.epsilonData[72]=113;
                emit session->sensorReadingReceived(packet);
            }
            if (satellites>=0) {
                packet.epsilonMessageId=0x5a;packet.epsilonData=QByteArray(9,0);packet.epsilonData[8]=char(satellites);
                emit session->sensorReadingReceived(packet);
            }
        } else r[0x1060]=0;
        f.transport->clear();recorded={};
        QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection);
        waitUntil([&]{return !recorded.isEmpty();},"UTC mapping captured in status refresh");
        require(clock==recorded,"UI and archive use the same clock");
        return f.transport->writes();
    };
    require(poll(0,hz,0x1d).isEmpty() && poll(2,hz,0x1d).isEmpty() && poll(4,hz,0x1d).isEmpty() &&
        clock["state"]=="waiting" && !clock.contains("utc_us"),"cold start: initialized UTC alone is not satellite time");
    poll(6,hz,0x1d,0,7);poll(8,hz,0x1d,0,7);poll(10,hz,0x1d,0,7); // satellite time without 3D
    require(clock["state"]=="locked" && clock["hz"].toDouble()==hz && clock["base_tick"].toString()==QString::number(start+10*hz),
        "confirmed UTC disciplines the FPGA clock without losing tick precision");
    auto w=poll(12,100012611); // stale fix still looks good, as does the hardware PPS status
    require(w.size()==1 && w[0].address==0x1078 && w[0].value==2 && clock["state"]=="holdover" && clock["reason"]=="frequency",
        "changing only PPS quality retires our hardware anchor");
    for(int second:{14,16,18,220})require(poll(second,100012611,0x1d).isEmpty(),"bad PPS cannot re-anchor");
    require(clock["state"]=="holdover" && clock["hz"].toDouble()==hz &&
        clock["utc_us"].toString().toULongLong()==epoch+220000000+27666,
        "210 slow pulses do not impose the observed ~28 ms error on UTC");
    poll(222,0);
    require(clock["utc_us"].toString().toULongLong()==epoch+222000000 && clock["drift_us"].toInt()==4240,
        "no pulses or serial tags: advance from the independent counter with frozen calibration");
    require(poll(224,hz,0x3f,1).isEmpty() && clock["reason"]=="jump" && clock["state"]=="holdover",
        "do not jump to a different second on return");
    require(poll(226).isEmpty() && poll(228).isEmpty() && clock["state"]=="reacquiring" && clock.contains("utc_us"),
        "reacquisition still uses holdover");
    require(poll(230).size()==3 && clock["state"]=="locked", "third fresh match and readback resume synchronization");
    poll(232,hz,0x3f,0,0); // fresh zero satellites overrides a lingering fix
    require(clock["state"]=="holdover" && clock["reason"]=="gnss", "no satellite evidence even with nominal PPS");
    poll(234,100003000); // within capture window but too far from the calibrated rate
    require(clock["reason"]=="frequency" && clock["hz"].toDouble()==hz,"tracking gate protects calibration");
    poll(5231,0);
    require(clock["state"]=="expired" && !clock.contains("utc_us"),"expired budget never publishes guessed UTC");
    poll(5232);poll(5234);poll(5236);
    require(clock["state"]=="locked", "matching satellite time can recover after expiry");
    poll(1,0);
    require(clock["state"]=="waiting" && !clock.contains("utc_us"),"counter reset discards the previous epoch");
    r[0x1060]=0x30f;
    require(poll(3).isEmpty() && poll(5).isEmpty() && poll(7).isEmpty() && clock["state"]=="locked" &&
        poll(9,hz,0x1d).isEmpty() && clock["state"]=="holdover", "foreign anchor is qualified but never changed");
    f.controller.disconnectDevice();require(clock.isEmpty(),"disconnect forgets the clock");
}
void backgroundRefresh(){
    Fixture f;f.connect();
    const auto legacyWarnings=[&] {
        return std::count_if(f.records.cbegin(),f.records.cend(),[](const LogRecord& r) {
            return r.level==LogLevel::Warning && r.message.contains(QStringLiteral("不支持 SDFM300 启停"));
        });
    };
    require(legacyWarnings()==1,"legacy firmware warns that receiver control cannot stop the rangefinder");
    QTimer *statusTimer=nullptr;
    for(auto *timer:f.controller.findChildren<QTimer*>())
        if(timer->interval()==2000)statusTimer=timer;
    require(statusTimer,"periodic status timer exists");
    int stateChanges=0,readbacks=0;
    bool uiBusy=false;
    QJsonObject lastOperation;
    QObject::connect(&f.controller,&FpgaDeviceController::snapshot,&f.controller,
        [&](quint64,const QJsonObject& event){
            if(event["event"]=="operation_completed" || event["event"]=="operation_failed") lastOperation=event;
        });
    QObject::connect(&f.controller,&FpgaDeviceController::connectionChanged,&f.controller,
        [&](bool,bool busy,const QString&){++stateChanges;uiBusy=busy;});
    QObject::connect(&f.controller,&FpgaDeviceController::hardwareValuesChanged,&f.controller,
        [&](const auto&){++readbacks;});
    for(int cycle=0;cycle<3;++cycle){
        f.transport->regs[0x701c]=20+cycle;
        f.transport->regs[0x6010]=4800+cycle*1200;
        QMetaObject::invokeMethod(statusTimer,"timeout",Qt::DirectConnection);
        waitUntil([&]{return readbacks==cycle+1;},"background read completes");
        require(lastOperation["status_refresh"].toBool(),"background refresh keeps the recording segment");
        require(stateChanges==0&&!uiBusy,"automatic refresh never toggles page busy state or completion text");
        require(readbacks==cycle+1&&f.controller.hardwareValues().value(0x701c)==quint32(20+cycle),"silent refresh still publishes fresh hardware values");
        require(f.controller.hardwareValues().value(0x6010)==quint32(4800+cycle*1200),"periodic refresh reads changed sensor baud rather than cached presets");
    }
    f.transport->clear();f.transport->holdResponses=true;
    QMetaObject::invokeMethod(statusTimer,"timeout",Qt::DirectConnection);
    require(!f.controller.busy()&&!uiBusy&&f.transport->commands.size()==1,"background read leaves local and remote controls available");
    f.controller.setDac(1,true);
    require(uiBusy&&stateChanges==1,"user operation takes priority over background refresh");
    require(f.transport->commands.size()==1,"foreground command waits for in-flight read response");
    f.transport->holdResponses=false;f.finish();
    require(!uiBusy&&stateChanges==2&&f.transport->regs.value(0x3104)==1,"user operation completes rather than being rejected by polling");
    require(lastOperation["status_refresh"]==false,"foreground write does not inherit interrupted refresh marker");
    require(legacyWarnings()==1,"background reads do not repeat the legacy SDFM300 warning");
    require(f.diagnostics.isEmpty(),"background overlap generates no rejection");
    stateChanges=0;f.controller.refresh();
    require(uiBusy,"manual refresh retains visible progress");f.finish();
    require(lastOperation["status_refresh"].toBool(),"manual readback keeps the recording segment");
    require(stateChanges==2&&!uiBusy,"manual refresh retains completion notification");
    f.transport->regs[0x5024]=0;
    QMetaObject::invokeMethod(statusTimer,"timeout",Qt::DirectConnection);
    waitUntil([&]{return !f.controller.ready();},"background version failure completes");
    require(lastOperation["event"]=="operation_failed" && lastOperation["status_refresh"].toBool(),"failed readback remains identifiable");
    require(!f.controller.ready()&&stateChanges==3&&!f.diagnostics.isEmpty(),"background version failure remains visible and disables writes");
}
void commandTimeoutAttribution(){
    for (int scenario=0;scenario<3;++scenario) {
        Fixture f;f.connect();f.transport->clear();f.transport->holdResponses=true;
        auto *session=f.controller.findChild<FpgaDeviceSession*>();
        quint32 sentSequence=0;quint16 sentMessage=0;
        QObject::connect(session,&FpgaDeviceSession::commandSent,&f.controller,[&](const QByteArray& bytes) {
            FpgaVlp1::StreamParser parser;
            const auto frames=parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size());
            require(frames.size()==1,"timeout test captures a complete command");
            sentSequence=frames.front().header.sequence;sentMessage=frames.front().header.message;
        });
        if (scenario==0) {
            QTimer *statusTimer=nullptr;
            for (auto *timer:f.controller.findChildren<QTimer*>())if(timer->interval()==2000)statusTimer=timer;
            require(statusTimer,"periodic status timer exists for timeout attribution");
            QMetaObject::invokeMethod(statusTimer,"timeout",Qt::DirectConnection);
            require(sentSequence && sentMessage==2,"background read sequence captured");
        } else if (scenario==2) {
            session->writeRegisters(0x44,{1});
            require(sentSequence && sentMessage==3,"independent watchdog write sequence captured");
        }
        f.controller.setOperationLogContext(90,QStringLiteral("foreground-operation"),QStringLiteral("active-session"));
        if (scenario!=2) {
            f.controller.setDac(1,true);
            require(f.controller.busy(),"foreground operation started");
            require(sentSequence && (scenario==0?sentMessage==2:sentMessage==3),"expected command remains on the wire");
        }
        const auto timedOutSequence=sentSequence;
        const auto timedOutMessage=sentMessage;
        emit session->commandTimedOut(timedOutSequence,timedOutMessage);
        require(!f.controller.busy(),"timeout retains operation cancellation behavior");
        int unrelated=0,failures=0;
        for (const auto& record:f.records) {
            if (record.fields.value("event")=="fpga_unrelated_command_timeout") {
                ++unrelated;
                require(record.fields.value("command_sequence").toUInt()==timedOutSequence &&
                        record.fields.value("command_message").toUInt()==timedOutMessage,
                        "independent timeout records its own command identity");
                require(record.correlation_id.isEmpty() && record.session_id.isEmpty() && !record.fields.contains("operation"),
                        "independent timeout never inherits a foreground context or operation");
            } else if (record.fields.value("event")=="fpga_operation_diagnostic" && record.level==LogLevel::Error) {
                ++failures;
                if (scenario==2) {
                    require(record.correlation_id.isEmpty() && record.session_id.isEmpty() &&
                            record.fields.value("operation").toString().isEmpty(),"idle watchdog failure remains independent");
                } else {
                    require(record.correlation_id==QStringLiteral("foreground-operation") && record.session_id==QStringLiteral("active-session"),
                            "foreground failure retains its original context");
                    require(record.message.contains(scenario==0?QStringLiteral("另一条命令超时"):QStringLiteral("命令超时")),
                            "foreground failure describes the timed out command accurately");
                }
            }
        }
        require(unrelated==(scenario==1?0:1) && failures==1,"matching and unrelated timeouts take distinct diagnostic paths");
        if (scenario==0) require(f.transport->writes().isEmpty(),"cancelled foreground write is never sent behind the timed out read");
        f.controller.clearOperationLogContext(90);
        f.transport->holdResponses=false;
        QCoreApplication::processEvents();
    }
}
void independentAndAcquisition(){
    Fixture f;f.connect();f.transport->clear();f.controller.setWaveform(0,true);f.finish();
    for(const auto &c:f.transport->writes())require(c.address==4||inPage(c.address,0x2000),"independent WMS never writes DAC/ADC/DLIA");
    f.transport->clear();f.controller.setDac(1,true);f.finish();for(const auto &c:f.transport->writes())require(c.address==4||inPage(c.address,0x3000),"independent DAC never changes upload controls or other modules");
    f.transport->clear();f.controller.setAcquisition(true);f.finish();const auto writes=f.transport->writes();
    const int w0=indexOfWrite(writes,0x2004,1),w1=indexOfWrite(writes,0x2104,1),d0=indexOfWrite(writes,0x5004,1),d1=indexOfWrite(writes,0x5104,1),a0=indexOfWrite(writes,0x4004,1),a1=indexOfWrite(writes,0x4104,1);
    require(w0>=0&&w1>=0&&d0>w1&&d1>d0&&a0>d1&&a1>a0,"acquisition starts WMS labels before DLIA before both ADCs");
    for(const auto &c:writes)require(!inPage(c.address,0x3000),"acquisition never starts DAC");
    require(indexOfWrite(writes,0x2c,0xffffffff)>=0&&indexOfWrite(writes,0x30,0xffffffff)>=0&&indexOfWrite(writes,0x7004,1)>=0&&indexOfWrite(writes,0x8004,1)>=0,"acquisition restores complete stream masks and enables STREAM/USB without reset pulses");
    f.transport->clear();f.controller.setAcquisition(false);f.finish();const auto stop=f.transport->commands;
    const int sa0=indexOfWrite(stop,0x4004,0),sa1=indexOfWrite(stop,0x4104,0),sd0=indexOfWrite(stop,0x5004,0);
    require(sa0>=0&&sa1>sa0&&sd0>sa1,"stop disables both ADCs before DLIA");
    bool fifoRead=false;for(int i=sa1+1;i<sd0;++i)if(stop[i].message==2&&stop[i].address==0x4020)fifoRead=true;
    require(fifoRead,"stop observes drained ADC FIFO before disabling DLIA");
    for(const auto &c:f.transport->writes())require(!inPage(c.address,0x2000)&&!inPage(c.address,0x3000)&&c.address!=4,"stop preserves WMS, DAC and global enable");
}
void waveCycleDiagnostics()
{
    Fixture f;
    f.transport->regs[0x2010]=f.transport->regs[0x2110]=100000;
    f.connect();
    auto* session=f.controller.findChild<FpgaDeviceSession*>();
    QVector<LogRecord> events;
    QObject::connect(&f.controller,&FpgaDeviceController::logRecordGenerated,&f.controller,[&](const LogRecord& r){
        if (r.fields.value("event")=="fpga_wave_cycle") events.append(r);
    });
    auto push=[&](quint16 source, quint32 cycle, quint32 flags, bool fragment=false){
        std::vector<std::uint8_t> payload;
        append16(payload,2); append16(payload,0); append32(payload,1000000);
        append32(payload,fragment ? 10000 : 2); append16(payload,0); append16(payload,fragment ? 2 : 1);
        for (auto value : {0,2,8,0,11,12,13,14}) append32(payload,value);
        auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,cycle,source,0x1001,payload,true,flags,quint64(cycle)+1,cycle);
        session->ingestReplayBytes(QByteArray(reinterpret_cast<const char*>(wire.data()),wire.size()));
    };
    push(0x30,0xffffffff,3); push(0x30,0,3); push(0x31,17,3);
    require(events.isEmpty(),"cycle wrap and independent lanes do not report loss");
    push(0x30,3,3);
    require(events.size()==1 && events.last().level==LogLevel::Warning && events.last().fields.value("skipped_ids")==2
            && events.last().fields.value("complete").toBool(),"jump warns without invalidating current good cycle");
    f.controller.setAcquisition(false);
    push(0x30,4,0x23);
    const auto tail=events.last();
    require(tail.level==LogLevel::Info && tail.fields.value("stop_tail").toBool() && !tail.fields.value("complete").toBool()
            && tail.fields.value("declared_points")==2 && tail.fields.value("expected_points")==10000
            && tail.fields.value("shortfall_points")==9998 && tail.fields.value("missing_points")==0,
            "firmware stop tail reports nominal deficit separately from transport gaps");
    push(0x31,18,0x2b);
    require(events.last().level==LogLevel::Warning && events.last().fields.value("overflow").toBool(),
            "overflow during stop is never downgraded");
    push(0x31,19,0x23,true);
    f.finish();
    require(events.last().level==LogLevel::Warning && events.last().fields.value("continuity_error").toBool()
            && events.last().fields.value("missing_points")==9998 && events.last().fields.value("received_points")==2,
            "missing fragments at explicit drain remain warnings");
    const auto before=events.size();
    push(0x30,200,3);
    require(events.size()==before,"restart resets continuity watermark");
    f.controller.setRawEnabled(false);
    push(0x30,201,0x23);
    require(events.size()==before+1 && events.last().level==LogLevel::Warning && !events.last().fields.value("draining").toBool(),
            "RAW-only stop does not mask DLIA faults");
    f.finish();

    auto raw=[&](quint16 source, quint32 cycle, quint32 flags=7, quint64 tick=0){
        std::vector<std::uint8_t> payload;
        append16(payload,1); append16(payload,24);
        for (auto value : {1000000,2,0,0,11,12}) append32(payload,value);
        auto wire=FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Data,cycle,source,0x1000,payload,true,flags,tick ? tick : quint64(cycle)+1,cycle);
        session->ingestReplayBytes(QByteArray(reinterpret_cast<const char*>(wire.data()),wire.size()));
    };
    f.controller.setAcquisition(true);f.finish();
    f.controller.setRawEnabled(true);f.finish();
    raw(0x20,81021); raw(0x21,81020);
    f.controller.setAcquisition(false);
    push(0x30,81022,0x27); push(0x31,81021,0x37);
    f.finish();
    require(events.last().fields.value("stop_tail").toBool(),"stop captures the DLIA boundary");
    f.controller.setAcquisition(true);f.finish();
    f.controller.setRawEnabled(true);f.finish();
    events.clear();
    // A RAW framer can hold its last bank until it sees the next scan.
    raw(0x20,81022); raw(0x21,81021);
    raw(0x20,82615); raw(0x21,82614);
    require(events.isEmpty(),"delayed ADC tails must not bridge the 1592 stopped scans on either lane");
    raw(0x20,82617); raw(0x21,82617);
    require(events.size()==2 && events[0].fields.value("skipped_ids")==1 && events[1].fields.value("skipped_ids")==2,
            "the first new ADC cycle immediately anchors real gap detection");

    f.controller.setAcquisition(false);
    push(0x30,82618,0x27); push(0x31,82618,0x27);
    f.finish();
    f.controller.setAcquisition(true);f.finish();
    f.controller.setRawEnabled(true);f.finish();
    events.clear();
    raw(0x20,82618,0x2f);
    require(events.size()==1 && events.last().level==LogLevel::Warning && events.last().fields.value("overflow").toBool(),
            "a delayed ADC tail still reports overflow");
    raw(0x20,83000); raw(0x21,83000); raw(0x21,83002);
    require(events.size()==2 && events.last().fields.value("source_id")==0x21 && events.last().fields.value("skipped_ids")==1,
            "a lane with no delayed ADC tail still detects loss after its first new cycle");

    // Only DLIA1 sends a stop tail. ADC0's last bank is released on restart;
    // the two lanes need not share cycle IDs or scan phase.
    constexpr quint64 stop=quint64(180)<<32;
    constexpr quint64 restart=stop+297000000;
    f.transport->responseTick=stop;
    f.controller.setAcquisition(false);
    push(0x31,83003,0x27);
    f.finish();
    f.transport->responseTick=restart;
    f.controller.setAcquisition(true);f.finish();
    f.controller.setRawEnabled(true);f.finish();
    events.clear();
    int delivered=0;
    QObject::connect(&f.controller,&FpgaDeviceController::adcCycleReady,&f.controller,[&]{ ++delivered; });
    raw(0x20,83001,7,stop-500000);
    raw(0x20,83298,7,restart+500000);
    require(events.isEmpty() && delivered==2,"a delayed ADC bank without a DLIA tail is delivered but cannot bridge a stop");
    // WMS keeps running: the first new scan may start before the redundant
    // empty drain in the start transaction, but after the real stop.
    raw(0x21,83300,7,restart-100000);
    raw(0x21,83302,7,restart+1900000);
    raw(0x20,83300,7,restart+2500000);
    require(events.size()==2 && events[0].fields.value("source_id")==0x21 && events[0].fields.value("skipped_ids")==1
            && events[1].fields.value("source_id")==0x20 && events[1].fields.value("skipped_ids")==1,
            "both lanes detect loss immediately after their first new scan");

    // A single-channel stop with no DLIA tails must not reset the peer.
    f.transport->responseTick=restart+5000000;
    f.controller.executeOperation({{"op","channel_acquisition"},{"channel",1},{"enabled",false}});f.finish();
    f.controller.executeOperation({{"op","channel_acquisition"},{"channel",1},{"enabled",true}});f.finish();
    events.clear();
    raw(0x21,83303,0x2f,restart+2900000);
    raw(0x21,83304,7,restart+3900000);
    raw(0x21,83600,7,restart+299900000);
    raw(0x20,83302,7,restart+4500000);
    require(events.size()==2 && events[0].level==LogLevel::Warning && events[0].fields.value("overflow").toBool()
            && events[1].fields.value("source_id")==0x20 && events[1].fields.value("skipped_ids")==1,
            "old banks retain fault evidence without masking a live peer's gap");

    f.transport->responseTick=restart+301000000;
    f.controller.setRawEnabled(false);f.finish();
    f.controller.setRawEnabled(true);f.finish();
    events.clear();
    raw(0x20,83598,7,restart+300500000);
    raw(0x20,83900,7,restart+602500000);
    raw(0x20,83902,7,restart+604500000);
    require(events.size()==1 && events.last().fields.value("skipped_ids")==1,
            "RAW-only restart separates old banks from the first live cycle");

    f.controller.disconnectDevice();
    f.transport->responseTick=0;f.connect();
    events.clear();
    raw(0x20,1); raw(0x20,3);
    require(events.size()==1 && events.last().fields.value("skipped_ids")==1,
            "a new connection cannot inherit the previous FPGA clock boundary");
}
void restartClearsDliaState(){
    Fixture f;f.connect();
    f.transport->regs[0x501c]=20000;f.transport->regs[0x511c]=10000;
    for(int attempt=0;attempt<2;++attempt){
        f.transport->regs[0x500c]=f.transport->regs[0x510c]=0x84;
        f.transport->clear();f.controller.setAcquisition(true);f.finish();
        const auto commands=f.transport->commands;
        const int a0=indexOfWrite(commands,0x4004,0),a1=indexOfWrite(commands,0x4104,0);
        const int d1=indexOfWrite(commands,0x5104,0),resetAdc=indexOfWrite(commands,0x4004,2);
        const int resetD0=indexOfWrite(commands,0x5004,2),resetD1=indexOfWrite(commands,0x5104,2);
        const int enable=indexOfWrite(commands,0x5004,1);
        require(a0>=0&&a1>a0&&d1>a1&&resetAdc>d1&&resetD0>resetAdc&&resetD1>resetD0&&enable>resetD1,"restart drains producers before resetting and enabling consumers");
        bool adcCommitted=false,peerCommitted=false,d0Committed=false,d1Committed=false;
        for(int i=resetD1+1;i<enable;++i)if(commands[i].message==5){adcCommitted|=commands[i].source==0x20;peerCommitted|=commands[i].source==0x21;d0Committed|=commands[i].source==0x30;d1Committed|=commands[i].source==0x31;}
        require(adcCommitted&&peerCommitted&&d0Committed&&d1Committed,"restart commits retained ADC and both DLIA settings before enabling");
        require(f.transport->regs[0x500c]==0&&f.transport->regs[0x510c]==0,"restart clears sticky DLIA error state");
        require(f.transport->regs[0x504c]==20000&&f.transport->regs[0x514c]==10000,"restart preserves different per-channel output rates");
        for(const auto &c:f.transport->writes())require(!((c.address>=0x4010&&c.address<=0x403c)||(c.address>=0x4110&&c.address<=0x413c)||(c.address>=0x5010&&c.address<=0x5054)||(c.address>=0x5110&&c.address<=0x5154)),"start never overwrites user sampling or demodulation parameters");
        require(f.diagnostics.isEmpty(),"restart completes without diagnostics");
        f.controller.setAcquisition(false);f.finish();
    }
    f.transport->failWriteAddress=0x5004;f.transport->failWriteValue=2;f.transport->clear();
    f.controller.setAcquisition(true);f.finish();
    require(indexOfWrite(f.transport->commands,0x4004,1)<0&&indexOfWrite(f.transport->commands,0x4104,1)<0,"failed preparation must not enable ADC capture");
}
void configurationAndFailure(){
    Fixture f;f.connect();FpgaControlConfig config;
    f.transport->clear();config.adcRateHz=2000000;f.controller.applyConfiguration(config,"adc");
    config.dac[0].spiClockHz=22222223;f.controller.applyConfiguration(config,"wms");
    require(f.transport->writes().isEmpty(),"legacy firmware rejects fast ADC and DDR before writes");
    config=FpgaControlConfig{};config.adcRateHz=500000;f.transport->clear();f.controller.applyConfiguration(config);f.finish();
    bool peerCommitted=false;
    for(const auto& cmd:f.transport->commands)if(cmd.message==5 && cmd.source==0x21)peerCommitted=true;
    require(peerCommitted,"ADC1 expected cycle count is committed separately from the shared clock");
    int rateWrites=0;for(const auto &c:f.transport->writes()){if(c.address==0x4010){++rateWrites;require(c.value==500000,"shared ADC requested rate");}require(c.address!=0x4110&&c.address!=0x4130&&c.address!=0x4134,"ADC1 common PHY registers remain read only");}
    require(rateWrites==1&&f.controller.hardwareValues().value(0x4114)==500000,"only ADC0 programs shared rate and both actual rates read back");
    int pendingPolls=0;bool shadowRead=false;for(const auto &c:f.transport->commands){if(c.message==2&&c.address==0x2008&&c.count==1)++pendingPolls;if(c.message==2&&c.address==0x2010)shadowRead=true;}
    require(pendingPolls>=3&&shadowRead,"configuration checks shadow and waits pending to clear");
    f.transport->clear();f.transport->failWriteAddress=0x2010;f.controller.applyConfiguration(config);f.finish();
    require(!f.diagnostics.isEmpty(),"failed write reports diagnostic");
    bool failed=false;for(const auto &c:f.transport->commands){if(failed)require(c.message==2,"failed operation cannot continue downstream side effects");if(c.message==3&&c.address==0x2010)failed=true;}require(failed,"failure injected at WMS shadow");
}
void scopedConfiguration(){
    for(const QString section:{QString("wms"),QString("dlia"),QString("acquisition")}) {
        Fixture f;f.connect();FpgaControlConfig config;f.transport->clear();
        f.controller.applyConfiguration(config,section);f.finish();
        require(f.diagnostics.isEmpty(),"scoped configuration completes");
        bool selected=false;
        for(const auto &c:f.transport->writes()) {
            const bool wms=c.address>=0x2000&&c.address<0x3200;
            const bool dlia=(c.address>=0x5010&&c.address<=0x5020)||(c.address>=0x5110&&c.address<=0x5120);
            require(section=="wms"||!wms,"other sections never write WMS or DAC");
            require(section=="dlia"||!dlia,"other sections never write DLIA parameters");
            require(section=="acquisition"||c.address!=0x4010,"other sections never write ADC rate");
            selected|=section=="wms"?wms:section=="dlia"?dlia:c.address==0x4010;
        }
        require(selected,"selected section writes parameters");
    }
    Fixture f;f.connect();FpgaControlConfig config;config.adcRateHz=1000;
    f.transport->clear();f.controller.applyConfiguration(config,"dlia");f.finish();
    require(f.diagnostics.isEmpty(),"DLIA validates against device ADC rate, not unrelated edits");
    f.transport->clear();f.controller.applyConfiguration(config,"acquisition");f.finish();
    require(f.transport->writes().isEmpty(),"ADC reduction cannot invalidate existing DLIA output rate");
    f.transport->clear();f.controller.applyConfiguration(config,"invalid");f.finish();
    require(f.transport->writes().isEmpty(),"unknown section cannot write hardware");

    // AI8-only apply must leave a live ADC/DLIA/RAW acquisition running.
    f.controller.setAcquisition(true);f.finish();f.controller.setRawEnabled(true);f.finish();
    config.ai8.channel=2;f.transport->clear();f.diagnostics.clear();
    f.controller.applyConfiguration(config,"ai8");f.finish();
    require(f.diagnostics.isEmpty() && f.transport->regs.value(0x661c)==2,"AI8 accepts polling changes with an unrelated low draft ADC rate");
    for(const auto &command:f.transport->writes())
        require(command.address>=0x6600 && command.address<0x6700,"AI8 only writes its polling registers");
    require((f.transport->regs.value(0x4004)&1) && (f.transport->regs.value(0x5104)&1) && f.transport->regs.value(0x50)==3,"AI8 apply preserves live sampling and raw upload");
    f.controller.setSensorEnabled(0x46,true);f.finish();
    config.adcRateHz=500000;config.ai8.channel=3;f.transport->clear();f.diagnostics.clear();
    f.controller.applyConfiguration(config,"adc");f.finish();
    require(f.diagnostics.isEmpty() && f.transport->regs.value(0x4014)==500000 && f.transport->regs.value(0x661c)==2,
        "ADC apply succeeds while AI8 is active and preserves its channel");
    for(const auto &command:f.transport->writes())
        require(command.address<0x6600 || command.address>=0x6700,"ADC never writes AI8 polling registers");
}
void dacChannelParity(){
    Fixture f;
    f.connect();
    FpgaControlConfig config;
    auto legacy = config;
    legacy.dac[0].clearCode=0x8ea15;
    legacy.dac[0].minCode=0x1f5e7;
    legacy.dac[0].maxCode=0xa65e8;
    auto saved=legacy.toJson();
    require(FpgaControlConfig::fromJson(saved).dac[0].minCode==0x1f5e7,"retain newly edited limits");
    saved.remove("dacConnectorVoltage");
    require(FpgaControlConfig::fromJson(saved).toJson()==config.toJson(),"remove obsolete forced DAC1 clamp from legacy presets");
    for (int ch=0; ch<2; ++ch) {
        f.controller.setDac(ch,true); f.finish();
        require(f.transport->regs.value(0x3004+ch*0x100)==1,"independent enable works on both DACs");
        config.wms[ch].bias=-536870912;
        config.dac[ch].minCode=123;
        config.dac[ch].offset=-42;
    }
    f.controller.applyConfiguration(config,"wms"); f.finish();
    for (int ch=0; ch<2; ++ch) {
        require(f.transport->regs.value(0x2018+ch*0x100)==quint32(-536870912)
            && f.transport->regs.value(0x3018+ch*0x100)==123
            && f.transport->regs.value(0x3038+ch*0x100)==quint32(-42),"both DACs retain requested signed bias and DAC settings");
    }
}
void rawAndBusy(){
    Fixture f;f.connect();f.controller.setConfiguration(FpgaControlConfig::fromJson({{"rawWindowSeconds",1}}));f.transport->clear();
    f.transport->holdResponses=true;f.controller.setRawEnabled(true);const auto commands=f.transport->commands.size();f.controller.setWaveform(1,true);require(f.transport->commands.size()==commands,"busy controller rejects overlapping operation");
    f.controller.setTemperature(std::numeric_limits<double>::quiet_NaN());
    require(f.controller.busy()&&f.transport->commands.size()==commands,"invalid overlapping request must not abort in-flight RAW operation");
    f.transport->holdResponses=false;f.finish();for(const auto &c:f.transport->writes())require(c.address==0x50||c.address==0x403c||c.address==0x413c,"RAW streaming is not ADC acquisition enable");
    bool maskVerified=false;for(const auto &c:f.transport->commands)if(c.message==2&&c.address==0x50&&c.count==1)maskVerified=true;require(maskVerified,"RAW high mask write is independently verified before proceeding");
    f.transport->clear();QElapsedTimer observation;observation.start();
    waitUntil([&]{return observation.elapsed()>11000;},"observe RAW beyond the former default window",12500);
    require(f.transport->regs.value(0x50)==3&&f.transport->regs.value(0x403c)==1&&f.transport->regs.value(0x413c)==1,
        "RAW remains enabled beyond ten seconds and ignores a saved legacy window");
    require(f.transport->writes().isEmpty(),"elapsed time never sends a RAW stop command");
    f.transport->regs[0x7020]=f.transport->regs[0x7024]=16; // Framer retains the tail until RAW masking finalizes it.
    f.controller.setRawEnabled(false);f.finish();
    require(f.transport->regs.value(0x403c)==0&&f.transport->regs.value(0x413c)==0,"RAW stop clears both enables");
    require(indexOfWrite(f.transport->commands,0x50,0)>indexOfWrite(f.transport->commands,0x413c,0),"stop RAW producers before closing upload gate");
    int drainReads=0;for(const auto &c:f.transport->commands)if(c.message==2&&c.count==1&&(c.address==0x7020||c.address==0x7024))++drainReads;
    require(drainReads>=2,"RAW stop waits for both finalized RAW frame buffers");
}
void sensorUploadAndFailure(){
    Fixture f;f.transport->regs[0x2c]=0x7d;f.transport->regs[0x30]=0;f.transport->regs[0x7004]=0;f.transport->regs[0x50]=3;f.connect();
    f.transport->clear();f.controller.setSensorEnabled(0x40,true);f.finish();
    require(f.transport->regs.value(0x2c)==0xffffffff&&f.transport->regs.value(0x30)==0xffffffff&&f.transport->regs.value(0x7004)==1&&f.transport->regs.value(0x8004)==1,"sensor enable restores management/time upload bits and STREAM/USB path");
    require(f.transport->regs.value(0x50)==3,"sensor enable does not turn off existing RAW upload");
    for(const auto &c:f.transport->writes())require(c.address!=0x6104&&c.address!=0x6704&&c.address!=0x1004&&c.address!=0x50,"upload preparation never starts HC2A, motor, time or modifies RAW mask");
    f.transport->clear();f.transport->failWriteAddress=0x2c;f.controller.setAcquisition(true);f.finish();
    const auto attemptedWrites=f.transport->writes();
    require(attemptedWrites.size()==1&&attemptedWrites.front().address==0x2c,"upload mask failure aborts before acquisition side effects");
    f.transport->failWriteAddress=0xffffffff;f.transport->regs[0x8004]=0;f.controller.refresh();f.finish();f.transport->clear();f.controller.setAcquisition(true);
    require(!f.controller.ready()&&f.transport->commands.isEmpty(),"observed disabled USB path removes readiness and forbids blind write recovery");
}
void temperature(){
    Fixture f;f.connect();
    for (quint32 hidden : {7u,8u}) {
        f.transport->regs[0x661c]=hidden;
        f.transport->clear();f.diagnostics.clear();
        f.controller.setTemperature(40.0);f.finish();
        require(!f.diagnostics.isEmpty() && f.transport->commands.last().address==0x661c,
                "legacy AI8 rejects a hidden hardware target after fresh readback");
        for (const auto& command : f.transport->commands)
            require(command.message==2,"legacy hidden target permits only register reads");
    }
    f.transport->regs[0x661c]=6;
    f.diagnostics.clear();f.transport->clear();f.controller.setTemperature(40.0);f.finish();
    require(f.diagnostics.isEmpty(),"verified AI8 setpoint completes without diagnostic failure");
    require((f.transport->regs.value(0x6658)>>16)==400,"AI8 actual setpoint confirmed by readback");
    bool result=false,actual=false;for(const auto &c:f.transport->commands){result|=c.message==2&&c.address==0x6648;actual|=c.message==2&&c.address==0x6654;}
    require(result&&actual,"AI8 reads result and actual setpoint after action");
    f.transport->clear();f.transport->failTemperature=true;f.controller.setTemperature(41.0);f.finish();
    require(f.transport->commands.size()==3&&f.transport->commands.last().message==0xb,"failed AI8 action stops after baseline, channel check and action");
    f.transport->failTemperature=false;f.transport->confirmTemperature=false;f.transport->clear();f.diagnostics.clear();f.controller.setTemperature(42.0);f.finish();
    require(!f.diagnostics.isEmpty(),"AI8 ACK without updated confirmation count or equal readback fails");
    f.transport->clear();f.controller.setTemperature(2200.0);f.finish();require(f.transport->commands.isEmpty(),"AI8 microdegree command rejects values beyond signed I32");
}
void ai8DisabledConfiguration(){
    Fixture f;f.transport->regs[0x6660]=200;f.transport->regs[0x6664]=1;f.connect();
    FpgaControlConfig config;config.ai8.channel=2;config.ai8.slaveAddress=7;config.ai8.timeoutMs=250;config.ai8.retryLimit=2;
    f.transport->clear();f.controller.applyConfiguration(config);f.finish();
    require(f.transport->regs.value(0x6614)==7&&f.transport->regs.value(0x661c)==2&&f.transport->regs.value(0x6660)==250&&f.transport->regs.value(0x6664)==2,"disabled AI8 applies verified address, channel, timeout and retries");
    f.controller.setSensorEnabled(0x46,true);f.finish();
    config.ai8.channel=3;f.transport->clear();f.controller.applyConfiguration(config);f.finish();
    require(f.transport->writes().isEmpty(),"enabled AI8 configuration changes rejected before any unrelated side effects");
}
void ptbHistoricalErrorRecovery(){
    Fixture f;f.connect();f.transport->regs[0x600c]=5;f.controller.refresh();f.finish();f.transport->clear();
    bool evidence=false;
    QObject::connect(&f.controller,&FpgaDeviceController::snapshot,[&](quint64,const QJsonObject &o){
        if(o.value("hardware_registers").toObject().value("0x0000600c").toInt()==5)evidence=true;
    });
    f.controller.setSensorEnabled(0x40,true);f.finish();
    require(evidence&&f.transport->regs.value(0x600c)==0,"PTB re-enable preserves evidence and acknowledges stale errors");
    require(indexOfWrite(f.transport->commands,0x600c,5)>=0,"PTB clears only observed error bits");
    f.transport->clear();f.controller.setSensorEnabled(0x40,false);f.finish();
    require(indexOfWrite(f.transport->commands,0x600c,5)<0,"disable never clears diagnostic evidence");
    f.transport->regs[0x600c]=1;f.controller.refresh();f.finish();f.transport->clear();f.transport->failWriteAddress=0x600c;
    f.controller.setSensorEnabled(0x40,true);f.finish();
    for(const auto &c:f.transport->commands)require(c.message!=0xb,"failed error acknowledgement aborts re-enable");
}
void sensorConfiguration(){
    Fixture f;f.connect();
    for(quint16 source:{0x40,0x42,0x43,0x44,0x45,0x46}) {
        const quint32 base=0x6000+(source-0x40)*0x100;
        for(bool enabled:{true,false}) {
            f.controller.setSensorEnabled(source,enabled);f.finish();f.transport->clear();f.diagnostics.clear();
            QJsonObject request{{"op","sensor_config"},{"source",source}};
            const bool uart=source==0x40 || source==0x42 || source==0x45;
            const quint32 address=uart?base+0x10:base+(source==0x46?0x2c:0x14);
            const quint32 value=uart?(source==0x40?9600:source==0x42?921600:460800):500;
            request[uart?"baud":"poll_ms"]=int(value);
            if(source==0x40)request["poll_ms"]=750;
            f.controller.configureSensor(request);f.finish();
            require(f.diagnostics.isEmpty() && f.controller.hardwareValues().value(address)==value,"sensor parameters succeed only after actual readback");
            require(bool(f.transport->regs.value(base+4)&1)==enabled,"parameter transaction restores prior enabled state");
            const int writeIndex=indexOfWrite(f.transport->commands,address,value);
            require(writeIndex>=0,"target parameter written over VLP1");
            bool stopped=false,verified=false,restarted=false;
            for(int i=0;i<f.transport->commands.size();++i) {
                const auto &command=f.transport->commands[i];
                if(command.message==0xb) {require(command.source==source,"parameter update never stops another sensor");stopped|=command.value==0&&i<writeIndex;restarted|=command.value==1&&i>writeIndex;}
                if(command.message==3)require((command.address&~255u)==base,"no acquisition or unrelated configuration writes");
                if(command.message==2 && command.address==address && i>writeIndex)verified=true;
                if(command.message==0xb && command.value==1)require(verified,"restore only after parameter verification");
            }
            require(stopped==enabled && restarted==enabled,"disabled channels remain disabled");
        }
    }
    f.transport->clear();f.controller.configureSensor({{"op","sensor_config"},{"source",0x40},{"baud",115200}});
    require(f.transport->commands.isEmpty(),"invalid range causes no hardware side effects");
    for(const auto &entry:{qMakePair(0x601c,1u),qMakePair(0x641c,1u)}) {
        f.transport->regs[entry.first]=entry.second;f.transport->clear();f.diagnostics.clear();
        const quint16 source=entry.first==0x601c?0x40:entry.first==0x641c?0x44:0x45;
        f.controller.configureSensor(source==0x45?QJsonObject{{"op","sensor_config"},{"source",source},{"baud",115200}}:
            QJsonObject{{"op","sensor_config"},{"source",source},{"poll_ms",500}});f.finish();
        require(!f.diagnostics.isEmpty() && f.transport->writes().isEmpty(),"current mode constraints checked before disabling or writing");
        for(const auto &command:f.transport->commands)require(command.message==2,"constraint rejection only reads hardware");
        f.transport->regs[entry.first]=0;
    }
    f.controller.setSensorEnabled(0x40,true);f.finish();f.transport->clear();f.transport->failWriteAddress=0x6010;
    f.controller.configureSensor({{"op","sensor_config"},{"source",0x40},{"baud",4800}});f.finish();
    require(!f.controller.hardwareValues().contains(0x6010) && f.transport->regs.value(0x6004)==0,"failed write leaves channel stopped and parameter unconfirmed");
    int writes=0;for(const auto &c:f.transport->commands)if(c.message==3)++writes;
    require(writes==1,"failed parameter write is never retried");
    f.transport->failWriteAddress=0xffffffff;f.transport->ignoreWriteAddress=0x6010;f.transport->clear();f.diagnostics.clear();
    f.controller.configureSensor({{"op","sensor_config"},{"source",0x40},{"baud",4800}});f.finish();
    require(!f.diagnostics.isEmpty() && f.transport->regs.value(0x6004)==0,"ACK without matching readback fails without restoring channel");
    writes=0;for(const auto &c:f.transport->commands)if(c.message==3)++writes;
    require(writes==1,"readback mismatch rereads but never repeats write");

    Fixture connected;connected.connect();
    for(quint16 source:{0x40,0x42,0x43,0x44,0x45,0x46}) {
        connected.controller.setSensorEnabled(source,false);connected.finish();
        const auto before=connected.transport->regs;connected.transport->clear();connected.diagnostics.clear();
        QJsonObject request{{"op","sensor"},{"source",source},{"enabled",true}};
        const quint32 base=0x6000+(source-0x40)*0x100;
        const bool baud=source==0x40||source==0x42||source==0x45;
        const quint32 address=base+(baud?0x10:source==0x46?0x2c:0x14),value=baud?(source==0x40?9600:460800):500;
        request[baud?"baud":"poll_ms"]=int(value);
        if(source==0x43)request["parameters"] = QJsonObject{{"address",0x77}};
        connected.controller.connectSensor(request);connected.finish();
        require(connected.diagnostics.isEmpty()&&connected.controller.hardwareValues().value(address)==value
            &&connected.controller.hardwareValues().value(base+4)==1,"connect applies and verifies the staged parameter before enabling");
        bool verified=false,enabled=false;
        const int written=indexOfWrite(connected.transport->commands,address,value);
        for(int i=0;i<connected.transport->commands.size();++i) {
            const auto& command=connected.transport->commands[i];
            if(source==0x43)require(command.message!=5,"BMP390 loads staged parameters on enable without a disabled commit");
            if(i>written&&command.message==2&&command.address==address)verified=true;
            if(command.message==0xb&&command.value==1){require(command.source==source&&verified,"only target sensor starts after parameter readback");enabled=true;}
        }
        require(written>=0&&enabled,"connect actually writes and enables over VLP1");
        for(quint32 control:{0x6004u,0x6204u,0x6304u,0x6404u,0x6504u,0x6604u,0x4004u,0x4104u,0x5004u,0x5104u})
            if(control!=base+4)require(connected.transport->regs.value(control)==before.value(control),"connect preserves other sensors and acquisition");
    }
    connected.controller.setSensorEnabled(0x42,false);connected.finish();connected.transport->clear();
    connected.transport->failWriteAddress=0x6210;
    connected.controller.connectSensor({{"op","sensor"},{"source",0x42},{"enabled",true},{"baud",921600}});connected.finish();
    require(connected.transport->regs.value(0x6204)==0,"rejected staged write keeps the device disconnected");
    for(const auto& command:connected.transport->commands)require(command.message!=0xb,"failed staged write never enables a sensor");
    require(connected.transport->writes().size()==1,"failed connection never automatically resends parameters");
}
void threadCleanup(){
    QThread worker;auto *transport=new ScriptedTransport;QPointer<FpgaDeviceController> controller=new FpgaDeviceController(std::unique_ptr<FpgaUsbTransport>(transport));
    controller->moveToThread(&worker);QObject::connect(&worker,&QThread::finished,controller,&QObject::deleteLater);worker.start();
    QMetaObject::invokeMethod(controller,[controller]{controller->connectDevice({},"auto");},Qt::BlockingQueuedConnection);
    QMetaObject::invokeMethod(controller,[controller]{controller->disconnectDevice();},Qt::BlockingQueuedConnection);
    worker.quit();require(worker.wait(3000),"USB worker thread stops promptly");require(controller.isNull(),"controller, session, transport and timers destroyed on owning thread");
}
}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    if(app.arguments().contains("--selective-connection")) {selectiveConnection();std::puts("FPGA selective connection tests passed");return 0;}
    if(app.arguments().contains("--sensor-config")) {sensorConfiguration();std::puts("FPGA sensor configuration tests passed");return 0;}
    if(app.arguments().contains("--startup-grace")) {startupWarningGrace();ptbStartupWarningGrace();std::puts("FPGA startup warning grace tests passed");return 0;}
    if(app.arguments().contains("--scan-presentation")) {temperature();ai8ScanPresentation();std::puts("FPGA scan presentation tests passed");return 0;}
    if(app.arguments().contains("--command-timeout")) {commandTimeoutAttribution();std::puts("FPGA command timeout attribution tests passed");return 0;}
    if(app.arguments().contains("--motor-ownership")) {currentFirmwareSafety();motorPresets();motorRejectionOwnership();std::puts("FPGA motor ownership tests passed");return 0;}
    if(app.arguments().contains("--hardware-probe")) {
        FpgaDeviceController controller;
        const int durationIndex=app.arguments().indexOf("--hardware-duration-ms");
        const int durationMs=durationIndex>=0?app.arguments().value(durationIndex+1).toInt():6000;
        require(durationMs>0,"positive hardware probe duration");
        QString error;
        QJsonObject beforeRecovery;
        QObject::connect(&controller,&FpgaDeviceController::snapshot,[&](quint64,const QJsonObject &o){
            if(o.value("event")=="config") {
                beforeRecovery=o.value("hardware_registers").toObject();
                for(quint32 b:{0x2000u,0x2100u,0x3000u,0x3100u,0x4000u,0x4100u,0x5000u,0x5100u,0x6000u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u})
                    std::printf("before recovery control %04x=%u\n",b+4,quint32(beforeRecovery.value(QString("0x%1").arg(b+4,8,16,QChar('0'))).toDouble()));
            }
        });
        QObject::connect(&controller,&FpgaDeviceController::logRecordGenerated,[&](const LogRecord &record){
            if(record.level>=LogLevel::Error) error=record.message;
            std::fprintf(stderr,"%s\n",qPrintable(record.message));
        });
        // Exercises the production connection recovery, preserving prior enable
        // states and parameters while clearing historical error/partial state.
        for(int attempt=0;attempt<2;++attempt) {
            controller.connectDevice({},"auto");
            waitUntil([&]{return !controller.busy();},"hardware connection handshake finishes");
            require(error.isEmpty() && controller.ready(),"real board passes complete UI connection handshake");
            for(quint32 b:{0x2000u,0x2100u,0x3000u,0x3100u,0x4000u,0x4100u,0x5000u,0x5100u,0x6000u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u}) {
                const auto key=QString("0x%1").arg(b+4,8,16,QChar('0'));
                require(beforeRecovery.contains(key)&&controller.hardwareValues().value(b+4)==quint32(beforeRecovery.value(key).toDouble()),"connection preserves existing module enable state");
            }
            QMap<quint16,int> completeCycles,incompleteCycles,validSamples,invalidSamples;
            QElapsedTimer timer;timer.start();
            auto *session=controller.findChild<FpgaDeviceSession*>();
            const auto waveConnection=QObject::connect(session,&FpgaDeviceSession::waveformCompleted,[&](const VaporView::FpgaWave::CompletedStream &w){
                if(timer.elapsed()<1500)return;
                if(w.complete&&!w.partial&&!w.overflow&&!w.continuityError)++completeCycles[w.source];else ++incompleteCycles[w.source];
            });
            const auto sensorConnection=QObject::connect(session,&FpgaDeviceSession::sensorReadingReceived,[&](const VaporView::FpgaSensor::Reading &r){
                if(timer.elapsed()<1500)return;
                if(r.validity.measurement)++validSamples[r.source];else ++invalidSamples[r.source];
            });
            while(timer.elapsed()<durationMs && error.isEmpty()) {
                QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);
            }
            require(error.isEmpty() && controller.ready(),"idle polling and periodic register refresh remain connected");
            const auto diagnostic=controller.findChild<FpgaDeviceSession*>()->transport()->diagnostic();
            std::printf("hardware idle %d ms: cancelled read retries=%llu, bytes=%llu\n",durationMs,
                diagnostic.fields.value("cancelled_read_retries").toULongLong(),diagnostic.bytesRead);
            controller.refresh();
            waitUntil([&]{return !controller.busy();},"readback after extended idle finishes");
            require(error.isEmpty() && controller.ready(),"readback still succeeds after extended idle");
            QObject::disconnect(waveConnection);QObject::disconnect(sensorConnection);
            for(quint16 source:{0x30,0x31})std::printf("source=%04x complete=%d incomplete=%d\n",source,completeCycles.value(source),incompleteCycles.value(source));
            for(quint16 source:{0x40,0x42,0x43,0x44,0x45,0x46})std::printf("sensor=%04x valid=%d invalid=%d\n",source,validSamples.value(source),invalidSamples.value(source));
            controller.disconnectDevice();
        }
        std::puts("hardware controller connect/idle/reconnect probe passed");return 0;
    }
    localAcquisitionHandoff();guardedRangefinder();dliaFaultEvidence();connectionEventTimeFilter();currentFirmwareSafety();motorPresets();motorRejectionOwnership();advancedDataPaths();connectionResultLogs();sensorRates();ai8ScanPresentation();connectionAndVersions();connectionRecovery();automaticUtcAnchor();utcHoldover();backgroundRefresh();commandTimeoutAttribution();independentAndAcquisition();waveCycleDiagnostics();restartClearsDliaState();configurationAndFailure();scopedConfiguration();dacChannelParity();rawAndBusy();temperature();sensorUploadAndFailure();ai8DisabledConfiguration();ptbHistoricalErrorRecovery();threadCleanup();std::puts("FPGA controller tests passed");return 0;
}
