#include "test_settings_sandbox.h"
#include "RemoteWaveTestPeer.h"
#include "SkyRuntime.h"
#include "ground/main/MainWindow.h"
#include "ground/session/SessionViewerWindow.h"
#include "ground/session/SessionViewerWidgets.h"
#include "shared/theme/AppTheme.h"
#include "test_ui_helpers.h"
#include <QAction>
#include <QComboBox>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTcpSocket>
#include <cmath>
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

static void testRemoteWaveBoundaries()
{
    VaporViewTest::RemoteWaveTestPeer peer;
    require(peer.listen(QHostAddress::LocalHost), "listen for page requests");
    auto remote = std::make_unique<Ground::Devices::RemoteSkyController>();
    const auto connectSky = [&] { require(remote->openTcp("127.0.0.1", peer.serverPort()), "open page test link"); };
    connectSky();
    SessionViewerWindow viewer;
    viewer.setEnglish(true);
    viewer.resize(1280, 800);
    viewer.show();
    auto *reload = viewer.findChild<QPushButton*>("sessionViewerReloadButton");
    auto *next = viewer.findChild<QPushButton*>("remoteNextSegment");
    auto *prev = viewer.findChild<QPushButton*>("remotePreviousSegment");
    auto *cycle = viewer.findChild<QPushButton*>("remoteNextCycle");
    auto *retry = viewer.findChild<QPushButton*>("remoteWaveRetry");
    auto *plot = viewer.findChild<QWidget*>("sessionViewerWaveformPlot");
    auto *stats = viewer.findChild<QLabel*>("remoteWaveStatistics");
    auto *status = viewer.findChild<QLabel*>("sessionViewerStatusLabel");
    auto *choice = viewer.findChild<QComboBox*>("sessionFpgaWaveformChoice");
    int received = 0;
    const auto waitRequest = [&] { ++received; until([&] { return peer.requests == received; }); };
    const auto read = [&](QJsonArray samples) {
        peer.reply(samples, 1025);
        until([&] { return reload->isEnabled() && !retry->isVisible(); });
    };
    QJsonArray samples;
    QJsonArray gaps;
    for (int i = 0; i < 512; ++i) {
        samples.append(i);
        gaps.append(QJsonValue::Null);
    }
    require(viewer.openRemoteCalibrationWaveform(remote.get(), "boundary.waves"), "start first reading");
    waitRequest();
    require(!reload->isEnabled(), "delayed same-generation connected signal preserves the outstanding request");
    remote->close();
    connectSky();
    waitRequest();
    require(peer.args["first"] == 0 && peer.args["wave_frame"] == 0, "first page retries on the new connection");
    read(samples);
    const auto loaded = plot->grab().toImage();
    next->click();
    waitRequest();
    remote->close();
    connectSky();
    until([&] { return next->isEnabled(); });
    require(reload->isEnabled() && plot->grab().toImage() == loaded && peer.requests == received,
            "rapid reconnect releases navigation and preserves the last completed plot");

    cycle->click(); waitRequest(); read(samples);
    choice->setCurrentText("Q2"); waitRequest(); read(samples);
    next->click(); waitRequest(); read(gaps);
    require(stats->text().contains("showing 512 / 1025") && stats->text().contains("min=—"), "all-gap page remains loaded");
    const auto gapImage = plot->grab().toImage();
    viewer.setEnglish(false);
    require(plot->grab().toImage() != gapImage, "all-gap canvas text follows the active language");
    viewer.setEnglish(true);
    reload->click(); waitRequest();
    require(peer.args == QJsonObject{{"category","calibration_evidence"},{"name","boundary.waves"},{"first",512},
                                     {"wave_frame",1},{"component","Q2"}}, "reload sends the exact non-default wire location");
    read(gaps);
    for (const auto& invalid : {QJsonObject{{"first",-1}}, QJsonObject{{"first",513}},
                                QJsonObject{{"points",512}}, QJsonObject{{"points",513}}}) {
        reload->click(); waitRequest();
        peer.reply(gaps, 1025, invalid);
        until([&] { return retry->isVisible(); });
        require(stats->text().contains("showing 512 / 1025") && stats->text().contains("min=—") &&
                choice->currentText() == "Q2", "malformed page coordinates preserve the previous page");
        retry->click(); waitRequest(); read(gaps);
    }
    next->click(); waitRequest(); read({42});
    require(!next->isEnabled() && prev->isEnabled() && stats->text().contains("showing 1 / 1025"),
            "one-point tail retains navigation and sample count");
    QImage tail(plot->size(), QImage::Format_RGB32);
    plot->render(&tail);
    const int axisY = tail.height() - std::max(30, plot->fontMetrics().height() + 7) + 6;
    for (int y = axisY; y < tail.height(); ++y)
        for (int x = tail.width()/3; x < tail.width(); ++x)
            require(tail.pixel(x,y) == tail.pixel(0,0), "single-point page has no repeated X labels");
    prev->click(); waitRequest();
    require(peer.args["first"] == 512, "back from short tail uses the full page width");
    remote.reset();
    until([&] { return status->text().contains("disconnected"); });
    require(viewer.isVisible() && !reload->isEnabled() && stats->text().contains("showing 1 / 1025"),
            "in-flight controller destruction preserves the visible page");
}

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    testRemoteWaveBoundaries();
    QTemporaryDir temp;
    require(temp.isValid(),"temporary directory");
    QDir root(temp.path());
    auto file = [&](QString path, const QByteArray& data = "{}") {
        require(root.mkpath(QFileInfo(root.filePath(path)).absolutePath()),"create directory");
        QFile f(root.filePath(path));
        require(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"create file");
    };
    file("old/session.json", R"({"session_name":"old"})"); file("active/session.json"); file("unmanaged/precious");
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
    // Relay the actual SkyRuntime connection so one lost response exercises the real operation timer.
    QTcpServer relay;
    bool dropDownlink = false;
    require(relay.listen(QHostAddress::LocalHost, 0), "start loopback relay");
    QObject::connect(&relay, &QTcpServer::newConnection, &relay, [&] {
        auto *client = relay.nextPendingConnection();
        auto *upstream = new QTcpSocket(client);
        const auto forward = [client, upstream] {
            if (upstream->state() == QAbstractSocket::ConnectedState) upstream->write(client->readAll());
        };
        QObject::connect(client, &QTcpSocket::readyRead, upstream, forward);
        QObject::connect(upstream, &QTcpSocket::connected, client, forward);
        QObject::connect(upstream, &QTcpSocket::readyRead, client, [&, client, upstream] {
            const auto bytes = upstream->readAll();
            if (!dropDownlink) client->write(bytes);
        });
        QObject::connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
        upstream->connectToHost(options.telemetry_host, options.telemetry_tcp_port);
    });
    const QString waveRun = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        Session::CalibrationWaves archive;
        require(archive.open(root.filePath("calibration_evidence"),waveRun,error),"open evidence");
        FpgaWave::CompletedStream adc;
        adc.source=0x20; adc.message=0x1000; adc.adcBits=24; adc.rate=1000; adc.totalPoints=10000;
        adc.fragmentFirstPoints={0, 513};
        adc.fragmentPointCounts={511, adc.totalPoints - 513};
        for (int i = 0; i < adc.totalPoints; ++i) {
            if (i == 511 || i == 512) continue;
            char word[4];
            const double phase = i * .026;
            qToLittleEndian<qint32>(qRound(21000 * std::sin(phase) + 5200 * std::sin(phase * 2.7)), word);
            adc.pointBytes.append(word, 4);
        }
        for (int i=0;i<2;++i) {
            adc.cycleId=101+i;
            require(archive.appendAdc(100+i,adc,error),"write ADC frame");
        }
        FpgaWave::CompletedStream dlia;
        dlia.source=0x31; dlia.format=2; dlia.totalPoints=10000; dlia.cycleId=201;
        dlia.fragmentFirstPoints={0,2}; dlia.fragmentPointCounts={1,9998};
        for (int i = 0; i < dlia.totalPoints; ++i) {
            if (i == 1) continue;
            const int v = qRound(16000 * std::sin(i * .031) + 4400 * std::sin(i * .074));
            dlia.dliaPoints.append({v, -v, v/2, i == 0 ? -725 : i == 2 ? 339 : -v/2, v+1200, v-800, true, true});
        }
        require(!archive.append(123,dlia,error).isEmpty(),"write DLIA frame");
    }
    {
        Ground::Devices::RemoteSkyController remote;
        require(remote.openTcp(options.telemetry_host,relay.serverPort()),"connect to Sky storage");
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

        QSettings("VaporView", "MainWindow").setValue("dark_theme_enabled", false);
        MainWindow appearance;
        SessionViewerWindow viewer;
        viewer.resize(1280, 800);
        dialog.openRemoteCalibrationWave = [&](const QString& name, const QJsonObject& entry) {
            viewer.show();
            return viewer.openRemoteCalibrationWaveform(&remote, name, entry);
        };
        auto *plot = viewer.findChild<QWidget*>("sessionViewerWaveformPlot");
        auto *status = viewer.findChild<QLabel*>("sessionViewerStatusLabel");
        auto *path = viewer.findChild<QLineEdit*>("sessionViewerSessionPath");
        auto *choice = viewer.findChild<QComboBox*>("sessionFpgaWaveformChoice");
        auto *scroll = viewer.findChild<QScrollArea*>("sessionViewerScrollArea");
        auto *retry = viewer.findChild<QPushButton*>("remoteWaveRetry");
        auto *reload = viewer.findChild<QPushButton*>("sessionViewerReloadButton");
        auto *next = viewer.findChild<QPushButton*>("remoteNextSegment");
        auto *nextCycle = viewer.findChild<QPushButton*>("remoteNextCycle");
        auto *clear = viewer.findChild<QPushButton*>("sessionViewerClearButton");
        auto displays = [&](const QString& text) {
            for (auto *l : viewer.findChildren<QLabel*>()) if (l->isVisible() && l->text().contains(text)) return true;
            return false;
        };
        auto openWave = [&](const QString& suffix, bool doubleClick) {
            int r = 0;
            while (r < table->rowCount() && table->item(r,2)->text() != waveRun + suffix) ++r;
            require(r < table->rowCount(), "wave is listed");
            table->selectRow(r);
            if (doubleClick) table->cellDoubleClicked(r, 2); else button->click();
            until([&]{ return path->text() == "sky://calibration_evidence/" + waveRun + suffix &&
                              next->isEnabled() && !retry->isVisible(); });
            require(viewer.currentPage() == SessionViewerWindow::Page::Data && !dialog.findChild<QPlainTextEdit*>(),
                    "remote storage opens the data page directly");
        };
        auto checkLayout = [&] {
            QApplication::processEvents();
            require(viewer.size() == QSize(1280,800) && plot->height() >= 260 &&
                    scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0,
                    "remote plot expands within a single screen");
        };
        auto setScale = [&](int percent) {
            for (auto *action : appearance.findChildren<QAction*>()) {
                if (action->data().toInt() == percent) {
                    action->trigger();
                    QApplication::processEvents();
                    return;
                }
            }
            require(false, "application font scale action exists");
        };
        auto checkColor = [&](AppThemeColor role) {
            const auto image = plot->grab().toImage();
            const QColor wanted = appThemeColor(role, isDarkThemeEnabled());
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const QColor pixel = image.pixelColor(x,y);
                    if (std::abs(pixel.red()-wanted.red()) < 10 && std::abs(pixel.blue()-wanted.blue()) < 10 &&
                        std::abs(pixel.green()-wanted.green()) < 10) return;
                }
            require(false, "selected series uses its theme color");
        };
        openWave(".adc.dat", false);
        require(!choice->isVisible() && displays("101（第 1 帧）") && displays("0–511"), "ADC first cycle");
        next->click();
        until([&]{return displays("512–1023");});
        checkLayout();
        checkColor(AppThemeColor::PlotSeriesWaveBlue);
        setScale(130);
        checkLayout();
        setScale(100);
        nextCycle->click();
        until([&]{return displays("102（第 2 帧）") && displays("0–511");});
        reload->click();
        until([&]{return next->isEnabled();});
        require(displays("102（第 2 帧）"), "reload targets the selected remote frame");
        remote.close();
        until([&]{return status->text().contains("数传已断开");});
        require(viewer.isVisible() && !next->isEnabled() && !reload->isEnabled() && !retry->isVisible() && !retry->isEnabled() &&
                displays("102（第 2 帧）"), "disconnected viewer retains its cycle and disables telemetry controls");
        checkColor(AppThemeColor::PlotSeriesWaveBlue);
        require(remote.openTcp(options.telemetry_host, relay.serverPort()), "reconnect");
        until([&]{return next->isEnabled() && table->rowCount()>0;});

        openWave(".waves", true);
        require(choice->isVisible() && choice->count()==6, "DLIA components from SkyCore");
        QMetaObject::invokeMethod(&appearance, "onToggleTheme");
        require(isDarkThemeEnabled(), "live dark theme");
        for (const auto& component : QStringList{"H1", "I1", "I2", "Q1", "Q2", "H2"}) {
            choice->setCurrentText(component);
            until([&]{return choice->isEnabled() && status->text().contains(component);});
            checkColor(component == "Q2" ? AppThemeColor::PlotSeriesWaveQ2 : component == "Q1" ? AppThemeColor::PlotSeriesWaveQ1 :
                       component.endsWith("2") ? AppThemeColor::PlotSeriesWaveOrange : AppThemeColor::PlotSeriesWaveBlue);
        }
        const auto before = viewer.findChild<QLabel*>("remoteWaveStatistics")->text();
        dropDownlink = true;
        next->click();
        require(!choice->isEnabled() && !next->isEnabled(), "paging disables concurrent navigation");
        require(VaporViewTest::processEventsUntil(37000, [&]{ return retry->isVisible(); }), "lost TCP response times out");
        dropDownlink = false;
        require(status->text().contains("读取超时") && displays(before) && displays("0–511"), "timeout preserves page");
        checkColor(AppThemeColor::PlotSeriesWaveOrange);
        checkLayout();
        viewer.setEnglish(true);
        require(status->text()=="Request timed out" && retry->text()=="Retry", "translate an active error");
        setScale(130);
        checkLayout();
        setScale(100);
        retry->click();
        until([&]{return displays("512–1023") && !retry->isVisible();});
        const auto wavesPath = root.filePath("calibration_evidence/" + waveRun + ".waves");
        require(QFile::rename(wavesPath, wavesPath + ".held"), "hold evidence file");
        choice->setCurrentText("Q2");
        until([&]{return retry->isVisible();});
        require(displays("512–1023") && choice->currentText()=="H2", "failed component change retains displayed component");
        checkColor(AppThemeColor::PlotSeriesWaveOrange);
        require(QFile::rename(wavesPath + ".held", wavesPath), "restore evidence file");
        retry->click();
        until([&]{return status->text().contains("Q2") && !retry->isVisible();});
        checkColor(AppThemeColor::PlotSeriesWaveQ2);
        QMetaObject::invokeMethod(&appearance, "onToggleTheme");
        bool receivedAfterClear = false;
        QObject::connect(&remote, &Ground::Devices::RemoteSkyController::deviceOperationResponseReceived, &viewer,
                         [&](const DeviceOperationResponse&) { receivedAfterClear = true; }, Qt::SingleShotConnection);
        reload->click();
        clear->click();
        until([&]{return receivedAfterClear;});
        require(displays("Session:") && displays("PPK Status:") && displays("Wave Files:") &&
                !viewer.findChild<QWidget*>("remoteNextSegment")->isVisible(), "clear restores local summary fields");
        require(plot->height()==120 && path->text().isEmpty() && viewer.findChild<QWidget*>("sessionViewerFrameSlider")->isVisible() &&
                viewer.findChild<QWidget*>("sessionViewerPeakPlot")->isVisible() &&
                viewer.findChild<QWidget*>("sessionDataExport")->isVisible() && !retry->isVisible(),
                "clear restores Session layout during a pending request");
        openWave(".adc.dat", true);
        reload->click();
        require(viewer.openSessionPath(root.filePath("old")), "open local Session during remote request");
        require(path->text()==root.filePath("old") && plot->height()==120 && displays("PPK Status:"), "local Session layout restored");
        table->selectRow(row);

        file("calibration_evidence/"+waveRun+".jsonl");
        QString opened;
        dialog.openInDataViewer = [&](const QString& path){ opened=path; return true; };
        bool refused = false;
        dialog.openRemoteCalibrationWave = [&](const QString&, const QJsonObject&) { refused = true; return false; };
        for (int r = 0; r < table->rowCount(); ++r)
            if (table->item(r,2)->text() == waveRun + ".waves") table->selectRow(r);
        button->click();
        until([&]{return dialog.findChild<QPlainTextEdit*>() != nullptr;});
        contents = dialog.findChild<QPlainTextEdit*>();
        require(refused && contents->toPlainText().contains("could not open"), "refusal explains the fallback in storage details");
        for (auto *action : contents->window()->findChildren<QPushButton*>())
            if (action->text()=="Open local calibration record in data viewer") action->click();
        require(opened==root.filePath("calibration_evidence/"+waveRun+".jsonl"), "refusal keeps the companion journal action");
        delete contents->window();
        table->selectRow(row);

        // Reproduce a row from a list-only SkyCore release.
        const QString run = QUuid::createUuid().toString(QUuid::WithoutBraces);
        file("calibration_evidence/"+run+".jsonl");
        auto legacy = item("calibration_evidence",run+".adc.dat");
        legacy.insert("size_bytes",123);
        table->item(row,0)->setData(Qt::UserRole,legacy);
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
    auto dliaPage = call(DeviceOperation::InspectStorage,page)["samples"].toArray();
    require(dliaPage.size()==512 && dliaPage[0]==-725 && dliaPage[1].isNull() && dliaPage[2]==339,
            "DLIA IQ samples preserve their signs and gap");
    page["name"]=waveRun+".adc.dat";
    const auto adcPage=call(DeviceOperation::InspectStorage,page)["samples"].toArray();
    require(adcPage.size()==512 && adcPage.first()==0 && adcPage.last().isNull(),"bounded ADC page preserves missing samples");
    page["first"]=9984;
    require(call(DeviceOperation::InspectStorage,page)["samples"].toArray().size()==16,"short last ADC page");
    page["first"]=10000;
    require(!call(DeviceOperation::InspectStorage,page)["ok"].toBool(),"out of range sample refused");
    auto result=call(DeviceOperation::DeleteStorage,{{"items",QJsonArray{item("sessions",locked),item("sessions","old"),item("calibration_evidence","raw"),item("sessions","unmanaged")}}});
    require(result["failed"].toArray().size()==2 && result["deleted"].toArray().size()==2 && root.exists("unmanaged/precious") && root.exists(locked),"sky deletion boundaries");
    require(sky.stopRecording(&error),qPrintable(error));
    return 0;
}
