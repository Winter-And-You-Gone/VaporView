#include "FpgaTelemetry.h"
#include "FpgaControlConfig.h"
#include "TelemetryCodec.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QtEndian>
#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char *message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
}
int main(int argc, char **argv)
{
    QCoreApplication app(argc,argv);
    using namespace VaporView;
    using namespace FpgaRemote;
    const auto bt=FpgaSensor::FpgaSensorDecoder::decode("$GNTHS,77.25,A*2E\r\n",0x42,0x1202,4,123);
    FpgaSensor::Reading remoteBt;
    require(parseSensor(encodeSensor(bt,456),remoteBt) && remoteBt.kind==FpgaSensor::SensorKind::Bt982 && remoteBt.trueHeadingDeg==77.25 && remoteBt.timestamp==123,"BT982 sentence survives SkyCore transport");
    QJsonObject parsed;
    require(parseControl(encodeControl({{"op","discover"}}),parsed),"read-only discovery operation round trip");
    require(!validateControl({{"op","discover"},{"address",42}}),"discovery cannot carry a register operation");
    const QJsonObject connect{{"op","connect"},{"locator","mock"},{"backend","auto"}};
    require(parseControl(encodeControl(connect),parsed)&&!parsed.contains("recover"),"legacy connection requests keep their recovery default");
    for(bool recover:{false,true}) {
        auto scoped=connect;scoped["recover"]=recover;
        require(parseControl(encodeControl(scoped),parsed)&&parsed.value("recover").toBool()==recover,"connection recovery policy survives remote encoding");
    }
    auto invalidConnect=connect;invalidConnect["recover"]="false";
    require(!validateControl(invalidConnect),"connection recovery policy requires a boolean");
    require(!validateControl({{"op","refresh"},{"recover",false}}),"recovery policy is limited to connection requests");
    const QJsonObject configure{{"op","configure"},{"configuration",FpgaControlConfig{}.toJson()}};
    require(parseControl(encodeControl(configure),parsed),"full configuration round trip");
    require(!configure.value("configuration").toObject().contains("rawWindowSeconds"),"remote configuration does not publish a RAW duration");
    {
        FpgaControlConfig fast;fast.adcRateHz=2000000;fast.dac[0].spiClockHz=22222223;fast.wms[0].updateRateHz=884956;
        auto valid=[&]{return validateControl({{"op","configure"},{"configuration",fast.toJson()}});};
        require(valid(),"high-speed request accepted by the remote codec");
        fast.dlia[0].outputRateHz=0;
        require(valid(),"native rate token accepted by the remote codec");
        fast.dac[0].spiClockHz=24600000;fast.wms[0].updateRateHz=1000000;require(valid(),"serial DAC full rate");
        fast.wms[0].updateRateHz=1000001;require(!valid(),"serial DAC over capacity");
        fast.wms[0].updateRateHz=884956;
        fast.dac[0].spiClockHz=22222222;require(!valid(),"actual DDR clock is not a request");
        fast.dac[0].spiClockHz=20000000;require(!valid(),"default SPI cannot request DDR throughput");
        fast.wms[0].updateRateHz=800000;fast.adcRateHz=2000001;require(!valid(),"reject oversized shared ADC rate");
    }
    auto legacyConfigure=configure;auto legacyConfig=FpgaControlConfig{}.toJson();legacyConfig.insert("rawWindowSeconds",10);
    legacyConfigure.insert("configuration",legacyConfig);
    require(parseControl(encodeControl(legacyConfigure),parsed)&&!FpgaControlConfig::fromJson(parsed.value("configuration").toObject()).toJson().contains("rawWindowSeconds"),"legacy remote RAW duration is accepted and discarded");
    legacyConfigure.insert("section","wms");require(validateControl(legacyConfigure),"scoped legacy configuration remains compatible");
    legacyConfig.insert("rawWindowSeconds",1.5);legacyConfigure.insert("configuration",legacyConfig);
    require(!validateControl(legacyConfigure),"malformed legacy duration still fails remote validation");
    for(const QString section:{QString("wms"),QString("dlia"),QString("adc"),QString("ai8"),QString("acquisition"),QString("all")}) {
        auto scoped=configure;scoped["section"]=section;
        require(parseControl(encodeControl(scoped),parsed)&&parsed.value("section")==section,"configuration scope survives remote codec");
    }
    auto invalidScope=configure;invalidScope["section"]="unknown";
    require(!validateControl(invalidScope),"unknown scope rejected");
    invalidScope["section"]=1;require(!validateControl(invalidScope),"non-string scope rejected");
    auto bad=configure;auto config=bad.value("configuration").toObject(); config.insert("adcRateHz",1.5);bad.insert("configuration",config);
    require(!validateControl(bad),"fractional register value rejected before coercion");
    require(validateControl({{"op","sensor"},{"source",0x41},{"enabled",true}}),"HC2A source is supported");
    require(validateControl({{"op","sensor"},{"source",0x4a},{"enabled",true},{"poll_ms",200},
        {"parameters",QJsonObject{{"address",2},{"channel",2}}}}),"RD105 uses its independent source and fixed shared-bus address");
    for (int source : {0x48,0x49}) {
        require(validateControl({{"op","sensor"},{"source",source},{"enabled",true}}),"individual TEC103 connection supported");
        require(!validateControl({{"op","sensor"},{"source",source},{"enabled",true},{"poll_ms",200}}),"raw UART rejects historical RD105 configuration");
    }
    QJsonObject legacyRd105{{"sensorParameters",QJsonObject{{"72",QJsonObject{{"address",7},{"channel",2}}}}}};
    const auto migratedRd105=FpgaControlConfig::fromJson(legacyRd105);
    require(!migratedRd105.sensorParameters.contains(0x48)
        &&migratedRd105.sensorParameters.value(0x4a)==QJsonObject{{"address",2},{"channel",2}},
        "legacy RD105 presets migrate to the independent source and fixed shared-bus address");
    require(validateControl({{"op","configure"},{"configuration",migratedRd105.toJson()}}),
        "a migrated RD105 preset remains usable by the typed remote configuration contract");
    legacyRd105["sensorParameters"]=QJsonObject{{"72",QJsonObject{{"address",7},{"channel",2}}},
        {"74",QJsonObject{{"address",2},{"channel",1}}}};
    require(FpgaControlConfig::fromJson(legacyRd105).sensorParameters.value(0x4a).value("channel")==1,
        "an explicit current RD105 preset takes priority over legacy values");
    require(!validateControl({{"op","sensor_config"},{"source",0x4a},{"parameters",QJsonObject{{"address",1}}}}),"RD105 cannot collide with AI8 address 1");
    for(int address:{0,1,2,3,7,8,9,12}) {
        require(!validateControl({{"op","instrument"},{"source",0x4a},{"action",2},{"address",address},{"count",1},{"data","AAE="}}),
            "RD105 shared-bus and read-only instrument words reject writes");
        require(validateControl({{"op","instrument"},{"source",0x4a},{"action",1},{"address",address},{"count",1},{"data",""}}),
            "RD105 instrument words remain readable");
    }
    require(!validateControl({{"op","instrument"},{"source",0x4a},{"action",2},{"address",6},{"count",2},{"data","AAEAAQ=="}}),
        "RD105 bulk writes cannot cross a protected register");
    require(!validateControl({{"op","instrument"},{"source",0x4a},{"action",3},{"address",0},{"count",1},{"data","AAE="}}),
        "FPGA rejects unsupported RD105 factory reset");
    require(parseControl(encodeControl({{"op","sensor_config"},{"source",0x40},{"baud",4800},{"poll_ms",250}}),parsed),"typed PTB settings survive remote transport");
    require(parseControl(encodeControl({{"op","sensor"},{"source",0x40},{"enabled",true},{"baud",4800},{"poll_ms",250}}),parsed),
        "sensor connect carries staged parameters through the typed remote contract");
    require(!validateControl({{"op","sensor"},{"source",0x40},{"enabled",false},{"baud",4800}}),"disconnect cannot apply parameters");
    require(!validateControl({{"op","sensor"},{"source",0x44},{"enabled",true},{"baud",4800}}),"connect rejects unsupported parameters");
    for(const auto &request:QVector<QJsonObject>{
        {{"op","sensor_config"},{"source",0x43},{"baud",9600}},
        {{"op","sensor_config"},{"source",0x46},{"baud",19200}},
        {{"op","sensor_config"},{"source",0x42},{"poll_ms",1000}},
        {{"op","sensor_config"},{"source",0x40},{"baud",115200}},
        {{"op","sensor_config"},{"source",0x45},{"baud",500000}},
        {{"op","sensor_config"},{"source",0x44},{"poll_ms",0}},
        {{"op","sensor_config"},{"source",0x46},{"poll_ms",3600001}},
        {{"op","sensor_config"},{"source",0x44},{"poll_ms",1.5}},
        {{"op","sensor_config"},{"source",0x40}},
        {{"op","sensor_config"},{"source",0x42},{"baud",921600},{"address",0x6210}}})
        require(!validateControl(request),"unsupported, invalid or arbitrary sensor settings rejected");
    for(int baud:{9600,19200,38400,115200,230400,256000,460800})
        require(validateControl({{"op","sensor_config"},{"source",0x45},{"baud",baud}}),"SDFM300 documented baud accepted by remote contract");
    for(int action:{32,33})
        require(!validateControl({{"op","sensor_action"},{"source",0x45},{"action",action},{"value",1}}),"legacy ranging actions rejected before transmission");
    require(!validateControl({{"op","sensor_config"},{"source",0x45},{"parameters",QJsonObject{{"mode",2}}}}),"legacy ranging mode parameter rejected");
    require(!validateControl({{"op","dac"},{"channel",2},{"enabled",true}}),"channel out of range rejected");
    require(!validateControl({{"op","raw"},{"enabled",1}}),"boolean coercion rejected");
    require(!validateControl({{"op","temperature"},{"celsius",25.01}}),"temperature precision rejected");
    require(!validateControl({{"op","refresh"},{"address",42}}),"arbitrary register fields rejected");
    require(encodeControl({{"op","write_register"},{"value",3}}).isEmpty(),"raw register operation rejected");
    const QJsonObject uart{{"op","uart_exchange"},{"ticket","42"},{"channel",2},
        {"data",QString::fromLatin1(QByteArray("TEC=?@").toBase64())},{"timeout_ms",1200},{"max_rx",16384},{"quiet_ms",20}};
    require(parseControl(encodeControl(uart),parsed) && parsed.value("channel")==2,
        "physical TEC103 UART channel and ticket survive SkyCore control codec");
    for(const auto& invalid:QVector<QPair<QString,QJsonValue>>{{"channel",0},{"channel",3},{"data","bad base64"},
        {"data",QString()},{"timeout_ms",199},{"timeout_ms",5001},{"max_rx",16385},{"quiet_ms",0}}) {
        auto bad=uart;bad[invalid.first]=invalid.second;
        require(!validateControl(bad),"invalid raw UART exchange rejected before transmission");
    }
    for(const auto& operation:QVector<QJsonObject>{
        {{"op","sensor"},{"source",0x41},{"enabled",true},{"baud",19200},{"poll_ms",1000},{"parameters",QJsonObject{{"address",99},{"measurements",3}}}},
        {{"op","sensor_config"},{"source",0x41},{"parameters",QJsonObject{{"address",0}}}},
        {{"op","sensor_config"},{"source",0x43},{"parameters",QJsonObject{{"address",118},{"oversampling",45},{"iir",14}}}},
        {{"op","time"},{"action",2},{"value",0}},{{"op","motor"},{"action",1},{"value",-100}},
        {{"op","motor_config"},{"frequency",1000}},{{"op","motor_heartbeat"}},
        {{"op","channel_acquisition"},{"channel",1},{"enabled",true}},
        {{"op","stream_config"},{"mode",1},{"high_water",4096},{"burst",8}},
        {{"op","watchdog"},{"value",30000}},{{"op","maintenance"},{"source",2},{"action",9},{"value",0}}})
        require(parseControl(encodeControl(operation),parsed),"advanced typed operations roundtrip for Local/SkyCore");
    for(int pulses:{-10000,-1,1,10000}) {
        const QJsonObject operation{{"op","motor"},{"action",1},{"value",pulses},{"frequency",1000}};
        require(parseControl(encodeControl(operation),parsed)&&parsed.value("value").toInt()==pulses,
            "signed DM422 pulse bounds survive Local/SkyCore encoding without clamping");
    }
    for(const auto& operation:QVector<QJsonObject>{
        {{"op","sensor_config"},{"source",0x43},{"parameters",QJsonObject{{"iir",3}}}},
        {{"op","sensor_config"},{"source",0x41},{"parameters",QJsonObject{{"address",240}}}},
        {{"op","sensor_config"},{"source",0x41},{"parameters",QJsonObject{{"address",65}}}},
        {{"op","sensor_config"},{"source",0x41},{"poll_ms",99}},
        {{"op","sensor_action"},{"source",0x41},{"action",16},{"value",double(0x447d5000)}},
        {{"op","sensor_action"},{"source",0x41},{"action",5},{"value",0}},
        {{"op","time_tag"},{"low",0},{"high",0}},
        {{"op","sensor_config"},{"source",0x44},{"parameters",QJsonObject{{"arbitrary",1}}}},
        {{"op","time"},{"action",9},{"value",0}},{{"op","watchdog"},{"value",100}},
        {{"op","motor_config"},{"frequency",196078},{"high_ticks",256},{"dir_ticks",505},{"polarity",0}},
        {{"op","motor"},{"action",1},{"value",0}},{{"op","motor"},{"action",1},{"value",10001}},
        {{"op","motor"},{"action",1},{"value",-10001}},{{"op","motor"},{"action",1},{"value",5000.5}},
        {{"op","motor"},{"action",1},{"value",-5000.5}},{{"op","motor"},{"action",1},{"value",0.5}},
        {{"op","motor_config"},{"frequency",19}},{{"op","motor_config"},{"frequency",1001}},
        {{"op","motor"},{"action",1},{"value",1},{"frequency",1001}},
        {{"op","motor"},{"action",3},{"value",1}}})require(!validateControl(operation),"unsafe or unknown advanced parameters rejected");
    QByteArray event(32,0);event[0]=1;
    require(!decodeManagementEvent(0x11,0x47,0x1300,42,event).isEmpty(),"motor event decoded");
    require(decodeManagementEvent(0x11,1,0x1300,42,event).isEmpty() && decodeManagementEvent(0x11,0x47,0x1300,42,event.left(31)).isEmpty(),"event source and size validated");
    auto lcEvent=event;lcEvent[4]=char(0x69);
    require(!decodeManagementEvent(0x12,0x49,0x1401,42,lcEvent).isEmpty(),"LC1 module status page is recognized");
    DeviceOperationRequest request;request.request_id=42;request.device_id=SkyDeviceId::Fpga;request.operation=DeviceOperation::FpgaControl;request.payload=encodeControl(configure);
    DeviceOperationRequest decoded;
    require(TelemetryCodec::parseDeviceOperationRequest(TelemetryCodec::serializeDeviceOperationRequest(request),decoded) &&
        decoded.device_id==SkyDeviceId::Fpga && decoded.operation==DeviceOperation::FpgaControl,"FPGA operation codec accepted");
    QJsonObject status{{"connected",true},{"ready",true},{"busy",false},{"detail","ready"},{"configuration",FpgaControlConfig{}.toJson()},
        {"registers",QJsonObject{{"4096",4294967295.0}}},{"archived_records","18446744073709551615"}};
    require(parseStatus(encodeStatus(status),parsed),"uint64 archive precision survives status");
    auto pairing=status;pairing["epsilon_config_paused"]=true;pairing["pps_matches"]=2;pairing["pps_residual_us"]=-1500;
    require(parseStatus(encodeStatus(pairing),parsed) && parsed["epsilon_config_paused"].toBool() &&
        parsed["pps_residual_us"].toInt()==-1500,"optional PPS and navigation pause status survive remote telemetry");
    QJsonObject clock{{"state","holdover"},{"reason","frequency"},{"hz",99999437},
        {"base_tick","18014398509481985"},{"tick","18014398609481422"},{"base_utc_us","1700000000000000"},
        {"utc_us","1700000001000000"},{"age_ms",1000},{"drift_us",20}};
    pairing["utc_clock"]=clock;
    require(parseStatus(encodeStatus(pairing),parsed) && parsed["utc_clock"]==clock,"remote holdover keeps full precision tick strings");
    clock["utc_us"]="1700000002000000";pairing["utc_clock"]=clock;
    require(!parseStatus(encodeStatus(pairing),parsed),"remote UTC must agree with reference and calibrated tick");
    clock["state"]="expired";pairing["utc_clock"]=clock;
    require(!parseStatus(encodeStatus(pairing),parsed),"expired telemetry cannot publish UTC");
    pairing.remove("utc_clock");
    pairing["pps_matches"]=4;
    require(!parseStatus(encodeStatus(pairing),parsed),"invalid PPS match count rejected");
    status["recording_statistics"]=QJsonObject{{"data_records",QJsonObject{{"waveform","123"},{"64","42"}}},
        {"waveform_frames","12"},{"waveform_points",100},{"waveform_source",48}};
    require(parseStatus(encodeStatus(status),parsed) && parsed.value("recording_statistics")==status.value("recording_statistics"),
        "FPGA waveform and device recording counters survive remote status codec");
    auto legacyStatus=status;legacyConfig.insert("rawWindowSeconds",10);legacyStatus.insert("configuration",legacyConfig);
    require(parseStatus(encodeStatus(legacyStatus),parsed),"status from older peers accepts the obsolete RAW field");
    status["usb_discovery"]=QJsonObject{{"devices",QJsonArray{QJsonObject{{"locator","opaque-path"},{"label","GP01"},
        {"driver","CYUSB3"},{"backend","cypress"},{"available",false}}}},{"error",""}};
    require(parseStatus(encodeStatus(status),parsed) && parsed.value("usb_discovery")==status.value("usb_discovery"),"device list survives remote status codec");
    auto malformed=status;malformed["usb_discovery"]=QJsonObject{{"devices",QJsonArray{42}},{"error",""}};
    require(!parseStatus(encodeStatus(malformed),parsed),"malformed discovery result rejected");
    status.insert("archived_records",9007199254740992.0);
    require(!parseStatus(encodeStatus(status),parsed),"numeric uint64 archive rejected");
    FpgaSensor::Reading sensor;sensor.source=0x43;sensor.message=0x1100;sensor.schema=1;sensor.timestamp=0xffffffffffffffffULL;
    sensor.pressurePa=101325.25;sensor.temperatureC=23.5;sensor.validity={true,true,true,true,false,5};
    FpgaSensor::Reading reading;quint64 host=0;
    require(parseSensor(encodeSensor(sensor,0xffffffffffffffffULL),reading,&host) && host==0xffffffffffffffffULL &&
        reading.timestamp==sensor.timestamp && reading.pressurePa==sensor.pressurePa,"compensated BMP values and uint64 ticks survive");
    FpgaWave::CompletedStream wave;wave.source=0x20;wave.message=0x1000;wave.schema=2;wave.format=1;wave.rate=1000000;
    wave.totalPoints=1000;wave.bytesPerPoint=4;wave.adcBits=24;wave.timestamp=0xffffffffffffffffULL;wave.complete=true;
    for(int i=0;i<1000;++i)wave.unsigned32Samples.append(0xffffffffu-quint32(i));
    FpgaWave::CompletedStream preview;
    require(parseWaveformPreview(encodeWaveformPreview(makeWaveformPreview(wave, 16)),preview),"legacy JSON point array round trip");
    require(preview.preview && preview.previewStride==16 && preview.totalPoints==1000 && preview.rate==wave.rate &&
        preview.unsigned32Samples.size()==63 && preview.unsigned32Samples[0]==0xffffffffu && preview.pointBytes.size()==63*4,
        "bounded preview preserves native unsigned codes and original coordinates");
    FpgaWave::CompletedStream encodedAgain;
    {
        FpgaWave::CompletedStream result;
        const auto legacy = encodeWaveformPreview(wave);
        require(parseWaveformPreview(thinWaveformPreviewPayload(legacy, 256), result) &&
                result.previewStride == 4 && result.unsigned32Samples.size() == 250 &&
                result.unsigned32Samples[1] == wave.unsigned32Samples[4], "thin legacy point arrays");
        auto legacyAdc = QJsonDocument::fromJson(legacy).object();
        legacyAdc["bytes_per_point"] = 8;
        require(thinWaveformPreviewPayload(QJsonDocument(legacyAdc).toJson(), 256).isEmpty(),
                "reject eight-byte legacy ADC samples");
        const auto small = encodeWaveformPreview(preview);
        require(thinWaveformPreviewPayload(small, 256) == small &&
                parseWaveformPreview(thinWaveformPreviewPayload(small, 256, 1000), result) &&
                result.pointBytes == preview.pointBytes && result.previewIntervalMs == 1000,
                "small previews preserve bytes and allow interval-only changes");
        auto packed = preview;
        packed.totalPoints = 19974;
        packed.previewStride = 5;
        for (int source : {0x20, 0x30}) {
            packed.source = source;
            packed.message = source == 0x20 ? 0x1000 : 0x1001;
            packed.format = 0;
            packed.bytesPerPoint = source == 0x20 ? 4 : 8;
            packed.pointBytes = QByteArray(4096 * packed.bytesPerPoint, 0);
            require(thinWaveformPreviewPayload(encodeWaveformPreview(packed), 256).isEmpty(),
                    "reject out-of-bounds samples before thinning");
            packed.pointBytes.resize(3995 * packed.bytesPerPoint);
            packed.pointBytes[16 * packed.bytesPerPoint] = 42;
            quint16 actual = 0;
            const auto thin = thinWaveformPreviewPayload(encodeWaveformPreview(packed), 256, 1000, &actual);
            require(actual == source && parseWaveformPreview(thin, result) && result.previewStride == 80 &&
                    result.previewIntervalMs == 1000 && result.pointBytes.at(packed.bytesPerPoint) == 42,
                    "packed native preview retains source and every sixteenth sample");
            const auto count = result.pointBytes.size() / result.bytesPerPoint;
            require(count == 250 && (count - 1) * result.previewStride < result.totalPoints,
                    "thinned samples stay within the original cycle");
        }
        packed.format = 1;
        require(thinWaveformPreviewPayload(encodeWaveformPreview(packed), 256).isEmpty(),
                "reject eight-byte packed DLIA format 1 samples");
        packed.source = 0x20;
        require(thinWaveformPreviewPayload(encodeWaveformPreview(packed), 256).isEmpty(), "reject eight-byte ADC samples");
        auto bad = QJsonDocument::fromJson(small).object();
        const auto invalid = [&] { return thinWaveformPreviewPayload(QJsonDocument(bad).toJson(), 2, 1000).isEmpty(); };
        bad["interval_ms"] = 0; require(invalid(), "reject zero interval before applying minimum");
        bad["interval_ms"] = "bad"; require(invalid(), "reject nonnumeric interval");
        bad.remove("interval_ms");
        require(thinWaveformPreviewPayload("bad", 1).isEmpty() && thinWaveformPreviewPayload(small, 0).isEmpty(),
                "reject invalid JSON and point budgets");
        bad["source"] = 1; require(invalid(), "reject invalid preview source");
        bad["source"] = 0x20; bad["stride"] = 4294967295.0; require(invalid(), "reject stride overflow");
        bad["stride"] = 1; bad["points"] = QJsonArray{1}; require(invalid(), "reject mixed point formats");
        bad.remove("points"); bad["points_le"] = "!!!!"; require(invalid(), "reject malformed base64");
    }
    require(parseWaveformPreview(encodeWaveformPreview(preview),encodedAgain) &&
        encodedAgain.previewStride==16 && encodedAgain.totalPoints==1000 &&
        encodedAgain.unsigned32Samples==preview.unsigned32Samples && encodedAgain.rate==preview.rate,
        "encoding a worker-prepared preview preserves original stride and samples");
    wave.totalPoints = 10000;
    wave.unsigned32Samples.clear();
    for (int i = 0; i < 10000; ++i) {
        wave.unsigned32Samples.append(0xffffffffu - i);
        char word[4]; qToLittleEndian(0xffffffffu - i, word); wave.pointBytes.append(word, 4);
    }
    for (const int ratio : {10, 5, 1}) {
        const int stride = std::max(3, ratio);
        const auto encoded = encodeWaveformPreview(makeWaveformPreview(wave, ratio));
        require(QJsonDocument::fromJson(encoded).object().contains("points_le"), "native ADC uses compact little-endian samples");
        require(parseWaveformPreview(encoded, preview) && preview.previewStride == stride &&
            preview.unsigned32Samples.size() == (10000 + stride - 1) / stride, "configured density capped at the packet limit");
        for (int i = 0; i < preview.unsigned32Samples.size(); ++i)
            require(preview.unsigned32Samples[i] == wave.unsigned32Samples[i * stride], "transmitted ADC code at its original sample index");
    }
    wave.pointBytes.clear();
    wave.source=0x30;wave.message=0x1001;wave.schema=2;wave.format=2;wave.bytesPerPoint=24;wave.adcBits=0;wave.totalPoints=1;
    wave.unsigned32Samples.clear();wave.dliaPoints.append({-1,2,-3,4,-5,6,true,true});
    require(parseWaveformPreview(encodeWaveformPreview(wave),preview) && preview.dliaPoints[0].i1==-1 &&
        preview.dliaPoints[0].h2==6 && preview.pointBytes.size()==24,"DLIA preview preserves all components");
    auto oversized=QJsonDocument::fromJson(encodeWaveformPreview(wave)).object();QJsonArray points;
    for(int i=0;i<65;++i)points.append(0);oversized.insert("points",points);
    require(!parseWaveformPreview(QJsonDocument(oversized).toJson(),preview),"oversized preview rejected");
    std::cout << "fpga_telemetry_test passed\n";
}
