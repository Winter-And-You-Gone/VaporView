#include "SerialBaudRateCapabilities.h"
#include "FpgaTelemetry.h"
#include "FpgaUtcClock.h"
#include "FpgaControlConfig.h"
#include "FpgaRates.h"
#include "FpgaAdvancedParameters.h"
#include "FpgaExtensions.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QUuid>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <limits>

namespace VaporView::FpgaRemote
{
namespace
{
bool integer(const QJsonValue& v, double min = 0, double max = 4294967295.0)
{
    return v.isDouble() && std::isfinite(v.toDouble()) && v.toDouble() >= min &&
        v.toDouble() <= max && std::floor(v.toDouble()) == v.toDouble();
}
bool decimal(const QJsonValue& v, quint64& out)
{
    if (!v.isString() || !QRegularExpression(QStringLiteral("^(0|[1-9][0-9]*)$")).match(v.toString()).hasMatch()) return false;
    bool ok = false;
    out = v.toString().toULongLong(&ok);
    return ok;
}
bool validUtcClock(const QJsonObject& clock)
{
    quint64 tick,base,epoch,utc;
    const auto state=clock.value("state").toString();
    if (!decimal(clock.value("tick"),tick) || !clock.value("reason").isString()) return false;
    if (state=="waiting" || state=="expired") return !clock.contains("utc_us") && !clock.contains("base_utc_us");
    if (state!="locked" && state!="holdover" && state!="reacquiring") return false;
    const auto hz=clock.value("hz").toDouble();
    if (!decimal(clock.value("base_tick"),base) || !base || tick<base || !decimal(clock.value("base_utc_us"),epoch) ||
        epoch<946684800000000ULL || epoch>0xffffffffULL*1000000 || epoch%1000000 ||
        !decimal(clock.value("utc_us"),utc) || !FpgaUtc::Reference{}.acceptsRate(hz)) return false;
    const auto age=FpgaUtc::Reference{base,epoch,hz}.elapsedUs(tick);
    const auto drift=FpgaUtc::driftUs(age);
    return utc==epoch+age && drift<=FpgaUtc::MaxDriftUs && age/1000==clock.value("age_ms").toInteger(-1) &&
        drift==clock.value("drift_us").toInteger(-1);
}
bool document(const QByteArray& payload, QJsonObject& out)
{
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(payload, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return false;
    out = doc.object();
    return integer(out.value("version"), 1, 1);
}
QByteArray bytes(QJsonObject object)
{
    object.insert("version", 1);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}
bool sensorSource(int source)
{
    return source == 0x40 || source == 0x41 || source == 0x42 || source == 0x43 ||
        source == 0x44 || source == 0x45 || source == 0x46 || source == 0x4a;
}
FpgaSensor::SensorKind kind(int source)
{
    switch (source) {
    case 0x40: return FpgaSensor::SensorKind::Ptb210;
    case 0x41: return FpgaSensor::SensorKind::Hc2a;
    case 0x42: return FpgaSensor::SensorKind::Epsilon;
    case 0x43: return FpgaSensor::SensorKind::Bmp390;
    case 0x44: return FpgaSensor::SensorKind::Sht45;
    case 0x45: return FpgaSensor::SensorKind::Sdfm300;
    case 0x46: return FpgaSensor::SensorKind::Ai8;
    case 0x4a: return FpgaSensor::SensorKind::Rd105;
    default: return FpgaSensor::SensorKind::Unknown;
    }
}
// The persisted configuration has an exact shape. Validate before fromJson,
// whose convenience defaults/coercions are inappropriate for remote writes.
bool configurationShape(const QJsonValue& value, const QJsonValue& model, const QString& key = {})
{
    if(key=="sensorParameters") {
        if(!value.isObject())return false;const auto sensors=value.toObject();
        for(auto it=sensors.begin();it!=sensors.end();++it) {bool ok=false;const auto source=it.key().toUInt(&ok);if(!ok || !sensorSource(int(source)) || !it.value().isObject() || !validSensorParameters(quint16(source),it.value().toObject()))return false;}return true;
    }
    if (model.isObject()) {
        if (!value.isObject()) return false;
        const auto o = value.toObject(), m = model.toObject();
        if (o.size() != m.size()) return false;
        for (auto it = m.begin(); it != m.end(); ++it)
            if (!o.contains(it.key()) || !configurationShape(o.value(it.key()), it.value(), it.key())) return false;
        return true;
    }
    if (model.isArray()) {
        if (!value.isArray() || value.toArray().size() != model.toArray().size()) return false;
        const auto a = value.toArray(), m = model.toArray();
        for (int i = 0; i < a.size(); ++i) if (!configurationShape(a[i], m[i])) return false;
        return true;
    }
    if (model.isBool()) return value.isBool();
    if (model.isString()) return value.isString() && QStringList{"auto", "cypress", "winusb"}.contains(value.toString());
    if (key == "voltsPerCode") return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() > 0;
    if (key == "polarity") return integer(value, -1, 1) && value.toInt() != 0;
    if (key == "scanAmplitude" || key == "sineAmplitude" || key == "bias" || key == "offset") return integer(value, -2147483648.0, 2147483647.0);
    if (!integer(value)) return false;
    if (key == "pressureSource") return value.toInt() == 0x40 || value.toInt() == 0x43;
    if (key == "phaseMode") return integer(value, 0, 2);
    if (key == "mode") return integer(value, 0, 7) && (value.toInt()&2);
    if(key=="fragmentPoints")return integer(value,1,256);
    if(key=="cutoffHz")return FpgaExtensions::cutoff(quint32(value.toDouble()));
    if(key=="adcCnvTicks")return integer(value,2,20);
    if(key=="adcBusyTimeoutTicks")return integer(value,40,1000000);
    if (key == "slaveAddress") return integer(value, 1, 247);
    if (key == "channel") return integer(value, 1, 8);
    if (key == "minCode" || key == "maxCode" || key == "clearCode") return integer(value, 0, 0xfffff);
    if (key == "adcRateHz" || key == "updateRateHz" || key == "spiClockHz" || key == "timeoutMs" || key == "pollIntervalMs") return integer(value, 1);
    return true;
}
bool configurationShapeValid(QJsonObject object)
{
    // Accept the obsolete field from older peers, without retaining its timer policy.
    if (object.contains("rawWindowSeconds") && !integer(object.take("rawWindowSeconds"), 1, 60)) return false;
    if(!object.contains("sensorParameters"))object["sensorParameters"]=QJsonObject{};
    if(!object.contains("adcCnvTicks"))object["adcCnvTicks"]=2;
    if(!object.contains("adcBusyTimeoutTicks"))object["adcBusyTimeoutTicks"]=100;
    if(object.value("ai8").isObject()) {auto ai=object.value("ai8").toObject();ai.remove("scan");object["ai8"]=ai;}
    if(object.value("channels").isArray()) {auto channels=object.value("channels").toArray();for(int i=0;i<channels.size();++i)if(channels[i].isObject()){auto c=channels[i].toObject();if(!c.contains("expectedPoints"))c["expectedPoints"]=0;if(!c.contains("fragmentPoints"))c["fragmentPoints"]=256;if(!c.contains("cutoffHz"))c["cutoffHz"]=1000;channels[i]=c;}object["channels"]=channels;}
    return configurationShape(object, FpgaControlConfig{}.toJson());
}
bool configurationValid(const QJsonObject& object)
{
    if (!configurationShapeValid(object)) return false;
    const auto c = FpgaControlConfig::fromJson(object);
    for (int i = 0; i < 2; ++i) if (c.dac[i].minCode > c.dac[i].maxCode || c.dlia[i].outputRateHz > c.adcRateHz) return false;
    return true;
}
}

QJsonObject decodeManagementEvent(quint8 type, quint16 source, quint16 message,
                                 quint64 tick, const QByteArray& payload)
{
    const bool status=message==0x1400 || message==0x1401;
    if(payload.size()!=32 || type!=(status?0x12:0x11) ||
       (!status && message!=0x1402 && message!=0x1201 && message!=0x1300) ||
       (message==0x1400 && source!=1) || (message==0x1201 && source!=2) ||
       (message==0x1300 && source!=0x47))return {};
    const auto word=[&](int i){return qFromLittleEndian<quint32>(payload.constData()+4*i);};
    if(word(0)!=1)return {};
    if(message==0x1401 || message==0x1402) {
        const auto page=word(1);quint16 expected=0xffff;
        if(page==0)expected=1;else if(page==0x10)expected=2;
        else if(page==0x20 || page==0x30)expected=0x10;else if(page==0x21 || page==0x31)expected=0x11;
        else if(page==0x40 || page==0x41)expected=quint16(page-0x20);else if(page==0x50 || page==0x51)expected=quint16(page-0x20);
        else if(page>=0x60 && page<=0x69)expected=quint16(page-0x20);else if(page==0x70 || page==0x80)expected=0x50;
        if(source!=expected)return {};
    }
    QJsonArray words;for(int i=1;i<8;++i)words.append(double(word(i)));
    return {{"message",message},{"source",source},{"tick",QString::number(tick)},{"words",words}};
}

bool validateControl(const QJsonObject& control, QString *error)
{
    const auto fail = [error] { if (error) *error = QStringLiteral("Invalid FPGA control payload"); return false; };
    if (!control.value("op").isString()) return fail();
    const auto op = control.value("op").toString();
    QStringList keys{"op"};
    if(control.contains("ticket")) {
        quint64 ticket=0;
        if(!QStringList{"save_device_defaults","restore_device_defaults","instrument","epsilon_mailbox","ai8_cache","dlia_cutoff","dlia_sos","wms_trigger","pps_snapshot","device_temperature","uart_exchange"}.contains(op)
            || !decimal(control.value("ticket"),ticket) || !ticket)return fail();
        keys << "ticket";
    }
    if (control.contains("version")) { keys.append("version"); if (!integer(control.value("version"), 1, 1)) return fail(); }
    if (op == "calibration_waves") {
        keys << "run" << "wavelength" << "enabled";
        const QString id=control["run"].toString();
        if(QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces)!=id || !control["enabled"].isBool() ||
           (control["wavelength"]!=816 && control["wavelength"]!=1368))return fail();
    } else if (op == "connect") {
        keys << "locator" << "backend";
        if (control.contains("recover")) {
            keys << "recover";
            if (!control.value("recover").isBool()) return fail();
        }
        if (!control.value("locator").isString() || !control.value("backend").isString() ||
            !QStringList{"auto", "cypress", "winusb"}.contains(control.value("backend").toString())) return fail();
    } else if (op == "configure") {
        keys << "configuration";
        if (control.contains("section")) {
            keys << "section";
            if (!control.value("section").isString() || !QStringList{"all","wms","dlia","acquisition","adc","ai8"}.contains(control.value("section").toString())) return fail();
        }
        const auto section=control.value("section").toString("all");
        const auto object=control.value("configuration").toObject();
        if (!(section=="all" ? configurationValid(object) : configurationShapeValid(object))) return fail();
        const auto config=FpgaControlConfig::fromJson(object);
        if((section=="all" || section=="adc" || section=="acquisition") &&
           (config.adcRateHz<1000 || config.adcRateHz>FpgaRates::AdcMaxRequest))return fail();
        if(section=="all" || section=="wms")for(int ch=0;ch<2;++ch)
            if(config.wms[ch].updateRateHz>FpgaRates::capacity(config.dac[ch].spiClockHz,6))return fail();
    } else if (op == "acquisition" || op == "wms" || op == "dac" || op == "sensor" || op == "raw") {
        keys << "enabled";
        if (!control.value("enabled").isBool()) return fail();
        if (op == "acquisition" && control.contains("configuration")) {
            keys << "configuration";
            if (!control.value("enabled").toBool() || !configurationShapeValid(control.value("configuration").toObject())) return fail();
        }
        if (op == "acquisition" && control.contains("enableDacs")) {
            keys << "enableDacs";
            if (!control.value("enabled").toBool() || !control.value("enableDacs").isBool()) return fail();
        }
        if (op == "wms" || op == "dac") {
            keys << "channel";
            if (!integer(control.value("channel"), 0, 1)) return fail();
        }
        if (op == "sensor") {
            keys << "source";
            const int source = control.value("source").toInt();
            if (!integer(control.value("source"), 0, 65535) || !(sensorSource(source) || source==0x48 || source==0x49)) return fail();
            if (control.contains("baud") || control.contains("poll_ms") || control.contains("parameters")) {
                if (!control.value("enabled").toBool()) return fail();
                auto settings=control;settings["op"]="sensor_config";settings.remove("enabled");
                if (!validateControl(settings,error)) return false;
                keys << "baud" << "poll_ms" << "parameters";
            }
        }
    } else if (op == "sensor_config") {
        keys << "source" << "baud" << "poll_ms" << "parameters";
        if (!integer(control.value("source"), 0, 65535) || !sensorSource(control.value("source").toInt())) return fail();
        const int source = control.value("source").toInt();
        if (!control.contains("baud") && !control.contains("poll_ms") && !control.contains("parameters")) return fail();
        if(control.contains("parameters") && (!control.value("parameters").isObject() || !validSensorParameters(quint16(source),control.value("parameters").toObject())))return fail();
        if (control.contains("baud")) {
            if (source != 0x40 && source != 0x41 && source != 0x42 && source != 0x45) return fail();
            if (!integer(control.value("baud"), (source == 0x40 || source == 0x41) ? 1200 : 9600,
                         source == 0x40 ? 19200 : source == 0x41 ? 115200 : 6250000)) return fail();
            if (source == 0x45 && !isBaudRateSupported(lidarBaudCapabilities(), control.value("baud").toInt())) return fail();
        }
        if (control.contains("poll_ms") &&
            ((source != 0x40 && source != 0x41 && source != 0x43 && source != 0x44 && source != 0x46 && source != 0x4a) ||
             !integer(control.value("poll_ms"), source==0x41?100:1, 3600000))) return fail();
    } else if(op=="time" || op=="motor" || op=="sensor_action" || op=="maintenance") {
        keys << "action" << "value";
        if(!integer(control.value("action"),1,33) || !integer(control.value("value"),op=="motor"?-2147483648.0:0,op=="motor"?2147483647.0:4294967295.0))return fail();
        const int a=control.value("action").toInt();const double v=control.value("value").toDouble();
        if(op=="time" && !((a==1 || a==3)?v<=1:a==2?v==0:a==4?(v>=1 && v<=3600000):false))return fail();
        if(op=="motor" && !((a==1 && std::abs(v)>=1 && std::abs(v)<=MotorMaxPulses) || ((a==2 || a==3) && v==0) || (a==4 && v>=0 && v<=1)))return fail();
        if(op=="motor" && control.contains("frequency")) {
            keys << "frequency";
            if(a!=1 || !integer(control.value("frequency"),MotorMinFrequencyHz,MotorMaxFrequencyHz))return fail();
        }
        if(op=="sensor_action" || op=="maintenance") {
            keys << "source";if(!integer(control.value("source"),0,65535))return fail();const int src=control.value("source").toInt();
            if(op=="sensor_action" && !(sensorSource(src) && (((a==3 || a==4) && v==0) || (a==5 && src!=0x41))))return fail();
            if(op=="maintenance" && (!(a==8 || a==9) || v!=0 || !(src==2 || sensorSource(src) || src==0x10 || src==0x11 || src==0x20 || src==0x21 || src==0x30 || src==0x31 || src==0x47)))return fail();
        }
    } else if(op=="motor_heartbeat") {
        // Receipt of this message is the live controlling host's lease.
    } else if(op=="motor_config") {
        keys << "frequency";
        if(!integer(control.value("frequency"),MotorMinFrequencyHz,MotorMaxFrequencyHz))return fail();
    } else if(op=="channel_acquisition") {
        keys << "channel" << "enabled";if(!integer(control.value("channel"),0,1) || !control.value("enabled").isBool())return fail();
    } else if(op=="stream_config") {
        keys << "mode" << "high_water" << "burst";if(!integer(control.value("mode"),0,1) || !integer(control.value("high_water"),1) || !integer(control.value("burst"),1,65535))return fail();
    } else if(op=="watchdog") {
        keys << "value";if(!integer(control.value("value"),0,3600000) || (control.value("value").toInt()!=0 && control.value("value").toInt()<30000))return fail();
    } else if(op=="uart_exchange") {
        keys << "channel" << "data" << "timeout_ms" << "max_rx" << "quiet_ms" << "tx_only";
        if(control.contains("tx_only") && !control.value("tx_only").isBool())return fail();
        if(!integer(control.value("channel"),1,2) || !control.value("data").isString()
            || (control.contains("timeout_ms") && !integer(control.value("timeout_ms"),200,5000))
            || (control.contains("max_rx") && !integer(control.value("max_rx"),1,16384))
            || (control.contains("quiet_ms") && !integer(control.value("quiet_ms"),10,200)))return fail();
        const auto encoded=control.value("data").toString().toLatin1(),data=QByteArray::fromBase64(encoded);
        if(data.toBase64()!=encoded || data.isEmpty() || data.size()>256)return fail();
    } else if(op=="instrument") {
        keys << "source" << "action" << "address" << "count" << "data";
        if(!integer(control.value("source"),0,65535) || (control.value("source").toInt()!=0x46 && control.value("source").toInt()!=0x4a)
            || !integer(control.value("action"),1,3) || !integer(control.value("address"),0,65535)
            || !integer(control.value("count"),1,16) || !control.value("data").isString())return fail();
        const int src=control.value("source").toInt(),action=control.value("action").toInt(),address=control.value("address").toInt(),count=control.value("count").toInt();
        if(address+count>65536)return fail();
        const auto encoded=control.value("data").toString().toLatin1(),data=QByteArray::fromBase64(encoded);
        if(data.toBase64()!=encoded || (action==1?!data.isEmpty():data.size()!=count*2))return fail();
        if(src==0x46 && (count!=1 || action==3 || !((address<=0x4df) || (address>=0x600 && address<=0x6ef) || (address>=0x800 && address<=0x85f))))return fail();
        if(src==0x46 && action==2 && ((address>=0x480 && address<0x800) || (address>=0x842 && address<=0x843) || address==0x851 || (address>=0x853 && address<=0x855)))return fail();
        if(src==0x4a) {
            if(action==3)return fail();
            if(action==2)for(int word:{0,1,2,3,7,8,9,12})
                if(address<=word && address+count>word)return fail();
        }
    } else if(op=="epsilon_mailbox") {
        keys << "kind" << "data" << "target" << "baud" << "timeout_ms";
        const int kind=control.value("kind").toInt();
        const int target=control.value("target").toInt();
        if(!integer(control.value("kind"),0,FpgaExtensions::RawTransmit) || kind==2 || !control.value("data").isString()
            || (control.contains("target") && !integer(control.value("target"),0,1))
            || (control.contains("baud") && !integer(control.value("baud"),9600,6250000))
            || (control.contains("timeout_ms") && !integer(control.value("timeout_ms"),100,10000)))return fail();
        const auto encoded=control.value("data").toString().toLatin1(),data=QByteArray::fromBase64(encoded);
        if(data.toBase64()!=encoded || data.isEmpty() || data.size()>1029)return fail();
        if(kind==1) {if(!FpgaExtensions::rtcmFrame(data))return fail();}
        else if(kind==FpgaExtensions::Reboot) {
            if(target || data!="#freboot\r\n" || control.contains("baud") || control.contains("timeout_ms"))return fail();
        } else if(kind==FpgaExtensions::RawExchange || kind==FpgaExtensions::RawTransmit) {
            if((target && kind!=FpgaExtensions::RawTransmit) || (!target && control.contains("baud")))return fail();
        }
        else if(control.value("target").toInt()!=0 || data[0]!='#' || !data.endsWith('\n') || data.contains('\0'))return fail();
    } else if(op=="ai8_cache") {
        keys << "channel";if(!integer(control.value("channel"),1,8))return fail();
    } else if(op=="dlia_sos") {
        keys << "channel" << "order" << "hz";
        if(!integer(control.value("channel"),0,1) || !integer(control.value("order"),2,8) || !integer(control.value("hz"),1))return fail();
    } else if(op=="wms_trigger") {
        keys << "channel" << "mode" << "idle";
        if(!integer(control.value("channel"),0,1) || !integer(control.value("mode"),0,1) || !integer(control.value("idle"),-2147483648.0,2147483647.0))return fail();
    } else if(op=="pps_snapshot") {
        keys << "channel";if(!integer(control.value("channel"),0,1))return fail();
    } else if(op=="dlia_cutoff") {
        keys << "channel" << "hz";if(!integer(control.value("channel"),0,1) || !integer(control.value("hz")) || !FpgaExtensions::cutoff(quint32(control.value("hz").toDouble())))return fail();
    } else if (op == "temperature" || op=="device_temperature") {
        keys << "celsius";
        if(op=="device_temperature") {
            keys << "source" << "channel";
            if(!integer(control.value("source"),0,65535) || (control.value("source").toInt()!=0x46 && control.value("source").toInt()!=0x4a)
                || (control.contains("channel") && (!integer(control.value("channel"),1,8) || control.value("source").toInt()!=0x46)))return fail();
        }
        const auto v = control.value("celsius");
        const bool rd105=op=="device_temperature" && control.value("source").toInt()==0x4a;
        const double scale=rd105?100000.0:10.0;
        if (!v.isDouble() || !std::isfinite(v.toDouble()) || v.toDouble() < (rd105?-400:-999) || v.toDouble() > (rd105?1000:2147.4) ||
            std::abs(v.toDouble() * scale - std::round(v.toDouble() * scale)) > 1e-6) return fail();
    } else if (op != "save_device_defaults" && op != "restore_device_defaults" && op != "disconnect" && op != "refresh" && op != "discover") return fail();
    for (auto it = control.begin(); it != control.end(); ++it) if (!keys.contains(it.key())) return fail();
    return true;
}
QByteArray encodeControl(const QJsonObject& control) { return validateControl(control) ? bytes(control) : QByteArray{}; }
bool parseControl(const QByteArray& payload, QJsonObject& control, QString *error)
{
    QJsonObject result;
    if (!document(payload, result) || !validateControl(result, error)) return false;
    control = result; return true;
}
QByteArray encodeStatus(const QJsonObject& status) { return bytes(status); }
bool parseStatus(const QByteArray& payload, QJsonObject& status)
{
    QJsonObject result; quint64 archived;
    if (!document(payload, result) || !result.value("connected").isBool() || !result.value("ready").isBool() ||
        !result.value("busy").isBool() || !result.value("detail").isString() || !result.value("configuration").isObject() ||
        !configurationValid(result.value("configuration").toObject()) || !result.value("registers").isObject() ||
        !decimal(result.value("archived_records"), archived)) return false;
    if (result.contains("recording_state") && !integer(result.value("recording_state"),0,2)) return false;
    if(result.contains("extensions") && !integer(result.value("extensions")))return false;
    if(result.contains("epsilon_config_paused") && !result.value("epsilon_config_paused").isBool())return false;
    if(result.contains("utc_clock") && !validUtcClock(result.value("utc_clock").toObject()))return false;
    if(result.contains("pps_matches") && !integer(result.value("pps_matches"),0,3))return false;
    if(result.contains("pps_residual_us") && !integer(result.value("pps_residual_us"),-500000,500000))return false;
    if(result.contains("operation_result") && (!result.value("operation_result").isObject() || QJsonDocument(result.value("operation_result").toObject()).toJson().size()>32768))return false;
    if(result.contains("tec103_connected") && !result.value("tec103_connected").isBool())return false;
    if (result.contains("session_directory") && !result.value("session_directory").isString()) return false;
    if (result.contains("usb_discovery")) {
        if (!result.value("usb_discovery").isObject()) return false;
        const auto discovery = result.value("usb_discovery").toObject();
        if (!discovery.value("error").isString() || !discovery.value("devices").isArray()) return false;
        for (const auto &value : discovery.value("devices").toArray()) {
            if (!value.isObject()) return false;
            const auto device = value.toObject();
            for (const auto *key : {"locator","label","driver","backend"}) if (!device.value(QLatin1String(key)).isString()) return false;
            if (!device.value("available").isBool() || !QStringList{"auto","cypress","winusb"}.contains(device.value("backend").toString())) return false;
        }
    }
    if(result.contains("management")) {
        if(!result.value("management").isObject() || result.value("management").toObject().size()>64)return false;
        const auto events=result.value("management").toObject();
        for(auto it=events.begin();it!=events.end();++it) {
            if(!it.value().isObject())return false;const auto event=it.value().toObject();quint64 tick;
            if(!integer(event.value("source"),0,65535) || !integer(event.value("message"),0,65535) || !decimal(event.value("tick"),tick) || !event.value("words").isArray() || event.value("words").toArray().size()!=7)return false;
            QByteArray payload(32,0);qToLittleEndian<quint32>(1,payload.data());const auto words=event.value("words").toArray();
            for(int i=0;i<7;++i){if(!integer(words[i]))return false;qToLittleEndian<quint32>(quint32(words[i].toDouble()),payload.data()+4*(i+1));}
            const int msg=event.value("message").toInt();if(decodeManagementEvent(msg==0x1400||msg==0x1401?0x12:0x11,quint16(event.value("source").toInt()),quint16(msg),tick,payload).isEmpty())return false;
        }
    }
    const auto registers = result.value("registers").toObject();
    for (auto it = registers.begin(); it != registers.end(); ++it) {
        quint64 address;
        if (!decimal(it.key(), address) || address > 0xffffffffULL || !integer(it.value())) return false;
    }
    status = result; return true;
}

QByteArray encodeSensor(const FpgaSensor::Reading& r, quint64 hostTimestampUs)
{
    QJsonObject values;
#define PUT(field) if (r.field) values.insert(#field, double(*r.field));
    PUT(pressurePa) PUT(temperatureC) PUT(humidityPct) PUT(heaterMode) PUT(distanceMm) PUT(pressureMilliPa)
    PUT(ai8PvRaw) PUT(ai8SpRaw) PUT(ai8SvRaw) PUT(ai8PvMicroC) PUT(ai8SpMicroC) PUT(ai8OpRaw) PUT(ai8Alarm)
    PUT(ai8Control) PUT(ai8Host) PUT(ai8SetResult) PUT(ai8DeviceStatus) PUT(ai8DeviceError) PUT(ai8SampleCounter)
    PUT(ai8Channel) PUT(rd105TargetMicroC) PUT(rd105ActualMicroC) PUT(rd105Error) PUT(rd105Channel)
    PUT(rd105OutputRaw) PUT(rd105OutputEnabled)
    PUT(bmpPressureRaw) PUT(bmpTemperatureRaw) PUT(epsilonMessageId) PUT(epsilonSequence)
#undef PUT
    if(r.kind==FpgaSensor::SensorKind::Bt982)values.insert("bt982Sentence",QString::fromLatin1(r.rawPayload));
    if (r.epsilonDeviceTimestampUs) values.insert("epsilonDeviceTimestampUs", QString::number(*r.epsilonDeviceTimestampUs));
    // EPSILON data is a validated FDILink body, not a raw USB frame.
    if (!r.epsilonData.isEmpty()) values.insert("epsilonData", QString::fromLatin1(r.epsilonData.toBase64()));
    const auto& v = r.validity;
    return bytes({{"source",r.source},{"message",r.message},{"schema",r.schema},{"flags",double(r.flags)},
        {"tick",QString::number(r.timestamp)},{"host_timestamp_us",QString::number(hostTimestampUs)},
        {"valid",QJsonObject{{"structure",v.structure},{"crc",v.crc},{"online",v.deviceOnline},
             {"measurement",v.measurement},{"continuity_loss",v.continuityLoss},{"flags",double(v.rawFlags)}}},
        {"values",values},{"error",r.ai8DeviceError ? double(*r.ai8DeviceError) : 0.0}});
}
bool parseSensor(const QByteArray& payload, FpgaSensor::Reading& reading, quint64 *hostTimestampUs)
{
    QJsonObject o; quint64 timestamp, host;
    if (!document(payload,o) || !integer(o.value("source"),0,65535) || !sensorSource(o.value("source").toInt()) ||
        !integer(o.value("message"),0,65535) || !integer(o.value("schema"),0,65535) || !integer(o.value("flags")) ||
        !decimal(o.value("tick"),timestamp) || !decimal(o.value("host_timestamp_us"),host) ||
        !o.value("valid").isObject() || !o.value("values").isObject() || !integer(o.value("error"))) return false;
    FpgaSensor::Reading r;
    r.source=quint16(o.value("source").toInt()); r.kind=kind(r.source); r.message=quint16(o.value("message").toInt());
    r.schema=quint16(o.value("schema").toInt()); r.flags=quint32(o.value("flags").toDouble()); r.timestamp=timestamp;
    const auto v=o.value("valid").toObject();
    for (const auto *key : {"structure","crc","online","measurement","continuity_loss"}) if (!v.value(QLatin1String(key)).isBool()) return false;
    if (!integer(v.value("flags"))) return false;
    r.validity={v.value("structure").toBool(),v.value("crc").toBool(),v.value("online").toBool(),
        v.value("measurement").toBool(),v.value("continuity_loss").toBool(),quint32(v.value("flags").toDouble())};
    const auto values=o.value("values").toObject();
#define GET(field, minimum, maximum) if (values.contains(#field)) { const auto x=values.value(#field); if (!integer(x,minimum,maximum)) return false; r.field=decltype(r.field)::value_type(x.toDouble()); }
    for (const auto *key : {"pressurePa","temperatureC","humidityPct"}) {
        if (values.contains(QLatin1String(key)) && (!values.value(QLatin1String(key)).isDouble() || !std::isfinite(values.value(QLatin1String(key)).toDouble()))) return false;
    }
    if(values.contains("pressurePa")) r.pressurePa=values.value("pressurePa").toDouble();
    if(values.contains("temperatureC")) r.temperatureC=values.value("temperatureC").toDouble();
    if(values.contains("humidityPct")) r.humidityPct=values.value("humidityPct").toDouble();
    GET(pressureMilliPa,-2147483648.0,2147483647.0) GET(ai8PvRaw,-2147483648.0,2147483647.0)
    GET(ai8SpRaw,-2147483648.0,2147483647.0) GET(ai8SvRaw,-2147483648.0,2147483647.0)
    GET(ai8PvMicroC,-2147483648.0,2147483647.0) GET(ai8SpMicroC,-2147483648.0,2147483647.0)
    GET(heaterMode,0,4294967295.0) GET(distanceMm,0,4294967295.0) GET(ai8OpRaw,0,4294967295.0)
    GET(ai8Alarm,0,4294967295.0) GET(ai8Control,0,4294967295.0) GET(ai8Host,0,4294967295.0)
    GET(ai8SetResult,0,4294967295.0) GET(ai8DeviceStatus,0,4294967295.0) GET(ai8DeviceError,0,4294967295.0)
    GET(ai8SampleCounter,0,4294967295.0) GET(bmpPressureRaw,0,16777215) GET(bmpTemperatureRaw,0,16777215)
    GET(epsilonMessageId,0,255) GET(epsilonSequence,0,255)
    GET(ai8Channel,1,8) GET(rd105TargetMicroC,-2147483648.0,2147483647.0) GET(rd105ActualMicroC,-2147483648.0,2147483647.0) GET(rd105Error,0,4294967295.0) GET(rd105Channel,1,2)
    GET(rd105OutputRaw,-2000000,2000000) GET(rd105OutputEnabled,0,1)
#undef GET
    if(values.contains("epsilonDeviceTimestampUs")) {
        bool ok=false; const auto x=values.value("epsilonDeviceTimestampUs");
        if (!x.isString()) return false;
        r.epsilonDeviceTimestampUs=x.toString().toLongLong(&ok); if(!ok) return false;
    }
    if(values.contains("epsilonData")) {
        if (!values.value("epsilonData").isString()) return false;
        const auto encoded=values.value("epsilonData").toString().toLatin1();
        r.epsilonData=QByteArray::fromBase64(encoded);
        if(r.epsilonData.toBase64()!=encoded) return false;
    }
    if(r.source==0x42 && r.message==0x1202) {
        const auto sentence=values.value("bt982Sentence");
        if(!sentence.isString())return false;
        auto decoded=FpgaSensor::FpgaSensorDecoder::decode(sentence.toString().toLatin1(),r.source,r.message,r.flags,r.timestamp);
        decoded.validity.deviceOnline=r.validity.deviceOnline;
        decoded.validity.measurement &= r.validity.measurement && r.validity.deviceOnline;
        r=std::move(decoded);
    }
    r.hostSampleUs=host;
    reading=r; if(hostTimestampUs) *hostTimestampUs=host; return true;
}

QJsonObject encodeCycleFeatureObject(quint64 host,const FpgaWave::CompletedStream& s)
{
    if(!s.normalizedFeature || s.preview || (s.source!=0x30 && s.source!=0x31))return {};
    const auto& f=*s.normalizedFeature;
    return {{"schema",2},{"host_time_us",QString::number(host)},
        {"channel",s.source},{"cycle",double(s.cycleId)},{"tick",QString::number(s.timestamp)},
        {"points",double(s.totalPoints)},{"quality",double(f.quality)},{"valid_points",double(f.validPoints)},
        {"peak_index",double(f.peakIndex)},{"peak",std::isfinite(f.peak)?QJsonValue(f.peak):QJsonValue(QJsonValue::Null)},
        {"minimum",std::isfinite(f.minimum)?QJsonValue(f.minimum):QJsonValue(QJsonValue::Null)},
        {"mean",std::isfinite(f.mean)?QJsonValue(f.mean):QJsonValue(QJsonValue::Null)},
        {"rms",std::isfinite(f.rms)?QJsonValue(f.rms):QJsonValue(QJsonValue::Null)}};
}
QByteArray encodeCycleFeature(quint64 host,const FpgaWave::CompletedStream& s)
{
    const auto object = encodeCycleFeatureObject(host, s);
    return object.isEmpty() ? QByteArray{} : QJsonDocument(object).toJson(QJsonDocument::Compact);
}
bool parseCycleFeature(const QByteArray& bytes,quint64& host,FpgaWave::CompletedStream& s)
{
    if(bytes.size()>4096)return false;
    const auto j=QJsonDocument::fromJson(bytes).object();bool h=false,t=false;
    for(const auto *key:{"channel","cycle","points","quality","valid_points"})if(!integer(j[QLatin1String(key)]))return false;
    if(!integer(j["peak_index"],-1,4294967295.0))return false;
    host=j["host_time_us"].toString().toULongLong(&h);s.timestamp=j["tick"].toString().toULongLong(&t);
    s.source=quint16(j["channel"].toInt());s.cycleId=quint32(j["cycle"].toDouble());s.totalPoints=quint32(j["points"].toDouble());
    FpgaWave::NormalizedFeature f;f.quality=quint32(j["quality"].toDouble());f.validPoints=quint32(j["valid_points"].toDouble());
    f.peakIndex=qint64(j["peak_index"].toDouble(-2));
    const auto number=[&](const char *key){return j[QLatin1String(key)].isDouble()?j[QLatin1String(key)].toDouble():std::numeric_limits<double>::quiet_NaN();};
    f.peak=number("peak");f.minimum=number("minimum");f.mean=number("mean");f.rms=number("rms");
    s.waterFileSha = j["water_file_sha"].toString();
    s.waterStatus = j["water_status"].toString();
    s.waterIntegral = number("water_integral");
    if(j.contains("stream_id")) {
        if(QUuid(j["stream_id"].toString()).isNull() || !decimal(j["event_sequence"],s.featureSequence) || !s.featureSequence)return false;
        s.featureStreamId=j["stream_id"].toString();
    }
    if(j["schema"]!=2 || !h || !t || !host || (s.source!=0x30 && s.source!=0x31) ||
       !s.totalPoints || f.validPoints>s.totalPoints || (f.quality & ~quint32(31)) ||
       (f.validPoints && (!std::isfinite(f.peak) || f.peakIndex<0 || quint64(f.peakIndex)>=s.totalPoints)) ||
       (!f.validPoints && !(f.quality&2)))return false;
    s.complete=!(f.quality&28);s.partial=bool(f.quality&4);s.overflow=bool(f.quality&8);s.continuityError=bool(f.quality&16);
    s.calibrationWave=j["raw_wave"].toObject();
    if(j.contains("raw_wave")) {
        const auto& ref=s.calibrationWave;
        const auto id=ref["run"].toString();quint64 offset=0;
        static const QRegularExpression digest(QStringLiteral("^[a-f0-9]{64}$"));
        if(QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces)!=id || !decimal(ref["offset"],offset) ||
           !integer(ref["size"],5,128*1024*1024) || !digest.match(ref["sha256"].toString()).hasMatch())return false;
    }
    s.normalizedFeature=f;s.hasFullCyclePeak=true;s.fullCyclePeak=f.peak;return true;
}
FpgaWave::CompletedStream makeWaveformPreview(const FpgaWave::CompletedStream& source, int downsampleRatio)
{
    if (source.preview) return source;
    auto preview = source;
    preview.preview = true;
    const qsizetype count = std::max({source.dliaPoints.size(), source.signed32Samples.size(), source.unsigned32Samples.size()});
    const qsizetype stride = std::max<qsizetype>({1, downsampleRatio, (count + kMaxPreviewPoints - 1) / kMaxPreviewPoints});
    preview.previewStride = quint32(stride);
    if (stride == 1) return preview;
    const auto thin = [stride](auto& target, const auto& input) {
        target = {};
        target.reserve((input.size() + stride - 1) / stride);
        for (qsizetype i = 0; i < input.size(); i += stride) target.append(input[i]);
    };
    thin(preview.signed32Samples, source.signed32Samples);
    thin(preview.unsigned32Samples, source.unsigned32Samples);
    thin(preview.dliaPoints, source.dliaPoints);
    preview.pointBytes = {};
    if (source.bytesPerPoint && source.pointBytes.size() == count * source.bytesPerPoint) {
        preview.pointBytes.reserve(((count + stride - 1) / stride) * source.bytesPerPoint);
        for (qsizetype i = 0; i < count; i += stride)
            preview.pointBytes.append(source.pointBytes.constData() + i * source.bytesPerPoint, source.bytesPerPoint);
    }
    return preview;
}

