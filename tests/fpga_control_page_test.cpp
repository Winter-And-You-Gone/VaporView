#include "test_settings_sandbox.h"
#include "plot_axis_checks.h"
#include "shared/theme/PlotAxis.h"
#include "FpgaDeviceController.h"
#include "FpgaExtensions.h"
#include "FpgaVlp1.h"
#include "FpgaHarmonics.h"
#include <QtEndian>
#include <QElapsedTimer>
#include <QThread>
#include "ground/widgets/FpgaControlPage.h"
#include "shared/config/ApplicationConfig.h"
#include "shared/theme/AppTheme.h"
#include <QApplication>
#include <QBoxLayout>
#include <QStyleFactory>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QLabel>
#include <QKeyEvent>
#include <QMessageBox>
#include <QTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSemaphore>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTabBar>
#include <QVariantAnimation>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <limits>

namespace {
void require(bool value, const char *message) {
    if (!value) { std::fprintf(stderr,"FAIL: %s\n",message); std::exit(1); }
}
void motorQueuedCancellation()
{
    FpgaControlPage page;page.setUiTestState(true);
    const auto wait=[](const std::function<bool()>& done,const char* message) {
        QElapsedTimer timer;timer.start();
        while(!done() && timer.elapsed()<4000) {QCoreApplication::processEvents();QThread::msleep(1);}
        require(done(),message);
    };
    page.simulateOperation({{"op","connect"}});
    wait([&]{return page.uiTestReady()&&!page.uiTestBusy();},"queued cancellation fixture connects its isolated protocol simulator");
    auto* controller=page.uiTestController();auto* progress=page.findChild<QLabel*>("fpgaMotorProgress");
    int movesSent=0;
    QObject::connect(controller,&VaporView::Ground::Devices::FpgaDeviceController::rawCommand,&page,
        [&](quint64,const QByteArray& bytes) {
            VaporView::FpgaVlp1::StreamParser parser;
            for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),size_t(bytes.size())))
                if(frame.header.message==12 && frame.header.source==0x47 && frame.payload.size()>=4
                    && qFromLittleEndian<quint32>(frame.payload.data())==1)++movesSent;
        },Qt::QueuedConnection);
    const QJsonObject move{{"op","motor"},{"action",1},{"value",40}};
    const QJsonObject stop{{"op","motor"},{"action",2},{"value",0}};
    for(bool cancelWithStop:{false,true}) {
        QSemaphore entered,released;
        QMetaObject::invokeMethod(controller,[&] {entered.release();released.acquire();},Qt::QueuedConnection);
        require(entered.tryAcquire(1,1000),"simulated USB worker is held before the unsent MOVE");
        page.simulateOperation(move);
        require(progress->text().contains(QStringLiteral("等待指令结果")),"queued MOVE enters the pending UI state");
        if(cancelWithStop)page.simulateOperation(stop);
        else page.cancelPendingUiTestOperations();
        released.release();
        if(cancelWithStop) {
            wait([&]{return !page.uiTestBusy()&&progress->text().contains(QStringLiteral("已停止"));},
                "new STOP finishes without an older cancelled MOVE overwriting its result");
        } else {
            wait([&]{return progress->text().contains(QStringLiteral("执行结果未确认"));},
                "cancelled unsent MOVE receives a terminal result instead of remaining pending forever");
            page.simulateOperation(stop);
            wait([&]{return !page.uiTestBusy()&&progress->text().contains(QStringLiteral("已停止"));},
                "explicit STOP restores controls after a cancelled pending MOVE");
        }
        require(movesSent==0,"cancelled unsent MOVEs never reach the FPGA transport");
    }
    page.setUiTestState(false);
}
void motorMotionGuard() {
    FpgaControlPage page;page.setConnectionState(true,false);
    QMap<quint32,quint32> values{{0x6700,0x00470200},{0x6708,0x63},{0x673c,0x21},{0x6734,10},{0x6714,1000},{0x6728,0},{0x670c,0}};
    page.setHardwareValues(values);
    auto *run=page.findChild<QPushButton*>("fpgaMotorRun"),*stop=page.findChild<QPushButton*>("fpgaMotorStop"),*disable=page.findChild<QPushButton*>("fpgaMotorDisable");
    auto *steps=page.findChild<QDoubleSpinBox*>("fpgaMotorSteps"),*frequency=page.findChild<QDoubleSpinBox*>("fpgaMotorFrequency");
    auto *progress=page.findChild<QLabel*>("fpgaMotorProgress");
    QVector<QJsonObject> requests;int heartbeats=0;
    QObject::connect(&page,&FpgaControlPage::operationRequested,&page,[&](const QJsonObject& request){requests.append(request);});
    QObject::connect(&page,&FpgaControlPage::motorHeartbeatRequested,&page,[&]{++heartbeats;});
    const auto processFor=[](int ms) {QElapsedTimer clock;clock.start();while(clock.elapsed()<ms){QCoreApplication::processEvents();QThread::msleep(1);}};
    const auto event=[](quint32 id,quint64 tick) {return QJsonObject{{"1300",QJsonObject{{"message",0x1300},{"source",0x47},{"tick",QString::number(tick)},{"words",QJsonArray{double(id),0,0,0,0,0,0}}}}};};
    const auto idle=[&](quint32 id) {values[0x6734]=id;values[0x6708]=0x63;values[0x673c]=0x21;values[0x6728]=0;page.setHardwareValues(values);};
    const auto moving=[&](quint32 id) {values[0x6734]=id;values[0x6708]=0x69;values[0x673c]=0x23;values[0x6728]=50;page.setHardwareValues(values);};
    page.setManagementState(event(10,100));frequency->setValue(20);steps->setValue(1000);
    page.findChild<QPushButton*>("fpgaMotorEnable")->click();page.setConnectionState(true,false);
    run->click();run->click();const auto first=requests.last();
    require(requests.size()==2&&progress->text().contains("1.0 s"),"MOVE locks immediately and estimates from actual frequency rather than an unapplied edit");
    page.setConnectionState(true,false);idle(10);page.setManagementState(event(10,100));
    require(!run->isEnabled()&&!steps->isEnabled()&&!frequency->isEnabled(),"command completion and cached idle/event cannot unlock an unconfirmed move");
    for(const char *name:{"fpgaMotorRun","fpgaMotorEnable","fpgaMotorConfigure","fpgaMotorZero"})page.findChild<QPushButton*>(QString::fromLatin1(name))->click();
    require(requests.size()==2&&stop->isEnabled()&&disable->isEnabled(),"movement blocks repeated motor commands while keeping both safety actions available");
    auto *module=page.findChild<QComboBox*>("fpgaMaintenanceModule");module->setCurrentIndex(module->findData(0x47));
    page.findChild<QPushButton*>("fpgaModuleReset")->click();
    require(requests.size()==2&&!page.findChild<QPushButton*>("fpgaModuleClearErrors")->isEnabled(),"maintenance cannot bypass the motor movement guard");
    module->setCurrentIndex(module->findData(0x40));
    require(page.findChild<QPushButton*>("fpgaModuleReset")->isEnabled(),"movement does not lock maintenance for other modules");
    page.finishMotorOperation(first,true);const auto initialProgress=progress->text();const int beforeHeartbeats=heartbeats;
    processFor(350);
    require(progress->text()!=initialProgress&&requests.size()==2&&heartbeats>beforeHeartbeats,"local estimated progress advances without querying or sending new operations, while heartbeats continue");
    page.setLanguage(true);require(progress->text().contains("Estimated")&&!run->isEnabled(),"language change preserves the active movement and translates its estimate");
    moving(11);processFor(850);
    require(progress->text().contains("waiting for completion")&&!run->isEnabled(),"zero estimated time cannot confirm completion or permit a second move");
    idle(10);require(!run->isEnabled(),"a stale pre-move idle snapshot cannot complete the current motion");
    idle(11);require(run->isEnabled()&&progress->text().contains("Device confirmed"),"matching new motion id and idle readback confirm the move");

    steps->setValue(-100);run->click();const auto rejected=requests.last();page.setConnectionState(true,false);
    page.finishMotorOperation({{"op","motor"},{"action",3},{"value",0}},true);
    require(!run->isEnabled(),"an unrelated operation result cannot finish the pending move");
    page.finishMotorOperation(rejected,false);page.setLanguage(false);page.setLanguage(true);
    require(progress->text().contains("unconfirmed")&&!run->isEnabled(),"failure and language rerender retain the uncertain execution guard");
    idle(11);require(!run->isEnabled()&&progress->text().contains("unconfirmed"),"cached idle with the old motion id cannot release an uncertain failed command");
    stop->click();page.finishMotorOperation(requests.last(),true);page.setConnectionState(true,false);
    require(run->isEnabled()&&progress->text().contains("Stopped"),"explicit confirmed STOP restores control after an uncertain failed MOVE");
    run->click();const auto shortMove=requests.last();page.setConnectionState(true,false);
    page.setManagementState(event(10,100));require(!run->isEnabled(),"cached old completion cannot finish a newer move");
    page.setManagementState(event(12,300));require(!run->isEnabled(),"a short move completion arriving before its command result remains pending");
    page.finishMotorOperation(shortMove,true);require(run->isEnabled(),"matching fresh completion evidence is retained until command success");

    idle(12);steps->setValue(1000);run->click();page.finishMotorOperation(requests.last(),true);page.setConnectionState(true,false);moving(13);
    stop->click();const auto failedStop=requests.last();page.finishMotorOperation(failedStop,false);page.setConnectionState(true,false);
    require(!run->isEnabled()&&progress->text().contains("unconfirmed"),"failed STOP does not claim motion has completed");
    stop->click();page.finishMotorOperation(requests.last(),true);page.setConnectionState(true,false);
    require(progress->text().contains("moving")&&!run->isEnabled(),"a confirmed STOP cannot override hardware that still reports busy");
    idle(13);require(progress->text().contains("Stopped")&&run->isEnabled(),"STOP is distinct from pulse completion and releases the movement guard after idle");
    const int holdingHeartbeats=heartbeats;processFor(250);require(heartbeats>holdingHeartbeats,"STOP retains the existing owner's holding heartbeat");
    run->click();page.finishMotorOperation(requests.last(),true);page.setConnectionState(true,false);
    disable->click();page.finishMotorOperation(requests.last(),true);page.setConnectionState(true,false);
    const int disabledHeartbeats=heartbeats;processFor(250);
    require(progress->text().contains("disabled")&&heartbeats==disabledHeartbeats,"Disable clears the estimate and ends heartbeat ownership");
    run->click();page.setConnectionState(false,false,"Not ready");
    require(progress->text().contains("unconfirmed")&&!run->isEnabled(),"loss of readiness stops the estimate without asserting a motion end");
    page.setTransportConnected(false);page.setConnectionState(true,false);idle(13);
    require(run->isEnabled()&&!progress->text().contains("Estimated"),"disconnect clears the old local estimate before a fresh connection");
    moving(14);require(progress->text().contains("progress is unknown")&&!run->isEnabled(),"pre-existing device motion is locked and never given an invented estimate");idle(14);
}
}
void motorPresets() {
    const std::array<const char *, 4> names{"fpgaMotorInFrequency", "fpgaMotorInSteps",
                                           "fpgaMotorOutFrequency", "fpgaMotorOutSteps"};
    const std::array<int, 4> defaults{200, 8000, 200, -8000};
    const std::array<int, 4> edited{1000, 10000, 800, -10000};
    {
        QWidget home;
        auto *layout = new QVBoxLayout(&home);
        FpgaControlPage page(nullptr, nullptr, layout);
        QJsonObject request;
        int requests = 0;
        QObject::connect(&page, &FpgaControlPage::operationRequested, &page, [&](const QJsonObject &value) {
            request = value;
            ++requests;
        });
        for (size_t i = 0; i < names.size(); ++i) {
            auto *input = page.findChild<QDoubleSpinBox *>(names[i]);
            require(input && input->value() == defaults[i], "both home presets start with their specified defaults");
        }
        page.setConnectionState(true, false);
        const auto expectMove = [&](const char *name, int frequency, int pulses) {
            auto *button = home.findChild<QPushButton *>(name);
            require(button && button->isEnabled(), "home preset available on a ready FPGA");
            button->click();
            require(request.value("op") == "motor" && request.value("frequency").toInt() == frequency &&
                    request.value("value").toInt() == pulses && request.value("action").toInt() == 1,
                    "home sends the independently configured frequency and signed pulse count");
            require(!home.findChild<QPushButton *>("fpgaMotorMoveIn")->isEnabled() &&
                    !home.findChild<QPushButton *>("fpgaMotorMoveOut")->isEnabled(), "pending preset locks both moves");
            auto *stop = home.findChild<QPushButton *>("fpgaMotorDisable");
            require(stop && stop->isEnabled(), "home retains explicit stop and disable during a pending move");
            stop->click();
            page.finishMotorOperation(request, true);
            page.setConnectionState(true, false);
        };
        expectMove("fpgaMotorMoveIn", defaults[0], defaults[1]);
        expectMove("fpgaMotorMoveOut", defaults[2], defaults[3]);
        for (size_t i = 0; i < names.size(); ++i)
            page.findChild<QDoubleSpinBox *>(names[i])->setValue(edited[i]);
        require(requests == 4, "editing a preset does not send an FPGA command");
        expectMove("fpgaMotorMoveIn", edited[0], edited[1]);
        expectMove("fpgaMotorMoveOut", edited[2], edited[3]);
        require(requests == 8, "each preset and stop sends exactly one request");
    }
    FpgaControlPage reopened;
    for (size_t i = 0; i < names.size(); ++i)
        require(reopened.findChild<QDoubleSpinBox *>(names[i])->value() == edited[i], "both presets survive reopening");
}

static VaporView::FpgaWave::CompletedStream triggerFrame(int peak, int spike, int width = 1)
{
    VaporView::FpgaWave::CompletedStream wave;
    wave.source = 0x30; wave.message = 0x1001; wave.format = 0; wave.bytesPerPoint = 8;
    wave.totalPoints = 100; wave.rate = 10000; wave.complete = true;
    for (int i = 0; i < 100; ++i) {
        const int distance = std::min(std::abs(i-peak), 100-std::abs(i-peak));
        const int lobe = peak < 0 ? 0 : std::max(0, 7-distance);
        const int noise = (i*17+peak*13+107)%11;
        const bool glitch = spike >= 0 && (i+100-spike)%100 < width;
        for (qint32 value : {1000 + lobe*40, glitch ? 5000 : 100 + lobe*100 + noise}) {
            const auto word = qToLittleEndian(value);
            wave.pointBytes.append(reinterpret_cast<const char *>(&word), 4);
        }
    }
    return wave;
}

