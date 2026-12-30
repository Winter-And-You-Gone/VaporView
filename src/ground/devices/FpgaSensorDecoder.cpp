#include "FpgaSensorDecoder.h"

#include <QList>
#include <QDateTime>
#include <QTimeZone>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace VaporView::FpgaSensor
{
namespace
{
quint16 u16(const char *p) { return quint16(quint8(p[0])) | (quint16(quint8(p[1])) << 8); }
quint16 be16(const char *p) { return (quint16(quint8(p[0])) << 8) | quint16(quint8(p[1])); }
quint32 u32(const char *p) { return quint32(quint8(p[0])) | (quint32(quint8(p[1])) << 8) | (quint32(quint8(p[2])) << 16) | (quint32(quint8(p[3])) << 24); }
qint32 i32(const char *p) { return qint32(u32(p)); }
quint64 u64le(const char *p) { quint64 v=0; for (int i=0;i<8;++i) v |= quint64(quint8(p[i])) << (8*i); return v; }
bool readU32(const TlvRecord &r, quint32 &v) { if (r.type != 3 || r.value.size()!=4) return false; v=u32(r.value.constData()); return true; }
bool readI32(const TlvRecord &r, qint32 &v) { if (r.type != 7 || r.value.size()!=4) return false; v=i32(r.value.constData()); return true; }
const TlvRecord *find(const std::vector<TlvRecord> &rs, quint16 tag) { for (const auto &r:rs) if (r.tag==tag) return &r; return nullptr; }

std::optional<double> coordinate(const QByteArray &value, const QByteArray &side, bool latitude)
{
    bool ok=false;
    const double packed=value.toDouble(&ok);
    if(!ok || !std::isfinite(packed) || packed<0) return {};
    const double degrees=std::floor(packed/100), minutes=packed-100*degrees;
    const double result=degrees+minutes/60;
    if(minutes>=60 || result>(latitude?90:180)) return {};
    if(side==(latitude?"N":"E"))return result;
    if(side==(latitude?"S":"W"))return -result;
    return {};
}

std::optional<double> nmeaUnsigned(const QByteArray &field)
{
    if(field.isEmpty() || field.startsWith('.') || field.endsWith('.'))return {};
    for(char c:field)if(c!='.' && (c<'0' || c>'9'))return {};
    bool ok=false;
    const double value=field.toDouble(&ok);
    if(!ok || !std::isfinite(value))return {};
    return value;
}

void decodeGroundTrack(Reading &out, const QByteArray &knots, const QByteArray &course)
{
    if(auto speed=nmeaUnsigned(knots))out.gnssSpeedMps=*speed*(1852.0/3600.0);
    if(auto angle=nmeaUnsigned(course); angle && *angle<360)out.gnssCourseDeg=angle;
}

void decodeBt982(Reading &out)
{
    out.kind=SensorKind::Bt982;
    out.validity.crc=false;
    const auto &line=out.rawPayload;
    const bool unicore=line.startsWith("#HEADINGA,");
    const auto star=line.indexOf('*');
    const int digits=unicore?8:2;
    if((!unicore && !line.startsWith('$')) || star<6 || line.size()!=star+digits+3 || !line.endsWith("\r\n"))return;
    for(auto c:line.first(star))if(c<' ' || c>'~')return;
    const QByteArray checksum=line.mid(star+1,digits);
    for(char c:checksum)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F')))return;
    out.validity.structure=true;
    quint32 sum=0;
    for(qsizetype i=1;i<star;++i) {
        sum^=quint8(line[i]);
        if(unicore)for(int bit=0;bit<8;++bit)sum=(sum>>1)^((sum&1)?0xedb88320u:0u);
    }
    out.validity.crc=(sum==checksum.toUInt(nullptr,16));
    if(!out.validity.crc || (out.flags&(1u<<4)))return;
    auto fields=line.left(star).split(',');
    const auto type=fields.front().right(3);
    if(type=="GGA" && fields.size()>=11) {
        const int fix=fields[6].toInt();
        if(fix<1 || fix>5)return;
        out.ggaQuality=fix;
        out.latitudeDeg=coordinate(fields[2],fields[3],true);
        out.longitudeDeg=coordinate(fields[4],fields[5],false);
        if(out.latitudeDeg && out.longitudeDeg) {
            if(fields[7].size()<=2 && !fields[7].contains('.') && nmeaUnsigned(fields[7]))
                out.gnssSatellites=fields[7].toInt();
            if(auto hdop=nmeaUnsigned(fields[8]); hdop && *hdop>0 && *hdop<9999)out.hdop=hdop;
            // The BT982-K2 uses 00 when no differential data is available.
            if(fields.size()>13 && fields[13]!="00")out.diffAgeS=nmeaUnsigned(fields[13]);
        }
        bool ok=false;const double altitude=fields[9].toDouble(&ok);
        if(ok && std::isfinite(altitude) && fields[10]=="M")out.altitudeM=altitude;
    } else if(type=="RMC" && fields.size()>=10 && fields[2]=="A" && fields.value(12)!="N") {
        out.latitudeDeg=coordinate(fields[3],fields[4],true);
        out.longitudeDeg=coordinate(fields[5],fields[6],false);
        if(out.latitudeDeg && out.longitudeDeg)decodeGroundTrack(out,fields[7],fields[8]);
        // RMC supplies a dated GNSS time, independently of the FPGA PPS clock.
        const auto time=fields[1].split('.');
        const auto date=fields[9];
        if(date.size()==6 && time.size()<=2 && time[0].size()==6 && out.latitudeDeg && out.longitudeDeg) {
            const int yy=date.right(2).toInt();
            const QDate day((yy>=80?1900:2000)+yy,date.mid(2,2).toInt(),date.left(2).toInt());
            const QTime clock=QTime::fromString(QString::fromLatin1(time[0]),QStringLiteral("hhmmss"));
            const auto fraction=time.value(1);
            const auto digits=[](const QByteArray& s){return std::all_of(s.begin(),s.end(),[](char c){return c>='0' && c<='9';});};
            if(day.isValid() && clock.isValid() && digits(date) && digits(fraction))
                out.gnssUtcMs=QDateTime(day,clock,QTimeZone::UTC).toMSecsSinceEpoch()+fraction.left(3).leftJustified(3,'0').toInt();
        }
    } else if(type=="VTG" && fields.size()>=9 && fields.value(9)!="N") {
        decodeGroundTrack(out,fields[6]=="N"?fields[5]:QByteArray{},fields[2]=="T"?fields[1]:QByteArray{});
        if(fields[5].isEmpty() && fields[8]=="K") {
            if(auto kmh=nmeaUnsigned(fields[7]))out.gnssSpeedMps=*kmh/3.6;
        }
    } else {
        QByteArray angle;
        if(type=="THS" && fields.size()>=3 && fields[2]=="A")angle=fields[1];
        if(unicore) {
            const auto separator=line.indexOf(';');
            if(separator<0 || separator>=star)return;
            fields=line.mid(separator+1,star-separator-1).split(',');
            if(fields.size()>=4 && fields[0]=="SOL_COMPUTED" && fields[1]!="NONE" && !fields[1].isEmpty())angle=fields[3];
        }
        bool ok=false;const double heading=angle.toDouble(&ok);
        if(ok && heading>=0 && heading<360)out.trueHeadingDeg=heading;
    }
    out.validity.measurement=(out.latitudeDeg && out.longitudeDeg) || out.trueHeadingDeg
        || out.gnssSpeedMps || out.gnssCourseDeg;
}

quint8 crc8(const QByteArray &b, int n) { quint8 c=0; for(int i=0;i<n;++i){ c ^= quint8(b[i]); for(int j=0;j<8;++j) c=(c&1)?quint8((c>>1)^0x8c):quint8(c>>1); } return c; }
quint16 crc16(const char *p, int n) { quint16 c=0; for(int i=0;i<n;++i){ c ^= quint16(quint8(p[i]))<<8; for(int j=0;j<8;++j) c=(c&0x8000)?quint16((c<<1)^0x1021):quint16(c<<1); } return c; }
}

bool FpgaSensorDecoder::parseTlv(const QByteArray &payload, quint16 &schema, std::vector<TlvRecord> &records)
{
    records.clear();
    if (payload.size()<4) return false;
    schema=u16(payload.constData()); const quint16 count=u16(payload.constData()+2);
    int off=4;
    for (quint16 i=0;i<count;++i) {
        if (off+4>payload.size()) return false;
        const quint16 tag=u16(payload.constData()+off); const quint8 type=quint8(payload[off+2]); const int len=quint8(payload[off+3]); off+=4;
        if (find(records,tag)) return false;
        if (off+len>payload.size()) return false;
        records.push_back({tag,type,payload.mid(off,len)}); off += len;
        off = (off+3)&~3;
        if (off>payload.size()) return false;
    }
    return off==payload.size();
}

Reading FpgaSensorDecoder::decode(const QByteArray &payload, quint16 source, quint16 message, quint32 flags, quint64 timestamp)
{
    Reading out; out.source=source; out.message=message; out.flags=flags; out.timestamp=timestamp; out.rawPayload=payload;
    out.validity.rawFlags=flags; out.validity.continuityLoss=(flags&(1u<<3))!=0;
    if (source==0x42 && message==0x1202) {decodeBt982(out);return out;}
    if (source==0x0042) {
        out.kind=SensorKind::Epsilon; out.validity.structure=payload.size()>=8;
        if (!out.validity.structure || quint8(payload[0])!=0xfc) { out.validity.crc=false; return out; }
        const int len=quint8(payload[2]); out.validity.structure=(payload.size()==len+8 && quint8(payload[7+len])==0xfd);
        if (!out.validity.structure) return out;
        const quint8 id=quint8(payload[1]); out.epsilonMessageId=id; out.epsilonSequence=quint8(payload[3]); out.epsilonData=payload.mid(7,len);
        out.validity.crc=(crc8(payload,4)==quint8(payload[4])) && (crc16(payload.constData()+7,len)==be16(payload.constData()+5));
        int expected = -1;
        switch(id) {
        case 0x39: expected=40; break; case 0x40: expected=56; break;
        case 0x41: expected=48; break; case 0x42: expected=72; break;
        case 0x50: expected=102; break; case 0x51: expected=8; break;
        case 0x53: expected=4; break; case 0x59: expected=74; break;
        case 0x5a: expected=9; break; case 0x5c: expected=32; break;
        case 0x5d: expected=24; break; case 0x5f: expected=12; break;
        case 0x63: expected=12; break; case 0x64: expected=16; break;
        }
        out.validity.measurement=out.validity.crc && len==expected && !(flags&(1u<<4));
        if (out.validity.measurement && id==0x41) out.epsilonDeviceTimestampUs=qint64(u64le(payload.constData()+47));
        return out;
    }
    out.kind = source==0x0040?SensorKind::Ptb210:source==0x0041?SensorKind::Hc2a:source==0x0043?SensorKind::Bmp390:source==0x0044?SensorKind::Sht45:source==0x0045?SensorKind::Sdfm300:source==0x0046?SensorKind::Ai8:source==0x004a?SensorKind::Rd105:SensorKind::Unknown;
    out.validity.structure=parseTlv(payload,out.schema,out.records); if(!out.validity.structure) return out;
    auto scalarI=[&](quint16 tag, std::optional<qint32> &dst){ if(auto r=find(out.records,tag)){qint32 v; if(readI32(*r,v)) dst=v;} };
    auto scalarU=[&](quint16 tag, std::optional<quint32> &dst){ if(auto r=find(out.records,tag)){quint32 v; if(readU32(*r,v)) dst=v;} };
    if (out.kind==SensorKind::Hc2a && out.schema==1) {
        const auto f32=[&](quint16 tag, std::optional<double>& dst) {
            if (auto r=find(out.records,tag);r && r->type==9 && r->value.size()==4) {
                const quint32 bits=u32(r->value.constData()); float value;std::memcpy(&value,&bits,4);
                if(std::isfinite(value))dst=value;
            }
        };
        f32(0x100,out.humidityPct);f32(0x101,out.temperatureC);
        scalarU(2,out.hc2aDeviceError);
    }
    if (out.kind==SensorKind::Ptb210 && out.schema==1) { scalarI(0x0012,out.pressureMilliPa); if(out.pressureMilliPa) out.pressurePa=*out.pressureMilliPa/1000.0; }
    else if(out.kind==SensorKind::Sht45 && out.schema==1){ std::optional<qint32> t; scalarI(0x10,t); if(t) out.temperatureC=*t/1000.; if(auto r=find(out.records,0x11)){quint32 v; if(readU32(*r,v)) out.humidityPct=v/1000.;} scalarU(1,out.heaterMode); }
    else if(out.kind==SensorKind::Sdfm300 && out.schema==1) scalarU(0x13,out.distanceMm);
    else if(out.kind==SensorKind::Bmp390 && out.schema==1){ if(auto r=find(out.records,0x100);r&&r->type==11)out.bmpCalibration=r->value; scalarU(0x101,out.bmpPressureRaw); scalarU(0x102,out.bmpTemperatureRaw); }
    else if(out.kind==SensorKind::Ai8 && (out.schema==2 || out.schema==3)){ scalarI(0x460,out.ai8PvRaw); scalarI(0x461,out.ai8SpRaw); scalarI(0x462,out.ai8SvRaw); scalarU(0x463,out.ai8OpRaw); scalarU(0x464,out.ai8Alarm); scalarU(0x465,out.ai8Control); scalarU(0x466,out.ai8Host); scalarU(0x467,out.ai8SetResult); scalarU(0x468,out.ai8Channel); scalarU(1,out.ai8DeviceStatus); scalarU(2,out.ai8DeviceError); scalarU(4,out.ai8SampleCounter); scalarI(0x14,out.ai8SpMicroC); scalarI(0x15,out.ai8PvMicroC); if(out.ai8DeviceStatus) out.validity.deviceOnline=(*out.ai8DeviceStatus&1)!=0; }
    else if(out.kind==SensorKind::Rd105 && (out.schema==1 || out.schema==2)) {
        scalarI(0x14,out.rd105TargetMicroC);scalarI(0x15,out.rd105ActualMicroC);scalarU(2,out.rd105Error);
        if(out.schema==2) {
            scalarU(0x480,out.rd105Channel);scalarI(0x481,out.rd105OutputRaw);scalarU(0x482,out.rd105OutputEnabled);
        }
    }
    out.validity.measurement = false;
    if (out.kind==SensorKind::Bmp390) out.validity.measurement=out.schema==1 && out.bmpPressureRaw && out.bmpTemperatureRaw && *out.bmpPressureRaw<0x1000000 && *out.bmpTemperatureRaw<0x1000000;
    if (out.kind==SensorKind::Ptb210) out.validity.measurement=out.pressureMilliPa.has_value();
    if (out.kind==SensorKind::Hc2a) out.validity.measurement=out.temperatureC && out.humidityPct
        && *out.temperatureC>=-100 && *out.temperatureC<=600
        && *out.humidityPct>=0 && *out.humidityPct<=100 && (!out.hc2aDeviceError || !*out.hc2aDeviceError);
    if (out.kind==SensorKind::Sht45) out.validity.measurement=out.temperatureC.has_value()&&out.humidityPct.has_value()&&out.heaterMode.has_value();
    if (out.kind==SensorKind::Sdfm300) out.validity.measurement=out.distanceMm && *out.distanceMm>=50 && *out.distanceMm<=300000;
    if (out.kind==SensorKind::Ai8) out.validity.measurement=out.ai8DeviceStatus.has_value() && out.ai8DeviceError.has_value()
        && (out.schema==2 || (out.schema==3 && out.ai8Channel && *out.ai8Channel>=1 && *out.ai8Channel<=8));
    if (out.kind==SensorKind::Rd105) out.validity.measurement=out.rd105TargetMicroC && out.rd105ActualMicroC
        && out.rd105Error && !*out.rd105Error && *out.rd105TargetMicroC>=-400000000 && *out.rd105TargetMicroC<=1000000000
        && *out.rd105ActualMicroC>=-400000000 && *out.rd105ActualMicroC<=1000000000
        && *out.rd105TargetMicroC%10==0 && *out.rd105ActualMicroC%10==0;
    if (out.kind==SensorKind::Rd105 && out.schema==2)
        out.validity.measurement = out.validity.measurement && out.rd105Channel && *out.rd105Channel>=1 && *out.rd105Channel<=2
            && out.rd105OutputRaw && *out.rd105OutputRaw>=-2000000 && *out.rd105OutputRaw<=2000000
            && out.rd105OutputEnabled && *out.rd105OutputEnabled<=1;
    // AI8 sets the packet error flag for instrument alarms as well as I/O
    // failures. A successful poll still carries usable PV/SP with its alarm.
    const bool ai8AlarmOnly = out.kind==SensorKind::Ai8 && (out.schema==2 || out.schema==3)
        && out.ai8DeviceStatus && (*out.ai8DeviceStatus&0x1fff)==1
        && (out.ai8Alarm.value_or(0)!=0 || (out.ai8Host.value_or(0)&0x300)!=0);
    out.validity.measurement = out.validity.measurement && (!(flags&(1u<<4)) || ai8AlarmOnly);
    return out;
}
}