QJsonArray waveformPreviewPoints(const FpgaWave::CompletedStream& s)
{
    QJsonArray points;
    for (const auto& p : s.dliaPoints)
        points.append(QJsonObject{{"i1",p.i1},{"q1",p.q1},{"i2",p.i2},{"q2",p.q2},{"h1",p.h1},{"h2",p.h2},{"iq",p.hasIq},{"harmonics",p.hasHarmonics}});
    for (auto value : s.unsigned32Samples) points.append(double(value));
    for (auto value : s.signed32Samples) points.append(value);
    return points;
}

QByteArray encodeWaveformPreview(const FpgaWave::CompletedStream& stream)
{
    const auto s = makeWaveformPreview(stream, 1);
    const bool dlia = s.source == 0x30 || s.source == 0x31;
    QJsonObject object{{"source",s.source},{"message",s.message},{"flags",double(s.flags)},{"cycle",double(s.cycleId)},
        {"tick",QString::number(s.timestamp)},{"schema",s.schema},{"format",s.format},{"rate",double(s.rate)},
        {"original_points",double(s.totalPoints)},{"stride",double(s.previewStride)},{"bytes_per_point",double(s.bytesPerPoint)},
        {"adc_bits",s.adcBits},{"sample_type",dlia?"dlia":s.format==1?"uint32":"int32"},
        {"full_cycle_peak",s.hasFullCyclePeak}, {"normalized_peak",std::isfinite(s.fullCyclePeak)?QJsonValue(s.fullCyclePeak):QJsonValue(QJsonValue::Null)},
        {"quality",QJsonObject{{"complete",s.complete},{"partial",s.partial},{"overflow",s.overflow},{"continuity_error",s.continuityError}}}};
    if (s.previewIntervalMs) object["interval_ms"] = s.previewIntervalMs;
    if (!s.pointBytes.isEmpty()) object["points_le"] = QString::fromLatin1(s.pointBytes.toBase64());
    else object["points"] = waveformPreviewPoints(s);
    return bytes(object);
}
QByteArray thinWaveformPreviewPayload(const QByteArray& payload, int maxPoints, int minIntervalMs, quint16 *sourceOut)
{
    QJsonObject o;
    if (maxPoints < 1 || !document(payload, o) || !integer(o.value("source"), 0, 65535) ||
        !integer(o.value("format"), 0, 2) || !integer(o.value("bytes_per_point"), 4, 24) ||
        !integer(o.value("stride"), 1) || !integer(o.value("original_points"), 1, 1 << 20) ||
        (o.contains("interval_ms") && !integer(o.value("interval_ms"), 1, 10000))) return {};
    const int source = o.value("source").toInt();
    if (source != 0x20 && source != 0x21 && source != 0x30 && source != 0x31) return {};
    const bool adc = source == 0x20 || source == 0x21;
    const int format = o.value("format").toInt();
    const int expectedWidth = adc ? (format <= 1 ? 4 : 0) : (format == 0 ? 8 : format == 1 ? 16 : format == 2 ? 24 : 0);
    const int width = o.value("bytes_per_point").toInt();
    if (!expectedWidth || width != expectedWidth) return {};
    const bool packed = o.contains("points_le");
    const auto points = o.value("points").toArray();
    QByteArray raw;
    int count = int(points.size());
    if (packed) {
        if (!o.value("points_le").isString() || o.contains("points")) return {};
        const auto encoded = o.value("points_le").toString();
        if (encoded.size() > ((kMaxPreviewPoints * width + 2) / 3) * 4) return {};
        auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.size() % width) return {};
        raw = std::move(decoded.decoded);
        count = int(raw.size() / width);
    } else if (!o.value("points").isArray()) return {};
    if (count < 1 || count > kMaxPreviewPoints) return {};
    const quint64 stride = o.value("stride").toInteger();
    const quint64 total = o.value("original_points").toInt();
    if (quint64(count - 1) * stride >= total) return {};
    bool changed = count > maxPoints;
    if (changed) {
        const int step = (count + maxPoints - 1) / maxPoints;
        if (stride * step > UINT32_MAX) return {};
        QByteArray samples;
        QJsonArray values;
        for (int i = 0; i < count; i += step) {
            if (packed) samples.append(raw.constData() + i * width, width);
            else values.append(points.at(i));
        }
        o["stride"] = qint64(stride * step);
        if (packed) o["points_le"] = QString::fromLatin1(samples.toBase64());
        else o["points"] = values;
    }
    if (minIntervalMs > 0) {
        const int existing = o.contains("interval_ms") ? o.value("interval_ms").toInt() : 0;
        const int interval = qBound(1, qMax(existing, minIntervalMs), 10000);
        if (!o.contains("interval_ms") || existing != interval) {
            o["interval_ms"] = interval;
            changed = true;
        }
    }
    if (sourceOut) *sourceOut = quint16(source);
    return changed ? bytes(o) : payload;
}

