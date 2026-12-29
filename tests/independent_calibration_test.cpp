#include "shared/session/CalibrationWaves.h"
#include "IndependentCalibrationFixture.h"
#include "ground/session/GroundRecordingService.h"
#include "FpgaTelemetry.h"
#include "shared/session/CalibrationRuntime.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>

using namespace IndependentCalibrationTest;
int main(int argc,char **argv)
{
    QCoreApplication app(argc,argv);
    for (int wave : {1368}) {
        Rig rig;
        const QString formula = QStringLiteral("CL = (6895R − 1364) ppm·m");
        rig.service->generateManualFile("manual", wave, formula);
        rig.service->synchronize();
        const auto files = rig.service->view().files;
        check(files.size() == 1, qPrintable(rig.service->view().message));
        QString error;
        const auto file = CalibrationFileStore(rig.root.path()).read(files.first(), false, &error);
        check(file.valid && file.project.manualFormula == formula && file.project.stages.isEmpty(), "read original formula without synthetic samples");
        auto altered = file.project.toJson();
        altered["manual_formula"] = "10R";
        CalibrationProject::fromJson(altered, &error);
        check(!error.isEmpty(), "formula and persisted coefficients must agree");
        rig.service->selectFile(files.first());
        rig.service->synchronize();
        rig.pair(1, 1);
        const auto live = rig.service->view().live.value(wave);
        check(live.valid && live.value == 5531, "manual coefficients drive the live concentration display");
        QJsonObject snapshot;
        check(rig.service->prepare(snapshot, &error), qPrintable(error));
        check(Session::validateSessionRuntimeSnapshot(snapshot, true).isEmpty(), "manual runtime validates for measurement");
        const auto stream = cycle(wave, 1, 120);
        Session::HarmonicLayout layout;
        layout.channel = stream.source;
        layout.originalPoints = 3;
        const auto result = Session::calculateRuntimeConcentration(snapshot["runtime"].toObject(), "manual", 1000, 1, layout, *stream.normalizedFeature);
        check(result["valid"].toBool() && result["initial_concentration"].toDouble() == 5531 && result["unit"] == QStringLiteral("ppmv·m"), "evaluate exact integrated formula at R=1");
        rig.service->finish();
        rig.service->generateManualFile("invalid", wave, QStringLiteral("CL = (6895R² − 1364) ppm·m"));
        rig.service->synchronize();
        check(rig.service->view().error && rig.service->view().files == files, "reject nonlinear input without writing a file");
    }
    {
        Rig rig;rig.task(1368,QStringLiteral("ppmv·m"),37.5);
        rig.service->addStage(100,500);rig.service->synchronize();rig.pair(2,4);
        const QJsonObject channel{{"polarity", -1}, {"cutoffHz", 250}, {"scanMilliHz", 75000},
                                  {"dac", QJsonObject{{"offset", -12}}}};
        QJsonObject config{{"backend", "simulator"}, {"adcRateHz", 1000}, {"channels", QJsonArray{channel}}};
        QJsonObject registers{{QString::number(0x4014), 998}};
        const auto settings = [&] { return QJsonObject{{"configuration", config}, {"registers", registers}}; };
        rig.service->noteConfiguration(false, settings());
        rig.pair(99,4);
        check(rig.service->view().project.stages[0].evidenceRuns.isEmpty(), "no recording before stable start");
        rig.service->startStage(0);rig.service->synchronize();
        VaporView::FpgaWave::CompletedStream adc;
        adc.source = 0x20; adc.message = 0x1000; adc.rate = 1000000; adc.adcBits = 24; adc.totalPoints = 1;
        adc.complete = true; adc.fragmentFirstPoints = {0}; adc.fragmentPointCounts = {1}; adc.pointBytes = QByteArray(4, 0x12);
        rig.service->recordAdc(1700000000000000ULL, adc);
        registers.insert(QString::number(0x4024), 10); // Drop counter, not a setting.
        rig.service->noteConfiguration(false, settings());
        config.insert("adcRateHz", 2000);
        rig.service->noteConfiguration(true, settings());
        check(rig.service->view().project.stages[0].acquisitionSettings.size() == 1, "ignore counters and inactive transport");
        rig.service->noteConfiguration(false, settings());
        rig.service->noteSensor("probe",{{"temperature_c",21.3}});
        rig.now+=500;rig.pair(2,4);
        rig.stage(200,4,8,500);rig.service->fitProject();rig.service->generateFile("original");rig.service->synchronize();
        auto view=rig.service->view();check(view.files.size()==1,"original file generated");
        const auto file=view.files.first();const auto original=read(file);const auto fit=view.project.fits[1368].parameters;
        auto stage=view.project.stages[0];check(stage.samples[1368].size()==1,"only the cycle after stable start enters the fit");
        const QString dir=rig.root.filePath("calibrations/evidence");
        const QString run=stage.evidenceRuns.first().toString();const auto timeline=read(QDir(dir).filePath(run+".jsonl"));
        check(!timeline.contains("\"device\"") && !timeline.contains("\"backend\"") && timeline.contains("adcRateHz"),
              "evidence records acquisition settings without device metadata");
        const auto saved = QJsonDocument::fromJson(original).object().value("project")["stages"][0]["acquisition_settings"].toArray();
        const auto first = saved.first()["settings"];
        const auto groups = first["desired"]["channels"][0];
        check(saved.size() == 2 && saved == stage.acquisitionSettings && saved.first()["run"] == run &&
              !saved.first()["utc"].toString().isEmpty() && !first["desired"].toObject().contains("backend") &&
              first["desired"]["adcRateHz"] == 1000 && saved.last()["settings"]["desired"]["adcRateHz"] == 2000 &&
              first["register_readback"]["0x4014"] == 998 && groups["ADC"]["polarity"] == -1 &&
              groups["DAC"]["offset"] == -12 && groups["DLIA"]["cutoffHz"] == 250 && groups["WMS"]["scanMilliHz"] == 75000,
              "vcal preserves per-run desired settings and independent readbacks at start and on change");
        check(stage.adcFiles.contains(run+".waves") && original.contains((run+".waves").toUtf8()) &&
              !QFileInfo::exists(QDir(dir).filePath(run+".adc.dat")) &&
              VaporView::Session::CalibrationWaves::samplePage(QDir(dir).filePath(run+".waves"),0,0,"ADC")["has_dlia"].toBool(), "generated calibration references recorded ADC samples");
        for(const auto& event:{"sensor","stable_start","collecting","complete","0.1","registers"})
            check(timeline.contains(event),event);
        rig.bus.setDevice(false,{});rig.service->openProject(file,false);rig.service->synchronize();
        check(rig.service->view().project.stages[0].acquisitionSettings == saved, "reopening file preserves settings history");
        rig.service->replayWaves(dir,0,0);rig.service->fitProject();rig.service->synchronize();view=rig.service->view();
        check(!view.error && view.project.fits[1368].parameters.a==fit.a && view.project.fits[1368].parameters.b==fit.b,"full wave replay reproduces offline fit");
        rig.service->replayWaves(dir,0,1);rig.service->fitProject();rig.service->generateFile("window");rig.service->synchronize();view=rig.service->view();
        check(view.files.size()==2 && view.project.replayEnd==1 && view.project.fits[1368].parameters.a!=fit.a && read(file)==original,"changed peak window generates independent file offline");
        const auto window=view.files.first()==file?view.files.last():view.files.first();
        rig.service->selectFile(window);rig.service->synchronize();check(rig.service->view().error,"windowed file rejected by full-cycle runtime");
        const auto rawPath=QDir(dir).filePath(run+".waves");auto damaged=read(rawPath);damaged[damaged.size()-1]^=1;write(rawPath,damaged);
        const auto id=view.project.id;rig.service->replayWaves(dir,0,0);rig.service->synchronize();
        check(rig.service->view().error && rig.service->view().project.id==id,"damaged wave fails without replacing the current task");
        for(int format:{1,2}) {
            auto iq=cycle(1368,4,1);iq.format=format;
            for(auto& point:iq.dliaPoints){point.hasIq=true;point.i1=-3;point.q1=4;point.i2=6;point.q2=-8;}
            QString error;Session::CalibrationWaves writer;check(writer.open(dir,calibrationUuid(),error),qPrintable(error));
            const auto ref=writer.append(812,iq,error);writer.close();FpgaWave::CompletedStream decoded;
            check(Session::CalibrationWaves::read(dir,ref,812,decoded,error),qPrintable(error));const auto& p=decoded.dliaPoints.last();
            check(decoded.format==format && p.i1==-3 && p.q1==4 && p.i2==6 && p.q2==-8 && (format==1 || p.h2==8),"IQ and harmonics retain signed input values");
        }
    }
    Rig rig;
    rig.task(816);
    check(rig.service->view().error && rig.service->view().project.id.isEmpty(), "remote task rejected");
    rig.service->generateManualFile("unsupported",816,"2R");
    rig.service->synchronize();
    check(rig.service->view().error && rig.service->view().files.isEmpty(), "remote manual formula rejected");
    for (int wave : {1368}) {
        const int other = 816;
        const auto unit = QStringLiteral("ppmv·m");
        rig.task(wave, unit, 37.5);
        auto publish = [&](int lane, int peak, bool invalid=false) {
            rig.bus.publish(1700000000000000ULL + rig.now * 1000, cycle(lane, peak, rig.cycleId++, invalid));
            rig.service->synchronize();
        };
        for (int i=0; i<2; ++i) {
            rig.service->addStage(100*(i+1),500);
            publish(wave,2*(i+1));
            rig.service->startStage(i);rig.service->synchronize();
            check(rig.service->view().acquiring,"selected wavelength alone passes preflight");
            rig.now+=500;publish(other,1,true);publish(wave,2*(i+1));
            const auto stage=rig.service->view().project.stages[i];
            check(stage.status=="complete" && stage.samples.value(other).isEmpty(),"other lane cannot pause or enter the stage");
        }
        rig.service->fitProject();rig.service->generateFile("single");rig.service->synchronize();
        const auto view=rig.service->view();
        check(view.files.size()==1 && view.project.fits.keys()==QList<int>{wave},"only selected fit is required");
        const auto filename=*std::find_if(view.files.cbegin(),view.files.cend(),[&](const QString& path){return QFileInfo(path).fileName().startsWith(QString::number(wave)+"nm_");});
        check(QFileInfo(filename).fileName().startsWith(QString::number(wave)+"nm_"),"file identifies wavelength");
        rig.service->selectFile(filename);rig.service->synchronize();publish(wave,2);publish(other,2);
        check(rig.service->view().live.value(wave).valid && !rig.service->view().live.contains(other),"only CH0 drives live concentration");
        QJsonObject snapshot;QString error;
        check(rig.service->prepare(snapshot,&error),qPrintable(error));
        check(Session::validateSessionRuntimeSnapshot(snapshot).isEmpty(),"single-channel recording snapshot is valid");
        for(int lane:{wave,other}) {
            const auto stream=cycle(lane,2,120);Session::HarmonicLayout layout;
            layout.channel=stream.source;layout.originalPoints=3;
            const auto result=Session::calculateRuntimeConcentration(snapshot["runtime"].toObject(),"test",1000,1,layout,*stream.normalizedFeature);
            if(lane==wave)check(result["valid"].toBool() && result["unit"]==unit &&
                result["vcal_sha256"]==rig.service->view().fileFor(lane).sha256 && result["temperature_pressure_factor"]==1.0 &&
                std::abs(result["initial_concentration"].toDouble()-10.0)<1e-8,"recorded concentration has the correct path length");
            else check(result.isEmpty(),"unsupported lane has no concentration record");
        }
        rig.service->finish();
    }
    {
        Rig r;r.task();r.service->addStage(100);r.service->synchronize();
        check(r.service->view().project.stages[0].configuredMs==600000,"default stage is ten minutes");
        r.service->startStage(0);r.service->synchronize();check(!r.service->view().acquiring,"missing in-situ stream rejected");
        r.pair(2,4);r.service->startStage(0);r.service->synchronize();r.now+=1000;r.pair(2,4);
        auto v=r.service->view();check(v.project.stages[0].effectiveMs==1000,"in-situ effective time");
        const auto row=v.project.stages[0].samples[1368][0];
        r.service->offer(row);r.service->synchronize();check(r.service->view().project.stages[0].samples[1368].size()==1,"duplicate record not admitted twice");
        r.now+=5000;r.service->synchronize();v=r.service->view();check(v.acquiring&&v.project.stages[0].effectiveMs==1000,"missing time never credited");
        r.now+=7000;r.service->synchronize();
        check(r.service->view().project.stages[0].wallMs==13000,"wall elapsed includes paused interruption without effective credit");
        r.service->pauseStage(true);r.service->synchronize();
        check(r.service->view().project.stages[0].status=="incomplete","stop after automatic pause preserves incomplete status");
        r.service->editStage(r.service->view().project.stages.first().id,999,1,{});r.service->synchronize();check(r.service->view().project.stages[0].concentration==100,"started stage immutable");
        r.bus.setDevice(false,{});r.service->synchronize();check(!r.service->view().connected,"disconnect event reaches acquisition");
        check(!QFileInfo::exists(QDir(r.root.path()).filePath("data")),"no ordinary Session directory");
        const auto draft=r.service->view().drafts;
        CalibrationFileStore store(r.root.path());QString e;const auto p=store.read(store.drafts().first(),true,&e);
        check(p.valid&&p.project.stages[0].effectiveMs==1000,"interrupted independent draft survives");
    }
    for (const auto& unit : {QStringLiteral("ppmv"), QStringLiteral("mol/mol")}) {
        Rig legacy;
        const auto file = legacy.complete(unit);
        legacy.service->selectFile(file.filename);
        legacy.service->synchronize();
        check(!legacy.service->view().selected.valid && legacy.service->view().error, "legacy concentration files cannot drive a new measurement");
        legacy.service->ensureSimulationFile();
        legacy.service->synchronize();
        const auto selected = legacy.service->view().selected;
        check(selected.valid && selected.sha256 != file.sha256 && selected.project.outputUnit(1368) == QStringLiteral("ppmv·m"),
              "a legacy file does not block creation of an integrated simulator calibration");
    }
    Rig r;const auto f=r.complete();auto p=f.project;
    check(p.origin=="live_acquisition","task acquisition uses the same workflow for every transport");
    check(p.fits.size()==1 && std::abs(p.fits[1368].parameters.a-2.5)<1e-10,"in-situ slope includes the fixed 0.10 m path");
    check(p.fits[1368].parameters.sampleCount==3&&p.fits[1368].parameters.rmse==0,"stage means have equal weight");
    check(p.stages[0].samples[816].isEmpty() && p.stages[0].samples[1368].size()==4,"only CH0 samples collected");
    const auto id=p.stages[0].samples[1368][0].feature.id;QString error;
    {
        auto legacy=p.toJson();legacy.remove("wavelength_nm");
        auto fits=legacy.value("fits").toObject();
        fits["816"]=QJsonObject{{"parameters",QJsonObject{{"a",999}}}};
        legacy["fits"]=fits;
        const auto inSitu=CalibrationProject::fromJson(legacy,&error);
        check(error.isEmpty() && inSitu.fits.size()==1 && inSitu.fits[1368].parameters.id==p.fits[1368].parameters.id,
              "historical dual files retain only the explicitly tagged in-situ fit");
        fits.remove("1368");legacy["fits"]=fits;
        CalibrationProject::fromJson(legacy,&error);
        check(!error.isEmpty(),"remote-only historical fit is never substituted for CH0");
        legacy["wavelength_nm"]=816;
        CalibrationProject::fromJson(legacy,&error);
        check(!error.isEmpty(),"explicit remote file rejected");
        error.clear();
    }
    check(p.exclude(p.stages[0].id,1368,{id},true,QStringLiteral("软件测试人工剔除"),&error),"single-point exclusion");
    check(p.fits.isEmpty()&&p.stages[0].statistics(1368).used==3,"review invalidates fits and is wavelength independent");
    check(p.exclude(p.stages[0].id,1368,{id},false,QStringLiteral("软件测试恢复"),&error),"restore audit");
    check(p.stages[0].samples[1368].size()==4&&p.stages[0].operations.size()==2,"raw samples and full audit retained");
    p.fit();check(p.validate(true).isEmpty(),"refit after review");
    {
        auto audited=f.project;auto& stage=audited.stages[0];
        for(int i=0;i<4;++i)stage.samples[1368][i].feature.peak=i+1;
        const auto rawBefore=stage.toJson().value("channels");
        const QSet<QString> batch{stage.samples[1368][0].feature.id,stage.samples[1368][1].feature.id};
        check(audited.exclude(stage.id,1368,batch,true,{},&error),"batch exclusion with an optional empty reason");
        const auto statistics=stage.statistics(1368);
        check(statistics.used==2 && statistics.mean==3.5 && std::abs(statistics.standardDeviation-std::sqrt(0.5))<1e-12,"review recomputes stage mean and sample deviation");
        check(stage.statistics(1368).used==2 && stage.toJson()["channels"]==rawBefore,"batch review preserves raw input");
        audited.fit();QTemporaryDir auditRoot;CalibrationFileStore auditStore(auditRoot.path());CalibrationFile saved;
        check(auditStore.generate(audited,QStringLiteral("软件审核往返"),saved,&error),"review audit persists in self-contained file");
        auto restored=auditStore.read(saved.filename,false,&error).project;
        check(restored.stages[0].operations.size()==2 && restored.stages[0].statistics(1368).used==2,"batch audit reload retains exclusions");
        check(restored.revision==audited.revision,"file round-trip preserves the reviewed project revision");
        for(const auto& operation : restored.stages[0].operations)
            check(operation.excluded && operation.reason.isEmpty(),"file round-trip preserves empty exclusion reasons");
        for (const auto& reason : QList<QJsonValue>{QJsonValue::Undefined, "", "operator note", QJsonValue::Null,
                                                    3, true, QJsonObject{}, QJsonArray{}}) {
            auto document=audited.toJson();
            auto stages=document["stages"].toArray();
            auto first=stages[0].toObject();
            auto operations=first["exclusions"].toArray();
            auto operation=operations[0].toObject();
            operation.insert("reason",reason); // Undefined removes the optional field.
            operations[0]=operation;
            first["exclusions"]=operations;
            stages[0]=first;
            document["stages"]=stages;
            QString reasonError;
            CalibrationProject::fromJson(document,&reasonError);
            check(reasonError.isEmpty()==(reason.isUndefined() || reason.isString()),
                  "audit reason must be absent or a JSON string");
        }
        check(restored.exclude(stage.id,1368,batch,false,QStringLiteral("软件测试批量恢复"),&error) && restored.fits.isEmpty(),"batch restoration invalidates saved fit revision");
        check(restored.stages[0].statistics(1368).used==4 && restored.stages[0].operations.size()==4 && restored.stages[0].toJson()["channels"]==rawBefore,"batch restoration retains complete raw and audit history");
    }
    auto invalid=p.stages[0].samples[1368][0];invalid.feature.qualityFlags|=8;
    p.stages[0].samples[1368][0]=invalid;
    check(p.stages[0].statistics(1368).invalid==1,"manual restoration never overrides hardware quality");
    CalibrationFileStore store(r.root.path());CalibrationFile duplicate;
    {
        auto original=f.document();original["future_optional_metadata"]=QJsonObject{{"note",QStringLiteral("保留未知字段")}};
        original.remove("sha256");original["sha256"]=QString::fromLatin1(calibrationDigest(original));
        auto verified=CalibrationFileStore::decode(QJsonDocument(original).toJson(),false,&error);
        check(verified.valid && verified.document()==original,"verified immutable source retains full raw data, audit and unknown metadata");
        const auto sourcePath=QDir(r.root.path()).filePath("temporary-source.vcal");write(sourcePath,QJsonDocument(original).toJson());
        verified=store.read(sourcePath,false,&error);check(QFile::remove(sourcePath),"remove original calibration source");
        check(verified.valid && verified.document()==original,"full verified snapshot remains available after source deletion");
        auto metadata=f.project.stages[0].samples[1368][0];
        const QJsonObject sensors{{"ptb",QJsonObject{{"temperature",25.1},{"future_field",QJsonArray{1,"raw",true}}}}};
        metadata.setSensorReadings(sensors);
        const auto decoded=PeakRecord::fromJson(metadata.toJson(),&error);
        check(error.isEmpty() && decoded.toJson()==metadata.toJson() && decoded.sensorReadings()==sensors,
            "compact sensor storage preserves all original values and unknown fields");
        const auto stage=verified.summary["project"].toObject()["stages"].toArray().first().toObject();
        check(stage["channels"].toObject()["1368"].toObject()["raw_sample_count"].toInt()==4,
            "light inspection summary retains raw sample counts");
    }
    check(store.generate(f.project,QStringLiteral("中文 软件测试定标"),duplicate,&error)&&duplicate.filename!=f.filename,"Chinese filename collision creates another file");
    auto bytes=read(f.filename);bytes[bytes.size()/2]^=1;
    check(!CalibrationFileStore::decode(bytes,false,&error).valid,"corrupt SHA rejected");
    auto bad=f.document();bad["schema_version"]=99;bad.remove("sha256");bad["sha256"]=QString::fromLatin1(calibrationDigest(bad));
    check(!CalibrationFileStore::decode(QJsonDocument(bad).toJson(),false,&error).valid,"unsupported schema rejected even with correct digest");
    auto snapshot=f.project.toJson();auto mapping=snapshot["hardware_mapping"].toObject();mapping["1368"]=0x31;snapshot["hardware_mapping"]=mapping;
    CalibrationProject::fromJson(snapshot,&error);check(!error.isEmpty(),"incompatible mapping rejected");
    auto wav=cycle(1368,7,55);const auto encoded=FpgaRemote::encodeCycleFeature(1700000000000000ULL,wav);
    FpgaWave::CompletedStream decoded;quint64 host=0;check(FpgaRemote::parseCycleFeature(encoded,host,decoded)&&decoded.normalizedFeature->peak==7,"remote full-cycle summary round trip");
    auto payload=VaporView::Session::encodeHarmonics(wav,1);
    VaporView::Session::HarmonicLayout layout;check(VaporView::Session::parseHarmonicLayout(payload,payload.size(),layout),"raw harmonic layout");
    check(VaporView::Session::harmonicFeatureCsv(host,1,payload)==VaporView::Session::harmonicFeatureCsv(host,1,layout,*wav.normalizedFeature),"Session and realtime peak CSV exactly equal");
    {
        RealtimePeakBus remote;remote.setDevice(true,"remote_fpga");QVector<PeakRecord> received;
        QObject::connect(&remote,&RealtimePeakBus::peakReady,&remote,[&](const PeakRecord& row){received.append(row);});
        auto full=cycle(1368,2,100);full.featureStreamId=calibrationUuid();full.featureSequence=1;remote.publish(host,full,"remote_fpga");
        full.cycleId=101;full.featureSequence=3;remote.publish(host+1000,full,"remote_fpga");
        check(received.size()==2 && received[0].feature.invalidReason().isEmpty() && !received[1].feature.invalidReason().isEmpty(),"remote sequence loss becomes explicit continuity quality failure");
    }
    {
        RealtimePeakBus bus;
        bus.setDevice(true, "fpga_usb");
        QVector<double> peaks, rawPeaks;
        QVector<quint64> times;
        QObject::connect(&bus, &RealtimePeakBus::cycleTrendReady, &bus,
            [&](quint16, quint32, quint64, quint64 time, double peak, double raw) {
                times.append(time); peaks.append(peak); rawPeaks.append(raw);
            });
        auto spike = cycle(1368, 1, 1);
        // With a flat reference of 2, the default seven-point quadratic SG
        // filter gives the central impulse a weight of 1/3 (1.5 vs 4.5 raw).
        spike.totalPoints = 7;
        const auto center = spike.dliaPoints[1];
        spike.dliaPoints.fill(center, 7);
        for (auto& point : spike.dliaPoints) point.h2 = 0;
        spike.dliaPoints[3].h2 = 9;
        spike.normalizedFeature = FpgaWave::normalizedCycleFeature(spike);
        bus.publish(host, spike);
        bus.publish(host, spike);
        bus.publish(host + 1000, cycle(1368, 1, 2, true));
        check(times == QVector<quint64>{host, host + 1000} && std::abs(peaks[0] - 1.5) < 1e-10 && rawPeaks[0] == 4.5 && std::isnan(peaks[1]),
              "trend consumes deduplicated cycles with acquisition times, SG peak, raw maximum and quality gaps");
    }
    {
        RealtimePeakBus bus;
        bus.setDevice(true, "remote_fpga");
        QVector<double> peaks;
        QObject::connect(&bus, &RealtimePeakBus::cycleTrendReady, &bus,
            [&](quint16, quint32, quint64, quint64, double peak, double raw) {
                check(std::isnan(raw), "feature-only cycles report the unfiltered peak");
                peaks.append(peak);
            });
        auto summary = decoded;
        summary.normalizedFeature->quality |= VaporView::Session::InvalidReference;
        bus.publish(host, summary, "remote_fpga");
        check(peaks == QVector<double>{7}, "remote feature with usable maximum matches calibration quality policy");
    }
    int events=0;QObject subscriber;
    auto connection=QObject::connect(&r.bus,&RealtimePeakBus::peakReady,&subscriber,[&](const PeakRecord&){++events;});
    r.bus.publish(host,wav);r.bus.publish(host,wav);check(events==1,"same cycle dispatched once");QObject::disconnect(connection);
    r.bus.publish(host,cycle(1368,7,56));check(events==1,"subscriber disconnected safely");
    {
        auto destroyed=std::make_unique<QObject>();
        QObject::connect(&r.bus,&RealtimePeakBus::peakReady,destroyed.get(),[&](const PeakRecord&){++events;});
        destroyed.reset();r.bus.publish(host,cycle(1368,7,57));check(events==1,"subscriber destruction automatically disconnects");
    }
    {
        Rig recovery;recovery.task();recovery.service->addStage(100,4000);recovery.service->synchronize();recovery.pair(2,4);
        recovery.service->startStage(0);recovery.service->synchronize();recovery.now+=1000;recovery.pair(2,4);
        const auto savedRow=recovery.service->view().project.stages[0].samples[1368][0];
        recovery.service->pauseStage();recovery.service->synchronize();const auto draft=CalibrationFileStore(recovery.root.path()).drafts().first();
        recovery.service.reset();recovery.now+=50000;
        recovery.service=std::make_shared<CalibrationService>(recovery.root.path(),[&]{return recovery.now.load();});
        QObject::connect(&recovery.bus,&RealtimePeakBus::peakReady,recovery.service.get(),&CalibrationService::offer,Qt::DirectConnection);
        recovery.service->setDevice(true,recovery.transport);recovery.service->openProject(draft,true);recovery.service->synchronize();
        check(recovery.service->view().project.stages[0].effectiveMs==1000,"restart never credits offline gap");
        recovery.pair(2,4);recovery.service->startStage(0);recovery.service->synchronize();
        recovery.service->offer(savedRow);recovery.service->synchronize();
        check(recovery.service->view().project.stages[0].samples[1368].size()==1,"restored draft rejects previously saved IDs");
        for(int i=0;i<6;++i){recovery.now+=500;recovery.pair(2,4);}
        check(recovery.service->view().project.stages[0].status=="complete","restart resumes remaining effective duration");
    }
    {
        Rig repeated;repeated.task();repeated.stage(100,2,4);repeated.stage(200,5,10,4000);repeated.stage(300,6,12);repeated.stage(100,3,6);
        repeated.service->fitProject();repeated.service->synchronize();const auto result=repeated.service->view().project;
        const auto equal=fitLinearPoints({{4,100},{10,200},{12,300},{6,100}});
        check(result.fits[1368].parameters.a==equal.fit.a && result.fits[1368].parameters.b==equal.fit.b && result.fits[1368].parameters.sampleCount==4,"repeat stages and unequal cycle counts remain equal-weight fit inputs");
        auto two=result;two.stages=two.stages.mid(0,2);two.invalidateFits();two.fit();
        check(!two.fits[1368].warning.isEmpty(),"two-level fit has quality warning");
        two.stages[1].concentration=two.stages[0].concentration;two.invalidateFits();
        check(!two.fit().isEmpty(),"one concentration level fails fit");
    }
    {
        Rig quality;quality.task(1368);quality.service->addStage(100,1000);quality.service->synchronize();quality.pair(2,4);
        quality.service->startStage(0);quality.service->synchronize();
        quality.now+=500;quality.pair(2,4);
        for(int i=0;i<2;++i) {
            quality.now+=250;
            auto partial=cycle(1368,4,quality.cycleId++);
            partial.complete=false;partial.partial=true;partial.dliaPoints.removeLast();
            partial.normalizedFeature=FpgaWave::normalizedCycleFeature(partial);
            quality.bus.publish(1700000000000000ULL+quality.now*1000,partial);quality.service->synchronize();
        }
        auto stage=quality.service->view().project.stages[0];
        check(stage.status=="acquiring" && stage.effectiveMs==500 && stage.statistics(1368).invalid==2,
              "short burst of incomplete selected cycles retained without pausing or credit");
        quality.now+=1000;quality.pair(2,4);
        check(quality.service->view().project.stages[0].effectiveMs==500,"first good cycle after a loss only restores timing baseline");
        quality.now+=500;quality.pair(2,4);
        stage=quality.service->view().project.stages[0];
        check(stage.status=="complete" && stage.effectiveMs==1000 && stage.evidenceRuns.size()==1 &&
              stage.statistics(1368).valid==3 && stage.statistics(1368).invalid==2,
              "same evidence run completes automatically with only consecutive valid intervals");
    }
    {
        Rig backlog;
        backlog.task();
        backlog.service->addStage(100, 3000);
        backlog.service->synchronize();
        backlog.pair(2,4);
        backlog.service->startStage(0);
        backlog.service->synchronize();
        // Queue a continuous 100 Hz stream while the worker is in a callback.
        // At its first batch boundary, processing lags reception by over two seconds.
        std::atomic_bool queued{false};
        const auto connection = QObject::connect(backlog.service.get(), &CalibrationService::changed,
            backlog.service.get(), [&] {
                if (queued.exchange(true)) return;
                for (int i = 0; i < 310; ++i) {
                    backlog.now += 10;
                    backlog.bus.publish(1700000000000000ULL + backlog.now * 1000,
                                        cycle(1368, 2, backlog.cycleId++, i == 3));
                }
            }, Qt::DirectConnection);
        backlog.service->setExternalSessionOpen(false);
        backlog.service->synchronize();
        QObject::disconnect(connection);
        backlog.service->synchronize();
        const auto stage = backlog.service->view().project.stages[0];
        check(stage.status == "complete" && stage.effectiveMs == 3000 && stage.statistics(1368).invalid == 1,
              "queued valid cycles after a quality gap complete without a watchdog pause");
    }
    {
        Rig quality;quality.task();quality.service->addStage(100,4000);quality.service->synchronize();quality.pair(2,4);
        quality.service->startStage(0);quality.service->synchronize();
        for(int i=0;i<4;++i){quality.now+=500;quality.bus.publish(1700000000000000ULL+quality.now*1000,cycle(1368,4,quality.cycleId++,true));quality.service->synchronize();}
        check(quality.service->view().acquiring,"quality gaps up to the stream timeout keep the stage open");
        ++quality.now;quality.service->synchronize();
        const auto stage=quality.service->view().project.stages[0];
        check(stage.status=="acquiring" && stage.effectiveMs==0 && stage.statistics(1368).invalid==4,
              "sustained bad cycles keep evidence open while the timer waits");
        check(quality.service->view().message.contains(QStringLiteral("等待恢复")),"watchdog reports waiting");
        quality.now+=3000;quality.pair(2,4);
        check(quality.service->view().project.stages[0].effectiveMs==0 &&
              quality.service->view().message.contains(QStringLiteral("继续累计")),"first good cycle clears the warning without crediting the gap");
        quality.now+=500;quality.pair(2,4);
        check(quality.service->view().acquiring && quality.service->view().project.stages[0].effectiveMs==500,
              "automatic resume after sustained loss credits only new data");
        quality.service->setExternalSessionOpen(true);quality.pair(2,4);quality.service->startStage(0);quality.service->synchronize();
        check(!quality.service->view().acquiring,"externally started or paused remote Session blocks collection");
    }
    {
        QTemporaryDir blocked;write(QDir(blocked.path()).filePath("calibrations"),"not a directory");
        CalibrationFileStore denied(blocked.path());CalibrationFile output;
        check(!denied.generate(f.project,"blocked",output,&error) && error.contains(QStringLiteral("安装目录")),"unwritable target returns actionable error without another-directory fallback");
        check(!QFileInfo::exists(QDir(blocked.path()).filePath("data")),"write failure never falls back to Session data");
    }
    std::cout<<"Independent calibration software tests passed; no hardware accuracy claim.\n";
}
