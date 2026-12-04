#include "test_settings_sandbox.h"
#include "SkyRuntime.h"
#include "shared/session/CalibrationWaves.h"
#include <QtEndian>
#include <QLabel>
#include "ground/devices/RemoteSkyController.h"
#include "ground/widgets/StorageManagerDialog.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QTcpServer>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>

using namespace VaporView;
namespace VaporView {
class SkyRuntimeEpsilonContextTestAccess {
public:
    static bool startSession(SkyRuntime& runtime, const QString& directory, QString* error) {
        return runtime.session_recorder_.start(directory, QStringLiteral("test"), 0, error);
    }
};
}
static void require(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
static void until(std::function<bool()> ready) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 10000) { QApplication::processEvents(); QThread::msleep(2); }
    require(ready(),"operation timed out");
}
static QJsonObject item(QString category, QString name) { return {{"category",category},{"name",name}}; }
int main(int argc,char** argv) {
    QApplication app(argc,argv);
    QTemporaryDir temp;
    require(temp.isValid(),"temporary directory");
    QDir root(temp.path());
    auto file = [&](QString path) {
        require(root.mkpath(QFileInfo(root.filePath(path)).absolutePath()),"create directory");
        QFile f(root.filePath(path));
        require(f.open(QIODevice::WriteOnly) && f.write("{}")==2,"create file");
    };
    file("old/session.json"); file("active/session.json"); file("unmanaged/precious");
#ifdef Q_OS_WIN
    file("MixedCaseRoot/flight/session.json");
    auto configuredRoot = root.filePath("mixedcaseroot");
    if (configuredRoot.at(1) == ':') configuredRoot[0] = configuredRoot.at(0).toLower();
    StorageCatalog::Catalog mixedCase{configuredRoot, {{"sessions", configuredRoot}}, {}};
    require(StorageCatalog::scanStorage(mixedCase)["entries"].toArray().size() == 1, "scan using configured path casing");
    const auto deletion = StorageCatalog::deleteStorageEntries(mixedCase, {{"items", QJsonArray{item("sessions","flight")}}});
    require(deletion["deleted"].toArray().size() == 1 && !root.exists("MixedCaseRoot/flight"), "delete using configured path casing");
#endif
    file("drafts/a.vcaldraft"); file("drafts/a.vcaldraft.parts/part");
    file("calibration_evidence/raw"); file("calibration_evidence/held");
    StorageCatalog::Catalog catalog{root.path(),{{"sessions",root.path()},{"calibration_drafts",root.filePath("drafts")},
        {"calibration_evidence",root.filePath("calibration_evidence")}},[](const QString&,const QString& name) {
        return name=="active" ? QStringLiteral("正在录制中") : QString(); }};
    auto entries = StorageCatalog::scanStorage(catalog)["entries"].toArray();
    require(entries.size()==5,"only managed entries");
    qint64 last = std::numeric_limits<qint64>::max();
    for (const auto& v : entries) {
        const auto e = v.toObject();
        require(e["modified_ms"].toInteger()<=last,"descending timestamps");
        last = e["modified_ms"].toInteger();
        if (e["name"]=="a.vcaldraft") require(e["size_bytes"].toInt()==4 && e["file_count"].toInt()==2,"draft pair stats");
    }
    {
        QTemporaryDir samples;
        QDir base(samples.path());
        StorageCatalog::Catalog formats{base.path(), {}, {}};
        auto put = [&](QString category, QString name, QByteArray data) {
            base.mkpath(category);
            formats.directories[category] = base.filePath(category);
            QFile output(base.filePath(category + "/" + name));
            require(output.open(QIODevice::WriteOnly) && output.write(data)==data.size(),"write summary fixture");
        };
        const QByteArray project = R"({"project":{"name":"sample","wavelength_nm":1368,"stages":[{},{}]}})";
        put("calibration_drafts","task.vcaldraft",project);
        put("calibration_archive","task.vcal",project);
        put("calibration_evidence","run.jsonl",R"({"event":"begin","wavelength_nm":1368,"concentration":0,"wave_location":"sky"})");
        put("calibration_evidence","run.waves",QByteArray("\x0d\0\0\0",4) + R"({"source":49})");
        const auto scanned = StorageCatalog::scanStorage(formats)["entries"].toArray();
        require(scanned.size()==4,"all calibration formats scanned");
        for (const auto& v : scanned) {
            const auto e=v.toObject();
            const auto summary=e["summary"].toString();
            if (e["name"]=="run.waves") require(summary.contains("DLIA") && summary.contains("816 nm"),"wave header");
            else if (e["name"]=="run.jsonl") require(summary.contains("0 ppmv") && summary.contains("天空端"),"journal header");
            else require(summary.contains("1368 nm") && summary.contains("sample") && summary.contains("2 阶段"),"project summary");
        }
    }
    const auto active = StorageCatalog::inspectStorageEntry(catalog,"sessions","active");
    require(active["ok"].toBool() && active["locked"].toBool() && active["children"].toArray().size()==1 &&
        active["summary"].toString().contains("Session"),"inspect locked Session");
    require(!StorageCatalog::inspectStorageEntry(catalog,"sessions","../old")["ok"].toBool(),"inspect traversal denied");
    QJsonArray denied;
    for (const auto& name : QStringList{"..","x/y","x\\y",root.path(),"active","unmanaged"})
        denied.append(item("sessions",name));
    auto removed = StorageCatalog::deleteStorageEntries(catalog,{{"items",denied}});
    require(removed["failed"].toArray().size()==denied.size(),"reject locked and untrusted targets");
    removed = StorageCatalog::deleteStorageEntries(catalog,{{"items",QJsonArray{item("calibration_drafts","a.vcaldraft")}}});
    require(removed["freed_bytes"].toInt()==4 && !root.exists("drafts/a.vcaldraft.parts") && !root.exists("drafts/a.vcaldraft"),"delete draft pair");
    {
        StorageManagerDialog dialog(catalog,nullptr,true);
        auto* table = dialog.findChild<QTableWidget*>("localStorageTable");
        until([&]{return table->rowCount()==4;});
        auto* details = dialog.findChild<QPushButton*>("localStorageDetailsButton");
        require(details && !details->isEnabled(),"details needs selection");
        QString opened;
        dialog.openInDataViewer = [&](const QString& path){ opened = path; return true; };
        for (int r=0; r<table->rowCount(); ++r) {
            if (table->item(r,2)->text()=="active") {
                require(!(table->item(r,0)->flags() & Qt::ItemIsUserCheckable),"locked checkbox");
                table->selectRow(r);
                require(details->isEnabled(),"locked row permits details");
                details->click();
                until([&]{return opened==root.filePath("active");});
            }
            if (table->item(r,2)->text()=="held") table->item(r,0)->setCheckState(Qt::Checked);
        }
        for (auto* b : dialog.findChild<QWidget*>("remoteStorageTab")->findChildren<QPushButton*>())
            if (b->text()=="Refresh" || b->text()=="Delete selected") require(!b->isEnabled(),"offline controls");
        for (auto* b : dialog.findChild<QWidget*>("localStorageTab")->findChildren<QPushButton*>()) {
            if (b->text()!="Delete selected") continue;
            require(b->isEnabled(),"selected delete");
            QTimer::singleShot(0,[]{
                auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                require(box && box->defaultButton()==box->button(QMessageBox::No),"confirmation default");
                box->button(QMessageBox::Yes)->click();
            });
            b->click();
        }
        until([&]{return table->rowCount()==3;});
    }
    SkyRuntimeOptions options;
    options.simulate_data=true; options.recording_directory=root.path();
    QTcpServer reservation;
    require(reservation.listen(QHostAddress::LocalHost,0),"reserve loopback telemetry port");
    options.config_path=root.filePath("sky.json");
    options.telemetry_host="127.0.0.1";
    options.telemetry_tcp_port=reservation.serverPort();
    reservation.close();
    require(SkyConfig::defaults().saveToFile(options.config_path),"sky config");
    SkyRuntime sky(options);
    QString error;
    require(sky.start(),"start sky runtime");
    const QString waveRun = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        Session::CalibrationWaves archive;
        require(archive.open(root.filePath("calibration_evidence"),waveRun,error),"open evidence");
        FpgaWave::CompletedStream adc;
        adc.source=0x20; adc.message=0x1000; adc.adcBits=24; adc.rate=1000; adc.totalPoints=513;
        adc.fragmentFirstPoints={0,512}; adc.fragmentPointCounts={1,1}; adc.pointBytes.resize(8);
        qToLittleEndian<qint32>(-1234,adc.pointBytes.data());
        qToLittleEndian<qint32>(5678,adc.pointBytes.data()+4);
        for (int i=0;i<2;++i) {
            adc.cycleId=101+i;
            require(archive.appendAdc(100+i,adc,error),"write ADC frame");
        }
        FpgaWave::CompletedStream dlia;
        dlia.source=0x31; dlia.format=2; dlia.totalPoints=3; dlia.cycleId=201;
        dlia.fragmentFirstPoints={0,2}; dlia.fragmentPointCounts={1,1}; dlia.dliaPoints.resize(2);
        dlia.dliaPoints[0].q2=-725; dlia.dliaPoints[1].q2=339;
        require(!archive.append(123,dlia,error).isEmpty(),"write DLIA frame");
    }
    {
        Ground::Devices::RemoteSkyController remote;
        require(remote.openTcp(options.telemetry_host,options.telemetry_tcp_port),"connect to Sky storage");
        until([&]{return remote.isOpen();});
        StorageManagerDialog dialog(catalog,&remote,true);
        auto* table = dialog.findChild<QTableWidget*>("remoteStorageTable");
        until([&]{return table->rowCount()>0;});
        int row = 0;
        while (row<table->rowCount() && table->item(row,2)->text()!="old") ++row;
        require(row<table->rowCount(),"remote Session listed");
        table->selectRow(row);
        auto* button = dialog.findChild<QPushButton*>("remoteStorageDetailsButton");
        button->click();
        until([&]{return dialog.findChild<QPlainTextEdit*>()!=nullptr;});
        auto* contents = dialog.findChild<QPlainTextEdit*>();
        require(contents->toPlainText().contains("session.json"),"remote inspect returns actual Session contents over TCP");
        delete contents->window();

        int adcRow=0;
        while (adcRow<table->rowCount() && table->item(adcRow,2)->text()!=waveRun+".adc.dat") ++adcRow;
        require(adcRow<table->rowCount(),"remote ADC listed without local journal");
        table->selectRow(adcRow);
        button->click();
        auto findButton = [&](QString title) -> QPushButton* {
            for (auto* b : dialog.findChildren<QPushButton*>()) if (b->text()==title) return b;
            return nullptr;
        };
        until([&]{return findButton("View waveform over telemetry")!=nullptr;});
        findButton("View waveform over telemetry")->click();
        auto displays = [&](QString text) {
            for (auto* label : dialog.findChildren<QLabel*>()) if (label->text().contains(text)) return true;
            return false;
        };
        until([&]{return displays("Cycle 101 · ADC · samples 0–511 of 513");});
        findButton("Next samples")->click();
        until([&]{return displays("samples 512–512 of 513");});
        findButton("Next cycle")->click();
        until([&]{return displays("Cycle 102 · ADC · samples 0–511 of 513");});
        delete dialog.findChild<QPlainTextEdit*>()->window();
        table->selectRow(row);

        // Reproduce a row from a list-only SkyCore release.
        const QString run = QUuid::createUuid().toString(QUuid::WithoutBraces);
        file("calibration_evidence/"+run+".jsonl");
        auto legacy = item("calibration_evidence",run+".adc.dat");
        legacy.insert("size_bytes",123);
        table->item(row,0)->setData(Qt::UserRole,legacy);
        QString opened;
        dialog.openInDataViewer = [&](const QString& path){ opened=path; return true; };
        button->click();
        contents = dialog.findChild<QPlainTextEdit*>();
        require(contents && contents->toPlainText().contains(run+".adc.dat") &&
                contents->toPlainText().contains("list information only"),"legacy Sky details open immediately");
        for (auto* action : contents->window()->findChildren<QPushButton*>())
            if (action->text()=="Open local calibration record in data viewer") action->click();
        require(opened==root.filePath("calibration_evidence/"+run+".jsonl"),"legacy evidence opens matching ground journal");
    }
    require(SkyRuntimeEpsilonContextTestAccess::startSession(sky,root.path(),&error),"start actual session");
    quint32 id=0;
    auto call=[&](DeviceOperation op,QJsonObject request){
        DeviceOperationRequest req{++id,SkyDeviceId::All,op,QJsonDocument(request).toJson()};
        CommandMessage cmd;
        cmd.command_seq=id; cmd.command_id=CommandId::DeviceOperation;
        cmd.payload=TelemetryCodec::serializeDeviceOperationRequest(req);
        QJsonObject result;
        bool done=false;
        sky.submitCommand(cmd,[&](const SkyCommandResult& response){
            require(response.send_device_operation_response && response.device_operation_response.error_code==CommandErrorCode::Ok,"sky response");
            result=QJsonDocument::fromJson(response.device_operation_response.payload).object(); done=true;
        });
        until([&]{return done;}); return result;
    };
    QString locked;
    for (const auto& v : call(DeviceOperation::ListStorage,{})["entries"].toArray())
        if (v.toObject()["locked"].toBool()) locked=v.toObject()["name"].toString();
    require(!locked.isEmpty(),"sky active session");
    const auto inspected=call(DeviceOperation::InspectStorage,item("sessions","old"));
    require(inspected["ok"].toBool() && inspected["path"]==root.filePath("old") &&
        inspected["children"].toArray().first().toObject()["name"]=="session.json","sky inspect contents");
    require(!call(DeviceOperation::InspectStorage,item("sessions","../old"))["ok"].toBool(),"sky inspect traversal denied");
    auto page=item("calibration_evidence",waveRun+".waves");
    page["wave_frame"]=0; page["first"]=0; page["component"]="Q2";
    require(call(DeviceOperation::InspectStorage,page)["samples"].toArray()==QJsonArray{-725,QJsonValue::Null,339},
            "DLIA IQ samples preserve their signs and gap");
    page["name"]=waveRun+".adc.dat";
    const auto adcPage=call(DeviceOperation::InspectStorage,page)["samples"].toArray();
    require(adcPage.size()==512 && adcPage.first()==-1234 && adcPage.last().isNull(),"bounded ADC page preserves missing samples");
    page["first"]=512;
    require(call(DeviceOperation::InspectStorage,page)["samples"].toArray()==QJsonArray{5678},"last ADC page");
    page["first"]=513;
    require(!call(DeviceOperation::InspectStorage,page)["ok"].toBool(),"out of range sample refused");
    auto result=call(DeviceOperation::DeleteStorage,{{"items",QJsonArray{item("sessions",locked),item("sessions","old"),item("calibration_evidence","raw"),item("sessions","unmanaged")}}});
    require(result["failed"].toArray().size()==2 && result["deleted"].toArray().size()==2 && root.exists("unmanaged/precious") && root.exists(locked),"sky deletion boundaries");
    require(sky.stopRecording(&error),qPrintable(error));
    return 0;
}