static void testTriggerStability(bool benchmark)
{
    FpgaControlPage page;
    page.setLanguage(true);
    page.setConnectionState(true,false);
    auto *trigger = page.findChild<QCheckBox *>("fpgaWaveformTrigger");
    auto *label = page.findChild<QLabel *>("fpgaWaveSummary48");
    QVector<QVector<double>> display;
    QObject::connect(&page,&FpgaControlPage::waveformDisplayUpdated,&page,
        [&](quint16, const QVector<QVector<double>> &samples) { display = samples; });
    if (benchmark) {
        QVector<VaporView::FpgaWave::CompletedStream> frames;
        for (int i=0; i<100; ++i) frames.append(triggerFrame(i,(i+41)%100,1+i%2));
        for (bool enabled : {false,true}) {
            trigger->setChecked(enabled);
            QVector<qint64> times;
            qint64 sum=0;
            int hits=0;
            for (int i=-100; i<10000; ++i) {
                auto &frame=frames[(i+100)%100];
                frame.cycleId=i+100;
                QElapsedTimer timer;
                timer.start();
                page.updateWaveform(frame);
                const auto ns=timer.nsecsElapsed();
                if (i<0) continue;
                times.append(ns); sum+=ns;
                hits+=display[0][50]==1280 && display[1][91]==5000;
            }
            std::sort(times.begin(),times.end());
            std::printf("updateWaveform enabled=%d mean=%.2f us p99=%.2f us max=%.2f us centered=%d/10000\n",
                        int(enabled),sum/1e7,times[9899]/1e3,times.last()/1e3,hits);
        }
        return;
    }
    trigger->setChecked(true);
    for (int i=0; i<200; ++i) {
        const int peak=(i+95)%100;
        auto wave=triggerFrame(peak,(peak+41)%100,1+i%2);
        wave.cycleId=i+1;
        page.updateWaveform(wave);
        require(display[0][50]==1280 && display[1][91]==5000 && display[1][50]==800+(peak*30+107)%11,
                "track the wide peak through wraparound without filtering the displayed spikes");
    }
    // A taller competing lobe and a moving transient must not steal the existing lock.
    for (int i=0; i<50; ++i) {
        auto wave=triggerFrame(94,12+i%12,1+i%2);
        wave.cycleId=201+i;
        for (int j=-6; j<=6; ++j)
            qToLittleEndian<qint32>(100+(7-std::abs(j))*150,wave.pointBytes.data()+(45+j)*8+4);
        page.updateWaveform(wave);
        require(display[0][50]==1280 && display[1][1]==1150 && display[1][68+i%12]==5000,
                "a competing lobe and moving transient cannot steal a stable lock");
    }
    const auto previous=display;
    for (int i=0; i<3; ++i) {
        auto wave=triggerFrame(35,76);
        wave.cycleId=251+i;
        page.updateWaveform(wave);
        if (i==0) {
            page.setLanguage(false);
            page.setLanguage(true);
        }
        if (i<2) require(display==previous,"a remote candidate needs three confirmations");
        else require(display[0][50]==1280 && display[1][50]==800+(35*30+107)%11,
                     "reacquire a persistent phase jump");
    }
    page.updateWaveform(triggerFrame(-1,22));
    require(label->text().contains("showing previous sweep"),"hold on a spike-only cycle");
    QThread::msleep(510);
    page.updateWaveform(triggerFrame(-1,22,2));
    require(label->text().contains("Unlocked") && display[1][22]==5000,"loss of lock restores unshifted samples");
    page.updateWaveform(triggerFrame(0,58,2));
    require(display[0][50]==1280 && display[1][8]==5000,"relock on a broad peak spanning the scan boundary");
    trigger->setChecked(false);
    require(display[0][0]==1280 && display[1][58]==5000,"disabling alignment preserves the unfiltered scan");
}


int main(int argc,char **argv) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    const bool benchmark = app.arguments().contains("--trigger-benchmark");
    testTriggerStability(benchmark);
    if (benchmark) return 0;
#ifdef Q_OS_WIN
    auto *windowsStyle=QStyleFactory::create("windows11");
    require(windowsStyle,"Windows 11 style is available for font regression");
    QApplication::setStyle(windowsStyle);
