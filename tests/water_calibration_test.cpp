#include "WaterCalibrationFixture.h"
#include "IndependentCalibrationFixture.h"
#include <QFileInfo>
#include "ground/session/SessionLoader.h"
#include "ground/session/SessionWaveformRepository.h"
#include "shared/session/SessionPackageLayout.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <cmath>

using namespace VaporView::Ground;
using namespace VaporView::Ground::Calibration;
using namespace WaterCalibrationTest;
static void testLiveWaterSnapshot()
{
    IndependentCalibrationTest::Rig rig;
    auto& service = *rig.service;
    rig.pair(3, 8);
    auto snapshot = service.liveSnapshot();
    check(snapshot.connected && !snapshot.calibrationSelected && !snapshot.calibrationValid &&
          snapshot.calibrationSha256.isEmpty() && snapshot.unit.isEmpty() &&
          !snapshot.inSitu1368.valid && !snapshot.column816.valid, "no readings without calibration");

    const auto file = rig.complete();
    service.selectFile(file.filename);
    service.synchronize();
    rig.pair(5, 4); // 816: 50 * 5, 1368: 25 * 4
    const auto host = 1700000000000000ULL + rig.now.load() * 1000;
    rig.now += 170;
    snapshot = service.liveSnapshot();
    check(snapshot.calibrationSelected && snapshot.calibrationValid && snapshot.calibrationSha256 == file.sha256 &&
          snapshot.calibrationName == QFileInfo(file.filename).fileName() && snapshot.unit == QStringLiteral("ppmv·m") && snapshot.warning.isEmpty(),
          "snapshot identifies the selected calibration and shared unit");
    const auto& ground = snapshot.inSitu1368;
    const auto& column = snapshot.column816;
    check(ground.valid && column.valid && std::abs(ground.value - 10) < 1e-8 && std::abs(column.value - 25000) < 1e-8 &&
          ground.hostTimeUs == host && column.hostTimeUs == host && ground.ageMs == 170 && column.ageMs == 170 &&
          !ground.id.isEmpty() && !column.id.isEmpty() && ground.id != column.id && ground.unit == snapshot.unit && column.unit == snapshot.unit &&
          !ground.status.isEmpty() && column.origin == "unverified", "both readings carry mapped values, source and reception time");
    rig.bus.publish(host + 170000, IndependentCalibrationTest::cycle(816, 9, rig.cycleId++));
    service.synchronize();
    rig.now += 1831;
    snapshot = service.liveSnapshot();
    check(!snapshot.inSitu1368.valid && snapshot.inSitu1368.id.isEmpty() && snapshot.inSitu1368.ageMs == -1 &&
          snapshot.column816.valid && snapshot.column816.ageMs == 1831 &&
          std::abs(snapshot.column816.value - 45000) < 1e-8 && snapshot.column816.status == QStringLiteral("有效浓度（默认温压补偿）"), "a stream gap expires only the silent channel at read time");
    service.synchronize();
    check(!service.view().live.contains(1368) && service.view().live.contains(816), "tick agrees with snapshot freshness");
    rig.pair(5, 4, true);
    snapshot = service.liveSnapshot();
    check(snapshot.inSitu1368.valid && !snapshot.column816.valid && std::isnan(snapshot.column816.value) &&
          !snapshot.column816.status.isEmpty() && snapshot.column816.ageMs == -1, "invalid quality exposes status instead of an old value");

    CalibrationFile replacement;
    QString error;
    check(CalibrationFileStore(rig.root.path()).generate(file.project, "replacement", replacement, &error), qPrintable(error));
    service.selectFile(replacement.filename);
    service.synchronize();
    snapshot = service.liveSnapshot();
    check(snapshot.calibrationSha256 == replacement.sha256 && snapshot.calibrationSha256 != file.sha256 &&
          !snapshot.inSitu1368.valid && snapshot.inSitu1368.id.isEmpty() && snapshot.column816.id.isEmpty(), "switching files clears both readings");
    rig.pair(3, 8);
    check(service.liveSnapshot().inSitu1368.valid, "readings resume with the replacement calibration");
    rig.bus.setDevice(false, {});
    service.synchronize();
    snapshot = service.liveSnapshot();
    check(!snapshot.connected && snapshot.calibrationSha256 == replacement.sha256 && snapshot.calibrationValid &&
          !snapshot.inSitu1368.valid && !snapshot.column816.valid && snapshot.column816.ageMs == -1 && service.view().live.isEmpty(),
          "disconnect clears both readings and retains calibration metadata");
}

