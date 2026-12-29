#include "test_settings_sandbox.h"
#include "ground/main/MainWindow.h"
#include "ground/main/GroundMainWindowState.h"
#include "ground/main/UiTestReplayWindow.h"
#include "ground/map/Map3DController.h"
#include "ground/wave/WaterProfileAccumulator.h"
#include "IndependentCalibrationFixture.h"
#include <QtNetwork/QTcpServer>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>

#include <cstdlib>
#include <iostream>

namespace
{

void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void processEventsFor(int timeoutMs)
{
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
    while (QDateTime::currentMSecsSinceEpoch() < deadline)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

QAction* findActionByText(QWidget* root, const QStringList& expectedTexts)
{
    const QList<QAction*> actions = root->findChildren<QAction*>();
    for (QAction* action : actions)
    {
        if (action && expectedTexts.contains(action->text()))
        {
            return action;
        }
    }
    return nullptr;
}

QWidget* findMap3DWindow()
{
    const QWidgetList topLevelWidgets = QApplication::topLevelWidgets();
    for (QWidget* widget : topLevelWidgets)
    {
        if (widget && widget->objectName() == QStringLiteral("map3DWindow"))
        {
            return widget;
        }
    }
    return nullptr;
}

VaporView::EpsilonData makeSample(double latitudeDeg)
{
    VaporView::EpsilonData sample;
    sample.valid = true;
    sample.latitude_deg = latitudeDeg;
    sample.longitude_deg = 116.3;
    sample.height_m = 45.0;
    sample.gnss_fix_code = 6;
    sample.gnss_satellites = 12;
    sample.hdop = 0.9;
    sample.vdop = 1.1;
    sample.yaw_deg = 91.0;
    return sample;
}

VaporView::TelemetryBasic makeRemoteTelemetry(double latitudeDeg, quint64 hostTimeUs)
{
    VaporView::TelemetryBasic telemetry;
    telemetry.host_time_us = hostTimeUs;
    telemetry.epsilon_time_us = hostTimeUs - 2000;
    telemetry.validity_flags = VaporView::BasicHasEpsilonTime |
                               VaporView::BasicHasPosition |
                               VaporView::BasicHasGnssQuality |
                               VaporView::BasicHasAttitude;
    telemetry.latitude_deg = latitudeDeg;
    telemetry.longitude_deg = 116.4;
    telemetry.height_m = 50.0;
    telemetry.gnss_fix_code = 6;
    telemetry.gnss_satellites = 14;
    telemetry.hdop = 0.8f;
    telemetry.vdop = 1.0f;
    telemetry.roll_deg = 1.5f;
    telemetry.pitch_deg = -2.0f;
    telemetry.yaw_deg = 93.0f;
    return telemetry;
}

} // namespace

namespace VaporView::Ground {
struct Map3DLivePipelineTest {
    static void advance(MainWindow& window, quint64 clockUs) { window.flushFlightPositions(clockUs); }
    static void run(MainWindow& window, IndependentCalibrationTest::Rig& rig)
    {
        auto& state = *window.state_;
        auto& map = *state.map3d_controller_;
        const auto pending = [&]() -> const Geo::TrajectoryRenderSample& {
            require(map.pending_samples_.size() == 1, "one frozen render sample per flush interval");
            return map.pending_samples_.back();
        };
        QTcpServer server;
        require(server.listen(QHostAddress::LocalHost, 0), "loopback Sky endpoint");
        window.onDataSourceModeChanged(1);
        auto *remote = window.testRemoteSkyController();
        require(remote->openTcp(QStringLiteral("127.0.0.1"), server.serverPort()), "open real remote controller path");
        auto config = SkyConfig::defaults();
        config.sensor_transport_path = SensorTransportPath::FpgaRelay;
        window.testInjectRemoteSkyConfig(config.toJson());
        emit remote->fpgaStatusUpdated({{"ready", true}, {"connected", true}, {"simulation", false}});
        require(window.isRemoteSkyMode() && window.isFpgaRelayPath(), "remote relay is active");
        auto packet = makeRemoteTelemetry(39.91, 3000000);
        packet.validity_flags |= BasicHasPressure | BasicHasLidar | BasicHasTemperature | BasicHasHumidity;
        packet.pressure_hpa = 970;
        packet.lidar_distance_m = 12;
        packet.temperature_c = 99;
        packet.humidity_percent = 98;
        FpgaSensor::Reading raw;
        raw.validity.structure = raw.validity.measurement = true;
        raw.source = 0x41;
        raw.kind = FpgaSensor::SensorKind::Hc2a;
        raw.hostSampleUs=2900000;
        raw.temperatureC = 20;
        raw.humidityPct = 45;
        emit remote->fpgaSensorUpdated(raw);
        auto internal = raw;
        internal.source = 0x44;
        internal.kind = FpgaSensor::SensorKind::Sht45;
        internal.temperatureC = 70;
        internal.humidityPct = 71;
        emit remote->fpgaSensorUpdated(internal);
        internal.source = 0x43;
        internal.kind = FpgaSensor::SensorKind::Bmp390;
        internal.pressurePa = 88000;
        emit remote->fpgaSensorUpdated(internal);
        auto aux = raw;
        aux.source = 0x40;
        aux.kind = FpgaSensor::SensorKind::Ptb210;
        aux.pressurePa = 90000;
        emit remote->fpgaSensorUpdated(aux);
        aux.source = 0x45;
        aux.kind = FpgaSensor::SensorKind::Sdfm300;
        aux.distanceMm = 2000;
        emit remote->fpgaSensorUpdated(aux);
        auto navOnly = makeRemoteTelemetry(39.90, 2900000);
        navOnly.position_sample_us=navOnly.host_time_us;
        emit remote->basicTelemetryUpdated(navOnly);
        advance(window,navOnly.host_time_us+1000001);
        require(pending().heat.pressureHpa == 900 && std::isnan(pending().heat.lidarDistanceM),
                "raw relay readings survive Basic packets without auxiliary flags");
        packet.position_sample_us=packet.pressure_sample_us=packet.lidar_sample_us=packet.host_time_us;
        emit remote->basicTelemetryUpdated(packet);
        advance(window,packet.host_time_us+1000001);
        auto snapshot = window.map3DLiveTelemetrySnapshot();
        require(snapshot.hasTemperature && snapshot.temperatureC == 20 && snapshot.humidityRh == 45 &&
                snapshot.temperatureSource.contains("HC2A") && snapshot.pressureHpa == 970 && !snapshot.hasLidar,
                "remote sidebar uses external HC2A and same-packet PTB210 but ignores old distance flags");
        const auto first = pending();
        require(first.heat.temperatureC == 20 && first.heat.humidityRh == 45 && first.heat.pressureHpa == 970 &&
                std::isnan(first.heat.lidarDistanceM) && std::isnan(first.heat.inSituWaterConcentration) &&
                std::isnan(first.heat.columnWaterConcentration) && first.heat.calibrationEpoch == 0,
                "same-packet measurements reach track without a calibration");

        rig.service->setDevice(true, rig.transport);
        rig.service->synchronize();
        const auto file = rig.complete();
        rig.service->selectFile(file.filename);
        rig.service->synchronize();
        QCoreApplication::sendPostedEvents(nullptr,QEvent::MetaCall);
        const quint64 t=1700000000000000ULL+rig.now.load()*1000;
        packet.position_sample_us=packet.host_time_us=t-250000;
        packet.height_m=-10;
        emit remote->basicTelemetryUpdated(packet);
        rig.pair(5,4);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::MetaCall);
        require(state.pending_profile_.contains(t),"1368 waits for navigation after its acquisition");
        packet.position_sample_us=packet.host_time_us=t+750000;
        packet.pressure_sample_us=packet.lidar_sample_us=t+750000;
        packet.height_m=30;
        emit remote->basicTelemetryUpdated(packet);
        // The raw sensor report arrives after the navigation packet, with an earlier acquisition time.
        raw.hostSampleUs=t+700000; raw.temperatureC=22; raw.humidityPct=46;
        emit remote->fpgaSensorUpdated(raw);
        advance(window,packet.host_time_us+1000001);
        const auto calibrated=pending();
        const auto close=[](double a,double b){return std::abs(a-b)<1e-7;};
        require(calibrated.heat.calibrationEpoch>0 && close(calibrated.heat.inSituWaterConcentration,10) &&
                std::isnan(calibrated.heat.columnWaterConcentration) && calibrated.heat.temperatureC==22,
                "nearest airborne times include late reports and only the in-situ reading");
        const auto profile=map.profile_provider_(0,5);
        require(profile.calibrationSelected && profile.unit==QStringLiteral("ppmv·m") && profile.channels[0].hasLatest &&
                close(profile.channels[0].latestHeightM,0) && !profile.channels[0].rawPoints.isEmpty() &&
                !profile.channels[1].hasLatest && profile.channels[1].layers.isEmpty(),
                "only 1368 is drawn at its interpolated navigation altitude");
        packet.position_sample_us=packet.host_time_us=t+1700000;
        emit remote->basicTelemetryUpdated(packet);
        advance(window,packet.host_time_us+1000001);
        require(pending().heat.humidityRh==46 && std::isnan(pending().heat.inSituWaterConcentration),
                "exactly one second is usable and expired water is independent");
        ++packet.position_sample_us; ++packet.host_time_us;
        emit remote->basicTelemetryUpdated(packet);
        advance(window,packet.host_time_us+1000001);
        require(std::isnan(pending().heat.humidityRh),"one microsecond beyond the limit is unavailable");
        packet.gnss_fix_code = 0;
        emit remote->basicTelemetryUpdated(packet);
        require(std::isnan(pending().heat.inSituWaterConcentration) && std::isnan(pending().heat.lidarDistanceM),
                "invalid-fix marker never carries science values");

