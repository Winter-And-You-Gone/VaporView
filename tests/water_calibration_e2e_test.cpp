#include "test_settings_sandbox.h"
#include "IndependentCalibrationFixture.h"
#include "ground/session/GroundRecordingService.h"
#include "ground/calibration/RecordedConcentrations.h"
#include "SkySessionRecorder.h"
#include "shared/session/CalibrationRuntime.h"
#include <QCoreApplication>
#include <QDir>
#include <QThread>
#include <QElapsedTimer>
using namespace IndependentCalibrationTest;
int main(int argc,char **argv)
{
    QCoreApplication app(argc,argv);
    {
        QTemporaryDir simulationRoot;
        auto service=std::make_shared<CalibrationService>(simulationRoot.path());
        service->setDevice(true,"fpga_usb");
        service->ensureSimulationFile();
        service->synchronize();
        check(service->view().files.size()==1&&service->view().selected.valid,
              "fresh simulator installation seeds and selects a valid vcal");
        check(service->view().selected.project.origin==QStringLiteral("software_test"),
              "simulator vcal is marked as software test data");
        Ground::Session::GroundRecordingService recorder;
        recorder.setCalibrationPolicy(service);
        Ground::Session::GroundRecordingOptions options;
        options.baseDirectory=QDir(simulationRoot.path()).filePath("sessions");
        QString error;
        check(recorder.start(options,nullptr,&error),qPrintable(error));
        check(recorder.stop().writeFailed==false,"simulator recording stops after seeded calibration");
        service->setDevice(true,"fpga_virtual_tcp");
        service->synchronize();
        const auto selected = service->view().selected;
        service->selectFile(selected.filename);
        service->synchronize();
        check(!service->view().error, "simulator file can be selected on hardware");
        check(recorder.start(options,nullptr,&error),qPrintable(error));
        const auto directory = recorder.status().sessionDirectory;
        check(!recorder.stop().writeFailed, "recording with simulator calibration stops cleanly");
        const auto snapshot = QJsonDocument::fromJson(read(QDir(directory).filePath("calibration_snapshot.json"))).object();
        check(!snapshot.contains("identity_warning") && snapshot["runtime"].toObject()["origin"] == "software_test",
              "recording retains the generated fixture data category");
    }
    Rig r;auto f=r.complete(WaterCalibrationUnits::integratedColumn,37.5);
    {
        auto dual = f.project;
        const QSet<QString> subset{dual.stages[0].id, dual.stages[1].id};
        check(dual.fit(subset).isEmpty(), "historical dual-channel subset fits both wavelengths");
        CalibrationFileStore store(r.root.path());
        QString error;
        check(store.saveDraft(f.project,&error), qPrintable(error));
        QString draft;
        for (const auto& candidate : store.drafts())
            if (store.read(candidate,true,&error).project.id == dual.id) { draft = candidate; break; }
        r.service->openProject(draft,true);
        r.service->synchronize();
        const CalibrationService::FitSelection selected{dual.id,dual.revision,dual.fits};
        auto mismatched = selected;
        mismatched.fits[1368] = f.project.fits[1368];
        const auto before = r.service->view().files;
        r.service->generateFile("mixed subsets",mismatched);
        r.service->synchronize();
        check(r.service->view().error && r.service->view().files==before,"mixed historical subsets cannot generate a file");
        auto historical = f.project;
        historical.fits = mismatched.fits;
        check(store.saveDraft(historical,&error),qPrintable(error));
        r.service->openProject(draft,true);
        r.service->synchronize();
        check(r.service->view().project.fits[816].stageIds != r.service->view().project.fits[1368].stageIds,
              "a historical draft with different per-channel stage sets still opens");
        r.service->generateFile("implicit mixed subsets");
        r.service->synchronize();
        check(r.service->view().error && store.files()==before,
              "implicit generation also refuses mixed historical subsets without writing");
        r.service->generateFile("paired subset",selected);
        r.service->synchronize();
        const auto saved = store.read(QDir(store.directory()).filePath("paired subset.vcal"),false,&error);
        check(saved.valid && saved.project.fits[816].stageIds==dual.fits[816].stageIds &&
              saved.project.fits[1368].stageIds==dual.fits[816].stageIds,
              "both saved wavelengths use exactly the preview's stages");
        r.service->addStage(500);
        r.service->generateFile("stale preview",selected);
        r.service->synchronize();
        check(r.service->view().error && !QFileInfo::exists(QDir(store.directory()).filePath("stale preview.vcal")),
              "a queued generation rechecks the revision after earlier edits");
    }
    {
        auto doc = f.document();
        check(!QJsonDocument(doc).toJson().contains("device_identity"), "new calibration omits device identity throughout");
        auto project = doc["project"].toObject();
        const QJsonObject legacyIdentity{{"serial", "legacy-fixture"}};
        project["device_identity"] = legacyIdentity;
        auto stages = project["stages"].toArray();
        auto stage = stages.at(0).toObject();
        auto channels = stage["channels"].toObject();
        auto rows = channels["816"].toArray();
        auto row = rows.at(0).toObject();
        row["device_identity"] = legacyIdentity;
        rows[0] = row;
        channels["816"] = rows;
        stage["channels"] = channels;
        stages[0] = stage;
        project["stages"] = stages;
        doc["project"] = project;
        doc.remove("sha256");
        doc["sha256"] = QString::fromLatin1(calibrationDigest(doc));
        QTemporaryDir root;
        check(QDir(root.path()).mkpath("calibrations"), "create calibration directory");
        const auto source = root.filePath("calibrations/legacy.vcal");
        const auto original = QJsonDocument(doc).toJson();
        write(source, original);
        CalibrationFileStore store(root.path());
        CalibrationFile copy;
        QString error;
        check(store.copy(source,"copy",copy,&error) && copy.document() == f.document(), "copy removes only legacy device metadata and reseals the document");
        CalibrationService service(root.path());
        service.setDevice(true,"fpga_usb");
        service.selectFile(source);
        service.synchronize();
        QJsonObject snapshot;
        check(service.prepare(snapshot,&error), qPrintable(error));
        check(snapshot["vcal_document"].toObject() == f.document() && !QJsonDocument(snapshot).toJson().contains("device_identity") &&
              snapshot["file_sha256"].toString().toLatin1() == QCryptographicHash::hash(original,QCryptographicHash::Sha256).toHex(),
              "session embeds a clean document and traces the original source bytes");
        service.finish();
    }
    {
        auto project = f.project;
        for (double path : {0.0, std::numeric_limits<double>::infinity()}) {
            project.cellPathM = path;
            check(!project.validate().isEmpty(), "integral calibration requires a positive finite effective path");
        }
        project.cellPathM = 100;
        project.legacyColumnOnly = true;
        check(project.fit().isEmpty(), "fit historical mixed-unit references");
        QString readError;
        const auto restored = CalibrationProject::fromJson(project.toJson(), &readError);
        check(readError.isEmpty() && restored.outputUnit(1368) == "ppmv" &&
              restored.outputUnit(816) == WaterCalibrationUnits::integratedColumn &&
              restored.calculationFit(1368).a == 25 && restored.calculationFit(816).a == 5000,
              "historical mixed-unit files round-trip with their original slopes and units");
    }
    Ground::Session::GroundRecordingService recorder;recorder.setCalibrationPolicy(r.service);
    Ground::Session::GroundRecordingOptions options;options.baseDirectory=QDir(r.root.path()).filePath("sessions");
    QString error;check(!r.service->bindSession(options.baseDirectory,&error),"unprepared policy cannot bind a Session");
    check(!recorder.start(options,nullptr,&error)&&error.contains(QStringLiteral("定标文件管理")),
          "online device without calibration gets a file selection instruction");
    r.bus.setDevice(false,{});r.service->synchronize();r.service->selectFile(f.filename);r.service->synchronize();
    check(r.service->view().selected.valid,"selection allowed before connection");
    check(!recorder.start(options,nullptr,&error)&&error.contains(QStringLiteral("请先连接 FPGA"))&&
          error.contains(QStringLiteral("设备在线"))&&!error.contains(QStringLiteral(".vcal")),
          "offline FPGA with valid selection gets a connection instruction");
    check(r.service->view().selected.sha256==f.sha256&&!r.service->view().locked,
          "offline rejection preserves selected calibration and leaves the session unlocked");
    r.bus.setDevice(true,r.transport);r.service->synchronize();
    r.bus.setDevice(true,"fpga_virtual_tcp");
    r.service->selectFile(f.filename);
    r.service->synchronize();
    check(!r.service->view().error, "selection accepts different device metadata");
    QJsonObject snapshot;
    check(r.service->prepare(snapshot,&error) && !snapshot.contains("identity_warning"),
          "recording accepts transport changes");
    r.service->finish();
    r.bus.setDevice(true,r.transport);r.service->synchronize();
    check(!r.service->view().error,
          "returning to the original transport succeeds");
    r.service->setExternalSessionOpen(true);r.service->synchronize();
    check(!recorder.start(options,nullptr,&error)&&error.contains(QStringLiteral("请先停止机载记录")),
          "open external session gets a remote stop instruction");
    r.service->setExternalSessionOpen(false);r.service->synchronize();
    check(recorder.start(options,nullptr,&error),qPrintable(error));const auto dir=recorder.status().sessionDirectory;
    check(r.service->view().locked,"formal start locks calibration in the service");
    check(!r.service->bindSession(dir+"_other",&error),"another Session cannot replace an existing lock binding");
    {
        Ground::Session::GroundRecordingService concurrent;concurrent.setCalibrationPolicy(r.service);
        check(!concurrent.start(options,nullptr,&error)&&error.contains(QStringLiteral("请先停止当前录制"))&&
              r.service->view().locked,"a second recorder gets a stop instruction and preserves the first recorder's lock");
    }
    CalibrationFile next;
    const auto alternate = CalibrationProject::fromManualFormula("next session", 816, "CL = 3R", &error);
    check(CalibrationFileStore(r.root.path()).generate(alternate, "next session", next, &error), "create a different calibration for the next recording");
    r.service->selectFile(next.filename); r.service->synchronize();
    check(!r.service->view().error && r.service->view().selected.filename == f.filename &&
          !r.service->view().nextSelectionName.isEmpty(), "next selection does not replace active session parameters");
    r.service->startStage(0);r.service->synchronize();check(!r.service->view().acquiring,"ordinary Session blocks independent acquisition");
    auto stream=cycle(816,4,888);check(recorder.recordFpgaHarmonics(1700000000000000ULL,stream),"shared canonical feature recorded");
    check(recorder.pause()&&r.service->view().locked,"pause retains calibration lock");
    check(recorder.start(options,nullptr,&error)&&r.service->view().locked,"resume uses original locked parameters");
    check(!recorder.stop().writeFailed&&!r.service->view().locked,"stop drains all workers before releasing lock");
    check(r.service->view().selected.filename == next.filename && r.service->view().nextSelectionName.isEmpty(),
          "next selection takes effect on stop");
    const auto rows=read(QDir(dir).filePath("calibration_concentrations.jsonl"));
    const auto row=QJsonDocument::fromJson(rows.trimmed()).object();
    check(row["valid"].toBool()&&row["initial_concentration"].toDouble()==7500&&row["unit"]==WaterCalibrationUnits::integratedColumn&&row["vcal_sha256"]==f.sha256,"recorded initial concentration traces vcal and parameters");
    check(!row["compensated"].toBool()&&row["compensation_status"].toString().contains(QStringLiteral("未进行")),"uncompensated state explicit");
    auto historical=QJsonDocument::fromJson(read(QDir(dir).filePath("calibration_snapshot.json"))).object();
    check(QFile::remove(f.filename),"original file can be removed after Session stop");
    auto original=CalibrationFileStore::decode(QJsonDocument(historical["vcal_document"].toObject()).toJson(QJsonDocument::Compact),false,&error);
    check(original.valid&&original.project.fits[816].parameters.a==1875 && original.project.outputUnit(1368)==WaterCalibrationUnits::integratedColumn && original.project.cellPathM==37.5,"historical Session remains self-contained without original file");
    const auto history=readRecordedConcentrations(QDir(dir).filePath("calibration_concentrations.jsonl"));
    check(history.success&&history.rows.size()==1,qPrintable(history.error));
    const auto exportFile=QDir(r.root.path()).filePath("historical-export.json");
    check(exportRecordedConcentrations(exportFile,history,&error)&&readRecordedConcentrations(exportFile).success,"historical export is self-contained and revalidates original parameters");
    const auto preview = readRecordedConcentrations(QDir(dir).filePath("calibration_snapshot.json"), 0);
    check(preview.success && preview.rows.isEmpty() && preview.recordCount == 1, "bounded preview counts undisplayed rows");
    check(exportRecordedConcentrations(exportFile, preview, &error) &&
          readRecordedConcentrations(exportFile).rows == history.rows, "GUI export includes rows outside the preview");
    // Both compact and indented v1 exports may put the snapshot after the rows.
    const auto prettyPath = QDir(r.root.path()).filePath("pretty.json");
    auto package = QJsonDocument::fromJson(read(exportFile)).object();
    package.remove("sha256");
    package["note"] = QString(1024 * 1024, 'x') + QStringLiteral("括号 ]}, 引号 \" 和反斜线 \\");
    package["sha256"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(package));
    write(prettyPath, QByteArray::fromHex("efbbbf") + QJsonDocument(package).toJson());
    const auto truncated = r.root.filePath("truncated.json");
    write(truncated, R"({"results":[)" + QJsonDocument(history.rows.first().toObject()).toJson(QJsonDocument::Compact) + ",broken");
    check(!readRecordedConcentrations(truncated, 1).success, "quick check rejects truncated packages");
    const auto imported = readRecordedConcentrations(prettyPath, 0);
    check(imported.success && imported.recordCount == 1 && imported.rows.isEmpty(), "streamed pretty package preview");
    check(exportRecordedConcentrations(exportFile, imported, &error) &&
          readRecordedConcentrations(exportFile).rows == history.rows, "re-export reads past package preview");
    const auto indexed = readRecordedConcentrations(exportFile, 1);
    check(indexed.success && indexed.countKnown && indexed.recordCount == 1 && indexed.quickSummary.contains("record_count"),
          "copy carries a size and sample baseline and reports a known count");
    const auto copiedBytes = read(exportFile);
    check(copiedBytes == read(prettyPath), "package copy preserves the original bytes and metadata");
    auto changedBytes = copiedBytes;
    changedBytes[128 * 1024] = 'y'; // within note, outside the three sampled blocks
    write(exportFile, changedBytes);
    check(readRecordedConcentrations(exportFile, 1).success, "off-sample equal-length edit is outside the quick-check guarantee");
    changedBytes = copiedBytes;
    changedBytes[changedBytes.size()/2] ^= 1;
    write(exportFile, changedBytes);
    check(!readRecordedConcentrations(exportFile, 1).success, "middle sample differs from the manifest");
    write(exportFile, copiedBytes + " ");
    check(!readRecordedConcentrations(exportFile, 1).success, "changed length fails even with a valid JSON ending");
    write(exportFile, copiedBytes);
    const auto manifest = exportFile + ".quick.json";
    const auto manifestBytes = read(manifest);
    write(manifest, "{}");
    check(!readRecordedConcentrations(exportFile, 1).success, "a damaged manifest is not treated as missing");
    write(manifest, manifestBytes);
    const auto originalExport = read(exportFile);
    package["sha256"] = QString(64, '0');
    write(prettyPath, QJsonDocument(package).toJson());
    const auto withoutManifest = readRecordedConcentrations(prettyPath, 1);
    check(withoutManifest.success && withoutManifest.checkDescription.contains(QStringLiteral("无抽查清单")), "legacy package does not replay the full v1 checksum");
    check(!exportRecordedConcentrations(exportFile, imported, &error) && read(exportFile) == originalExport,
          "corrupt source leaves previous export intact");
    package.remove("sha256");
    auto changedRow = package["results"].toArray().first().toObject();
    changedRow["initial_concentration"] = 999;
    package["results"] = QJsonArray{changedRow};
    package["sha256"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(package));
    write(prettyPath, QJsonDocument(package).toJson());
    check(!readRecordedConcentrations(prettyPath, 0).success, "a damaged sampled row fails even without a companion");
    changedRow.remove("sha256");
    changedRow["sha256"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(changedRow));
    package.remove("sha256");
    package["results"] = QJsonArray{changedRow};
    package["sha256"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(package));
    write(prettyPath, QJsonDocument(package).toJson());
    const auto archived = readRecordedConcentrations(prettyPath, 0);
    check(archived.success && exportRecordedConcentrations(exportFile, archived, &error) &&
          readRecordedConcentrations(exportFile).rows == QJsonArray{changedRow},
          "package import and re-export preserve the archived result without replaying the model");
    write(prettyPath, R"({"results":[],"kind":"water_initial_concentrations","schema_version":1})");
    check(readRecordedConcentrations(prettyPath, 0).legacySnapshot, "legacy snapshot still routed to its reader");
    auto damaged=history;auto altered=damaged.rows[0].toObject();altered["initial_concentration"]=999;damaged.rows[0]=altered;
    check(!exportRecordedConcentrations(exportFile,damaged,&error),"historical concentration tampering rejected");
    r.service->selectFile(QStringLiteral("missing.vcal"));r.service->synchronize();
    check(QJsonDocument::fromJson(read(QDir(dir).filePath("calibration_snapshot.json"))).object()==historical,"new selections cannot overwrite history");
    {
        Rig active;active.task();active.service->addStage(100,5000);active.service->synchronize();active.pair(2,4);
        active.service->startStage(0);active.service->synchronize();Ground::Session::GroundRecordingService blocked;blocked.setCalibrationPolicy(active.service);
        check(!blocked.start(options,nullptr,&error)&&error.contains(QStringLiteral("停止并保留未完成阶段")),
              "active calibration acquisition gets an instruction to end or pause acquisition");
        check(active.service->view().acquiring,"failed formal start does not alter independent task");
    }
    QTemporaryDir crashRoot;
    {
        Rig sky;const auto file=sky.complete(WaterCalibrationUnits::integratedColumn,37.5);sky.service->selectFile(file.filename);sky.service->synchronize();
        QJsonObject snapshot;check(sky.service->prepare(snapshot,&error),"remote parameter snapshot prepared");snapshot.remove("vcal_document");
        {
            auto invalid=snapshot;auto runtime=invalid["runtime"].toObject();runtime["hardware_mapping"]=QJsonObject{{"816",0x30},{"1368",0x31}};
            runtime.remove("sha256");runtime["sha256"]=QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(runtime));invalid["runtime"]=runtime;
            SkySessionRecorder rejected;check(!rejected.setCalibrationSnapshot(invalid,&error),"remote mapping rejected despite recomputed digest");
            invalid=snapshot;invalid["file_id"]=calibrationUuid();check(!rejected.setCalibrationSnapshot(invalid,&error),"outer Session snapshot cannot change parameter identity");
        }
        const auto base=QDir(sky.root.path()).filePath("sky_sessions");QString session;
        {
            SkySessionRecorder writer;check(writer.setCalibrationSnapshot(snapshot,&error),"Sky validates transmitted independent parameter snapshot");
            check(writer.start(base,"",0,&error),qPrintable(error));session=writer.sessionDirectory();
            auto s=cycle(1368,16,5);check(writer.recordFpgaHarmonics(quint64(QDateTime::currentMSecsSinceEpoch())*1000,s),"Sky concentration uses shared full-cycle feature");
            writer.pause();check(!writer.setCalibrationSnapshot({},&error),"Sky pause prevents parameter switch");
            SkySessionRecorder observer;
            observer.recoverInterruptedSession(base);
            check(QJsonDocument::fromJson(read(QDir(session).filePath("session.json"))).object()["state"] == "recording",
                  "another controller cannot finalize the live paused Sky writer");
        }
        SkySessionRecorder restarted;
        restarted.recoverInterruptedSession(base);
        check(!restarted.isPaused() && !restarted.hasCalibrationSnapshot(), "Sky restart permits a fresh selection");
        check(QJsonDocument::fromJson(read(QDir(session).filePath("session.json"))).object()["state"] == "incomplete",
              "Sky restart automatically closes the interrupted recording");
        const auto recorded=readRecordedConcentrations(QDir(session).filePath("calibration_snapshot.json"));
        check(recorded.success&&recorded.rows.size()==1&&recorded.rows[0].toObject()["unit"]==WaterCalibrationUnits::integratedColumn&&
              recorded.rows[0].toObject()["status"].toString() == QStringLiteral("有效初始浓度；未进行温压补偿") &&
              std::abs(recorded.rows[0].toObject()["initial_concentration"].toDouble()-40.0)<1e-8,"headless Sky records extrapolated 1368 nm concentration");
        check(restarted.setCalibrationSnapshot(snapshot,&error) && restarted.start(base,"",0,&error) &&
              restarted.sessionDirectory() != session && restarted.stop(&error), "Sky starts a new session after recovery");
    }
    const auto interrupted = crashRoot.filePath("interrupted");
    check(QDir().mkpath(interrupted), "create interrupted session");
    const auto interruptedManifest = QDir(interrupted).filePath("session.json");
    write(interruptedManifest, R"({"session_format":"vaporview.session","recording_origin":"ground","session_name":"interrupted","state":"recording","elapsed_ms":"55"})");
    {
        Rig source;const auto file=source.complete();CalibrationFileStore target(crashRoot.path());CalibrationFile copy;
        check(target.copy(file.filename,"crash fixture",copy,&error),"copy software fixture to second installation");
        CalibrationService service(crashRoot.path());service.setDevice(true,source.transport);service.selectFile(copy.filename);service.synchronize();
        QJsonObject snapshot;
        check(service.prepare(snapshot,&error) && service.bindSession(interrupted,&error), "bind interrupted recording");
        CalibrationService observer(crashRoot.path());observer.synchronize();
        check(QJsonDocument::fromJson(read(interruptedManifest)).object()["state"] == "recording", "second service leaves active writer alone");
    }
    {
        CalibrationService recovered(crashRoot.path());recovered.synchronize();
        const auto metadata = QJsonDocument::fromJson(read(interruptedManifest)).object();
        check(metadata["state"] == "incomplete" && metadata["elapsed_ms"] == "55" && !recovered.view().locked,
              "restart automatically closes interrupted Ground recording without changing recorded counters");
        recovered.setDevice(true,"fpga_usb");
        QJsonObject snapshot;
        check(recovered.prepare(snapshot,&error), "new Ground session can start without operator recovery");
        recovered.finish();
    }
    std::cout<<"Independent acquisition / vcal / Session lock software E2E passed.\n";
}