int main(int argc,char **argv)
{
    QCoreApplication app(argc,argv);
    if(app.arguments().size()==4&&app.arguments()[1]=="--reload-library") {
        Library library;QString error;check(Store(app.arguments()[2]).load(library,&error),qPrintable(error));
        const auto *fit=library.activeFit(816);
        check(fit&&fit->id==app.arguments()[3]&&!library.activeFit(1368),"new process loads exact active version");
        check(calculate(fit->dataset.samples.first(),816,fit).value==5,"new process predicts from saved snapshot");return 0;
    }
    testLiveWaterSnapshot();
    QTemporaryDir temp;check(temp.isValid(),"temporary test scope");
    const auto first=recordSession(temp.filePath("first"),2,true), second=recordSession(temp.filePath("second"),4);
    const auto rawBefore=read(first+"/raw/waveform.dat"), featuresBefore=read(first+"/sensors/waveform_features.csv");
    // Existing sensor-summary format: timestamps are record snapshots, not an
    // asserted physical sensor acquisition time. No invented compensation.
    const auto sensorFile=QDir(first).filePath(VaporView::Session::standardSessionPackageLayout().sensorSummaryCsvPath);
    QFile sensors(sensorFile);check(sensors.open(QIODevice::WriteOnly),"write software-test sensor snapshot");
    sensors.write("record_timestamp_us,hc2a_temperature_c,ptb_pressure_hpa\n1700000000000000,23.5,1001.2\n");sensors.close();
    auto dataset=Dataset::create("SOFTWARE TEST ONLY",816,0x31,"ppmv");
    check(channelForWavelength(816)==0x31&&channelForWavelength(1368)==0x30&&channelForWavelength(0)==0,
        "confirmed hardware mapping is 816/DLIA1 and 1368/DLIA0");
    const auto wrongMapping=importSession(first,Dataset::create("OLD MAPPING SOFTWARE TEST",816,0x30,"ppmv"),5,true);
    check(!wrongMapping.success&&wrongMapping.samples.isEmpty()&&wrongMapping.error.contains(QStringLiteral("固定对应")),
        "wrong hardware mapping cannot import or relabel the other channel");
    const auto imported=importSession(first,dataset,5,false);
    check(imported.success&&imported.samples.size()==4&&imported.invalid==2,"map actual CSV, retain bad-quality rows");
    dataset.samples=imported.samples;
    check(dataset.samples.first().feature.channel==0x31,"816 imports the confirmed DLIA1 feature records");
    check(dataset.samples[0].feature.peak==2&&dataset.samples[0].feature.peakIndex==1,"use max(H2)/mean(H1)");
    check(dataset.samples[0].feature.fpgaTick==0xfedcba9876543210ULL&&dataset.samples[0].feature.waveformSequence==4,"lossless tick and record identity");
    check(dataset.samples[1].feature.qualityFlags==0&&dataset.samples[1].feature.invalidReason().isEmpty(),"skip invalid point but retain valid-cycle peak");
    check(dataset.samples[2].feature.invalidReason().size()>0&&dataset.samples[3].feature.invalidReason().size()>0,"reject no-valid and overflow cycles");
    check(dataset.samples[0].origin=="software_test","detect recorded simulator provenance");
    check(dataset.samples[0].environment.temperatureC==23.5&&dataset.samples[0].environment.pressureHpa==1001.2&&
        dataset.samples[0].environment.snapshotTimeUs==1700000000000000ULL&&dataset.samples[0].environment.deltaUs==0x31,"reuse existing sensor time alignment and retain snapshot timestamp");
    check(!std::isfinite(importSession(second,dataset,9,true).samples.first().environment.temperatureC),"missing temperature stays missing");
    auto model=FitModel::create("linear",1);check(bool(model),"versioned model factory");
    check(!model->fit(Dataset::create("empty",816,0x31,"ppmv")).success,"reject insufficient samples");
    check(!model->fit(dataset).success,"reject one concentration level");
    auto more=importSession(second,dataset,9,true);check(more.success&&more.samples.size()==1,"import another known standard");dataset.samples+=more.samples;
    auto fitted=model->fit(dataset);check(fitted.success&&std::abs(fitted.fit.a-2)<1e-12&&std::abs(fitted.fit.b-1)<1e-12,"synthetic linear coefficients C=2R+1");
    check(fitted.fit.sampleCount==3&&fitted.fit.concentrationCount==2&&fitted.fit.rSquared==1&&fitted.fit.rmse==0,"quality exclusion and fit metrics");
    const auto duplicate=importSession(first,dataset,123,true);check(duplicate.success&&duplicate.samples.isEmpty()&&duplicate.duplicates==4,"deduplicate by original Session/channel/sequence");
    const auto copied=temp.filePath("copy");check(QDir().mkpath(copied+"/sensors"),"copy fixture directory");
    check(QFile::copy(first+"/session.json",copied+"/session.json")&&QFile::copy(first+"/sensors/waveform_features.csv",copied+"/sensors/waveform_features.csv"),"copy existing Session identity and features");
    const auto relocated=importSession(copied,dataset,5,true);
    check(relocated.success&&relocated.samples.isEmpty()&&relocated.duplicates==4,"copying or moving standard Session does not duplicate original features");
    const auto predictionFit=fitted.fit;
    auto sample=dataset.samples.first();auto concentration=calculate(sample,816,&predictionFit);
    check(concentration.valid&&concentration.value==5&&concentration.compensated&&concentration.status.contains(QStringLiteral("默认温压补偿")),"known prediction, unity compensation");
    check(concentration.origin=="software_test"&&!calculate(sample,1368,&fitted.fit).valid,"software-test label and wavelength isolation");
    sample.feature.channel=0x30;check(!calculate(sample,816,&fitted.fit).valid,"DLIA isolation");sample=dataset.samples.first();
    for (int peak : {1, 5}) {
        auto outside = sample;
        outside.feature.peak = peak;
        for (const auto *field : {"peak", "max_value"})
            outside.feature.fields[outside.feature.headers.indexOf(QLatin1String(field))] = QString::number(peak);
        const auto predicted = calculate(outside, 816, &predictionFit);
        check(predicted.valid && predicted.value == 2 * peak + 1 && predicted.status == QStringLiteral("有效浓度（默认温压补偿）"),
              "extrapolate above and below the standards with the fitted slope and intercept");
        const auto historical = calculate(outside, 816, &predictionFit, PredictionPolicy::LegacyCalibratedRange);
        QString archiveError;
        const auto archive = temp.filePath("extrapolation.json");
        check(!historical.valid && exportResults(archive, {historical, predicted}, &archiveError, {predictionFit}),
              "export historical range rejection alongside new extrapolated result");
        const auto restored = readResults(archive);
        check(restored.success && restored.results.size() == 2 && !restored.results.first().valid &&
              restored.results.last().value == predicted.value, "reopen each result under its recorded prediction policy");
    }
    check(!calculate(dataset.samples[2],816,&fitted.fit).valid&&!calculate(dataset.samples.first(),816,nullptr).valid,"invalid input and missing calibration");
    auto invalid=dataset;invalid.samples[0].concentration=std::numeric_limits<double>::quiet_NaN();check(!model->fit(invalid).success,"reject invalid concentration");
    invalid=dataset;for(auto& s:invalid.samples)s.feature.peak=2;check(!model->fit(invalid).success,"reject singular matrix");
    invalid=dataset;invalid.samples[0].feature.channel=0x30;check(!model->fit(invalid).success,"reject mixed channel fitting");
    invalid=dataset;invalid.unit="ppm";check(!model->fit(invalid).success,"reject ambiguous unit");
    invalid=dataset;invalid.samples+=dataset.samples.first();check(!model->fit(invalid).success,"reject repeated source samples");
    QString error;Store store(temp.filePath("calibration/library.json"));Library library;
    check(store.load(library,&error),"load missing library as empty");dataset.revision=1;library.datasets.append(dataset);
    fitted=model->fit(dataset);library.fits.append(fitted.fit);library.active[816]=fitted.fit.id;
    check(store.save(library,&error),qPrintable(error));
    QProcess freshApplication;freshApplication.start(QCoreApplication::applicationFilePath(),{"--reload-library",store.filename(),fitted.fit.id});
    check(freshApplication.waitForFinished(10000)&&freshApplication.exitStatus()==QProcess::NormalExit&&freshApplication.exitCode()==0,"independent application process reloads saved parameters");
    Library reopened;check(Store(store.filename()).load(reopened,&error)&&reopened.activeFit(816)&&!reopened.activeFit(1368),"fresh store reload and per-wavelength active versions");
    check(calculate(dataset.samples.first(),816,reopened.activeFit(816)).value==5,"saved coefficients applied after reopen");
    const auto oldId=fitted.fit.id;dataset.revision=2;dataset.name="edited standard set";library.datasets.append(dataset);
    auto v2=model->fit(dataset);library.fits.append(v2.fit);library.active[816]=v2.fit.id;check(store.save(library,&error),qPrintable(error));
    library.active[816]=oldId;check(store.save(library,&error),"switch back to prior immutable calibration");
    check(!store.save(reopened,&error)&&error.contains(QStringLiteral("其他窗口")),"stale writer cannot lose another revision");
    auto tampered=library;tampered.fits[0].a=99;check(!store.save(tampered,&error),"reject history overwrite");
    auto wrongWave=library;wrongWave.active[1368]=oldId;check(!store.save(wrongWave,&error),"persisted cross-wavelength activation rejected");
    library.active[816].clear();check(store.save(library,&error),"disable calibration version");
    check(store.load(reopened,&error)&&!reopened.activeFit(816)&&reopened.fits.size()==2,"disable survives restart, versions retained");
    auto infrared=Dataset::create("1368 SOFTWARE TEST ONLY",1368,0x30,"ppmv");
    infrared.samples=importSession(first,infrared,10,true).samples;
    check(infrared.samples.first().feature.channel==0x30,"1368 imports the confirmed DLIA0 feature records");
    infrared.samples+=importSession(second,infrared,16,true).samples;infrared.revision=1;
    const auto irFit=model->fit(infrared);check(irFit.success&&irFit.fit.a==3&&irFit.fit.b==4,"1368 model fitted independently");
    library.datasets.append(infrared);library.fits.append(irFit.fit);library.active[1368]=irFit.fit.id;library.active[816]=oldId;
    check(store.save(library,&error)&&store.load(reopened,&error),"persist independent active versions for both wavelengths");
    check(calculate(dataset.samples.first(),816,reopened.activeFit(816)).value==5&&
        calculate(infrared.samples.first(),1368,reopened.activeFit(1368)).value==10,"both wavelengths use their own coefficients and data");
    {
        IndependentCalibrationTest::Rig rig;
        auto& service = *rig.service;
        CalibrationFileStore files(rig.root.path());
        service.importLegacy(store.filename(), oldId, irFit.fit.id);
        service.synchronize();
        auto project = service.view().project;
        check(project.origin=="legacy_import" && project.stages.isEmpty() && !project.fileGenerated &&
              project.hasCurrentFitGroup(project.fits), "both original fits are eligible for a stage-free pending preview");
        service.generateFile("legacy", CalibrationService::FitSelection{project.id,project.revision,project.fits});
        service.synchronize();
        const auto original = files.read(QDir(files.directory()).filePath("legacy.vcal"),false,&error);
        check(original.valid && original.project.fits[816].stageIds.isEmpty() && original.project.fits[1368].stageIds.isEmpty(),
              "legacy preview writes both models without fabricated stage IDs");
        service.openProject(original.filename,false);
        service.synchronize();
        project = service.view().project;
        check(project.id!=original.project.id && project.parentFileId==original.id && !project.fileGenerated &&
              project.hasCurrentFitGroup(project.fits), "a revision of the saved legacy file keeps the original fit group eligible");
        service.generateFile("legacy revision");
        service.synchronize();
        const auto revised = files.read(QDir(files.directory()).filePath("legacy revision.vcal"),false,&error);
        check(revised.valid && revised.project.parentFileId==original.id && revised.project.legacyFits.size()==2 &&
              revised.project.legacyFits[0].toJson()==fitted.fit.toJson() && revised.project.legacyFits[1].toJson()==irFit.fit.toJson(),
              "legacy revision retains both original immutable fits and parent linkage on disk");
    }
    auto json=v2.fit.toJson();json["model_version"]=99;Fit::fromJson(json,&error);check(!error.isEmpty(),"reject unsupported model version");
    error.clear();json=v2.fit.toJson();json["a"]=123;Fit::fromJson(json,&error);check(!error.isEmpty(),"validate saved coefficients against dataset snapshot");
    check(!importSession(temp.filePath("gone"),dataset,1,true).success,"missing source Session is explicit");
    check(exportResults(temp.filePath("results.json"),{concentration},&error,{predictionFit}),"export nested provenance atomically");
    const auto result=QJsonDocument::fromJson(read(temp.filePath("results.json"))).object()["results"].toArray().first().toObject();
    check(result["origin"]=="software_test"&&result["compensated"] == true && result["compensation_model"] == "default_unity"&&result["input"].toObject()["feature"].toObject()["id"]==concentration.input.feature.id,"export is traceable and never calls simulated concentration real");
    auto historicalPackage = QJsonDocument::fromJson(read(temp.filePath("results.json"))).object();
    auto historicalRow = result;
    historicalRow["compensated"] = false;
    historicalRow["compensation_model"] = "unconfigured";
    historicalRow["compensation_status"] = QStringLiteral("未进行温压补偿");
    historicalRow["status"] = QStringLiteral("有效初始浓度；未进行温压补偿");
    historicalPackage["results"] = QJsonArray{historicalRow};
    historicalPackage.remove("sha256");
    historicalPackage["sha256"] = QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(historicalPackage).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    QFile historicalFile(temp.filePath("old-results.json"));
    check(historicalFile.open(QIODevice::WriteOnly), "open historical export fixture");
    historicalFile.write(QJsonDocument(historicalPackage).toJson());
    historicalFile.close();
    const auto historicalSnapshot = readResults(historicalFile.fileName());
    check(historicalSnapshot.success && historicalSnapshot.results.size() == 1 &&
          historicalSnapshot.results.first().compensated && historicalSnapshot.results.first().value == concentration.value,
          "historical export reads with unity compensation and the original value");
    const auto metadata=SessionLoader::loadMetadata(first);auto catalog=SessionWaveformRepository::loadCatalog(metadata.metadata);
    check(catalog.success,"existing Session history catalog loads");const auto peaks=SessionWaveformRepository::loadCachedPeakSeries(catalog.catalog);
    check(peaks.success&&peaks.peakValues.size()==4&&peaks.peakValues[0]==2&&std::isnan(peaks.peakValues[2]),"viewer shares feature reader with quality gaps");
    check(SessionWaveformRepository::readFrame(catalog.catalog,0).success,"existing playback frame reads");
    check(read(first+"/raw/waveform.dat")==rawBefore&&read(first+"/sensors/waveform_features.csv")==featuresBefore,"import/fit/export do not alter Session files");
    // Malformed actual-format input must fail, not create default-valued records.
    QFile malformed(temp.filePath("bad.csv"));check(malformed.open(QIODevice::WriteOnly),"write corrupt fixture");malformed.write("host_time_us,peak\n1,2\n");malformed.close();
    check(!SessionWaveformFeatures::readFile(malformed.fileName(),temp.path()).success,"required CSV field validation");
    const auto allFeatures=SessionWaveformFeatures::read(first);check(allFeatures.success&&allFeatures.records.size()==8,"both channel row count matches actual file");
    const auto firstRow=featuresBefore.split('\n').at(1);
    check(malformed.open(QIODevice::WriteOnly|QIODevice::Truncate),"write duplicate CSV fixture");malformed.write(featuresBefore+firstRow+'\n');malformed.close();
    check(!SessionWaveformFeatures::readFile(malformed.fileName(),first).success,"duplicate rows within feature file rejected");
    check(malformed.open(QIODevice::WriteOnly|QIODevice::Truncate),"write closed CSV without final newline");malformed.write(featuresBefore.trimmed());malformed.close();
    check(SessionWaveformFeatures::readFile(malformed.fileName(),first).records.size()==8,"closed CSV final row retained without newline");
    std::cout<<"water_calibration_test passed (SOFTWARE TEST DATA ONLY)\n";return 0;
}