bool parseWaveformPreview(const QByteArray& payload, FpgaWave::CompletedStream& stream)
{
    QJsonObject o; quint64 tick;
    if(!document(payload,o) || !decimal(o.value("tick"),tick) || !o.value("quality").isObject()) return false;
    const bool packed = o.contains("points_le");
    if (packed ? (!o.value("points_le").isString() || o.contains("points")) : !o.value("points").isArray()) return false;
    for(const auto *k:{"source","message","schema","format","adc_bits"}) if(!integer(o.value(QLatin1String(k)),0,65535)) return false;
    for(const auto *k:{"flags","cycle","rate","original_points","bytes_per_point"}) if(!integer(o.value(QLatin1String(k)))) return false;
    if(!integer(o.value("stride"),1)) return false;
    const auto points=o.value("points").toArray();
    const auto q=o.value("quality").toObject();
    for(const auto *k:{"complete","partial","overflow","continuity_error"}) if(!q.value(QLatin1String(k)).isBool()) return false;
    FpgaWave::CompletedStream s;
    s.source=quint16(o.value("source").toInt()); s.message=quint16(o.value("message").toInt()); s.schema=quint16(o.value("schema").toInt());
    s.format=quint16(o.value("format").toInt()); s.adcBits=quint16(o.value("adc_bits").toInt()); s.timestamp=tick;
    s.flags=quint32(o.value("flags").toDouble()); s.cycleId=quint32(o.value("cycle").toDouble()); s.rate=quint32(o.value("rate").toDouble());
    s.totalPoints=quint32(o.value("original_points").toDouble()); s.bytesPerPoint=quint32(o.value("bytes_per_point").toDouble());
    s.preview=true; s.previewStride=quint32(o.value("stride").toDouble());
    if (o.contains("interval_ms")) {
        if (!integer(o["interval_ms"], 1, 10000)) return false;
        s.previewIntervalMs = o["interval_ms"].toInt();
    }
    if (o.contains("full_cycle_peak")) {
        if (!o.value("full_cycle_peak").isBool()) return false;
        s.hasFullCyclePeak=o.value("full_cycle_peak").toBool();
        const auto peak=o.value("normalized_peak");
        if (s.hasFullCyclePeak && !peak.isNull() && (!peak.isDouble() || !std::isfinite(peak.toDouble()))) return false;
        s.fullCyclePeak=peak.isNull()?std::numeric_limits<double>::quiet_NaN():peak.toDouble();
    }
    s.complete=q.value("complete").toBool();s.partial=q.value("partial").toBool();s.overflow=q.value("overflow").toBool();s.continuityError=q.value("continuity_error").toBool();
    const auto type=o.value("sample_type").toString();
    if(type!="int32" && type!="uint32" && type!="dlia") return false;
    const bool raw=s.source==0x20 || s.source==0x21;
    const bool dlia=s.source==0x30 || s.source==0x31;
    if(s.rate==0 || s.totalPoints==0 || s.totalPoints>(1u<<20) ||
        (raw && (s.message!=0x1000 || (s.schema!=1 && s.schema!=2) || s.format>1 || s.bytesPerPoint!=4 ||
            s.adcBits==0 || s.adcBits>32 || type!=(s.format==0?"int32":"uint32"))) ||
        (dlia && (s.message!=0x1001 || s.schema!=2 || s.format>2 || type!="dlia" ||
            s.bytesPerPoint!=(s.format==0?8u:s.format==1?16u:24u))) || (!raw && !dlia)) return false;
    qsizetype count = points.size();
    if (packed) {
        const auto encoded = o["points_le"].toString();
        if (encoded.size() > ((kMaxPreviewPoints * s.bytesPerPoint + 2) / 3) * 4) return false;
        auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.size() % s.bytesPerPoint != 0) return false;
        s.pointBytes = std::move(decoded.decoded);
        count = s.pointBytes.size() / s.bytesPerPoint;
    }
    if (count > kMaxPreviewPoints || (count && quint64(count - 1) * s.previewStride >= s.totalPoints)) return false;
    if (packed) {
        FpgaWave::decodePointBytes(s);
        stream = std::move(s);
        return true;
    }
    const auto appendWord=[&s](quint32 value) {
        char word[4]; qToLittleEndian(value, word); s.pointBytes.append(word,4);
    };
    for(const auto& value:points) {
        if(type=="dlia") {
            if(!value.isObject()) return false;
            const auto p=value.toObject();
            for(const auto *k:{"i1","q1","i2","q2","h1","h2"}) if(!integer(p.value(QLatin1String(k)),-2147483648.0,2147483647.0)) return false;
            if(!p.value("iq").isBool() || !p.value("harmonics").isBool()) return false;
            s.dliaPoints.append({p.value("i1").toInt(),p.value("q1").toInt(),p.value("i2").toInt(),p.value("q2").toInt(),p.value("h1").toInt(),p.value("h2").toInt(),p.value("iq").toBool(),p.value("harmonics").toBool()});
            if(s.format!=0) {appendWord(quint32(p.value("i1").toInt()));appendWord(quint32(p.value("q1").toInt()));appendWord(quint32(p.value("i2").toInt()));appendWord(quint32(p.value("q2").toInt()));}
            if(s.format!=1) {appendWord(quint32(p.value("h1").toInt()));appendWord(quint32(p.value("h2").toInt()));}
        } else if(type=="uint32") {if(!integer(value)) return false;s.unsigned32Samples.append(quint32(value.toDouble()));appendWord(quint32(value.toDouble()));}
        else {if(!integer(value,-2147483648.0,2147483647.0)) return false;s.signed32Samples.append(qint32(value.toDouble()));appendWord(quint32(qint32(value.toDouble())));}
    }
    stream=s;return true;
}
}