#endif
    VaporView::installButtonFocusStyle();
    VaporView::setAppStyleSheet(VaporView::startupAppThemeStyleSheet(false));
    {
        auto settings = VaporView::applicationConfigSettings();
        VaporView::Ground::Devices::FpgaDeviceController controller;
        {
            FpgaControlPage page;
            page.bindLocalTec103Polling(&controller);
            QApplication::processEvents();
            auto *rate = page.findChild<QDoubleSpinBox *>("fpgaTec103PollHz");
            require(rate && rate->value() == 1.0 && controller.tec103PollIntervalMs() == 1000, "TEC103 defaults to 1 Hz");
            page.setConnectionState(true, false);
            require(rate->isEnabled(), "local TEC103 rate remains editable online");
            rate->setValue(5.0);
            require(controller.tec103PollIntervalMs() == 200, "5 Hz updates the local timer");
            rate->setValue(0.1);
            require(controller.tec103PollIntervalMs() == 10000, "0.1 Hz updates the local timer");
            rate->setValue(10.1);
            require(rate->maximum() == 10.0 && controller.tec103PollIntervalMs() == 100, "TEC103 is capped at 10 Hz");
            page.setUsbDiscoveryHost(true, true);
            require(!rate->isEnabled(), "SkyCore does not expose local polling edits");
        }
        controller.setTec103PollHz(1.0);
        FpgaControlPage restored;
        restored.bindLocalTec103Polling(&controller);
        QApplication::processEvents();
        require(controller.tec103PollIntervalMs() == 100, "saved 10 Hz polling rate applies on startup");
        settings.remove(QStringLiteral("Fpga/localTec103PollHz"));
    }
    {
        auto settings = VaporView::applicationConfigSettings();
        const auto key = QStringLiteral("Fpga/linkDacsOnStart");
        require(!settings.contains(key), "the DAC preference is initially absent");
        {
            FpgaControlPage page;
            auto *link = page.findChild<QCheckBox *>("fpgaLinkDacsOnStart");
            auto *start = page.findChild<QPushButton *>("fpgaAcquisitionStart");
            auto *raw = page.findChild<QPushButton *>("fpgaRawStart");
            require(link && link->isChecked() && page.linkDacsOnStart(), "missing DAC preference defaults to checked");
            require(!start->isEnabled(), "the checked preference leaves H1/H2 disabled offline");
            QList<QPair<bool, bool>> acquisitionRequests;
            int rawStarts = 0;
            int dacRequests = 0;
            QObject::connect(&page, &FpgaControlPage::acquisitionRequested, &page,
                             [&](bool enabled, bool enableDacs) { acquisitionRequests.append({enabled, enableDacs}); });
            QObject::connect(&page, &FpgaControlPage::rawRequested, &page,
                             [&](bool enabled) { rawStarts += enabled; });
            QObject::connect(&page, &FpgaControlPage::dacRequested, &page, [&] { ++dacRequests; });
            page.setConnectionState(true, false);
            page.setHardwareValues({{0x4004, 1}, {0x4104, 1}, {0x5004, 1}, {0x5104, 1}});
            require(raw->isEnabled(), "RAW start is available with H1/H2 running");
            raw->click();
            require(rawStarts == 1 && acquisitionRequests.empty() && dacRequests == 0,
                    "connection and RAW start issue no linked DAC request");
            page.setConnectionState(true, false);
            page.setHardwareValues({});
            start->click();
            require(acquisitionRequests == QList<QPair<bool, bool>>{{true, true}}, "explicit H1/H2 start links the DACs by default");
            link->setChecked(false);
            require(acquisitionRequests.size() == 1 && dacRequests == 0, "editing the preference issues no DAC request");
        }
        settings.sync();
        require(settings.contains(key) && !settings.value(key).toBool(), "unchecking saves false");
        {
            FpgaControlPage restored;
            require(!restored.linkDacsOnStart(), "the next page honors a saved false");
            bool unlinkedStart = false;
            QObject::connect(&restored, &FpgaControlPage::acquisitionRequested, &restored,
                             [&](bool enabled, bool enableDacs) { unlinkedStart = enabled && !enableDacs; });
            restored.setConnectionState(true, false);
            restored.findChild<QPushButton *>("fpgaAcquisitionStart")->click();
            require(unlinkedStart, "H1/H2 start honors a saved false");
        }
        settings.remove(key);
    }
    {
        FpgaControlPage page;
        for (const QString name : {"Sampling", "Common", "Wms", "Dlia", "Sensors", "Advanced"}) {
            require(page.findChild<QPushButton *>("fpgaSaveDefaults" + name), "page has a save-defaults action");
            auto *restore = page.findChild<QPushButton *>("fpgaRestoreDefaults" + name);
            require(restore && !restore->isEnabled(), "empty page preset cannot be restored");
        }
        page.findChild<QDoubleSpinBox *>("fpgaAdcRate")->setValue(12345);
        page.findChild<QPushButton *>("fpgaSaveDefaultsCommon")->click();
    }
    {
        FpgaControlPage page;
        auto *scan = page.findChild<QDoubleSpinBox *>("fpga0Scan");
        scan->setValue(7);
        page.findChild<QDoubleSpinBox *>("fpgaAdcRate")->setValue(54321);
        page.findChild<QPushButton *>("fpgaRestoreDefaultsCommon")->click();
        require(page.configuration().adcRateHz == 12345 && scan->value() == 7,
                "saved defaults survive page recreation and restore only that page");
    }
    {
        FpgaControlPage page;page.setConnectionState(true,false);
        QMap<quint32,quint32> actual{{0xa100,0x4e560101},{0xa104,0x10},{0xa108,1},
            {0x50f0,0x534f5301},{0x5024,0x80000006},{0x5064,6},{0x50ec,1800}};
        page.setHardwareValues(actual);
        auto* order=page.findChild<QDoubleSpinBox*>("fpga0SosOrder");
        require(order->value()==6,"cold connection uses device active order");
        order->setValue(7);page.setHardwareValues(actual);
        require(order->value()==7,"background poll preserves an unapplied edit");
        QString op;QObject::connect(&page,&FpgaControlPage::operationRequested,&page,[&](const QJsonObject& r){op=r.value("op").toString();});
        page.findChild<QPushButton*>("fpgaSaveDefaultsAdvanced")->click();require(op=="save_device_defaults","online defaults require device transaction");
        page.finishDeviceDefaults({{"ok",false}});
        auto *restore=page.findChild<QPushButton*>("fpgaRestoreDefaultsAdvanced");
        require(!restore->isEnabled(),"board NV support alone does not provide a local page preset");
        page.findChild<QPushButton*>("fpgaSaveDefaultsAdvanced")->click();
        page.finishDeviceDefaults({{"ok",true},{"verified",true}});
        require(restore->isEnabled(),"verified online save makes the page preset available");
        order->setValue(4);
        auto *rate=page.findChild<QDoubleSpinBox*>("fpgaTec103PollHz");
        rate->setValue(10);
        auto *scan=page.findChild<QDoubleSpinBox*>("fpga0Scan");
        scan->setValue(7);
        op.clear();
        int changes=0;
        QObject::connect(&page,&FpgaControlPage::configurationChanged,&page,[&]{++changes;});
        restore->click();
        page.setHardwareValues(actual);
        require(order->value()==7 && scan->value()==7 && rate->value()==10 && op.isEmpty() && changes==0,
            "online restore edits only this page, preserves live polling and sends no operation or configuration");
        page.setHardwareValues({});
        page.findChild<QDoubleSpinBox*>("fpgaAdcRate")->setValue(54321);
        changes=0;
        page.findChild<QPushButton*>("fpgaRestoreDefaultsCommon")->click();
        require(page.configuration().adcRateHz==12345 && op.isEmpty() && changes==0,
            "online page restore needs no NV API and leaves the draft ready for explicit apply");
    }
    motorQueuedCancellation();
    motorMotionGuard();
    motorPresets();
    {
        FpgaControlPage page;
        page.setConnectionState(true,false);
        auto *sos=page.findChild<QPushButton*>("fpga0SosApply");
        auto *pps=page.findChild<QPushButton*>("fpga0TriggerApply");
        require(sos && pps && !sos->isEnabled() && !pps->isEnabled(),"new firmware controls require API readback");
        page.setHardwareValues({{0x50f0,0x534f5301},{0x2084,0x50505301},{0x5024,0x80000003},{0x5064,3},{0x50ec,1250}});
        require(sos->isEnabled() && pps->isEnabled(),"SOS and PPS enabled only after API probe");
        require(page.findChild<QLabel*>("fpga0SosStatus")->text().contains("1250"),"active SOS cutoff displayed separately from builtin");
        QJsonObject requested;
        const auto observer=QObject::connect(&page,&FpgaControlPage::operationRequested,&page,[&](const QJsonObject& request){requested=request;});
        page.findChild<QDoubleSpinBox*>("fpga0SosOrder")->setValue(7);
        page.findChild<QDoubleSpinBox*>("fpga0SosHz")->setValue(1250);sos->click();
        require(requested.value("op")=="dlia_sos" && requested.value("order").toInt()==7 && requested.value("hz").toInt()==1250,"UI sends selected filter design");
        QObject::disconnect(observer);page.setHardwareValues({});page.setConnectionState(false,false);
    }
    FpgaControlPage page;
    require(!page.findChild<QWidget*>("fpgaRecord") && !page.findChild<QWidget*>("fpgaDiagnostics"), "recording actions and log history belong to the main window");
    auto legacyRecordingOptions=page.configuration();legacyRecordingOptions.recordRaw=true;legacyRecordingOptions.recordDlia=false;legacyRecordingOptions.recordSensors=false;
    page.setConfiguration(legacyRecordingOptions);
    require(page.configuration().recordSensors && page.configuration().recordDlia && !page.configuration().recordRaw,"legacy options cannot disable H1/H2 or enable raw archive writes");
    auto *devices=page.findChild<QComboBox*>("fpgaLocator");
    auto *scan=page.findChild<QPushButton*>("fpgaDiscover");
    auto *connect=page.findChild<QPushButton*>("fpgaConnect");
    auto *disconnect=page.findChild<QPushButton*>("fpgaDisconnect");
    auto *backend=page.findChild<QComboBox*>("fpgaBackend");
    auto *discoveryStatus=page.findChild<QLabel*>("fpgaDiscoveryStatus");
    auto *connectionStatus=page.findChild<QLabel*>("fpgaConnectionStatus");
    const QJsonObject first{{"locator","board-a"},{"label","GP01 A"},{"driver","WinUSB"},{"backend","winusb"},{"available",true}};
    auto second=first;second["locator"]="board-b";second["label"]="GP01 B";
    page.setUsbDiscoveryResult({{"devices",QJsonArray{}},{"error",""}});
    require(!connect->isEnabled(),"no USB devices cannot connect");
    page.setUsbDiscoveryResult({{"devices",QJsonArray{first,second}},{"error",""}});
    require(devices->count()==3 && devices->currentIndex()==0 && !connect->isEnabled(),"multiple boards require an explicit selection");
    devices->setCurrentIndex(2);require(connect->isEnabled(),"enumerated board can be selected");
    page.setUsbDiscoveryResult({{"devices",QJsonArray{second,first}},{"error",""}});
    require(devices->currentData().toString()=="board-b","refresh preserves device by path rather than index");
    QString selected;
    QObject::connect(&page,&FpgaControlPage::connectRequested,&page,[&](const QString &path,const QString&){selected=path;});
    connect->click();require(selected=="board-b","connect uses hidden enumerated path");page.setConnectionState(false,false);
    auto unavailable=first;unavailable["available"]=false;
    page.setUsbDiscoveryResult({{"devices",QJsonArray{unavailable}},{"error",""}});
    require(!connect->isEnabled(),"detected device without driver backend cannot claim connectability");
    page.setUsbDiscoveryResult({{"devices",QJsonArray{first}},{"error",""}});
    require(devices->currentData().toString()=="board-a" && connect->isEnabled(),"single device selected automatically");
    auto backendConfig=page.configuration();backendConfig.backend="cypress";page.setConfiguration(backendConfig);
    require(!connect->isEnabled(),"saved backend incompatible with selected driver cannot connect");
    backendConfig.backend="auto";page.setConfiguration(backendConfig);require(connect->isEnabled(),"auto backend restores selected device connection");
    int discoveries=0;QObject::connect(&page,&FpgaControlPage::discoverDevicesRequested,&page,[&]{++discoveries;});
    scan->click();scan->click();require(discoveries==1 && !connect->isEnabled(),"pending enumeration blocks duplicates and connection");
    page.setUsbDiscoveryResult({{"devices",QJsonArray{first}},{"error",""}});
    page.setUsbDiscoveryHost(true,false);require(devices->count()==1&&!scan->isEnabled()&&!connect->isEnabled(),"switch to disconnected Sky clears Local candidates");
    page.setUsbDiscoveryHost(false);page.setUsbDiscoveryResult({{"devices",QJsonArray{first}},{"error",""}});
    auto c=page.configuration();
    require(c.pressureSource==0x40 && c.backend=="auto","safe PTB210 / auto defaults");
    require(c.adcRateHz==1000000 && c.dlia[0].outputRateHz==10000 && c.dlia[1].mode==3,"shared ADC / DLIA defaults");
    auto *outputRate = page.findChild<QDoubleSpinBox*>("fpga0Output");
    require(outputRate && outputRate->minimum()==0, "ADC 1:1 can be selected");
    outputRate->setValue(0);
    require(outputRate->text()=="ADC 1:1" && FpgaControlConfig::fromJson(page.configuration().toJson()).dlia[0].outputRateHz==0,
            "native ADC rate survives configuration round trip");
    page.setConfiguration(c);
    require(c.wms[0].scanMilliHz==100000 && c.wms[1].scanAmplitude==107374182,"WMS units and defaults");
    require(c.dac[0].deviceCtrl==0x312 && c.dac[1].spiClockHz==20000000 && c.ai8.slaveAddress==1 && c.ai8.channel==1,"DAC / AI8 safe defaults");
    require(!page.findChild<QCheckBox*>("fpgaAi8Scan"), "AI8 scanning has no user toggle");
    auto *ai8Channel = page.findChild<QDoubleSpinBox*>("fpgaAi8Channel");
    auto *runtimeChannel = page.findChild<QComboBox*>("fpgaAi8RuntimeChannel");
    require(ai8Channel && ai8Channel->maximum() == 6 && runtimeChannel && runtimeChannel->count() == 6,
            "AI8 register, setpoint and cache selectors expose six channels");
    auto legacyConfig = c;
    legacyConfig.ai8.channel = 8;
    page.setConfiguration(legacyConfig);
    require(page.configuration().ai8.channel == 6 && runtimeChannel->currentData().toInt() == 6,
            "legacy channel eight configuration selects a supported channel");
    page.setConfiguration(c);
    auto legacyAi8=c.toJson();auto ai8=legacyAi8.value("ai8").toObject();ai8["scan"]=false;legacyAi8["ai8"]=ai8;
    require(FpgaControlConfig::fromJson(legacyAi8).toJson()==c.toJson(),"legacy scan preferences are ignored");
    auto *samplingTabs=page.findChild<QTabWidget*>("fpgaTabs");
    samplingTabs->setCurrentIndex(1);page.selectSamplingTab();
    require(samplingTabs->currentIndex()==0,"sampling shortcut selects first tab");
    for (bool dark : {true,false}) {
        page.setTheme(dark);
        for (auto *button : {connect,disconnect}) {
            const QColor expected(button==connect ? "#40C977" : "#D24A30");
            const QImage image=button->icon().pixmap(20,20,QIcon::Normal).toImage();
            bool found=false;
            for (int y=0;y<image.height()&&!found;++y)
                for (int x=0;x<image.width();++x)
                    if (image.pixelColor(x,y)==expected) {found=true;break;}
            require(found,"connection icon uses its toolbar action color in both themes");
        }
    }
    auto oldProbe=c.toJson();oldProbe["sensorParameters"]=QJsonObject{{"65",QJsonObject{{"address",240},{"pressure",1013.25}}}};
    const auto migratedProbe=FpgaControlConfig::fromJson(oldProbe).sensorParameters.value(0x41);
    require(migratedProbe.value("address")==99 && !migratedProbe.contains("pressure"),"obsolete humidity address and pressure presets cannot reach HC2A");
    require(c.recordSensors && c.recordDlia && !c.recordRaw,"RAW recording off / sensor and DLIA recording");
    require(!page.findChild<QDoubleSpinBox*>("fpgaRawSeconds")&&!c.toJson().contains("rawWindowSeconds"),"RAW has no duration setting or persisted timer policy");
    auto legacy=c.toJson();legacy.insert("rawWindowSeconds",1);
    require(FpgaControlConfig::fromJson(legacy).toJson()==c.toJson(),"legacy RAW duration is ignored when restoring configuration");
    require(!c.frontend[0].calibrated && !c.frontend[1].calibrated,"unconfirmed frontend must retain raw codes");
    c.wms[1].phase=0xffffffffU;c.frontend[1].polarity=-1;c.frontend[1].calibrated=true;c.backend="winusb";
    const auto restored=FpgaControlConfig::fromJson(c.toJson());
    require(restored.wms[1].phase==0xffffffffU && restored.frontend[1].polarity==-1 && restored.backend=="winusb","configuration JSON retains unsigned phase and calibration");
    page.setConfiguration(c);require(page.configuration().wms[1].phase==0xffffffffU,"editor retains whole-turn unsigned phase");
    auto *apply=page.findChild<QPushButton*>("fpgaApply");
    require(apply&&!apply->isEnabled(),"offline cannot control hardware");
    auto *sensor=page.findChild<QLabel*>("fpgaSensor0040");
    require(sensor && !sensor->text().contains("Pa"),"no invented online pressure");
    page.setTransportConnected(true);page.setConnectionState(false,false,"Version mismatch");
    require(page.findChild<QPushButton*>("fpgaRefresh")->isEnabled()&&page.findChild<QPushButton*>("fpgaDisconnect")->isEnabled()&&!apply->isEnabled(),"incompatible connected hardware retains readback and disconnect while writes stay forbidden");
    page.setTransportConnected(false);require(page.findChild<QPushButton*>("fpgaConnect")->isEnabled(),"closed transport can reconnect");
    auto *bmpAddress=page.findChild<QDoubleSpinBox*>("fpgaSensorParameter6310");require(bmpAddress,"advanced sensor address editor exists");
    page.setConnectionState(true,false);page.setHardwareValues({{0x6304,1},{0x6310,119}});require(!bmpAddress->isEnabled(),"connected sensor parameters locked");
    page.setHardwareValues({{0x6304,0},{0x6310,119}});require(bmpAddress->isEnabled(),"disconnected sensor parameters editable");bmpAddress->setValue(118);require(page.configuration().sensorParameters.value(0x43).value("address")==118,"advanced edit stages desired settings");
    auto *navSelect=page.findChild<QComboBox*>("fpgaNavigationDevice");
    require(navSelect && !navSelect->isEnabled(),"legacy FPGA keeps EPSILON selection");
    page.setHardwareValues({{0x6280,0},{0x6204,0}});
    require(navSelect->isEnabled() && navSelect->currentText()=="EPSILON","disabled navigation UART allows selection");
    navSelect->setCurrentIndex(1);
    require(page.configuration().sensorParameters.value(0x42).value("navigationDevice").toInt()==1,"BT982 choice is staged");
    page.setHardwareValues({{0x6200,0x00420101},{0x6204,0}});
    require(navSelect->isEnabled(),"legacy hardware allows a saved BT selection to be changed to EPSILON");
    navSelect->setCurrentIndex(0);
    require(page.configuration().sensorParameters.value(0x42).value("navigationDevice").toInt()==0,"legacy EPSILON selection can be staged");
    page.setHardwareValues({{0x6280,1},{0x6204,1}});
    require(!navSelect->isEnabled() && navSelect->currentText()=="BT982-K2","running navigation device is locked");
    page.setHardwareValues({{0x6304,0},{0x6310,119}});require(bmpAddress->value()==118,"readback preserves staged settings");
    QJsonObject advancedRequest;QObject::connect(&page,&FpgaControlPage::operationRequested,&page,[&](const QJsonObject& request){advancedRequest=request;});
    page.findChild<QPushButton*>("fpgaTimeRearm")->click();require(advancedRequest.value("op")=="time" && advancedRequest.value("action")==2,"time control emits typed operation");page.setConnectionState(true,false);
    require(!page.findChild<QPushButton*>("fpgaTimeTag")&&!page.findChild<QPushButton*>("fpgaHc2aSetPressure"),"UTC tag writes and historical pressure compensation have no control entry");
    {
        const auto value=[&](const char* name){return page.findChild<QLabel*>(name)->text();};
        const quint64 us=1700000000000000ULL;
        QMap<quint32,quint32> pps{{0x1004,1},{0x1008,0x113},{0x100c,33},{0x1024,1},{0x1028,2000},
            {0x1040,1},{0x1048,99999366},{0x104c,54},{0x1060,0x30d},{0x1068,100000000},
            {0x1058,quint32(us)},{0x105c,quint32(us>>32)},{0x1064,2}};
        page.setHardwareValues(pps);page.setUtcPairingProgress(2,-4500);
        require(value("fpgaRegister1048")=="0.99999366 s" && value("fpgaRegister1068")==QStringLiteral("短 6.34 µs") &&
            page.findChild<QLabel*>("fpgaRegister1068")->toolTip().contains("-6.34 ppm") &&
            value("fpgaRegister1024")==QStringLiteral("下降沿") && value("fpgaRegister1028")=="2000 ms" &&
            value("fpgaRegister100c").contains(QStringLiteral("时钟故障")) && value("fpgaRegister104c")=="54" &&
            value("fpgaPpsCalibrationStatus").contains("2/3") && !value("fpgaPpsCalibrationStatus").contains("2023"),
            "PPS human units and real control offsets, stale UTC suppressed");
        page.setUtcPairingProgress(0,230000);
        require(value("fpgaPpsCalibrationStatus").contains(QStringLiteral("暂不锚定")),"large phase offsets have a clear explanation");
        pps[0x1060]=0x30f;page.setHardwareValues(pps);
        require(value("fpgaPpsCalibrationStatus").contains("2023-11-14 22:13:20") &&
            value("fpgaPpsCalibrationStatus").contains(QStringLiteral("精度未验证")),"verified register UTC is not an accuracy claim");
        pps[0x1060]=8;page.setHardwareValues(pps);
        require(!value("fpgaPpsCalibrationStatus").contains("2023") && value("fpgaRegister1048")==QStringLiteral("—"),"PPS loss hides UTC and stale period");
        QJsonObject clock{{"state","holdover"},{"reason","pulse"},{"tick","23400000000"},{"utc_us","1700000210123000"},
            {"hz",99999437},{"age_ms",210123},{"drift_us",4203}};
        page.setUtcPairingProgress(0,0,clock);
        const auto held=value("fpgaPpsCalibrationStatus");
        require(held.contains(QStringLiteral("守时中")) && held.contains("22:16:50.123") && held.contains("210.1 s") &&
            held.contains("4.203 ms") && !held.contains(QStringLiteral("已同步")),"holdover uses the software mapping without PPS");
        pps[0x1060]=0x30f;page.setHardwareValues(pps);
        clock["state"]="reacquiring";clock["reason"]="pairing";page.setUtcPairingProgress(2,0,clock);
        require(value("fpgaPpsCalibrationStatus").contains(QStringLiteral("重新同步 2/3")) &&
            !value("fpgaPpsCalibrationStatus").contains("22:13:20"),"raw hardware anchor does not override recovery");
        clock["state"]="locked";clock["reason"]="";page.setUtcPairingProgress(3,0,clock);
        require(value("fpgaPpsCalibrationStatus").contains(QStringLiteral("已同步")) &&
            value("fpgaPpsCalibrationStatus").contains("99999437.0 Hz"),"verified clock shows its calibration");
        page.setUtcPairingProgress(0,0,{{"state","expired"},{"tick","23400000001"}});
        require(value("fpgaPpsCalibrationStatus").contains(QStringLiteral("授时失效")) &&
            !value("fpgaPpsCalibrationStatus").contains("2023"),"expired holdover hides both UTC values");
        page.setUtcPairingProgress(0,0);
    }
    auto* hc2aAddress=page.findChild<QDoubleSpinBox*>("fpgaSensorParameter6114");
    require(hc2aAddress && hc2aAddress->minimum()==0 && hc2aAddress->maximum()==99,"HC2A address editor includes discovery and address zero");
    page.setHardwareValues({{0x1060,5},{0x104c,7},{0x1050,123},{0x1058,123456789},{0x6800,0x00480100},{0x6900,0x00490100}});
    require(page.findChild<QLabel*>("fpgaPpsCalibrationStatus")->text().contains(QStringLiteral("未确认"))
        && !page.findChild<QLabel*>("fpgaPpsCalibrationStatus")->text().contains("123456789"),"qualified PPS without UTC anchor never displays an absolute time");
    auto* lcStatus=page.findChild<QLabel*>("fpgaLcStatus");
    require(lcStatus && lcStatus->text().contains(QStringLiteral("LC0 模块匹配：1"))
        && lcStatus->text().contains(QStringLiteral("LC1 模块匹配：1"))
        && lcStatus->text().contains(QStringLiteral("TEC103"))
        && lcStatus->text().contains(QStringLiteral("CON11 5/7"))
        && lcStatus->text().contains(QStringLiteral("6/8"))
        && lcStatus->text().contains(QStringLiteral("38400 / 8N1"))
        && lcStatus->text().contains(QStringLiteral("内部 TC1"))
        && lcStatus->text().contains(QStringLiteral("激光温控页")),
        "LC status maps both real UART bridge IDs to the TEC103 wiring, protocol and temperature page");
    page.setHardwareValues({{0x6800,0x00480100},{0x6900,0}});
    require(lcStatus->text().contains(QStringLiteral("LC0 模块匹配：1"))
        && lcStatus->text().contains(QStringLiteral("LC1 模块匹配：0")),
        "LC status reports each bridge ID independently without inventing instrument identity");
    require(!page.property("tec103Connected").toBool(),
        "matching raw UART bridge IDs alone never confirm a TEC103 instrument connection");
    auto* motorFrequency=page.findChild<QDoubleSpinBox*>("fpgaMotorFrequency");auto* motorSteps=page.findChild<QDoubleSpinBox*>("fpgaMotorSteps");
    require(motorFrequency->minimum()==20 && motorFrequency->maximum()==1000 && motorSteps->minimum()==-10000 && motorSteps->maximum()==10000
        && motorSteps->value()==40 && motorSteps->decimals()==0
        && !page.findChild<QDoubleSpinBox*>("fpgaMotorHigh") && !page.findChild<QDoubleSpinBox*>("fpgaMotorPolarity"),"DM422 exposes bounded motion and fixed timing/polarity");
    for(int pulses:{-10000,10000}) {
        const quint32 motionId=pulses<0?0:1;
        page.setHardwareValues({{0x6734,motionId},{0x6714,100},{0x6708,2},{0x673c,0}});
        motorSteps->setValue(pulses);page.findChild<QPushButton*>("fpgaMotorRun")->click();
        require(advancedRequest.value("op")=="motor" && advancedRequest.value("action")==1 && advancedRequest.value("value").toInt()==pulses,
            "DM422 run submits both signed 10000-pulse bounds without clamping");
        page.finishMotorOperation(advancedRequest,true);page.setHardwareValues({{0x6734,motionId+1},{0x6708,2},{0x673c,0}});page.setConnectionState(true,false);
    }
    motorSteps->setValue(40);
    page.setHardwareValues({{0x6708,0x61},{0x673c,8}});
    require(page.findChild<QLabel*>("fpgaMotorSafetyStatus")->text() == QStringLiteral("请求使能 1 · 实际使能 1 · 心跳存活 1 · 故障 1"),
        "motor status reports all four live safety fields");
    page.setHardwareValues({{0x6708,2},{0x673c,0}});
    int heartbeats=0;QObject::connect(&page,&FpgaControlPage::motorHeartbeatRequested,&page,[&]{++heartbeats;});
    page.findChild<QPushButton*>("fpgaMotorEnable")->click();page.setConnectionState(true,true);
    QElapsedTimer leaseTime;leaseTime.start();while(leaseTime.elapsed()<250){QCoreApplication::processEvents();QThread::msleep(1);}
    require(heartbeats>0 && page.findChild<QPushButton*>("fpgaMotorStop")->isEnabled(),"live host lease continues while ordinary operations are busy and STOP remains enabled");
    page.findChild<QPushButton*>("fpgaMotorStop")->click();const int stoppedHeartbeats=heartbeats;
    leaseTime.restart();while(leaseTime.elapsed()<250){QCoreApplication::processEvents();QThread::msleep(1);}
    require(heartbeats>stoppedHeartbeats && advancedRequest.value("action")==2,"normal STOP keeps the owner's holding heartbeat");
    page.findChild<QPushButton*>("fpgaMotorDisable")->click();const int disabledHeartbeats=heartbeats;
    leaseTime.restart();while(leaseTime.elapsed()<250){QCoreApplication::processEvents();QThread::msleep(1);}
    require(heartbeats==disabledHeartbeats,"Disable ends host heartbeat ownership immediately");page.setConnectionState(true,false);
    int submitted=0;FpgaControlConfig requested;QString requestedSection;
    QObject::connect(&page,&FpgaControlPage::applyRequested,&page,[&](const FpgaControlConfig &v,const QString &section){++submitted;requested=v;requestedSection=section;});
    page.setConnectionState(true,false,"GP01");
    auto *rate=page.findChild<QDoubleSpinBox*>("fpgaAdcRate");
    auto *spi=page.findChild<QDoubleSpinBox*>("fpga0DacSpi");
    auto *updates=page.findChild<QDoubleSpinBox*>("fpga0Update");
    rate->setValue(2000000);spi->setValue(20000000);spi->stepUp();updates->setValue(884956);
    page.setHardwareValues({{0x4014,1960784},{0x303c,22222222},{0x202c,884955},{0x3040,884956},{0x2048,113}});
    require(updates->maximum()==884956 && rate->value()==2000000 && spi->value()==22222223 && updates->value()==884956
        && page.findChild<QLabel*>("fpga0DacSpiActual")->text().contains("22222222")
        && page.findChild<QLabel*>("fpga0UpdateActual")->text().contains("884955"),"high rate requests remain distinct from hardware labels");
    page.setHardwareValues({{0x4014,1997395}});
    require(rate->value()==2000000 && page.findChild<QLabel*>("fpgaAdcRateActual")->text().contains("1997395"),"independent rate readback");
    page.setHardwareValues({{0x3000,0x00120106},{0x3100,0x00130105}});
    require(updates->maximum()==884956,"mixed DACs do not enable 1 MHz");
    page.setHardwareValues({{0x3000,0x00120106},{0x3100,0x00130106}});
    spi->stepUp();require(spi->value()==24600000 && updates->maximum()==1000000,"serial DAC paired capability");
    spi->stepDown();require(spi->value()==22222223,"return from serial to DDR request");
    spi->stepDown();require(spi->value()==20000000,"SPI stepping skips the unsupported range");
    updates->setValue(500000);rate->setValue(500000);
    page.setHardwareValues({{0x4014,1000000}});
    require(rate->value()==500000,"readback must not overwrite user edits");
    require(page.findChild<QLabel*>("fpgaAdcRateActual")->text().contains("1000000"),"actual rate independently displayed");
    apply->click();apply->click();require(submitted==1 && requestedSection=="adc" && requested.adcRateHz==500000,"busy state blocks duplicate ADC submission");
    auto *applyAi8=page.findChild<QPushButton*>("fpgaApplyAi8");
    page.setConnectionState(true,false);
    auto *legacySet = page.findChild<QPushButton*>("fpgaSetTemperature");
    for (quint32 channel : {0u, 7u, 8u, 6u}) {
        page.setHardwareValues({{0x6604,1},{0x661c,channel}});
        require(legacySet && legacySet->isEnabled() == (channel == 6),
                "legacy setpoint action requires a supported hardware channel");
    }
    page.setHardwareValues({{0x6604,1}});
    require(apply->isEnabled()&&!applyAi8->isEnabled(),"active AI8 locks only its own apply button");
    page.setHardwareValues({{0x6604,0}});applyAi8->click();
    require(submitted==2 && requestedSection=="ai8","AI8 submits its own section");
    page.setConnectionState(true,false);
    int wmsApplied=0,dliaApplied=0;
    FpgaControlConfig requestedWms;
    QObject::connect(&page,&FpgaControlPage::applyWmsRequested,&page,[&](const FpgaControlConfig &config){
        ++wmsApplied;
        requestedWms=config;
    });
    QObject::connect(&page,&FpgaControlPage::applyDliaRequested,&page,[&](const FpgaControlConfig &){++dliaApplied;});
    auto *parameterTabs=page.findChild<QTabWidget*>("fpgaParameterTabs");
    auto *amplitude=page.findChild<QDoubleSpinBox*>("fpga0ScanAmplitude");
    auto *amplitude2=page.findChild<QDoubleSpinBox*>("fpga1ScanAmplitude");
    auto *bias=page.findChild<QDoubleSpinBox*>("fpga0Bias");
    require(parameterTabs&&parameterTabs->count()==2&&parameterTabs->widget(0)->isAncestorOf(amplitude)
        &&parameterTabs->widget(1)->isAncestorOf(page.findChild<QDoubleSpinBox*>("fpga0Reference")),"WMS and DLIA fields occupy separate pages");
    require(amplitude->value()==0.498&&amplitude2->value()==0.498&&bias->value()==0,"scan and bias defaults use the shared connector calibration");
    auto precise=page.configuration();
    precise.wms[0].bias=123456789;
    precise.wms[0].scanAmplitude=-13579111;
    precise.wms[0].sineAmplitude=3456789;
    precise.wms[1].bias=-123456789;
    page.setConfiguration(FpgaControlConfig::fromJson(precise.toJson()));
    bias->stepUp(); bias->stepDown();
    require(page.configuration().wms[0].bias==123456789 && page.configuration().wms[1].bias==-123456789
        && page.configuration().wms[0].scanAmplitude==-13579111 && page.configuration().wms[0].sineAmplitude==3456789,
        "loading a preset and returning to the same displayed volts preserves its exact signed codes");
    page.setHardwareValues({{0x2018,quint32(-536870912)},{0x2118,quint32(-536870912)},
        {0x2014,215746451},{0x2114,215746451},{0x2020,43149290},{0x2120,43149290}});
    for (int ch=0;ch<2;++ch) {
        const auto prefix=QString("fpga%1").arg(ch);
        require(page.findChild<QLabel*>(prefix+"BiasActual")->text().contains("-1.244 V")
            && page.findChild<QLabel*>(prefix+"ScanAmplitudeActual")->text().contains("1.000 Vpp")
            && page.findChild<QLabel*>(prefix+"SineAmplitudeActual")->text().contains("0.200 Vpp"),
            "both channels use the connector calibration for register readback");
        page.findChild<QDoubleSpinBox*>(prefix+"Bias")->setValue(-1.0);
        page.findChild<QDoubleSpinBox*>(prefix+"ScanAmplitude")->setValue(1.0);
        page.findChild<QDoubleSpinBox*>(prefix+"SineAmplitude")->setValue(0.2);
    }
    const int accepted=wmsApplied;
    auto *applyWms=page.findChild<QPushButton*>("fpgaApplyWms");
    applyWms->click();
    for (const auto &w : requestedWms.wms)
        require(w.bias==-431492902 && w.scanAmplitude==215746451 && w.sineAmplitude==43149290,
            "identical voltages emit identical signed waveform codes on both channels");
    page.setConnectionState(true,false);page.findChild<QPushButton*>("fpgaApplyDlia")->click();
    require(wmsApplied==accepted+1&&dliaApplied==1&&submitted==2,"DLIA has independent apply signal");
    page.setConnectionState(true,false);
    auto *restore = page.findChild<QPushButton*>("fpgaRestoreWmsDefaults");
    require(restore, "WMS restore action exists");
    const auto original = page.configuration();
    auto edited = original;
    edited.dac[1].offset = -42;
    auto expected = edited;
    expected.wms = FpgaControlConfig::factoryDefaults().wms;
    expected.dac = FpgaControlConfig::factoryDefaults().dac;
    for (bool online : {false, true}) {
        page.setConfiguration(edited);
        page.setConnectionState(online, false);
        const int before = wmsApplied;
        QTimer::singleShot(0, &page, [&] {
            auto *dialog = page.findChild<QMessageBox*>();
            require(dialog, "restore requires confirmation");
            dialog->button(QMessageBox::Yes)->click();
        });
        restore->click();
        require(page.configuration().toJson() == expected.toJson(), "restore replaces both WMS/DAC pairs only");
        require(wmsApplied == before + int(online) && (!online || requestedWms.toJson() == expected.toJson()),
            "restore sends the defaults only while ready");
    }
    page.setConfiguration(original);
    page.setConnectionState(true,false);
    int acquisitions=0,dacs=0;
    QObject::connect(&page,&FpgaControlPage::acquisitionRequested,&page,[&](bool){++acquisitions;});
    QObject::connect(&page,&FpgaControlPage::dacRequested,&page,[&](int,bool){++dacs;});
    page.findChild<QPushButton*>("fpgaAcquisitionStop")->click();require(acquisitions==1&&dacs==0,"stop acquisition never stops DAC");
    require(page.findChild<QDoubleSpinBox*>("fpga0Scan")->parentWidget()!=page.findChild<QDoubleSpinBox*>("fpga1Scan")->parentWidget(),"independent WMS channel cards");
    for (int ch=0; ch<2; ++ch) {
        auto *more=page.findChild<QPushButton*>(QString("fpga%1MoreParameters").arg(ch));
        auto *advanced=page.findChild<QDoubleSpinBox*>(QString("fpga%1Phase").arg(ch))->parentWidget();
        require(more && advanced->isHidden(),"advanced parameters start collapsed");
        more->click();require(!advanced->isHidden(),"more parameters expands the channel");
        more->click();require(advanced->isHidden(),"more parameters collapses the channel");
    }
    const auto beforeChannelEdit=page.configuration();
    page.findChild<QDoubleSpinBox*>("fpga1Scan")->setValue(123);
    require(page.configuration().wms[0].scanMilliHz==beforeChannelEdit.wms[0].scanMilliHz&&page.configuration().wms[1].scanMilliHz==123000,"merged editor preserves channel independence");
    page.setConfiguration(beforeChannelEdit);
    QList<QPair<int,bool>> scanCommands,dacCommands;
    QObject::connect(&page,&FpgaControlPage::waveformRequested,&page,[&](int channel,bool enabled){scanCommands.append({channel,enabled});});
    QObject::connect(&page,&FpgaControlPage::dacRequested,&page,[&](int channel,bool enabled){dacCommands.append({channel,enabled});});
    for(int channel=0;channel<2;++channel)for(const auto *suffix : {"ScanOn","ScanOff","DacOn","DacOff"}) {
        page.setConnectionState(true,false);page.findChild<QPushButton*>(QString("fpga%1%2").arg(channel).arg(suffix))->click();
    }
    const QList<QPair<int,bool>> expectedCommands{{0,true},{0,false},{1,true},{1,false}};
    require(scanCommands==expectedCommands&&dacCommands==expectedCommands,"merged card actions address each channel separately");
    page.setConnectionState(false,false,"Replay");require(!apply->isEnabled(),"offline replay never enables hardware commands");
    VaporView::FpgaSensor::Reading epsilon;epsilon.source=0x42;epsilon.kind=VaporView::FpgaSensor::SensorKind::Epsilon;epsilon.validity.measurement=true;page.updateSensor(epsilon);
    require(page.findChild<QLabel*>("fpgaSensor0042")->text().contains("UTC"),"communication validity never claims valid navigation or UTC");
    VaporView::FpgaSensor::Reading bmp;bmp.source=0x43;bmp.kind=VaporView::FpgaSensor::SensorKind::Bmp390;page.updateSensor(bmp);
    require(!page.findChild<QLabel*>("fpgaSensor0043")->text().contains(" Pa"),"BMP raw data without calibration never becomes pressure");
    page.setLanguage(true);require(page.findChild<QLabel*>("fpgaSensor0040")->text()=="Waiting for valid sample","unreceived sensor placeholder follows language changes");
    require(page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("FPGA not ready"),"waveform unavailable reason follows language changes");
    require(page.findChild<QLabel*>("fpgaSensor0043")->text().contains("Waiting for session calibration"),"cached sensor metadata rerenders in English");
    VaporView::FpgaWave::CompletedStream wave;wave.source=0x30;wave.message=0x1001;wave.format=2;wave.bytesPerPoint=24;wave.totalPoints=2;wave.rate=10000;wave.complete=true;
    double rawPeak=0,cyclePeak=0;bool peakPreview=false;int peakEvents=0;
    QObject::connect(&page,&FpgaControlPage::secondHarmonicPeakReady,&page,
        [&](quint16,quint32,quint64,double peak,bool preview,double raw){rawPeak=raw;cyclePeak=peak;peakPreview=preview;++peakEvents;});
    auto appendWord=[](QByteArray &bytes,qint32 value){for(int i=0;i<4;++i)bytes.append(char(quint32(value)>>(8*i)));};
    for(qint32 value:{1,2,3,4,100,200,11,12,13,14,110,210})appendWord(wave.pointBytes,value);
    page.setConnectionState(true,false);
    page.updateWaveform(wave);auto *plot=page.findChild<QWidget*>("fpgaWavePlot48");
    auto *secondPlot=page.findChild<QWidget*>("fpgaWaveSecondPlot48");
    require(!page.findChild<QComboBox*>("fpgaWaveComponent48")&&!page.findChild<QComboBox*>("fpgaWaveComponent49")&&secondPlot,"both DLIA channels display their data without component selectors");
    require(plot->property("sampleMaximum").toDouble()==110&&secondPlot->property("sampleMaximum").toDouble()==210,"H1 and H2 are displayed together by default");
    require(std::abs(cyclePeak-210.0/105)<1e-9&&!peakPreview,"format2 publishes cycle peak ratio");
    {
        FpgaControlPage hiddenPage;
        hiddenPage.setConnectionState(true, false);
        hiddenPage.resize(1280, 800);
        auto *cachedPlot = hiddenPage.findChild<QWidget *>("fpgaWavePlot48");
        int displayUpdates = 0;
        int peakUpdates = 0;
        QObject::connect(&hiddenPage, &FpgaControlPage::waveformDisplayUpdated,
                         &hiddenPage, [&] { ++displayUpdates; });
        QObject::connect(&hiddenPage, &FpgaControlPage::secondHarmonicPeakReady,
                         &hiddenPage, [&] { ++peakUpdates; });
        hiddenPage.updateWaveform(wave);
        require(cachedPlot && !cachedPlot->isVisible() &&
                    cachedPlot->property("sampleMaximum").toDouble() == 110 &&
                    displayUpdates == 1 && peakUpdates == 1,
                "a hidden FPGA page caches plot samples and notifies both consumers");
        hiddenPage.show();
        app.processEvents();
        require(cachedPlot->isVisible() && cachedPlot->property("sampleMaximum").toDouble() == 110 &&
                    displayUpdates == 1 && peakUpdates == 1,
                "showing the FPGA page keeps the cached plot without publishing the frame again");
    }
    qreal previousAxisLeft = 0;
    for (int scale : {100, 130}) {
        FpgaControlPage preview;
        preview.setConnectionState(true, false);
        preview.setTheme(false, scale);
        preview.ensurePolished();
        auto *h1 = preview.findChild<QWidget*>("fpgaWavePlot48");
        auto *h2 = preview.findChild<QWidget*>("fpgaWaveSecondPlot48");
        for (auto *trace : {h1, h2}) {
            trace->setFixedSize(560, 160);
            trace->setFont(PlotAxisChecks::scaledFont(*trace, scale));
        }
        qreal left = 0;
        for (int amplitude : {49, 20, 1000}) {
            auto frame = wave;
            frame.pointBytes.clear();
            frame.totalPoints = 81;
            for (int i = 0; i <= 80; ++i) {
                const int low = amplitude == 49 ? 2 : amplitude == 20 ? 0 : -1000;
                const int y = low + (amplitude - low) * std::abs(i % 40 - 20) / 20;
                for (int v : {0, 0, 0, 0, y, 20 - std::abs(i % 40 - 20)}) appendWord(frame.pointBytes, v);
            }
            preview.updateWaveform(frame);
            for (auto *trace : {h1, h2})
                PlotAxisChecks::verify(trace, left, trace->font(), 4);
            if (amplitude == 49)
                require(h1->property("yAxisTickLabels").toStringList() == QStringList{"49","33.3","17.7","2"},
                        "thirds use compact decimal ticks");
        }
        PlotAxisChecks::checkScale(previousAxisLeft, left);
        fprintf(stderr, "FPGA axes %d %g\n", scale, left);
        for (const auto& bounds : {qMakePair(1e-18, 9e-18), qMakePair(-1e30, 1e30), qMakePair(-1e308, 1e308), qMakePair(1e9, 1e9 + .01)}) {
            const auto labels = VaporView::PlotAxis::ticks(bounds.first, bounds.second, 3, h1->fontMetrics(), int(left) - 4);
            require(labels.size() == 4, "all four ticks survive extreme spans");
            for (int i = 1; i < labels.size(); ++i)
                require(labels[i-1].toDouble() > labels[i].toDouble(), "extreme ticks remain distinct");
        }
    }
    auto impulse = wave;
    impulse.format=0; impulse.bytesPerPoint=8; impulse.totalPoints=5; impulse.pointBytes.clear();
    for(qint32 value:{1,0,2,0,3,15,4,0,5,0})appendWord(impulse.pointBytes,value);
    page.updateWaveform(impulse);
    require(std::abs(cyclePeak-5.0/3)<1e-9 && rawPeak==5,"trend filters the harmonics within a scan and retains the raw ratio");
    page.updateWaveform(wave);
    auto *triggerMode = page.findChild<QCheckBox*>("fpgaWaveformTrigger");
    require(triggerMode && !triggerMode->isChecked(), "physical scan origin is the default");
    require(page.findChild<QLabel*>("fpgaWaveSummary48")->text().contains("FPGA scan origin"),
            "DLIA uses the scan origin on initial display");
    triggerMode->click();
    auto shifted = wave;
    shifted.format=0; shifted.bytesPerPoint=8; shifted.totalPoints=9;
    const auto plotPixel = [](QWidget *widget, const QImage &image, double xRatio, double yRatio) {
        const auto coordinate = [&](const char *start, const char *end, double ratio) {
            const double lo = widget->property(start).toDouble();
            const double hi = widget->property(end).toDouble();
            return qRound((lo + (hi - lo) * ratio) * image.devicePixelRatio());
        };
        return QPoint(coordinate("plotAreaLeft", "plotAreaRight", xRatio),
                      coordinate("plotAreaTop", "plotAreaBottom", yRatio));
    };
    const auto harmonicPixel = [](const QColor &color, bool secondHarmonic) {
        return secondHarmonic ? color.red() > color.blue() + 40 : color.blue() > color.red() + 40;
    };
    const auto hasTraceAtPeak = [&](QWidget *widget, double ratio, bool secondHarmonic) {
        const QImage image = widget->grab().toImage();
        const QPoint peak = plotPixel(widget, image, ratio, 0);
        for (int dy = 0; dy <= 3; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const QColor color = image.pixelColor(peak + QPoint(dx, dy));
                if (harmonicPixel(color, secondHarmonic)) return true;
            }
        }
        return false;
    };
    QVector<QVector<double>> displayed;
    const auto displayCapture = QObject::connect(&page, &FpgaControlPage::waveformDisplayUpdated, &page,
        [&](quint16 source, const QVector<QVector<double>> &samples) {
            if (source == 0x30) displayed = samples;
        });
    for (int peak : {2, 7}) {
        shifted.pointBytes.clear();
        for (int i=0; i<9; ++i) {
            appendWord(shifted.pointBytes, i==(peak+1)%9 ? 9 : 1);
            appendWord(shifted.pointBytes, i==peak ? 12 : 0);
        }
        page.updateWaveform(shifted);
        require(displayed.size() == 3 && displayed[0][5] == 9 && displayed[1][4] == 12 && displayed[2][4] > 0,
                "monitor receives the same triggered harmonic positions as the control plots");
        triggerMode->setChecked(false);
        require(displayed[0][peak+1] == 9 && displayed[1][peak] == 12 && displayed[2][peak] > 0,
                "disabling trigger immediately restores the cached scan order on the monitor");
        triggerMode->setChecked(true);

        require(hasTraceAtPeak(secondPlot, 0.5, true) && hasTraceAtPeak(plot, 5.0 / 8, false),
            "DLIA0 centers shifted H2 peaks and keeps the H1 peak one sample later");
        if (peak==2) {
            // Display positions 1 and 2 straddle the original last/first samples.
            for (QWidget *trace : {plot, secondPlot}) {
                const QImage image=trace->grab().toImage();
                const QPoint boundary = plotPixel(trace, image, 1.5 / 8, 1);
                bool connected=false;
                for (int dy=-2; dy<=2; ++dy) {
                    const QColor color=image.pixelColor(boundary + QPoint(0, dy));
                    connected |= harmonicPixel(color, trace == secondPlot);
                }
                require(connected,"both aligned harmonics draw through the original cycle boundary");
            }
        }
    }
    // Swap which H2 lobe is tallest while the whole sweep moves by three samples.
    auto multi = shifted;
    multi.totalPoints = 11;
    for (int shift : {0, 3, 0, 3}) {
        multi.pointBytes.clear();
        for (int i=0; i<11; ++i) {
            const int phase=(i+11-shift)%11;
            appendWord(multi.pointBytes, phase==3 ? 20 : phase==6 ? 5 : 0);
            appendWord(multi.pointBytes, phase==3 ? 100 : phase==6 ? (shift ? 101 : 99) : 0);
        }
        page.updateWaveform(multi);
        require(hasTraceAtPeak(plot, 0.5, false), "switching H2 peak heights keeps the same H1 lobe centered");
    }
    // A clearly taller lobe becomes the center even while the two traces still correlate.
    for (quint16 source : {0x30,0x31}) {
        auto boundary=multi; boundary.source=source;
        auto *h2Plot=page.findChild<QWidget*>(QString("fpgaWaveSecondPlot%1").arg(source));
        for (int edgeHeight : {96, 115}) {
            boundary.pointBytes.clear();
            for (int i=0; i<11; ++i) {
                appendWord(boundary.pointBytes, i==4 ? 20 : 0);
                appendWord(boundary.pointBytes, i==5 ? 100 : i==0 ? edgeHeight : 0);
            }
            page.updateWaveform(boundary);
        }
        require(hasTraceAtPeak(h2Plot, 0.5, true), "dominant H2 peak at the cycle boundary is centered on either channel");
    }
    const auto triggeredImage=secondPlot->grab().toImage();
    const auto triggeredDisplay = displayed;
    multi.pointBytes.fill(0);
    page.updateWaveform(multi);
    require(page.findChild<QLabel*>("fpgaWaveSummary48")->text().contains("showing previous sweep")
            && secondPlot->grab().toImage()==triggeredImage,"unmatched cycle explicitly holds the last trigger");
    require(displayed == triggeredDisplay, "monitor holds all three traces from the same triggered sweep");
    QObject::disconnect(displayCapture);
    page.updateWaveform(wave);
    const int beforeRerender=peakEvents;page.setLanguage(false);page.setLanguage(true);
    require(peakEvents==beforeRerender,"language rerender does not publish a new peak event");
    auto iq=wave;iq.format=1;iq.bytesPerPoint=16;iq.pointBytes.clear();
    for(qint32 value:{1,2,3,4,11,12,13,14})appendWord(iq.pointBytes,value);
    page.updateWaveform(iq);
    require(std::abs(cyclePeak-std::hypot(13.0,14.0)/(0.5*(std::hypot(1.0,2.0)+std::hypot(11.0,12.0))))<0.0001,"IQ format normalizes cycle peak magnitudes");
    auto *i2=page.findChild<QWidget*>("fpgaWaveIqPlot48_0"),*q2=page.findChild<QWidget*>("fpgaWaveIqPlot48_1");
    require(plot->property("sampleMaximum").toDouble()==11&&secondPlot->property("sampleMaximum").toDouble()==12&&i2&&q2
        &&i2->property("sampleMaximum").toDouble()==13&&q2->property("sampleMaximum").toDouble()==14&&!i2->parentWidget()->isHidden(),"IQ-only format displays all four components without a selector");
    auto partialIq=iq;partialIq.partial=true;page.updateWaveform(partialIq);
    require(i2->property("sampleCount").toInt()==0&&q2->property("sampleCount").toInt()==0,"incomplete IQ cycles clear both component pairs");
    page.updateWaveform(wave);
    require(i2->parentWidget()->isHidden()&&i2->property("sampleCount").toInt()==0,"harmonic format hides and clears the IQ-only pair");
    auto partial=wave;partial.complete=false;partial.partial=true;partial.pointBytes.truncate(24);page.updateWaveform(partial);
    require(std::isnan(cyclePeak),"invalid DLIA publishes a trend gap instead of a peak");
    require(plot->property("sampleCount").toInt()==0&&secondPlot->property("sampleCount").toInt()==0&&page.findChild<QLabel*>("fpgaWaveSummary48")->text().contains("No live waveform"),"partial cycle does not draw a fabricated connected trace");
    page.updateWaveform(wave);
    auto preview=wave;preview.preview=true;preview.previewStride=1024;preview.totalPoints=2048;
    page.updateWaveform(preview);
    require(std::abs(cyclePeak-210.0/105)<1e-9&&peakPreview,"normalized preview maximum is marked as a preview peak");
    require(plot->property("sampleCount").toInt()==2 && plot->property("previewStride").toInt()==1024,
        "bounded preview displays actual received points while preserving original stride");
    require(!plot->grab().isNull(), "preview plot renders");
    const auto sampleTicks = plot->property("xAxisTickLabels").toStringList();
    require(sampleTicks.size() >= 2 && sampleTicks.first() == "0" && sampleTicks.last() == "1024",
        "sample axis shows original point indices after preview decimation");
    const auto previewLabel=page.findChild<QLabel*>("fpgaWaveSummary48")->text();
    require(previewLabel.contains("Sky waveform preview") && previewLabel.contains("2/2048") && !previewLabel.contains("Complete cycle"),
        "preview cannot claim a full cycle or original-length sample buffer");
    page.updateWaveform(wave);
    triggerMode->setChecked(false);
    auto invalidReference=wave;invalidReference.format=0;invalidReference.bytesPerPoint=8;invalidReference.totalPoints=3;invalidReference.pointBytes.clear();
    for(qint32 value:{0,9999,-1,9999,4,2})appendWord(invalidReference.pointBytes,value);
    QVector<double> normalizedSamples;
    QObject::connect(&page,&FpgaControlPage::waveformDisplayUpdated,&page,
        [&](quint16 source,const QVector<QVector<double>>& samples,const QStringList& components,const QString&,quint32,bool) {
            if(source==0x30)normalizedSamples=samples.value(components.indexOf("H2/mean(H1)"));
        });
    page.updateWaveform(invalidReference);
    require(cyclePeak==9999.0/2 && normalizedSamples==QVector<double>({9999.0/2,9999.0/2,1.0}),
        "cycle reference preserves H2 shape even at local H1 minima");
    invalidReference.totalPoints=2;invalidReference.pointBytes.truncate(16);page.updateWaveform(invalidReference);
    require(std::isnan(cyclePeak),"a cycle with no valid H1 has no normalized peak");
    using VaporView::FpgaWave::normalizedSecondHarmonic;
    require(std::isnan(normalizedSecondHarmonic(std::numeric_limits<double>::infinity(),1))
        &&std::isnan(normalizedSecondHarmonic(1,std::numeric_limits<double>::quiet_NaN())),"non-finite normalization inputs are invalid");
    auto zeroIq=iq;zeroIq.totalPoints=1;zeroIq.pointBytes.clear();
    for(qint32 value:{0,0,100,200})appendWord(zeroIq.pointBytes,value);
    page.updateWaveform(zeroIq);require(std::isnan(cyclePeak),"zero IQ reference cannot produce a normalized peak");
    page.updateWaveform(wave);
    {
        FpgaControlPage dacPage;
        dacPage.setLanguage(true);
        dacPage.setConnectionState(true,false);
        auto *captureStatus = dacPage.findChild<QLabel*>("fpgaCaptureStatus");
        dacPage.setHardwareValues({{4,1},{0x3004,1},{0x3008,0x1b},{0x3104,0},{0x3108,0x12}});
        require(captureStatus->text().contains("DAC0 (1368 nm in-situ): on and ready") && captureStatus->text().contains("DAC1 (816 nm remote): off"),
                "capture status reports each DAC from its hardware readback");
        dacPage.setHardwareValues({{4,0},{0x3004,1},{0x3008,0x13},{0x3104,1},{0x3108,0x93}});
        require(captureStatus->text().contains("DAC0 (1368 nm in-situ): on, not ready") && captureStatus->text().contains("DAC1 (816 nm remote): fault"),
                "capture status distinguishes global disable and DAC fault");
        dacPage.setTransportConnected(false);
        dacPage.setConnectionState(true,false);
        require(captureStatus->text().contains("DAC0 (1368 nm in-situ): awaiting readback"), "reconnection needs fresh DAC state");
    }
    {
        auto dense = invalidReference;
        dense.totalPoints = 50000;
        dense.pointBytes.clear();
        for (quint32 i = 0; i < dense.totalPoints; ++i) {
            appendWord(dense.pointBytes, 2);
            appendWord(dense.pointBytes, i == 25001 ? 200 : 4);
        }
        QVector<QVector<double>> retained;
        const auto capture = QObject::connect(&page, &FpgaControlPage::waveformDisplayUpdated, &page,
            [&](quint16, const QVector<QVector<double>> &samples) { retained = samples; });
        page.updateWaveform(dense);
        require(retained.size() == 3 && retained[1].size() == 50000 && retained[1].at(25001) == 200
                && secondPlot->property("sampleMaximum").toDouble() == 200 && normalizedSamples.at(25001) == 100,
                "dense FPGA and normalized traces retain every point including a one-sample spike");
        for (int count : {10000, 19973, 19974, 20000, 20480}) {
            dense.totalPoints = count;
            dense.pointBytes.clear();
            for (int i = 0; i < count; ++i) {
                appendWord(dense.pointBytes, i + 1);
                appendWord(dense.pointBytes, count - i);
            }
            page.updateWaveform(dense);
            require(retained.size() == 3 && retained[0].size() == count && retained[1].size() == count
                    && retained[2].size() == count && secondPlot->property("sampleCount").toInt() == count,
                    "non-triggered raw and normalized harmonic plots use the received cycle length");
            for (int i = 0; i < count; ++i)
                require(retained[0][i] == i + 1 && retained[1][i] == count - i, "all H1/H2 values in capture order");
        }
        QObject::disconnect(capture);
        triggerMode->setChecked(true);
    }
    auto volts=page.configuration();volts.frontend[0].calibrated=true;volts.frontend[0].voltsPerCode=0.001;page.setConfiguration(volts);
    VaporView::FpgaWave::CompletedStream adc;adc.source=0x20;adc.message=0x1000;adc.bytesPerPoint=4;adc.totalPoints=3;adc.rate=1000000;adc.complete=true;
    for(qint32 value:{0,100,200})appendWord(adc.pointBytes,value);page.updateWaveform(adc);
    auto *adcPlot=page.findChild<QWidget*>("fpgaWavePlot32");require(adcPlot->property("sampleMaximum").toDouble()==0.2,"calibrated subvolt waveform retains physical range");
    page.setHardwareValues({{0x50,3},{0x403c,1},{0x413c,1}});
    // A modulated ramp has a single scan reset. Move it across the frame and across the decimation grid.
    for (int channel=0; channel<2; ++channel) {
        auto scan=adc;
        scan.source+=channel; scan.format=channel; scan.totalPoints=10000;
        auto *rawPlot=page.findChild<QWidget*>(QString("fpgaWavePlot%1").arg(scan.source));
        auto *summary=page.findChild<QLabel*>(QString("fpgaWaveSummary%1").arg(scan.source));
        QImage aligned;
        for (int edge : {0, 7683, 9999}) {
            scan.pointBytes.clear();
            for (int i=0; i<10000; ++i) {
                const int phase=(i+10000-edge)%10000;
                const int carrier=qRound(2000*std::sin(2*3.141592653589793*phase/50));
                appendWord(scan.pointBytes, (channel ? 20000 : 0) - phase + carrier);
            }
            page.updateWaveform(scan);
            require(summary->text().contains("Scan edge aligned"),"detect the scan reset under modulation");
            const auto image=rawPlot->grab().toImage();
            if (aligned.isNull()) aligned=image;
            else require(image==aligned,"raw trace starts after the reset even for a sub-stride frame shift");
        }
        scan.pointBytes.clear();
        for (int i=0;i<10000;++i) appendWord(scan.pointBytes,2000+(i%50)*20);
        page.updateWaveform(scan);
        require(!summary->text().contains("Scan edge aligned"),"repeated carrier edges alone do not trigger a scan");
    }
    triggerMode->click();
    require(page.findChild<QLabel*>("fpgaWaveSummary33")->text().contains("FPGA scan origin") &&
            page.findChild<QLabel*>("fpgaWaveSummary48")->text().contains("FPGA scan origin"),
            "switching back refreshes cached raw and harmonic plots together");
    auto rawTail=adc;rawTail.complete=false;rawTail.partial=true;rawTail.pointBytes.truncate(4);
    page.updateWaveform(rawTail);
    require(adcPlot->property("sampleCount").toInt()==0,"incomplete RAW clears the live plot instead of reusing an older cycle");
    require(page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("No live waveform"),"incomplete RAW is explicitly shown as unavailable");
    page.setHardwareValues({{0x50,0},{0x403c,0},{0x413c,0}});
    require(page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("No live waveform"),"stopped RAW is explicitly shown as unavailable");
    page.setLanguage(false);page.setLanguage(true);
    require(adcPlot->property("sampleCount").toInt()==0,"stopped RAW stays cleared after rerender");
    page.updateWaveform(adc);
    require(adcPlot->property("sampleCount").toInt()==0,"late RAW after stop stays hidden");
    page.updateWaveform(adc, true);
    require(adcPlot->property("sampleCount").toInt()==3 && page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("Historical replay"),"explicit replay displays recorded ADC with its origin");
    page.setHardwareValues({{0x50,3},{0x403c,1},{0x413c,1}});
    require(adcPlot->property("sampleCount").toInt()==0,"enabling RAW waits for the next frame");
    auto flat=adc;flat.pointBytes.fill(0);page.updateWaveform(flat);
    require(adcPlot->property("sampleCount").toInt()==3 && adcPlot->property("sampleMaximum").toDouble()==0,"a complete flat signal is displayed");
    auto invalid=adc;invalid.pointBytes.append(4,char(0));page.updateWaveform(invalid);
    require(adcPlot->property("sampleCount").toInt()==0,"a malformed length clears the previous frame");
    page.setTheme(true);
    page.setTransportConnected(true);page.setConnectionState(true,false);
    VaporView::FpgaSensor::Reading live;live.source=0x40;live.pressurePa=101325;live.validity.measurement=true;page.updateSensor(live);page.updateWaveform(adc);
    require(!sensor->text().contains("historical"),"fresh connected measurement is live");
    require(adcPlot->property("sampleCount").toInt()==3,"live ADC frame received before disconnect");
    page.setTransportConnected(false);page.setConnectionState(false,false,"Disconnected");
    page.updateWaveform(adc);
    require(adcPlot->property("sampleCount").toInt()==0,"disconnected late frame cannot repaint the waveform");
    require(sensor->text().contains("historical")&&page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("No live waveform"),"transport-first disconnect clears the live waveform while retaining sensor history status");
    page.setTransportConnected(true);page.setConnectionState(false,false,"Version mismatch");
    require(page.findChild<QLabel*>("fpgaConnectionStatus")->text().contains("Writes disabled"),"opened incompatible USB is connected but explicitly forbids writes");
    page.setLanguage(false);page.setLanguage(true);
    require(sensor->text().contains("historical"),"language changes and reconnect cannot promote old cached measurement to live");
    page.setConnectionState(true,false);page.updateSensor(live);
    const auto waveformStatusAfterSensor = page.findChild<QLabel*>("fpgaWaveSummary32")->text();
    require(!sensor->text().contains("historical") &&
        (waveformStatusAfterSensor.contains("No live waveform") || waveformStatusAfterSensor.contains("Waiting for waveform")),
        "new sensor sample refreshes only its source while the waveform waits for a new frame");
    quint16 requestedSensor=0;bool requestedEnabled=false;
    QObject::connect(&page,&FpgaControlPage::sensorEnableRequested,&page,[&](quint16 source,bool enabled){requestedSensor=source;requestedEnabled=enabled;});
    for(quint16 source:{0x40,0x42,0x43,0x44,0x45})for(bool enabled:{true,false}) {
        page.setConnectionState(true,false);
        auto *button=page.findChild<QPushButton*>(QString(enabled?"fpgaSensorEnable%1":"fpgaSensorDisable%1").arg(source,4,16,QChar('0')));
        require(button&&button->isEnabled(),"each merged device row retains its enabled control");button->click();
        require(requestedSensor==source&&requestedEnabled==enabled,"merged rows retain per-device enable and disable routing");
    }
    page.setConnectionState(true,false);
    page.resize(1280,800);page.show();
    auto *outerTabs=page.findChild<QTabWidget*>("fpgaTabs");
    outerTabs->setCurrentIndex(2);parameterTabs->setCurrentIndex(0);app.processEvents();
    auto *channelRail=qobject_cast<QScrollArea*>(outerTabs->currentWidget())->verticalScrollBar();
    require(channelRail->maximum()==0 && !channelRail->isVisible(),"collapsed WMS has no vertical scroll range");
    const int collapsedHeight=parameterTabs->height();
    parameterTabs->setCurrentIndex(1);
    for (auto *bar : {outerTabs->tabBar(), parameterTabs->tabBar()}) {
        auto *motion = bar->findChild<QVariantAnimation *>(Qt::FindDirectChildrenOnly);
        require(motion && motion->duration() == 480 && motion->state() == QAbstractAnimation::Running,
                "both FPGA tab levels animate their selection");
        motion->setCurrentTime(motion->duration());
        const auto segment = bar->tabRect(bar->currentIndex());
        const auto image = bar->grab().toImage();
        const auto point = QPoint(segment.left() + 7, segment.center().y()) * image.devicePixelRatio();
        require(image.pixelColor(point) == VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceRaised,
                    page.property(VaporView::kAppDarkThemeProperty).toBool()), "FPGA uses the raised selection surface");
    }
    app.processEvents();
    require(parameterTabs->height()>collapsedHeight+20,"the parameter tabs follow the taller DLIA page");
    parameterTabs->setCurrentIndex(0);app.processEvents();
    require(parameterTabs->height()==collapsedHeight && channelRail->maximum()==0,"returning to WMS removes the DLIA scroll range");
    require(outerTabs->count()==5, "FPGA has five device-control tabs");
    auto *navigationBar = outerTabs->tabBar();
    require(navigationBar->objectName() == "fpgaSectionNavigation", "outer tabs have a dedicated segmented style");
    navigationBar->setFocus();
    QKeyEvent nextTab(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(navigationBar, &nextTab);
    require(outerTabs->currentIndex() == 3, "right arrow still switches FPGA sections");
    auto *management=page.findChild<QScrollArea*>("fpgaManagementScroll");
    require(management && page.findChild<QWidget*>("fpgaConnectionContainer")->isAncestorOf(management), "live status shares the connection row");
    QJsonObject state;
    for(int n=0;n<40;++n)state[QString::number(n)]=QJsonObject{{"message",0x1401},{"words",QJsonArray{0x40+n,0x93,0x44,1,0,0,0}}};
    page.setManagementState(state);app.processEvents();
    require(management->verticalScrollBar()->maximum()>0,"large status snapshots scroll within the top card");
    page.setManagementState({});
    outerTabs->setCurrentIndex(0);
    page.resize(720,540);page.show();app.processEvents();
    auto *sensorChoice=page.findChild<QComboBox*>("fpgaAdvancedSensor");auto *sensorForms=page.findChild<QWidget*>("fpgaAdvancedSensorStack");
    auto *advancedTabs=page.findChild<QTabWidget*>("fpgaTabs");const int previousTab=advancedTabs->currentIndex();advancedTabs->setCurrentIndex(4);
    require(advancedTabs->widget(0)->isAncestorOf(page.findChild<QWidget*>("fpgaRawStart"))
        && advancedTabs->widget(0)->isAncestorOf(page.findChild<QWidget*>("fpgaWavePlot32"))
        && advancedTabs->widget(1)->isAncestorOf(rate) && advancedTabs->widget(1)->isAncestorOf(apply)
        && advancedTabs->widget(1)->isAncestorOf(page.findChild<QWidget*>("fpgaTimeSetEdge"))
        && advancedTabs->widget(3)->isAncestorOf(applyAi8),"sampling, shared settings and AI8 have dedicated locations");
    sensorChoice->setCurrentIndex(0);app.processEvents();app.processEvents();const int shortForm=sensorForms->parentWidget()->height();
    sensorChoice->setCurrentIndex(3);app.processEvents();app.processEvents();
    require(sensorForms->parentWidget()->height()>shortForm,"advanced sensor card height follows the visible form rather than the longest hidden form");
    sensorChoice->setCurrentIndex(5);app.processEvents();app.processEvents();
    require(sensorForms->parentWidget()->height()<=shortForm,"SDFM300 receive-only form no longer reserves space for withdrawn TFA controls");
    sensorChoice->setCurrentIndex(0);advancedTabs->setCurrentIndex(previousTab);app.processEvents();
    for(bool dark : {false,true}) for(bool english : {false,true}) for(int scale : {100,130,150}) {
        page.setLanguage(english); page.setTheme(dark,scale);
        QFont font=app.font();font.setPointSizeF(app.font().pointSizeF()*scale/100.0);page.setFont(font);
        auto *tabs=page.findChild<QTabWidget*>();
        if (scale <= 130) {
            app.processEvents();
            const QStringList labels = english
                ? QStringList{"Sampling", "Common settings", "Channel settings", "Sensors", "Advanced controls"}
                : QStringList{"采样", "公共参数", "通道参数", "传感器", "高级控制"};
            require(navigationBar->geometry().left() == qRound(18 * scale / 100.0)
                        && navigationBar->geometry().right() < tabs->width() - 1,
                    "segmented navigation is left-aligned and sized to its labels");
            int lastRight = -1;
            for (int i = 0; i < labels.size(); ++i) {
                const QRect segment = navigationBar->tabRect(i);
                require(navigationBar->tabText(i) == labels[i] && navigationBar->rect().contains(segment)
                            && segment.left() > lastRight
                            && segment.width() >= navigationBar->fontMetrics().horizontalAdvance(labels[i]) + 20
                            && segment.height() >= navigationBar->fontMetrics().height() + 6,
                        "localized FPGA segments fit without clipping or overlap");
                lastRight = segment.right();
            }
        }
        for(int i=0;i<tabs->count();++i) {
            tabs->setCurrentIndex(i);
            const bool channelSettings=tabs->widget(i)->isAncestorOf(parameterTabs);
            for(int subtab=0;subtab<(channelSettings?parameterTabs->count():1);++subtab) {
                if(channelSettings)parameterTabs->setCurrentIndex(subtab);
                app.processEvents();
                auto *scroll=qobject_cast<QScrollArea*>(tabs->widget(i));
                require(scroll&&scroll->widgetResizable(),"all tabs remain scrollable at large fonts");require(scroll->viewport()->width()>0,"tab viewport remains visible");
                if (scale <= 130) {
                    auto checkPair = [&](const char *left, const char *right) {
                        auto *a=scroll->findChild<QWidget*>(left);
                        auto *b=scroll->findChild<QWidget*>(right);
                        require(a && b && a->isVisibleTo(scroll) && b->isVisibleTo(scroll)
                            && a->parentWidget()==b->parentWidget()
                            && a->geometry().right()<b->geometry().left()
                            && qAbs(a->geometry().center().y()-b->geometry().center().y())<=1,
                            "paired FPGA fields share a row without overlap");
                        for(auto *widget : {a,b})
                            require(widget->parentWidget()->rect().contains(widget->geometry())
                                && widget->width()>=widget->minimumSizeHint().width()
                                && widget->height()>=widget->minimumSizeHint().height(),
                                "FPGA controls and readbacks fit at both font sizes");
                    };
                    if(i==1) {
                        checkPair("fpgaAdcRate","fpgaAdcExpected0");
                        checkPair("fpgaAdcCnvTicks","fpgaAdcExpected1");
                        checkPair("fpgaTimeEdge","fpgaTimeTimeout");
                        checkPair("fpgaRegister1004","fpgaRegister100c");
                        auto *rate=scroll->findChild<QDoubleSpinBox*>("fpgaAdcRate");
                        require(rate->parentWidget()->parentWidget()->height()<=3*scale,
                            "ADC settings fit three editor rows plus header and hint");
                    } else if(i==3) {
                        checkPair("fpgaAi8Address","fpgaAi8Channel");
                        checkPair("fpgaAi8Interval","fpgaAi8Timeout");
                    } else if(i==4) {
                        checkPair("fpga0SosOrder","fpga0SosHz");
                        checkPair("fpga1SosOrder","fpga1SosHz");
                        checkPair("fpgaRegister6800","fpgaRegister6808");
                    }
                }
                if (channelSettings && subtab == 0) {
                    require(applyWms->geometry().right() < restore->geometry().left()
                        && applyWms->geometry().top() == restore->geometry().top()
                        && applyWms->width() >= applyWms->minimumSizeHint().width()
                        && restore->width() >= restore->minimumSizeHint().width(),
                        "both WMS actions fit side by side at narrow widths and scaled fonts");
                }
                for(const auto *name : {"fpgaDliaChannels","fpgaWaveChannels"}) {
                    auto *row=page.findChild<QHBoxLayout*>(name);
                    require(row&&row->count()==2,"each paired row contains two cards");
                    auto *first=row->itemAt(0)->widget(),*second=row->itemAt(1)->widget();
                    if(!first->isVisibleTo(&page))continue;
                    const QRect firstRect(first->mapTo(&page,QPoint()),first->size()),secondRect(second->mapTo(&page,QPoint()),second->size());
                    require(firstRect.top()==secondRect.top()&&firstRect.bottom()==secondRect.bottom()&&firstRect.right()<secondRect.left(),"paired cards remain side by side with equal heights across themes, languages and font scales");
                    require(qAbs(firstRect.width()-secondRect.width())<=1,"channel cards retain equal widths across themes, languages and font scales");
                }
                if(i==0)for(int channel=0;channel<2;++channel) {
                    auto *adc=page.findChild<QWidget*>(QString("fpgaWavePlot%1").arg(32+channel));
                    auto *h1=page.findChild<QWidget*>(QString("fpgaWavePlot%1").arg(48+channel));
                    auto *h2=page.findChild<QWidget*>(QString("fpgaWaveSecondPlot%1").arg(48+channel));
                    require(adc->height()==scale&&h1->height()==scale&&h2->height()==scale,"all three plots retain two-thirds height at each font scale");
                    require(h1->geometry().left()==h2->geometry().left()&&h1->width()==h2->width()
                        &&h1->geometry().bottom()<h2->geometry().top(),"harmonic plots fill the same column in vertical order");
                }
                if(i==3) {
                    require(!page.findChild<QComboBox*>("fpgaPressureSource") && !page.findChild<QComboBox*>("fpgaHumiditySource"),
                        "independent sensor card has no source selectors");
                    auto *grid=page.findChild<QGridLayout*>("fpgaSensorGrid");
                    require(grid&&grid->count()==28&&grid->rowCount()==7&&grid->columnCount()==4,"seven ordinary sensors include independent RD105");
                    auto *sensorBody=grid->parentWidget();
                    int previousBottom=-1;
                    for(int row=0;row<7;++row) {
                        int previousRight=-1;
                        const auto *reading=qobject_cast<QLabel*>(grid->itemAtPosition(row,1)->widget());
                        require(reading&&reading->parentWidget()==sensorBody&&!reading->wordWrap(),"sensor readings stay on one line in the shared card");
                        const int center=reading->geometry().center().y();
                        for(int column=0;column<4;++column) {
                            auto *widget=grid->itemAtPosition(row,column)->widget();const QRect rect=widget->geometry();
                            require(widget->parentWidget()==sensorBody&&rect.left()>previousRight&&qAbs(rect.center().y()-center)<=1,
                                "sensor names, readings and controls align in one row without overlap");
                            require(rect.top()>previousBottom,"device rows do not overlap at large fonts");previousRight=rect.right();
                        }
                        previousBottom=grid->itemAtPosition(row,3)->widget()->geometry().bottom();
                    }
                    auto *ai8Card=page.findChild<QLabel*>("fpgaSensor0046")->parentWidget()->parentWidget();
                    auto *address=page.findChild<QDoubleSpinBox*>("fpgaAi8Address");
                    require(address->parentWidget()->parentWidget()==ai8Card&&page.findChild<QPushButton*>("fpgaSetTemperature")->parentWidget()->parentWidget()==ai8Card,"AI8 reading, polling and temperature controls share one card");
                    const QRect ai8Rect(ai8Card->mapTo(&page,QPoint()),ai8Card->size());
                    auto *sensorCard=sensorBody->parentWidget();const QRect sensorRect(sensorCard->mapTo(&page,QPoint()),sensorCard->size());
                    require(ai8Rect.top()>sensorRect.bottom()&&ai8Rect.left()==sensorRect.left()&&ai8Rect.width()==sensorRect.width(),
                        "AI8 retains its separate full-width card below the combined sensors");
                }
            }
        }
        int previousRight=-1;
        for(auto *widget : QList<QWidget*>{devices,backend,scan,connect,disconnect}) {
            const QRect geometry(widget->mapTo(devices->parentWidget(),QPoint()),widget->size());
            require(qAbs(geometry.center().y()-devices->geometry().center().y())<=1,"FPGA connection controls share one row");
            require(geometry.left()>previousRight&&geometry.right()<devices->parentWidget()->width(),"connection row stays ordered without overlap or overflow");
            previousRight=geometry.right();
        }
        auto *connectionHeader=connectionStatus->parentWidget();
        require(connectionHeader->objectName()=="sectionTitleBar"&&discoveryStatus->parentWidget()==connectionHeader,"both connection status labels occupy the card title bar");
        auto *connectionTitle=connectionHeader->findChild<QLabel*>("sectionTitleLabel");
        previousRight=connectionTitle->geometry().right();
        for(auto *status : {discoveryStatus,connectionStatus}) {
            require(qAbs(status->geometry().center().y()-connectionTitle->geometry().center().y())<=1,"status text is vertically centered with the card title");
            require(status->geometry().left()>previousRight&&status->geometry().right()<connectionHeader->width(),"title-bar status labels stay ordered without overlap or overflow");
            previousRight=status->geometry().right();
        }
        require(backend->width()<devices->width(),"device selector receives more available width than backend");
        for(auto *button : {scan,connect,disconnect}) {
            require(button->text().isEmpty()&&!button->icon().isNull(),"connection actions render only their icons");
            require(button->width()==button->height()&&button->width()>=40,"icon actions retain square clickable targets");
            require(!button->toolTip().isEmpty()&&button->accessibleName()==button->toolTip(),"icon actions retain translated tooltips and accessible names");
            button->setAttribute(Qt::WA_UnderMouse,false);button->clearFocus();
            auto *body=button->parentWidget();
            const QPoint blankPoint=button->mapTo(body,QPoint(4,button->height()/2));
            const auto pixel=[](const QImage &image,const QPoint &point) {
                return image.pixelColor(qRound(point.x()*image.devicePixelRatio()),qRound(point.y()*image.devicePixelRatio())).rgb();
            };
            const bool enabled=button->isEnabled();
            for(bool active : {false,true}) {
                button->setEnabled(active);
                const auto idle=body->grab().toImage();
                require(pixel(idle,blankPoint)==pixel(idle,QPoint(1,blankPoint.y())),"idle and disabled line-icon actions have transparent backgrounds");
            }
            button->setDown(true);
            const auto pressed=body->grab().toImage();
            require(pixel(pressed,blankPoint)==VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceAlt,dark).rgb(),"pressing a line-icon action highlights its background");
            button->setDown(false);button->setEnabled(enabled);
        }
        for (auto *button : {scan, connect, disconnect}) {
            const auto image=button->icon().pixmap(button->iconSize(),QIcon::Normal).toImage();
            const auto expected=button==disconnect ? VaporView::AppThemeColor::ToolbarRed :
                (button==connect ? VaporView::AppThemeColor::ToolbarGreen : VaporView::AppThemeColor::Primary);
            bool expectedStroke=false;
            for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x) {
                const auto color=image.pixelColor(x,y);
                expectedStroke|=color.alpha()>200&&color.rgb()==VaporView::appThemeColor(expected,dark).rgb();
            }
            require(expectedStroke,"scan uses primary, connect uses toolbar green, and disconnect uses toolbar red");
        }
        for (const char *name : {"fpgaLinkDacsOnStart", "fpgaWaveformTrigger"}) {
            auto *box = page.findChild<QCheckBox *>(name);
            require(box && box->testAttribute(Qt::WA_Hover) && box->styleSheet().contains("image: none"), "FPGA checkboxes replace native indicators");
        }
        for (auto *icon : page.findChildren<QLabel *>("fpgaCardIcon"))
            require(!icon->pixmap().isNull(), "each FPGA card icon is loaded");
        require(scan->toolTip()==(english?QStringLiteral("Refresh devices"):QStringLiteral("刷新设备")),"switching language keeps icon-only refresh action localized");
        require(discoveryStatus->toolTip()==discoveryStatus->text()&&connectionStatus->toolTip()==connectionStatus->text(),"connection status tooltips preserve complete text");
        require(devices->toolTip().startsWith(devices->currentText()+"\n")&&devices->toolTip().contains("04B4:00F1"),"compact device selector retains its full name and existing connection guidance");
        for(auto *card : page.findChildren<QFrame*>("fpgaSectionCard")) {
            require(card->property("vaporViewTopLevelCard").toBool(),"FPGA sections use shared card shadow and radius behavior");
            auto *header=card->findChild<QWidget*>("sectionTitleBar");
            auto *title=header->findChild<QLabel*>("sectionTitleLabel");
            require(header->height()>=title->fontMetrics().height()+4,"scaled section titles fit inside their headers");
            require(title->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard)&&title->cursor().shape()==Qt::IBeamCursor,"card titles preserve shared selection and copying behavior");
        }
    }
    page.setFont(app.font());page.setTheme(false);page.setLanguage(false);
    page.findChild<QTabWidget*>("fpgaTabs")->setCurrentIndex(0);
    auto pair=wave;pair.format=0;pair.bytesPerPoint=8;pair.pointBytes.clear();
    for(qint32 value:{10,20,30,40})appendWord(pair.pointBytes,value);
    page.updateWaveform(pair);app.processEvents();
    require(plot->property("sampleMaximum").toDouble()==30&&secondPlot->property("sampleMaximum").toDouble()==40,"format0 renders both harmonics together");
    require(plot->mapTo(&page,QPoint()).x()==secondPlot->mapTo(&page,QPoint()).x()
        &&plot->mapTo(&page,QPoint()).y()+plot->height()<secondPlot->mapTo(&page,QPoint()).y()
        &&plot->height()==100&&secondPlot->height()==100,"harmonics are stacked with compact equal-height plots");
    const auto beforeSimulation=page.configuration().toJson();
    page.setUiTestState(true,false,false,1000);
    auto *simulation=page.uiTestController();
    require(simulation&&simulation->thread()!=QThread::currentThread()&&!page.uiTestConnected()&&page.findChild<QPushButton*>("fpgaConnect")->isEnabled(),"UI test starts disconnected with an idle board");
    require(plot->property("sampleCount").toInt()==0,"entering UI test does not manufacture a waveform");
    const auto wait=[&](auto done,const char *message,int timeout=12000) {
        QElapsedTimer timer;timer.start();
        while(!done()&&timer.elapsed()<timeout){app.processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
        require(done(),message);
    };
    int wireCommands=0;
    QObject::connect(simulation,&VaporView::Ground::Devices::FpgaDeviceController::rawCommand,&page,[&]{++wireCommands;});
    const auto operation=[&](const QJsonObject& request) {
        const int before=wireCommands;page.simulateOperation(request);
        wait([&]{return !page.uiTestBusy()&&(request.value("op")!="connect"||page.uiTestReady());},"UI operation waits for actual command responses and readback");
        if(request.value("op")!="disconnect")require(wireCommands>before,"UI operation traverses real VLP1 wire commands");
    };
    quint32 capabilities = 0;
    QObject::connect(simulation, &VaporView::Ground::Devices::FpgaDeviceController::capabilitiesUpdated,
                     &page, [&](quint32 bits) { capabilities = bits; });
    operation({{"op","connect"}});
    require(page.uiTestReady(),"UI test completes the real controller handshake");
    const auto& ids = page.uiTestHardwareValues();
    require((capabilities & VaporView::FpgaExtensions::DliaNative) && ids.value(0x4000) == 0x00200102 &&
            ids.value(0x4100) == 0x00210102 && ids.value(0x3000) == 0x00120106 && ids.value(0x3100) == 0x00130106,
            "UI simulator advertises native DLIA, independent ADC 1.2 and DAC 1.6");
    FpgaControlConfig native;
    native.dlia[0].outputRateHz = native.dlia[1].outputRateHz = 0;
    operation({{"op","configure"},{"section","dlia"},{"configuration",native.toJson()}});
    require(ids.contains(0x501c) && ids.contains(0x511c) && !ids.value(0x501c) && !ids.value(0x511c),
            "UI simulator accepts ADC 1:1 on both DLIA channels");
    FpgaControlConfig wireConfig;wireConfig.backend="simulator";page.setConfiguration(wireConfig);
    operation({{"op","configure"},{"section","all"},{"configuration",wireConfig.toJson()}});
    for(quint32 base:{0x2000u,0x3000u,0x4000u,0x5000u,0x6000u,0x6100u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u})
        require(page.uiTestHardwareValues().value(base+4)==0,"opening FPGA does not enable any device");
    {
        const auto route=QObject::connect(&page,&FpgaControlPage::operationRequested,&page,[&](const QJsonObject& request){page.simulateOperation(request);});
        const auto heartbeat=QObject::connect(&page,&FpgaControlPage::motorHeartbeatRequested,&page,[&]{page.simulateOperation({{"op","motor_heartbeat"}});});
        int moves=0;
        const auto commands=QObject::connect(simulation,&VaporView::Ground::Devices::FpgaDeviceController::rawCommand,&page,[&](quint64,const QByteArray& bytes) {
            VaporView::FpgaVlp1::StreamParser parser;
            for(const auto& frame:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size()))
                if(frame.header.source==0x47&&frame.header.message==12&&frame.payload.size()==8&&qFromLittleEndian<quint32>(frame.payload.data())==1)++moves;
        });
        operation({{"op","motor_config"},{"frequency",20}});
        page.findChild<QPushButton*>("fpgaMotorEnable")->click();
        wait([&]{return !page.uiTestBusy()&&page.uiTestHardwareValues().value(0x6704)==1;},"simulated motor enable completes through actual controller results");
        motorSteps->setValue(40);auto *run=page.findChild<QPushButton*>("fpgaMotorRun");run->click();run->click();
        wait([&]{return !page.uiTestBusy()&&page.findChild<QLabel*>("fpgaMotorProgress")->text().contains(QStringLiteral("预计进度"));},"simulated MOVE acknowledgement enters the local running estimate");
        require(moves==1&&!run->isEnabled(),"UI simulator sends one MOVE and retains the physical movement guard after the command completes");
        QElapsedTimer clock;clock.start();while(clock.elapsed()<250){app.processEvents();QThread::msleep(1);}
        require(!page.uiTestBusy(),"simulated heartbeat forwarding does not fabricate a foreground busy transaction");
        wait([&]{return run->isEnabled();},"natural simulated idle readback confirms completion without a new query",5000);
        require(moves==1&&!(page.uiTestHardwareValues().value(0x673c)&8),"host heartbeats keep the estimated two-second motion alive without retries");
        page.findChild<QPushButton*>("fpgaMotorDisable")->click();wait([&]{return !page.uiTestBusy();},"simulated motor is disabled before restoring the test fixture");
        QObject::disconnect(commands);QObject::disconnect(heartbeat);QObject::disconnect(route);
    }
    operation({{"op","sensor"},{"source",0x40},{"enabled",true}});
    page.setLanguage(true);
    wait([&]{return sensor->text().contains("Valid measurement");},"sensor display comes from decoded protocol data");
    require(page.uiTestHardwareValues().value(0x6404)==0,"single device startup preserves other channels");
    operation({{"op","sensor"},{"source",0x40},{"enabled",false}});
    operation({{"op","sensor_config"},{"source",0x40},{"baud",4800}});
    require(page.uiTestHardwareValues().value(0x6010)==4800,"UI settings are committed and read back through the protocol");
    operation({{"op","disconnect"}});
    operation({{"op","connect"},{"recover",false}});
    require(page.uiTestHardwareValues().value(0x6010)==4800&&page.uiTestHardwareValues().value(0x6004)==0,"USB reconnect preserves configuration and stopped device state");
    operation({{"op","sensor"},{"source",0x40},{"enabled",true}});
    operation({{"op","dac"},{"channel",0},{"enabled",true}});
    operation({{"op","acquisition"},{"enabled",true}});
    QSet<quint32> rawCycles;bool wireGap=false;
    QObject::connect(simulation,&VaporView::Ground::Devices::FpgaDeviceController::rawUsbBytes,&page,[&,parser=VaporView::FpgaVlp1::StreamParser{}](quint64,const QByteArray& bytes) mutable {
        for(const auto& f:parser.feed(reinterpret_cast<const std::uint8_t*>(bytes.constData()),bytes.size()))
            if(f.header.source==0x20&&f.header.message==0x1000&&f.payload.size()>=28&&!rawCycles.contains(f.header.cycleId)) {
                rawCycles.insert(f.header.cycleId);wireGap|=qFromLittleEndian<quint16>(f.payload.data()+16)>0;
            }
    });
    operation({{"op","raw"},{"enabled",true}});
    wait([&]{return adcPlot->property("sampleCount").toInt()>0&&plot->property("sampleCount").toInt()>0;},"ADC and DLIA use the production parser and assembler");
    bool incompleteRaw=false;
    QObject::connect(simulation,&VaporView::Ground::Devices::FpgaDeviceController::waveformUpdated,&page,[&](const auto& wave) {
        if(wave.source==0x20&&!wave.complete)incompleteRaw=true;
    });
    page.simulateOperation({{"op","missing_cycle"}});
    wait([&]{return wireGap;},"fault injection drops an actual first fragment from a multi-fragment RAW cycle");
    operation({{"op","raw"},{"enabled",false}});
    wait([&]{return incompleteRaw;},"normal stop/drain flushes the incomplete cycle through the production assembler");
    operation({{"op","raw"},{"enabled",true}});
    page.simulateOperation({{"op","latch_dlia"}});
    wait([&]{return plot->property("sampleCount").toInt()==0;},"protocol fault clears invalid DLIA display");
    operation({{"op","acquisition"},{"enabled",false}});
    operation({{"op","acquisition"},{"enabled",true}});
    wait([&]{return plot->property("sampleCount").toInt()>0;},"normal stop/reset/start sequence clears DLIA latch");
    operation({{"op","raw"},{"enabled",true}});
    wait([&]{return adcPlot->property("sampleCount").toInt()>0;},"RAW restarts through normal control");
    operation({{"op","raw"},{"enabled",false}});
    require(adcPlot->property("sampleCount").toInt()==0&&page.findChild<QLabel*>("fpgaWaveSummary32")->text().contains("No live waveform"),"RAW stop clears the live plot");
    page.setUiTestState(true,false,true,75000);
    wait([&]{return sensor->text().contains("Invalid measurement");},"partial fault enters through wire validity flags");
    page.setUiTestState(true,false,false,75100);
    wait([&]{return sensor->text().contains("Valid measurement");},"removing a fault restores actual decoded measurements");
    page.setUiTestState(true,true,false,75200);
    wait([&]{return sensor->text().contains("historical",Qt::CaseInsensitive);},"stalled wire data expires through the normal sample freshness timer",7000);
    operation({{"op","refresh"}});
    require(page.uiTestReady(),"stalled measurements do not fake a USB disconnection");
    page.setUiTestState(true,false,false,75300);
    wait([&]{return sensor->text().contains("Valid measurement")&&!sensor->text().contains("historical",Qt::CaseInsensitive);},"new wire samples recover from a data stall");
    operation({{"op","disconnect"}});
    operation({{"op","connect"},{"recover",false}});
    require(page.uiTestHardwareValues().value(0x6004)==1,"reconnect preserves a running sensor");
    page.setUiTestState(false);
    require(!page.uiTestController()&&page.configuration().toJson()==beforeSimulation&&adcPlot->property("sampleCount").toInt()==0,"leaving UI test destroys its isolated controller, restores configuration and clears data");
    { FpgaControlPage pending;pending.setUiTestState(true);pending.simulateOperation({{"op","connect"}}); }
    app.processEvents(); // Pending worker results must not outlive their page.

    page.close();std::puts("FPGA control page tests passed");return 0;
}