        // No navigation packets are sent while the visible map's real timer runs.
        packet.validity_flags &= ~BasicHasPosition;
        emit remote->basicTelemetryUpdated(packet);
        state.current_ptb_.timestamp -= std::chrono::milliseconds(3001);
        int calls = 0;
        Map3D::Map3DLiveTelemetrySnapshot delivered;
        auto original = map.telemetry_provider_;
        map.setLiveTelemetryProvider([&] { ++calls; return delivered = original(); });
        int initial = calls;
        processEventsFor(700);
        require(calls > initial && !delivered.hasPosition && !delivered.hasLidar && delivered.hasPressure && delivered.pressureStale,
                "visible sidebar advances independently of navigation and marks expired pressure");
        map.setLiveTelemetryProvider(original);

        window.openUiTestSourceWindow();
        auto *replay = state.ui_test_source_window_;
        replay->resetSource(true);
        UiTestReplayWindow::Sample historical{};
        historical.stream = UiTestReplayWindow::Stream::Sensors;
        historical.timestamp = 123000;
        historical.fields = {{"epsilon_valid", "true"}, {"nav_lat_deg", "33"}, {"nav_lon_deg", "115"}, {"nav_height_m", "40"},
                             {"gnss_fix", "RTK_FIXED"}, {"sdfm300_valid", "true"}, {"sdfm300_distance_m", "15"},
                             {"hc2a_temperature_c", "10"}, {"hc2a_humidity_rh", "50"}, {"ptb_pressure_hpa", "950"}};
        require(rig.service->liveSnapshot().inSitu1368.valid, "live concentration still exists while replaying history");
        replay->present(historical);
        const auto history = pending();
        require(history.navigation.recordTimestampUs == 123000 && std::isnan(history.heat.lidarDistanceM) && history.heat.temperatureC == 10 &&
                history.heat.pressureHpa == 950 && history.heat.calibrationEpoch == 0 && std::isnan(history.heat.columnWaterConcentration) &&
                std::isnan(history.heat.inSituWaterConcentration), "Session presenter binds only historical measurements");
        replay->resetSource(false);
        require(!window.map3DLiveTelemetrySnapshot().hasLidar, "leaving replay clears historical distance");
        replay->close();
        remote->close();
        window.onDataSourceModeChanged(0);
    }
};
} // namespace VaporView::Ground

