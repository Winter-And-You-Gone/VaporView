#include "SkySessionRecorder.h"
#include "FailingRecordingStorage.h"
#include "shared/session/CalibrationWaves.h"
#include "shared/session/CalibrationRuntime.h"
#include <QUuid>
#include "FpgaHarmonics.h"
#include "FpgaDeviceController.h"
#include "FpgaDeviceSession.h"
#include "FpgaUsbSimulator.h"
#include "FpgaTelemetry.h"
#include "ground/session/GroundRecordingService.h"
#include "ground/session/SessionWaveformRepository.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/session/SessionPackageLayout.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <atomic>
#include <thread>
#include <cstdlib>
#include <iostream>
#include <cmath>

using namespace VaporView;
namespace {
void require(bool ok, const char *message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
constexpr double fixtureMeanH1=(16777217.0+2+0+2)/4;
constexpr double fixturePeak=16777218.0/fixtureMeanH1;
quint64 nowUs() { return quint64(QDateTime::currentMSecsSinceEpoch()) * 1000; }
FpgaWave::CompletedStream wave(quint16 channel=0x30, quint16 format=0, quint32 cycle=1, int points=4) {
    FpgaWave::CompletedStream s;
    s.source=channel; s.message=0x1001; s.schema=2; s.format=format; s.cycleId=cycle;
    s.rate=10000; s.totalPoints=points; s.bytesPerPoint=format==0?8:format==1?16:24;
    s.timestamp=0xfedcba9876543210ULL; s.flags=3; s.complete=true;
    for(int i=0;i<points;++i) {
        FpgaWave::CompletedStream::DliaPoint p;
        p.hasHarmonics=format!=1; p.hasIq=format!=0;
        p.h1=i==2?0:i==0?16777217:2; p.h2=i==2?999999:i==0?16777218:20;
        p.i1=3; p.q1=4; p.i2=5; p.q2=12;
        s.dliaPoints.append(p);
    }
    return s;
}
QByteArray read(const QString& path) { QFile file(path); require(file.open(QIODevice::ReadOnly),"read recorded file"); return file.readAll(); }
SessionRawDat::RawScanResult scan(const QString& directory) {
    QFile file(QDir(directory).filePath("raw/waveform.dat")); require(file.open(QIODevice::ReadOnly),"open common waveform file");
    return SessionRawDat::scan(file);
}
void checkPackage(const QString& directory, int count) {
    require(!QFile::exists(QDir(directory).filePath("raw/fpga_vlp1.dat")),"no protocol archive");
    require(!QFile::exists(QDir(directory).filePath("sensors/fpga_frames.jsonl")),"no duplicate FPGA semantic archive");
    const auto index=scan(directory);
    require(index.success() && index.records.size()==count,"all admitted cycles reach the shared waveform file");
    for(const auto& r:index.records) require(r.header.sourceId==5 && r.header.recordType==2,"waveforms use the common source and typed harmonic payload");
    const auto manifest=QJsonDocument::fromJson(read(QDir(directory).filePath("session.json"))).object();
    require(manifest.value("counts").toObject().value("waveform_frames").toString().toInt()==count,"manifest counts cycles once");
    require(manifest.value("counts").toObject().value("waveform_feature_rows").toString().toInt()==count,"one durable feature per cycle");
    require(!manifest.value("raw_files").toObject().contains("fpga_vlp1"),"manifest does not advertise removed archive");
    require(manifest.value("waveform_processing").toObject().value("algorithm_version").toInt()==2,"normalization rule is traceable");
    require(read(QDir(directory).filePath("sensors/waveform_features.csv")).trimmed().split('\n').size()==count+1,"feature csv includes every cycle");
}
static QJsonObject calibrationSnapshot()
{
    const QString fileId = QStringLiteral("11111111-1111-4111-8111-111111111111");
    const QString fileHash(64, QLatin1Char('a'));
    QJsonObject channels;
    for (int wavelength : {816, 1368}) {
        channels[QString::number(wavelength)] = QJsonObject{
            {"wavelength", wavelength}, {"channel", wavelength == 816 ? 0x31 : 0x30},
            {"model", "linear"}, {"model_version", 1},
            {"parameter_id", "22222222-2222-4222-8222-222222222222"},
            {"a", 1.0}, {"b", 0.0}, {"r_min", 0.0}, {"r_max", 10.0},
            {"c_min", 0.0}, {"c_max", 10.0}, {"r_squared", 1.0}, {"rmse", 0.0},
            {"sample_count", 2}, {"concentration_count", 2}, {"unit", WaterCalibrationUnits::integratedColumn}};
    }
    QJsonObject runtime{{"schema_version", 1}, {"kind", "water_runtime_parameters"},
        {"file_id", fileId}, {"file_sha256", fileHash}, {"peak_algorithm", "h2_over_cycle_mean_h1_v2"},
        {"model", "validation_linear_v1"}, {"compensation", "unconfigured"},
        {"hardware_mapping", QJsonObject{{"816", 0x31}, {"1368", 0x30}}},
        {"task_id", "33333333-3333-4333-8333-333333333333"}, {"task_name", "storage test"},
        {"created_utc", "2026-01-01T00:00:00.000Z"}, {"channels", channels}};
    runtime["sha256"] = QString::fromLatin1(Session::runtimeCalibrationDigest(runtime));
    return {{"kind", "vaporview_session_calibration"}, {"schema_version", 1},
        {"file_id", fileId}, {"file_sha256", fileHash}, {"runtime", runtime}};
}

void selectiveSkyRecording() {
    QTemporaryDir root;
    SkySessionRecorder sky;
    Session::RecordingSelection options;
    options.adc0 = options.harmonics0 = options.features1 = false;
    options.concentration = options.fpgaSnapshots = false;
    QString error;
    const auto snapshot = calibrationSnapshot();
    require(sky.setCalibrationSnapshot(snapshot, &error) &&
            sky.start(root.path(), "", 0, &error, "serial", "", options), "start selective FPGA recording");
    const QDir dir(sky.sessionDirectory());
    for (int lane : {0, 1}) {
        auto adc = wave(0x20 + lane);
        adc.message = 0x1000;
        adc.adcBits = 32;
        adc.fragmentFirstPoints = {0};
        adc.fragmentPointCounts = {4};
        adc.pointBytes = QByteArray(16, 'a');
        require(sky.recordFpgaAdc(nowUs(), adc) && sky.recordFpgaHarmonics(nowUs(), wave(0x30 + lane)),
                "independent ADC, harmonic and peak selection");
    }
    sky.pause();
    require(sky.hasCalibrationSnapshot() && !sky.setCalibrationSnapshot({}, &error), "pause retains calibration lock");
    require(sky.start(root.path(), "", 0, &error) && sky.recordFpgaHarmonics(nowUs(), wave()),
            "resume with derived-only channel");
    require(sky.stop(&error) && !sky.storageFailed(), "seal selective FPGA session");
    require(QJsonDocument::fromJson(read(dir.filePath("calibration_snapshot.json"))).object() == snapshot &&
            read(dir.filePath("calibration_concentrations.jsonl")).isEmpty(), "keep calibration and empty result companion");
    const auto metadata = QJsonDocument::fromJson(read(dir.filePath("session.json"))).object()["waveform_processing"].toObject();
    require(metadata["waveform_sequence_rule"] == "DAT sequence or 2^63 + zero-based derived-only cycle ordinal" &&
            metadata["recording_selection"].toObject() == options.toJson(), "archive derived-only sequence convention");
    const auto stats = sky.fpgaRecordingStatistics();
    require(sky.rawWaveformRecordCount() == 2 && sky.waveformFeatureRecordCount() == 2 &&
            stats["waveform_frames"].toString() == "1" && stats["normalized_features"].toString() == "2",
            "ADC contributes to DAT total, not harmonic frames or features");
    const auto index = scan(dir.path());
    const auto dat = read(dir.filePath("raw/waveform.dat"));
    require(index.success() && index.records.size() == 2 && index.records[0].header.sequence == 0 &&
            index.records[1].header.sequence == 1, "derived cycles do not consume DAT sequence numbers");
    const auto& first = index.records.first();
    const auto& last = index.records.last();
    Session::AdcLayout adc;
    Session::HarmonicLayout pair;
    require(Session::parseAdcHeader(QByteArrayView(dat).sliced(first.payloadOffset), first.header.payloadSize, adc) &&
            adc.channel == 0x21 && Session::parseHarmonicLayout(QByteArrayView(dat).sliced(last.payloadOffset),
            last.header.payloadSize, pair) && pair.channel == 0x31, "only selected lanes stored");
    const auto rows = read(dir.filePath("sensors/waveform_features.csv")).trimmed().split('\n');
    require(rows.size() == 3 && rows[1].split(',').value(5) == "48" && rows[2].split(',').value(5) == "48" &&
            rows[1].trimmed().split(',').last() != rows[2].trimmed().split(',').last(), "unique peak IDs across resume");
    require(!read(dir.filePath("logs/event_log.csv")).contains("fpga.snapshot"), "snapshots suppressed");

    options.concentration = true;
    options.features0 = options.harmonics1 = false;
    require(sky.setCalibrationSnapshot(snapshot, &error) && sky.start(root.path(), "", 0, &error, "serial", "", options),
            "start concentration-only output");
    require(sky.recordFpgaHarmonics(nowUs(), wave()) && sky.stop(&error), "write concentration without feature or DAT");
    require(!sky.rawWaveformRecordCount() && !sky.waveformFeatureRecordCount() &&
            !read(sky.sessionDirectory() + "/calibration_concentrations.jsonl").isEmpty(), "concentration independent of waves");
}

void statusRefreshDuringCapture() {
    QTemporaryDir root;
    Ground::Session::GroundRecordingService ground;
    Ground::Session::GroundRecordingOptions options;
    options.baseDirectory = root.filePath("ground");
    SkySessionRecorder sky;
    QString error;
    require(ground.start(options) && sky.start(root.filePath("sky"),"",0,&error), "start refresh test");
    const auto snapshot = [&](const QJsonObject& event) {
        require(ground.recordFpgaSnapshot(nowUs(),event) && sky.recordFpgaSnapshot(nowUs(),event), "record snapshot");
    };
    const auto adc = [&](const auto& s) {
        require(ground.recordFpgaAdc(nowUs(),s) && sky.recordFpgaAdc(nowUs(),s), "admit ADC across status refresh");
    };
    FpgaWave::Assembler assembler;
    auto h = wave();
    h.firstHostTimeUs = Session::harmonicReceptionTimeUs();
    // Same 10,000 samples in five USB fragments as the 1 MHz / 100 Hz capture.
    std::optional<FpgaWave::CompletedStream> result;
    for (quint32 i=0; i<5; ++i) {
        const quint32 first = i*2040, count = qMin(2040u,10000u-first);
        QByteArray bytes(32+4*count,0);
        const quint32 header[] = {2u|(24u<<16),1000000,10000,0,i|(5u<<16),first,count,0};
        for (int j=0;j<8;++j) qToLittleEndian(header[j],bytes.data()+4*j);
        result = assembler.accept({0x20,0x1000,3,0xffffffffu,100,bytes,Session::harmonicReceptionTimeUs()});
        if (!i) {
            QThread::msleep(2);
            snapshot({{"event","operation_completed"},{"status_refresh",true}});
        } else if (i==2) {
            snapshot({{"event","upload_monitor"}});
        }
    }
    require(result && result->complete,"assembled all five ADC fragments");
    adc(*result);
    require(ground.recordFpgaHarmonics(nowUs(),h) && sky.recordFpgaHarmonics(nowUs(),h),"admit H1/H2 across refresh");
    result->cycleId = 0; adc(*result);
    snapshot({{"event","firmware_event"}});
    result->cycleId = 3; adc(*result);
    result->source = 0x21; adc(*result);
    snapshot({{"event","operation_completed"},{"operation","apply"}});
    require(!ground.recordFpgaAdc(nowUs(),*result) && !sky.recordFpgaAdc(nowUs(),*result),"reject ADC across real boundary");
    result->firstHostTimeUs = Session::harmonicReceptionTimeUs();
    result->cycleId = 50; adc(*result);
    const auto directory = ground.status().sessionDirectory;
    require(!ground.stop().writeFailed && sky.stop(&error),"drain refresh test");
    for (const auto& path : {directory,sky.sessionDirectory()}) {
        require(scan(path).records.size()==6,"only the real boundary discards a cycle");
        const auto events = read(path+"/logs/event_log.csv");
        require(events.contains("status_refresh") && events.contains("upload_monitor"),"refresh still archived");
        const auto stats = QJsonDocument::fromJson(read(path+"/session.json")).object()["waveform_processing"].toObject()["continuity"].toObject();
        require(stats["adc0"].toObject()["missing_cycles"]=="2" && stats["adc1"].toObject()["missing_cycles"]=="0",
                "per-source gaps ignore rollover and segment changes");
        require(stats["adc1"].toObject()["boundary_rejects"]=="1", "cross-boundary rejection is not silent");
    }
}
void adcRoundTrip() {
    QTemporaryDir root;
    Ground::Session::GroundRecordingService ground;
    Ground::Session::GroundRecordingOptions options;
    options.baseDirectory = root.filePath("ground");
    QString error;
    SkySessionRecorder sky;
    require(ground.start(options) && sky.start(root.filePath("sky"),"",0,&error), "start both recorders");
    Session::CalibrationWaves evidence;
    const auto run = QUuid::createUuid().toString(QUuid::WithoutBraces);
    require(evidence.open(root.path(),run,error), "open calibration evidence");
    for (int channel = 0; channel < 2; ++channel) {
        FpgaWave::CompletedStream s;
        s.source = 0x20 + channel; s.message = 0x1000; s.cycleId = 123; s.timestamp = 0xabcdef0123456789ULL;
        s.rate = 1000000; s.totalPoints = 4; s.format = channel; s.adcBits = 32;
        s.partial = true; s.continuityError = true; s.fragmentFirstPoints = {0,3}; s.fragmentPointCounts = {2,1};
        for (quint32 word : {0xffffffffu, 0x01000001u, 0x80000000u}) {
            char bytes[4]; qToLittleEndian(word, bytes); s.pointBytes.append(bytes, 4);
        }
        require(ground.recordFpgaAdc(nowUs(),s) && sky.recordFpgaAdc(nowUs(),s) && evidence.appendAdc(nowUs(),s,error), "admit ADC on all writers");
    }
    const auto directory = ground.status().sessionDirectory;
    const auto skyDirectory = sky.sessionDirectory();
    require(ground.recordFpgaHarmonics(nowUs(),wave()) && sky.recordFpgaHarmonics(nowUs(),wave()), "interleave DLIA");
    require(!ground.stop().writeFailed && sky.stop(&error), "drain both recorders");
    require(!evidence.append(nowUs(),wave(),error).isEmpty(), "archive DLIA alongside ADC");
    evidence.close();
    const auto filename = root.filePath(run + ".waves");
    require(!QFileInfo::exists(root.filePath(run + ".adc.dat")), "single evidence file");
    for (int channel = 0; channel < 2; ++channel) {
        const auto page = Session::CalibrationWaves::samplePage(filename,channel,0,"ADC");
        const auto values = page["samples"].toArray();
        require(page["has_dlia"].toBool() && page["cycle"] == 123 && values.size() == 4 &&
            values[0].toDouble() == (channel ? 4294967295. : -1.) && values[2].isNull(), "embedded lossless ADC");
    }
    for (const auto& path : {directory + "/raw/waveform.dat", skyDirectory + "/raw/waveform.dat"}) {
        QFile file(path); require(file.open(QIODevice::ReadOnly), "open raw ADC file");
        const auto scan = SessionRawDat::scan(file);
        require(scan.success() && scan.records.size() == 3, "ADC and harmonic indices");
        for (int channel = 0; channel < 2; ++channel) {
            const auto& record = scan.records[channel];
            require(record.header.recordType == SessionRawDat::kRecordTypeAdc && file.seek(record.payloadOffset), "ADC ordinal");
            const auto payload = file.read(record.header.payloadSize);
            QVector<double> samples; Session::AdcLayout adc;
            require(Session::parseAdcHeader(payload, payload.size(), adc) && adc.channel == 0x20 + channel && adc.cycle == 123 && adc.tick == 0xabcdef0123456789ULL && adc.stored == 3 && adc.rate == 1000000 && adc.quality, "ADC clock and fragment metadata");
            require(Session::decodeAdc(payload,samples) && samples.size() == 4 && samples[0] == (channel ? 4294967295. : -1.) && samples[1] == 16777217. && std::isnan(samples[2]) && samples[3] == (channel ? 2147483648. : -2147483648.), "lossless ADC codes, signedness and missing position");
        }
    }
    const auto legacyRun = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto legacyPath = root.filePath(legacyRun + ".adc.dat");
    QFile legacy(legacyPath);
    require(legacy.open(QIODevice::WriteOnly) && SessionRawDat::writeFileHeader(legacy,SessionRawDat::kSourceWaveform,&error),
            "create historical raw file header");
    QFile recorded(directory + "/raw/waveform.dat");
    require(recorded.open(QIODevice::ReadOnly),"read legacy payload fixture");
    const auto original = SessionRawDat::scan(recorded).records.first();
    require(recorded.seek(original.payloadOffset) && SessionRawDat::writeRecord(legacy,original.header,
            recorded.read(original.header.payloadSize),&error),"write historical raw ADC");
    legacy.close();
    Session::CalibrationWaves companion;
    require(companion.open(root.path(),legacyRun,error) && !companion.append(nowUs(),wave(),error).isEmpty(),"DLIA legacy companion");
    companion.close();
    for (const auto& path : {legacyPath,root.filePath(legacyRun+".waves")}) {
        const auto page = Session::CalibrationWaves::samplePage(path,0,0,"ADC",123);
        require(page["ok"].toBool() && page["samples"].toArray()[0]==-1 &&
            Session::CalibrationWaves::samplePage(path,0,0,"ADC",124)["not_found"].toBool(),"legacy ordinal and exact cycle fallback");
    }
    Ground::SessionMetadata md; md.sessionDirectory = directory; md.waveformRawFilename = directory + "/raw/waveform.dat";
    auto catalog = Ground::SessionWaveformRepository::loadCatalog(md);
    require(catalog.success && catalog.catalog.fpgaChoices.size() == 5, "viewer lists two ADC channels and three DLIA choices");
    for (int i=0;i<2;++i) {
        require(Ground::SessionWaveformRepository::selectFpgaWaveform(catalog.catalog,i), "select ADC channel");
        const auto frame = Ground::SessionWaveformRepository::readFrame(catalog.catalog,0);
        require(frame.success && frame.samples.size()==4 && std::isnan(frame.samples[2]), "viewer preserves ADC gap");
    }
}
void commonFormatAndPreview() {
    auto s=wave();
    const auto payload=Session::encodeHarmonics(s,9);
    Session::HarmonicLayout l;
    require(Session::parseHarmonicLayout(payload,quint32(payload.size()),l),"typed layout parses");
    require(l.segment==9 && l.fpgaTick==s.timestamp && l.storedPoints==4 && l.sampleType==Session::HarmonicSampleType::Int32,"timing and integer metadata preserved");
    require(qFromLittleEndian<qint32>(payload.data()+Session::kHarmonicHeaderSize)==16777217,"native precision survives values beyond float32 integer range");
    require(payload.size()==48+4*8,"only H1 and H2 stored, without protocol or normalized samples");
    auto ratio=Session::harmonicSamples(payload,6);
    require(ratio.size()==4 && ratio[2]==float(999999/fixtureMeanH1) && ratio[3]==float(20/fixtureMeanH1),"ratio uses the reference mean across the entire scan");
    auto iq=Session::encodeHarmonics(wave(0x31,1),10);
    require(Session::parseHarmonicLayout(iq,quint32(iq.size()),l) && l.sampleType==Session::HarmonicSampleType::Float64,"IQ-only amplitude stored as float64");
    require(std::abs(Session::harmonicSamples(iq,6)[0]-2.6f)<1e-6f,"IQ normalization agrees with amplitude normalization");
    auto withIq=Session::encodeHarmonics(wave(0x31,2),11);
    require(withIq.size()==payload.size(),"combined format does not archive unused IQ words");
    auto bad=payload; qToLittleEndian<quint32>(99,bad.data()+20);
    require(!Session::parseHarmonicLayout(bad,quint32(bad.size()),l),"inconsistent counts rejected");
    auto large=wave(0x30,0,5,130);
    for(auto& p:large.dliaPoints) {p.h1=2;p.h2=2;}
    large.dliaPoints[1].h2=198;
    large.hasFullCyclePeak=true; large.fullCyclePeak=FpgaWave::normalizedCyclePeak(large);
    FpgaWave::CompletedStream preview;
    require(FpgaRemote::parseWaveformPreview(FpgaRemote::encodeWaveformPreview(FpgaRemote::makeWaveformPreview(large, 3)),preview),"preview metadata roundtrip");
    require(preview.preview && preview.dliaPoints.size()<=64 && preview.hasFullCyclePeak && preview.fullCyclePeak==99,"full-cycle peak survives even when thinning omits its sample");
    require(preview.dliaPoints[0].h2==2 && preview.dliaPoints[1].h2==2,"fixture genuinely loses the peak point during preview thinning");
}
void groundRoundTrip() {
    using namespace Ground::Session;
    QTemporaryDir temporary; GroundRecordingService recorder; GroundRecordingOptions options;
    options.baseDirectory=temporary.path(); options.fpgaConfiguration=FpgaControlConfig{}.toJson();
    require(recorder.start(options),"ground start"); const auto directory=recorder.status().sessionDirectory;
    require(recorder.recordFpgaSnapshot(nowUs(),{{"event","connected"}}),"ground configuration boundary");
    require(recorder.recordFpgaHarmonics(nowUs(),wave()),"ground H1 H2");
    require(recorder.recordFpgaHarmonics(nowUs(),wave(0x31,1)),"second lane IQ magnitudes");
    auto invalid=wave(0x30,0,2); for(auto& p:invalid.dliaPoints) p.h1=0;
    require(recorder.recordFpgaHarmonics(nowUs(),invalid),"all invalid reference cycle admitted");
    auto partial=wave(0x30,0,3); partial.complete=false; partial.partial=true;
    require(recorder.recordFpgaHarmonics(nowUs(),partial),"incomplete cycle quality marker admitted");
    require(recorder.pause(),"ground pause drains");
    require(!recorder.recordFpgaHarmonics(nowUs(),wave()),"ground pause rejects data");
    auto spanningPause = wave(); spanningPause.firstHostTimeUs = Session::harmonicReceptionTimeUs();
    require(recorder.start(options),"ground resume same session");
    require(!recorder.recordFpgaHarmonics(nowUs(),spanningPause),"ground rejects cycles started before the resume boundary");
    require(recorder.recordFpgaHarmonics(nowUs(),wave(0x30,2,1,7)),"resumed cycle may reset id and change point count");
    auto adc=wave();adc.source=0x20;require(!recorder.recordFpgaHarmonics(nowUs(),adc),"ADC forwarding is not recorded");
    auto preview=wave();preview.preview=true;require(!recorder.recordFpgaHarmonics(nowUs(),preview),"preview cannot masquerade as complete recording");
    require(!recorder.stop().writeFailed,"ground stop seals files"); checkPackage(directory,5);
    require(!recorder.recordFpgaHarmonics(nowUs(),wave()),"sealed ground file rejects later callbacks");
    const auto config=QJsonDocument::fromJson(read(QDir(directory).filePath("config/device_config.json"))).object();
    require(config.contains("fpga") && config.contains("waveform_processing"),"device config captures FPGA settings and algorithm");
    const auto raw=read(QDir(directory).filePath("raw/waveform.dat")); const auto index=scan(directory);
    Session::HarmonicLayout first,last;
    Session::parseHarmonicLayout(QByteArrayView(raw).sliced(index.records.first().payloadOffset),index.records.first().header.payloadSize,first);
    Session::parseHarmonicLayout(QByteArrayView(raw).sliced(index.records.last().payloadOffset),index.records.last().header.payloadSize,last);
    require(last.segment>first.segment && last.cycle==first.cycle,"segment separates reused cycle ids across pause/resume");
    const auto metadata=Ground::SessionLoader::loadMetadata(directory); require(metadata.success,"common metadata loads");
    auto result=Ground::SessionWaveformRepository::loadCatalog(metadata.metadata);
    require(result.success && result.catalog.fpgaChoices.size()==6 && !result.catalog.fpgaSampleCache,"catalog indexes H1/H2 without precomputing full normalized history");
    require(result.catalog.fpgaComponent==6 && result.catalog.frameCount==4,"default normalized view has independent channel timeline");
    auto frame=Ground::SessionWaveformRepository::readFrame(result.catalog,0);
    require(frame.success && frame.samples.size()==4 && frame.samples[2]==float(999999/fixtureMeanH1) && frame.samples[3]==float(20/fixtureMeanH1),"on-demand normalized frame");
    require(Ground::SessionWaveformRepository::readFrame(result.catalog,3).samples.size()==7,"per-frame length respected");
    const auto peaks=Ground::SessionWaveformRepository::loadCachedPeakSeries(result.catalog);
    require(peaks.success && peaks.peakValues.size()==4 && std::abs(peaks.peakValues[0]-fixturePeak)<1e-5 && std::isnan(peaks.peakValues[1]) && std::isnan(peaks.peakValues[2]),"viewer loads exact recorded per-cycle normalized peaks including quality gaps");
    auto cancelled=std::make_shared<std::atomic_bool>(true);
    require(Ground::SessionWaveformRepository::calculatePeakSeries(result.catalog,0,2,cancelled).cancelled,"on-demand calculations remain cancellable");
    const auto restricted=Ground::SessionWaveformRepository::calculatePeakSeries(result.catalog,1,2);
    require(restricted.success && std::abs(restricted.peakValues[0]-20/fixtureMeanH1)<1e-9,"changed search range recalculates from H1/H2");
    for(int c=0;c<result.catalog.fpgaChoices.size();++c) {
        require(Ground::SessionWaveformRepository::selectFpgaWaveform(result.catalog,c),"select source and component");
        require(Ground::SessionWaveformRepository::readFrame(result.catalog,0).success,"all saved components readable");
    }
}
void skyRoundTripAndFailures() {
    QTemporaryDir temporary; SkySessionRecorder recorder; recorder.setFpgaConfiguration(FpgaControlConfig{});
    QString error; require(recorder.start(temporary.path(),"",0,&error),"Sky start"); const auto directory=recorder.sessionDirectory();
    require(recorder.recordFpgaHarmonics(nowUs(),wave()),"Sky admits cycle"); recorder.pause();
    require(!recorder.recordFpgaHarmonics(nowUs(),wave()),"Sky pause rejects cycle");
    auto spanningPause = wave(); spanningPause.firstHostTimeUs = Session::harmonicReceptionTimeUs();
    require(recorder.start(temporary.path(),"",0,&error),"Sky resumes");
    require(!recorder.recordFpgaHarmonics(nowUs(),spanningPause),"Sky rejects cycles started before resume");
    require(recorder.recordFpgaHarmonics(nowUs(),wave(0x31,1)),"Sky second lane");
    QElapsedTimer visibleDeadline;visibleDeadline.start();
    while(visibleDeadline.elapsed()<3000&&read(directory+"/sensors/waveform_features.csv").count('\n')<3)QThread::msleep(10);
    require(read(directory+"/sensors/waveform_features.csv").count('\n')==3,"Sky feature rows visible before recording stops");
    require(recorder.stop(&error),"Sky drains and seals"); checkPackage(directory,2);
    require(recorder.rawWaveformRecordCount()==2 && recorder.waveformFeatureRecordCount()==2 && recorder.rawFpgaRecordCount()==0,"status reports shared waveform and feature counts");
    for(bool flush:{false,true}) {
        auto storage=std::make_shared<FailingRecordingStorage>(); QTemporaryDir fault;
        SkySessionRecorder failing(storage); require(failing.start(fault.path(),"",0,&error),"Sky fault fixture start");
        storage->failWrites=!flush;storage->failFlush=flush;
        require(failing.recordFpgaHarmonics(nowUs(),wave()),"Sky write admission precedes asynchronous failure");
        require(!failing.stop(&error) && failing.storageFailed(),"Sky short write and flush failure mark incomplete");
        Ground::Session::GroundRecordingService ground(storage); Ground::Session::GroundRecordingOptions o; o.baseDirectory=fault.path();
        storage->failWrites=false;storage->failFlush=false;
        require(ground.start(o),"ground fault fixture start"); storage->failWrites=!flush;storage->failFlush=flush;
        require(ground.recordFpgaHarmonics(nowUs(),wave()),"ground write admission precedes asynchronous failure");
        require(ground.stop().writeFailed,"ground short write and flush failure mark incomplete");
    }
    QTemporaryDir budget; SkySessionRecorder bounded;require(bounded.start(budget.path(),"",0,&error),"queue budget fixture start");
    auto tooLarge=wave(0x30,0,1,2097152);
    require(!bounded.recordFpgaHarmonics(nowUs(),tooLarge) && bounded.storageFailed(),"bounded queue rejects oversized cycle explicitly");
    require(!bounded.stop(&error),"overflow cannot seal a successful session");
}
void recordingPrecedesPresentationCoalescing() {
    QTemporaryDir directory;
    Ground::Session::GroundRecordingService recorder;
    Ground::Session::GroundRecordingOptions options; options.baseDirectory=directory.path();
    require(recorder.start(options),"controller recording starts");
    Ground::Devices::FpgaDeviceController controller(Ground::Devices::makeFpgaUsbSimulator());
    auto *session=controller.findChild<Ground::Devices::FpgaDeviceSession*>();
    require(session,"controller has a waveform assembly session");
    int cycles=0;
    QObject::connect(&controller,&Ground::Devices::FpgaDeviceController::harmonicCycleReady,
        &controller,[&](quint64 host,const FpgaWave::CompletedStream& s) {
            require(s.hasFullCyclePeak && std::abs(s.fullCyclePeak-fixturePeak)<1e-6,"controller computes the full-cycle peak");
            require(recorder.recordFpgaHarmonics(host,s),"each completed cycle reaches recording admission"); ++cycles;
        },Qt::DirectConnection);
    // No event-loop delivery of presentation timers between these cycles.
    for(quint32 i=0;i<40;++i) session->waveformCompleted(wave(0x30,0,i));
    require(cycles==40,"recording observes every cycle before the UI can coalesce them");
    const auto path=recorder.status().sessionDirectory;
    require(!recorder.stop().writeFailed && scan(path).records.size()==40,"all cycles survive bounded asynchronous recording");
}
void concurrentLifecycle() {
    QTemporaryDir temporary; SkySessionRecorder recorder;
    std::atomic_bool running{true};std::atomic_uint attempts{0};const auto s=wave();
    std::thread producer([&] { while(running) {recorder.recordFpgaHarmonics(nowUs(),s);++attempts;QThread::msleep(1);} });
    bool valid=true; QString error;
    for(int i=0;i<8 && valid;++i) {
        valid=recorder.start(temporary.path(),"",0,&error); if(!valid)break;
        QThread::msleep(3);recorder.pause();valid=recorder.start(temporary.path(),"",0,&error);if(!valid)break;
        QThread::msleep(3);valid=recorder.stop(&error);if(!valid)break;
        const auto count=recorder.rawWaveformRecordCount();const auto index=scan(recorder.sessionDirectory());
        valid=index.success() && quint64(index.records.size())==count;QThread::msleep(2);
        valid=valid && recorder.rawWaveformRecordCount()==count;
    }
    running=false;producer.join();require(attempts>0 && valid,"concurrent callbacks and lifecycle preserve sealed sessions");
}
}
int main(int argc,char **argv) {
    QCoreApplication application(argc,argv);
    if (application.arguments().contains("--adc")) { statusRefreshDuringCapture(); adcRoundTrip(); return 0; }
    selectiveSkyRecording();
    commonFormatAndPreview(); groundRoundTrip(); recordingPrecedesPresentationCoalescing(); skyRoundTripAndFailures(); concurrentLifecycle();
    std::cout<<"Unified FPGA harmonic recording passed; physical USB not exercised\n";
}
