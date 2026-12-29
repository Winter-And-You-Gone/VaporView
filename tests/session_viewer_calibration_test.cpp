#include "IndependentCalibrationFixture.h"
#include "RemoteWaveTestPeer.h"
#include "ground/session/RemoteCalibrationWaveform.h"
#include "test_settings_sandbox.h"
#include "test_ui_helpers.h"
#include "ground/session/CalibrationViewerControls.h"
#include "ground/session/SessionViewerWidgets.h"
#include "ground/session/SessionViewerWindow.h"
#include "shared/session/CalibrationWaves.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/theme/AppTheme.h"

#include "ground/devices/RemoteSkyController.h"
#include <QTcpServer>
#include <QLineEdit>
#include <QApplication>
#include <QComboBox>
#include <QFileDialog>
#include <QLabel>
#include <QSlider>
#include <QtEndian>
#include <QMenu>
#include <QPushButton>
#include <QTableView>
#include <QTimer>

using namespace IndependentCalibrationTest;
using namespace VaporView::Ground::SessionUi;

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    Rig rig;
    auto project = rig.complete().project;
    // Two different raw frames in one stage, including signed IQ and a gap.
    auto& rows = project.stages[0].samples[1368];
    const auto dir = rig.root.filePath("calibrations/evidence");
    const auto run = calibrationUuid();
    QString error;
    Session::CalibrationWaves writer;
    check(writer.open(dir, run, error), qPrintable(error));
    auto stream = cycle(1368, 5, rows[1].feature.cycleId);
    stream.format = 2;
    stream.dliaPoints[1].q2 = -725;
    FpgaWave::CompletedStream adc;
    adc.source=0x20; adc.message=0x1000; adc.rate=1000; adc.totalPoints=3; adc.adcBits=24;
    adc.cycleId=stream.cycleId; adc.complete=true; adc.fragmentFirstPoints={0}; adc.fragmentPointCounts={3};
    for (qint32 value : {37,92,12}) {
        char bytes[4];
        qToLittleEndian(value,bytes);
        adc.pointBytes.append(bytes,4);
    }
    check(writer.appendAdc(rows[1].feature.hostTimeUs,adc,error),"write aligned ADC fixture");
    rows[1].environment.temperatureC=19.5;
    rows[1].environment.snapshotTimeUs=rows[1].feature.hostTimeUs;
    rows[1].environment.source="probe";
    rows[1].setSensorReadings({{"probe",QJsonObject{{"humidity_percent",64.5},{"pressure_pa",100320}}}});
    rows[1].rawWave = writer.append(rows[1].feature.hostTimeUs, stream, error);
    check(!rows[1].rawWave.isEmpty(), qPrintable(error));
    auto partial = cycle(1368, 7, rows[2].feature.cycleId);
    partial.dliaPoints.removeAt(1);
    partial.fragmentFirstPoints = {0, 2};
    partial.fragmentPointCounts = {1, 1};
    partial.partial = true;
    partial.complete = false;
    rows[2].rawWave = writer.append(rows[2].feature.hostTimeUs, partial, error);
    rows[3].rawWave = {};
    auto& mismatched = project.stages[1].samples[1368][0];
    auto wrongCycle = cycle(1368, 20, mismatched.feature.cycleId + 1);
    mismatched.rawWave = writer.append(mismatched.feature.hostTimeUs, wrongCycle, error);
    writer.close();
    CalibrationFile file;
    CalibrationFileStore store(rig.root.path());
    check(store.generate(project, "viewer", file, &error), qPrintable(error));
    SessionViewerWindow viewer;
    viewer.setEnglish(true);
    viewer.resize(1280, 800);
    viewer.show();
    viewer.findChild<QPushButton *>("sessionViewerOpenButton")->click();
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    check(menu && menu->actions().size() == 2, "open menu offers Session and calibration");
    QTimer choose;
    QObject::connect(&choose, &QTimer::timeout, [&] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        choose.stop();
        dialog->selectFile(file.filename);
        QMetaObject::invokeMethod(dialog, "accept");
    });
    choose.start(10);
    menu->actions().last()->trigger();
    check(VaporViewTest::processEventsUntil(5000, [&] { return viewer.findChild<QComboBox *>("calibrationViewerStage"); }),
          "open .vcal through the file chooser");
    auto *cycles = viewer.findChild<QTableView *>("sessionViewerCsvTable");
    auto *component = viewer.findChild<QComboBox *>("calibrationViewerComponent");
    auto *wave = viewer.findChild<QComboBox *>("calibrationViewerWavelength");
    auto *stage = viewer.findChild<QComboBox *>("calibrationViewerStage");
    auto *status = viewer.findChild<QLabel *>("calibrationViewerCycleStatus");
    auto *plot = viewer.findChild<QWidget *>("sessionViewerSecondaryWavePlot");
    auto *page = static_cast<CalibrationViewerControls *>(component->parentWidget());
    check(wave && wave->count() == 1 && wave->findData(816) < 0 && wave->currentData().toInt() == 1368, "only in-situ calibration is selectable");
    auto expectStatus = [&](const QString& value) {
        const bool matched = VaporViewTest::processEventsUntil(5000,[&]{return status->text().contains(value);});
        check(matched,qPrintable(QString("Expected %1, got %2").arg(value,status->text())));
    };
    auto expectPlot = [&](const QVector<float>& values) {
        std::unique_ptr<SessionWavePlotWidget> expected(createSessionWavePlotWidget(plot->parentWidget()));
        expected->resize(plot->size());
        expected->setEnglish(true);
        expected->setSeriesColor(component->currentText() == "I2 & Q2" ? AppThemeColor::PlotSeriesWaveQ2 : AppThemeColor::PlotSeriesWaveOrange);
        expected->setSamples(values);
        check(plot->grab().toImage() == expected->grab().toImage(), "rendered plot matches the expected raw samples");
    };
    expectStatus("range 4 … 8");
    expectPlot({4, 8, 8});
    cycles->selectRow(1);
    expectStatus("range 5 … 10");
    expectPlot({5, 10, 10});
    auto *slider = viewer.findChild<QSlider*>("sessionViewerFrameSlider");
    auto *adcPlot = viewer.findChild<QWidget*>("sessionViewerAdcPlot");
    check(adcPlot->isVisible() && slider->value()==2 && cycles->model()->columnCount()==7 &&
          cycles->model()->index(1,4).data().toString()=="19.5" && cycles->model()->index(1,5).data().toString()=="64.5" &&
          cycles->model()->index(1,6).data().toString()=="1003.2","cycle table aligns ADC, slider and three environment values");
    auto* primaryStride = viewer.findChild<QComboBox*>("calibrationPrimaryDownsample");
    primaryStride->setCurrentIndex(primaryStride->findData(2));
    bool fullAdc = false, reducedPrimary = false, fullSecondary = false;
    for (auto* label : viewer.findChildren<QLabel*>()) {
        fullAdc |= label->text().contains("ADC Waveform · 3/3");
        reducedPrimary |= label->text().contains("DLIA · H1 · 2/3");
        fullSecondary |= label->text().contains("DLIA · H2 · 3/3");
    }
    check(fullAdc && reducedPrimary && fullSecondary, "local precision changes only the selected full-cycle trace");
    primaryStride->setCurrentIndex(0);
    slider->setValue(3);
    check(cycles->currentIndex().row()==2,"slider selects matching table row");
    slider->setValue(2);
    expectStatus("range 5 … 10");
    component->setCurrentIndex(component->findText("I2 & Q2"));
    expectStatus("range -725 … 0");
    expectPlot({0, -725, 0});
    cycles->selectRow(2);
    expectStatus("2/3 points");
    expectPlot({7, std::numeric_limits<float>::quiet_NaN(), 14});
    cycles->selectRow(3);
    expectStatus("Only the peak");
    expectPlot({});
    stage->setCurrentIndex(1);
    expectStatus("verification failed");
    expectPlot({});
    stage->setCurrentIndex(0);
    expectStatus("range 4 … 8");
    expectPlot({4, 8, 8});

    const auto moved = rig.root.filePath("archive");
    check(QDir().rename(dir, moved), "move external evidence");
    cycles->selectRow(1);
    expectStatus("verification failed");
    expectPlot({});
    page->setEvidenceDirectory(moved);
    expectStatus("range 5 … 10");
    auto rawPath = QDir(moved).filePath(run + ".waves");
    auto bytes = read(rawPath);
    const int frameEnd = rows[2].rawWave["offset"].toString().toInt() + rows[2].rawWave["size"].toInt();
    bytes[frameEnd - 1] ^= 1;
    write(rawPath, bytes);
    cycles->selectRow(2);
    expectStatus("verification failed");
    expectPlot({});
    cycles->selectRow(2);
    cycles->selectRow(0);
    cycles->selectRow(1);
    expectStatus("range 5 … 10");
    expectPlot({5, 10, 10});
    auto manual = CalibrationProject::fromManualFormula("manual", 1368, "CL = 3R + 2", &error);
    check(store.generate(manual, "manual", file, &error), qPrintable(error));
    check(viewer.openSessionPath(file.filename), "open manual calibration");
    check(viewer.findChild<QTableView *>("sessionViewerCsvTable")->model()->rowCount() == 0 &&
          viewer.findChild<QLabel *>("calibrationViewerCycleStatus")->text().contains("No acquired cycles"),
          "manual files have no synthetic cycles");
    check(store.saveDraft(project,&error), qPrintable(error));
    check(viewer.openSessionPath(store.draftPath(project.id)), "open draft with acquired cycles");
    auto expectTrend = [&](const QVector<PeakRecord>& records, int current) {
        auto* trend = viewer.findChild<QWidget*>("sessionViewerPeakPlot");
        check(trend && trend->isVisible(), "peak trend is visible");
        std::unique_ptr<SessionPeakPlotWidget> expected(createSessionPeakPlotWidget(trend->parentWidget()));
        expected->resize(trend->size());
        expected->setEnglish(true);
        expected->setPlotMode(SessionPeakPlotWidget::PlotMode::Scatter);
        QVector<float> peaks;
        QVector<quint64> timestamps;
        for (const auto& record : records) {
            peaks.append(record.feature.peak);
            timestamps.append(record.feature.hostTimeUs);
        }
        expected->setPeakValues(peaks,timestamps);
        expected->setCurrentFrame(current);
        check(trend->grab().toImage()==expected->grab().toImage(),"peak trend displays recorded peaks, times and selected cycle");
    };
    wave = viewer.findChild<QComboBox*>("calibrationViewerWavelength");
    check(wave && wave->currentData().toInt() == 1368, "draft retains in-situ wavelength");
    cycles = viewer.findChild<QTableView*>("sessionViewerCsvTable");
    cycles->selectRow(3);
    expectTrend(rows,3);
    check(VaporViewTest::processEventsUntil(3000,[&] {
        return viewer.findChild<QLabel*>("calibrationViewerCycleStatus")->text().contains("Only the peak");
    }), "peak-only draft row confirms missing waveform after reading");
    const auto journal = QDir(moved).filePath(run + ".jsonl");
    auto jsonLine = [](QJsonObject object){return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';};
    write(journal,jsonLine({{"event","begin"},{"run",run},{"task",project.id},{"wavelength_nm",1368},{"concentration",5}}) +
          jsonLine({{"event","sensor"},{"source","probe"},{"reading",QJsonObject{{"humidity_percent",63.25},{"pressure_pa",100310}}}}) +
          jsonLine({{"event","environment"},{"reading",rows[1].environment.toJson()}}) +
          jsonLine({{"event","cycle"},{"feature",rows[1].feature.toJson()},{"raw_wave",rows[1].rawWave}}));
    for (const auto& path : {journal,rawPath}) {
        check(viewer.openSessionPath(path), "open evidence and companion files");
        check(viewer.findChild<QTableView *>("sessionViewerCsvTable")->model()->rowCount()==1,"journal cycle is displayed");
        expectTrend({rows[1]},0);
        auto *model = viewer.findChild<QTableView*>("sessionViewerCsvTable")->model();
        check(model->index(0,5).data().toString()=="63.25" && model->index(0,6).data().toString()=="1003.1","journal sensor events follow the acquired cycle");
        check(VaporViewTest::processEventsUntil(5000,[&]{
            return viewer.findChild<QLabel *>("calibrationViewerCycleStatus")->text().contains("range 5 … 10");
        }),"journal resolves companion waveform");
    }
    check(QFile::rename(journal,journal+".held"),"temporarily separate standalone wave");
    check(viewer.openSessionPath(rawPath) &&
        viewer.findChild<QTableView*>("sessionViewerCsvTable")->model()->rowCount()>0,"index standalone waves into native table");
    const auto legacy = QDir(moved).filePath(calibrationUuid()+".adc.dat");
    QFile legacyFile(legacy);
    SessionRawDat::RawRecordHeader legacyHeader;
    legacyHeader.sourceId=SessionRawDat::kSourceWaveform;
    legacyHeader.recordType=SessionRawDat::kRecordTypeAdc;
    legacyHeader.hostTimestampUs=rows[1].feature.hostTimeUs;
    check(legacyFile.open(QIODevice::WriteOnly) &&
          SessionRawDat::writeFileHeader(legacyFile,SessionRawDat::kSourceWaveform,&error) &&
          SessionRawDat::writeRecord(legacyFile,legacyHeader,Session::encodeAdc(adc,1),&error),"prepare legacy standalone frame");
    legacyFile.close();
    check(viewer.openSessionPath(legacy) && VaporViewTest::processEventsUntil(5000,[&]{
        return adcPlot->isVisible() && viewer.findChild<QTableView*>("sessionViewerCsvTable")->model()->rowCount()==1;
    }),"open standalone legacy ADC on native layout");
    write(rig.root.filePath("session.json"), R"({"session_name":"calibration viewer fixture"})");
    check(viewer.openSessionPath(rig.root.path()), "load a local Session before remote viewing");
    const QStringList localSections{"sessionDataExport", "sessionCalibrationHistory", "sessionViewerFrameSlider",
        "sessionViewerFrameNumberSpin", "sessionViewerFrameInfoLabel", "sessionViewerPlotModeSwitch",
        "sessionViewerPeakPlot", "sessionViewerTemperaturePlot", "sessionViewerHumidityPlot",
        "sessionViewerPressurePlot", "sessionViewerCsvTable", "sessionPpkSummaryStatus", "sessionPpkSummarySource",
        "sessionChannelDetails", "sessionSelectedWaveStats", "sessionFpgaWaveformChoice"};
    QList<bool> visibility;
    for (const auto& name : localSections) visibility.append(viewer.findChild<QWidget*>(name)->isVisible());
    QSettings settings("VaporViewImprove","SessionViewer");
    const auto lastLocal = settings.value("last_session_directory");
    VaporViewTest::RemoteWaveTestPeer peer;
    check(peer.listen(QHostAddress::LocalHost), "listen for remote waveform requests");
    {
        Ground::Devices::RemoteSkyController remote;
        check(remote.openTcp("127.0.0.1", peer.serverPort()), "connect to telemetry peer");
        check(QFile::rename(journal+".held",journal),"restore journal for linked remote viewing");
        write(journal, read(journal) + jsonLine({{"event","cycle"},{"feature",rows[2].feature.toJson()}}));
        check(viewer.openRemoteCalibrationWaveform(&remote,run+".waves",{{"local_evidence_path",journal}}),
              "open remote evidence with matching local journal");
        auto target = qint64(rows[1].feature.cycleId);
        auto replyComponent = [&](int expectedRequests,const QString& name,QJsonArray samples,QStringList channels) {
            check(VaporViewTest::processEventsUntil(3000,[&]{return peer.requests==expectedRequests;}),"receive linked page request");
            check(peer.args["wave_cycle"]==target && peer.args["component"]==name,"linked request uses exact local cycle");
            peer.reply(samples,samples.size(),{{"has_adc",true},{"has_dlia",true},{"cycle",target},
                       {"stride",peer.args["stride"]},{"original_points",samples.size()*peer.args["stride"].toInt(1)},
                       {"channels",QJsonArray::fromStringList(channels)},{"component",name}});
        };
        replyComponent(1,"ADC",{37,92,12},{"ADC"});
        replyComponent(2,"H1",{1,2,3},{"H1","H2"});
        replyComponent(3,"H2",{5,10,10},{"H1","H2"});
        check(VaporViewTest::processEventsUntil(3000,[&]{return
            viewer.findChild<QPushButton*>("sessionViewerReloadButton")->isEnabled() && adcPlot->isVisible();
        }) && viewer.findChild<QTableView*>("sessionViewerCsvTable")->isVisible() &&
              viewer.findChild<QWidget*>("sessionViewerPeakPlot")->isVisible() &&
              viewer.findChild<QWidget*>("sessionViewerHumidityPlot")->isVisible(),"linked evidence combines telemetry with local trends and table");
        QApplication::processEvents();
        auto* primaryPlot = viewer.findChild<QWidget*>("sessionViewerWaveformPlot");
        const QList<QWidget*> traces{adcPlot, primaryPlot, plot};
        auto images = [&] {
            QList<QImage> result;
            for (auto* trace : traces) result.append(trace->grab().toImage());
            return result;
        };
        auto* peak = viewer.findChild<QWidget*>("sessionViewerPeakPlot");
        auto* segments = viewer.findChild<QPushButton*>("remoteNextSegment")->parentWidget();
        const int peakY = peak->y();
        const auto previous = images();
        auto checkStable = [&] {
            for (auto* trace : traces) check(trace->isVisible(), "all three plots remain visible during cycle change");
            check(!segments->isVisible() && peak->y() == peakY && images() == previous,
                  "segment navigation, peak position and previous curves stay stable until all components arrive");
        };
        slider->setSliderDown(true);
        slider->setSliderPosition(2);
        check(cycles->currentIndex().row()==1 && slider->value()==2 && peer.requests<=4, "drag previews row immediately");
        checkStable();
        slider->setSliderDown(false);
        target = rows[2].feature.cycleId;
        for (int i=0; i<3; ++i) {
            check(VaporViewTest::processEventsUntil(3000,[&]{return peer.requests==4+i;}),"wait for staged waveform request");
            checkStable();
            const QString name = QStringList{"ADC","H1","H2"}.at(i);
            replyComponent(4+i,name,{10,2,1},i==0 ? QStringList{"ADC"} : QStringList{"H1","H2"});
        }
        check(VaporViewTest::processEventsUntil(3000,[&]{return viewer.findChild<QPushButton*>("sessionViewerReloadButton")->isEnabled();}),
              "complete staged cycle");
        const auto updated = images();
        for (int i=0; i<traces.size(); ++i) check(updated[i]!=previous[i], "each trace shows the new cycle");
        check(peak->y()==peakY && !segments->isVisible(), "committed cycle preserves geometry");
        bool combinedType = false;
        for (auto* label : viewer.findChildren<QLabel*>()) combinedType |= label->isVisible() && label->text()=="ADC + DLIA";
        check(combinedType, "overview identifies combined waveform");
        check(viewer.openSessionPath(rig.root.path()),"return to normal Session after linked remote viewing");
        QApplication::processEvents();
        const int beforeLegacy = peer.requests;
        check(viewer.openRemoteCalibrationWaveform(&remote, "test.waves"), "replace local Session with a remote waveform");
        auto *remoteStatus = viewer.findChild<QLabel*>("sessionViewerStatusLabel");
        auto *reload = viewer.findChild<QPushButton*>("sessionViewerReloadButton");
        auto *remotePlot = viewer.findChild<QWidget*>("sessionViewerWaveformPlot");
        auto *remotePath = viewer.findChild<QLineEdit*>("sessionViewerSessionPath");
        check(remoteStatus->text().contains("Reading"), "remote load is inline");
        check(VaporViewTest::processEventsUntil(3000, [&]{return peer.requests == beforeLegacy + 1;}), "first waveform requested");
        peer.reply({16777216,16777217}, 64);
        check(VaporViewTest::processEventsUntil(3000, [&]{return reload->isEnabled();}), "receive adjacent int32 counts");
        QApplication::processEvents();
        QImage image(remotePlot->size(), QImage::Format_RGB32);
        remotePlot->render(&image);
        const auto series = appThemeColor(AppThemeColor::PlotSeriesWaveBlue, isDarkThemeEnabled());
        int top = image.height(), bottom = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = image.width()/4; x < 3*image.width()/4; ++x) {
                const auto pixel = image.pixelColor(x,y);
                if (std::abs(pixel.red()-series.red()) < 18 && std::abs(pixel.green()-series.green()) < 18 &&
                    std::abs(pixel.blue()-series.blue()) < 18) {
                    top = std::min(top, y);
                    bottom = std::max(bottom, y);
                }
            }
        check(bottom-top > image.height()/3 && viewer.findChild<QLabel*>("remoteWaveStatistics")->text().contains("vpp=1"),
              "int32 counts above float precision render a sloping line with Vpp one");
        QTemporaryDir invalid;
        const auto orphan = invalid.filePath("missing.waves");
        const auto corrupt = invalid.filePath("invalid.vcal");
        write(orphan, "raw");
        write(corrupt, "{}");
        for (const QString& bad : {invalid.path(), orphan, corrupt}) {
            check(!viewer.openSessionPath(bad), qPrintable("invalid local target rejected: " + bad));
            check(remotePath->text() == "sky://calibration_evidence/test.waves" && reload->isEnabled() &&
                  remoteStatus->text().contains("connected") && viewer.findChild<QPushButton*>("remoteNextSegment")->isEnabled(),
                  "invalid local selection retains the remote page and navigation");
        }
        check(settings.value("last_session_directory") == lastLocal && lastLocal == rig.root.path(),
              "remote viewing never overwrites the last local Session");
        remote.close();
        check(VaporViewTest::processEventsUntil(3000, [&]{return remoteStatus->text().contains("disconnected");}) &&
              viewer.isVisible() && !reload->isEnabled(), "disconnect while viewing retains the remote file");
    }
    check(viewer.openSessionPath(rig.root.path()), "switch back to Session directories");
    for (int i = 0; i < localSections.size(); ++i)
        check(viewer.findChild<QWidget*>(localSections[i])->isVisible() == visibility[i], qPrintable(localSections[i]));
    check(!viewer.findChild<QWidget *>("sessionViewerSecondaryWavePlot")->isVisible(), "calibration is cleared when opening a Session");
    {
        VaporViewTest::RemoteWaveTestPeer windowPeer;
        check(windowPeer.listen(QHostAddress::LocalHost),"listen for prefetch");
        Ground::Devices::RemoteSkyController remote;
        check(remote.openTcp("127.0.0.1",windowPeer.serverPort()),"connect for prefetch");
        RemoteCalibrationWaveform wave(&remote,"window.waves");
        QVector<qint64> ids;
        for (int i=0; i<70; ++i) ids << 100+i;
        wave.setCycleList(ids);
        wave.selectCycle(135,35);
        int requests = 0;
        auto awaitRequest = [&] {
            ++requests;
            check(VaporViewTest::processEventsUntil(3000,[&]{return windowPeer.requests==requests;}),"receive window request");
            return windowPeer.args["wave_cycle"].toInteger();
        };
        auto reply = [&](qint64 cycle) {
            windowPeer.reply({cycle},1,{{"has_adc",true},{"has_dlia",false},{"cycle",cycle},
                {"stride",10},{"original_points",10},{"channels",QJsonArray{"ADC"}}});
        };
        QSet<qint64> fetched;
        for (int i=0; i<50; ++i) {
            const auto cycle = awaitRequest();
            check(cycle>=111 && cycle<=160 && !fetched.contains(cycle),"50-cycle prefetch bounds");
            if (i) check(wave.state()==RemoteCalibrationWaveform::State::Connected,"silent prefetch keeps foreground available");
            fetched.insert(cycle);
            reply(cycle);
        }
        check(VaporViewTest::processEventsUntil(3000,[&]{return wave.cachedFrames()==50;}),"complete window");
        wave.selectCycle(136,36);
        check(windowPeer.requests==50 && wave.page().cycle==136 && wave.state()==RemoteCalibrationWaveform::State::Connected,
              "cached frame commits synchronously");
        const auto inFlight = awaitRequest();
        check(inFlight==161,"window advances one frame");
        wave.selectCycle(102,2);
        reply(inFlight);
        check(awaitRequest()==102,"new foreground preempts after one packet");
        reply(102);
        check(awaitRequest()==103 && wave.page().cycle==102,"resume prefetch around new position");
    }
    return 0;
}