int main(int argc, char** argv)
{
    qputenv("VAPORVIEW_MAP3D_HEADLESS_TEST", "1");

    QTemporaryDir settingsDir;
    require(settingsDir.isValid(), "temporary settings directory");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDir.path());

    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("VaporViewMap3DLiveTest"));
    app.setApplicationName(QStringLiteral("main_window_map3d_live_test"));

    IndependentCalibrationTest::Rig rig;
    MainWindow window(nullptr, rig.service);
    window.resize(1000, 700);
    window.show();
    processEventsFor(200);

    QAction* mapAction = findActionByText(&window,
                                          {QStringLiteral("三维地图"),
                                           QStringLiteral("3D Map")});
    require(mapAction != nullptr, "3D map action exists");
    mapAction->trigger();
    processEventsFor(100);

    QWidget* mapWindow = findMap3DWindow();
    require(mapWindow != nullptr && mapWindow->isVisible(), "3D map window opens");
    QLabel* mapStatusLabel = mapWindow->findChild<QLabel*>(QStringLiteral("map3DStatusLabel"));
    require(mapStatusLabel != nullptr, "3D map status label exists");
    auto* diagnosticsAction = mapWindow->findChild<QAction*>(QStringLiteral("map3DDiagnosticsAction"));
    require(diagnosticsAction != nullptr, "3D map diagnostics action exists");
    const auto diagnosticsText = [&] {
        diagnosticsAction->trigger();
        auto* diagnostics = mapWindow->findChild<QPlainTextEdit*>();
        require(diagnostics != nullptr, "3D map diagnostics text exists");
        const QString text = diagnostics->toPlainText();
        diagnostics->window()->hide();
        return text;
    };

    window.testMaybeForwardMap3DSampleForMap3D(makeSample(39.900001), 1000000);
    window.testMaybeForwardMap3DSampleForMap3D(makeSample(39.900002), 1005000);
    window.testMaybeForwardMap3DSampleForMap3D(makeSample(39.900003), 1010000);

    VaporView::Ground::Map3DLivePipelineTest::advance(window,2010001);
    require(window.testPendingMap3DSampleCount() == 1,
            "3D map live forwarding keeps only the latest pending sample per flush interval");
    require(window.testLatestPendingMap3DRecordTimestampUs() == 1010000,
            "3D map live forwarding retains the newest pending sample timestamp");
    require(window.testMap3DFlushTimerActive(),
            "3D map flush timer starts after a valid live sample");

    VaporView::TelemetryBasic remoteTelemetry = makeRemoteTelemetry(39.910001, 2010000);
    window.testOnRemoteBasicTelemetryUpdatedForMap3D(remoteTelemetry);
    require(window.testPendingMap3DSampleCount() == 1,
            "remote sky telemetry forwards one pending 3D map sample");
    require(window.testLatestPendingMap3DRecordTimestampUs() == 2010000,
            "remote sky telemetry uses host timestamp for the pending 3D map sample");
    processEventsFor(80);
    require(diagnosticsText().contains(QStringLiteral("姿态来源： 欧拉角")),
            "flushed remote sky telemetry reports Euler aircraft attitude source");

    VaporView::EpsilonData invalidSample = makeSample(39.900004);
    invalidSample.valid = false;
    window.testMaybeForwardMap3DSampleForMap3D(invalidSample, 1015000);
    require(window.testPendingMap3DSampleCount() == 0,
            "invalid live sample clears pending 3D map samples");
    require(!window.testMap3DFlushTimerActive(),
            "invalid live sample stops the 3D map flush timer");
    require(window.testLastMap3DDropReason() == QStringLiteral("epsilon invalid"),
            "invalid live sample records a 3D map drop reason");
    require(diagnosticsText().contains(QStringLiteral("最近丢弃原因： epsilon invalid")),
            "3D map diagnostics report invalid live sample drop reason");

    VaporView::EpsilonData invalidFixSample = makeSample(39.900005);
    invalidFixSample.gnss_fix_code = 0;
    window.testMaybeForwardMap3DSampleForMap3D(invalidFixSample, 1018000);
    require(window.testPendingMap3DSampleCount() == 1,
            "live sample with invalid GNSS fix but valid LLH queues for 3D marker display");
    require(window.testLatestPendingMap3DRecordTimestampUs() == 1018000,
            "invalid-fix live sample retains its timestamp while queued");
    require(window.testMap3DFlushTimerActive(),
            "invalid-fix live sample starts the 3D map flush timer");
    require(window.testLastMap3DDropReason().isEmpty(),
            "invalid-fix live sample is not treated as a dropped 3D map sample");
    processEventsFor(80);
    require(mapStatusLabel->text().contains(QStringLiteral("定位 无效")),
            "3D map status reports the forwarded invalid GNSS fix");
    require(diagnosticsText().contains(QStringLiteral("无效或不可用： 1")),
            "3D map diagnostics count invalid GNSS fixes as marker samples");

    window.testMaybeForwardMap3DSampleForMap3D(makeSample(39.900005), 1020000);
    VaporView::Ground::Map3DLivePipelineTest::advance(window,2020001);
    require(window.testPendingMap3DSampleCount() == 1,
            "valid live sample queues after invalid sample reset");

    VaporView::TelemetryBasic ecefOnlyRemote = makeRemoteTelemetry(39.920001, 2020000);
    ecefOnlyRemote.validity_flags = VaporView::BasicHasEpsilonTime |
                                    VaporView::BasicHasEcef |
                                    VaporView::BasicHasGnssQuality;
    ecefOnlyRemote.latitude_deg = 0.0;
    ecefOnlyRemote.longitude_deg = 0.0;
    ecefOnlyRemote.height_m = 0.0;
    ecefOnlyRemote.ecef_x_m = -2170000.0;
    ecefOnlyRemote.ecef_y_m = 4380000.0;
    ecefOnlyRemote.ecef_z_m = 4070000.0;
    window.testOnRemoteBasicTelemetryUpdatedForMap3D(ecefOnlyRemote);
    require(window.testPendingMap3DSampleCount() == 0,
            "remote telemetry without BasicHasPosition clears pending samples and does not inject a 0/0/0 3D map point");
    require(!window.testMap3DFlushTimerActive(),
            "remote telemetry without position leaves the 3D map flush timer stopped");
    require(window.testLastMap3DDropReason() == QStringLiteral("missing BasicHasPosition"),
            "remote telemetry without position records a 3D map drop reason");
    require(diagnosticsText().contains(QStringLiteral("最近丢弃原因： missing BasicHasPosition")),
            "3D map diagnostics report remote telemetry drop reason");

    VaporView::Ground::Map3DLivePipelineTest::run(window, rig);

    mapWindow->hide();
    window.testMaybeForwardMap3DSampleForMap3D(makeSample(39.900006), 1025000);
    require(window.testPendingMap3DSampleCount() == 0,
            "hidden 3D map window clears pending live samples");
    require(!window.testMap3DFlushTimerActive(),
            "hidden 3D map window stops live sample flush timer");

    mapWindow->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    processEventsFor(200);
    window.close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    processEventsFor(200);
    std::cout << "main_window_map3d_live_test passed\n";
    return 0;
}
