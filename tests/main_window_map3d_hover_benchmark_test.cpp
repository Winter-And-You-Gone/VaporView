#include "test_settings_sandbox.h"
#include "ground/main/MainWindow.h"
#include "ground/map/Map3DController.h"
#include "map3d/Map3DWindow.h"
#include "shared/diagnostics/UiStallTracer.h"

#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QWindow>

#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
using VaporView::Diagnostics::MapTraceBucket;
using VaporView::Diagnostics::UiStallTracer;
using VaporView::Map3D::Map3DWindow;
using VaporView::Map3D::OsgEarthViewWidget;

void require(bool condition, const QString& message)
{
    if (!condition) throw std::runtime_error(message.toStdString());
}

// A blocking Qt dispatcher is important here: the tracer measures awake -> aboutToBlock.
void runLoop(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

template<class Predicate>
void waitFor(Predicate ready, int timeoutMs, const QString& message)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        require(timer.elapsed() < timeoutMs, message);
        runLoop(8);
    }
}

void writeFile(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    require(QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
            && file.write(data) == data.size() && file.commit(),
            QStringLiteral("Cannot write %1: %2").arg(path, file.errorString()));
}

struct Session {
    QPoint originalCursor = QCursor::pos();
    ~Session()
    {
        UiStallTracer::disableAndFlush();
        QCursor::setPos(originalCursor);
        VaporView::Ground::Map3DController::shutdownBackgroundJobs();
    }
};

void activate(QWidget& window)
{
    window.raise();
    window.activateWindow();
    waitFor([&] { return QApplication::activeWindow() == &window; }, 1500,
            "Could not activate " + window.objectName());
}

QPoint center(QWidget& widget)
{
    return widget.mapToGlobal(widget.rect().center());
}

bool hit(QWidget& widget, const QPoint& global)
{
    auto* actual = QApplication::widgetAt(global);
    return actual && (actual == &widget || widget.isAncestorOf(actual));
}

struct Pointer {
    bool native = true;
    QPointer<QWidget> previous;

    void move(QWidget& target)
    {
        const QPoint global = center(target);
        require(hit(target, global), "Hover target is occluded or off-screen: " + target.objectName());
        if (native) {
            QCursor::setPos(global);
            native = QCursor::pos() == global;
        }
        // Private Win32 test desktops cannot always warp the system cursor. In that case,
        // deliver the same crossing to the widget actually under our virtual pointer.
        if (!native && previous != &target) {
            if (previous) {
                QEvent leave(QEvent::Leave);
                QCoreApplication::sendEvent(previous, &leave);
            }
            QEnterEvent enter(target.mapFromGlobal(global), target.window()->mapFromGlobal(global), global);
            QCoreApplication::sendEvent(&target, &enter);
        }
        previous = &target;
        QMouseEvent motion(QEvent::MouseMove, target.mapFromGlobal(global),
                           target.window()->mapFromGlobal(global), global,
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &motion);
    }
};

struct Buttons {
    QWidget* title = nullptr;
    QWidget* side = nullptr;
    QList<QWidget*> participants;

    explicit Buttons(MainWindow& window)
    {
        title = window.findChild<QToolButton*>("titleBarMenuButton");
        for (auto* button : window.findChildren<QToolButton*>())
            if (button->property("_vv_title_bar_hover_button").toBool()) participants << button;
        for (auto* button : window.findChildren<QPushButton*>("appSidebarButton")) {
            if (!button->property("_vv_sidebar_hover_button").toBool()) continue;
            participants << button;
            if (!side && button->isVisible() && button->isEnabled() && !button->isChecked())
                side = button;
        }
        require(title && side && participants.contains(title), "Missing title or sidebar hover participant");
    }

    int residuals(const QWidget* expected) const
    {
        int count = 0;
        for (auto* button : participants) {
            if (button != expected && button->isVisible() &&
                hovered(*button))
                ++count;
        }
        return count;
    }

    static bool hovered(const QWidget& button)
    {
        const char* property = button.property("_vv_title_bar_hover_button").toBool() ? "titleBarHover" : "_vv_hover";
        return button.property(property).toBool();
    }
};

void configureOffline(const QTemporaryDir& temp)
{
    QSettings("VaporViewImprove", "MainWindow").setValue("font_scale_percent", 100);
    const QString earth = temp.filePath("benchmark.earth");
    const QString vrtPath = QStringLiteral("resources/maps/natural_earth/NE2_50M_SR_W/NE2_50M_SR_W.vrt");
    QFileInfo vrt(QDir(QCoreApplication::applicationDirPath()).filePath(vrtPath));
    if (!vrt.isFile())
        vrt.setFile(QDir(QStringLiteral(VAPORVIEW_SOURCE_DIR)).filePath(vrtPath));
    require(vrt.isFile(), QStringLiteral("Missing Natural Earth imagery: %1").arg(vrtPath));
    const QString url = QDir::fromNativeSeparators(vrt.absoluteFilePath()).toHtmlEscaped();
    // A custom filename pins this scene instead of letting startup select a built-in Earth file.
    writeFile(earth, QStringLiteral("<map name=\"VaporView Natural Earth\">\n"
                                    "  <GDALImage name=\"Natural Earth II 1:50m shaded relief with water\">\n"
                                    "    <url>%1</url>\n"
                                    "    <interpolation>bilinear</interpolation>\n"
                                    "  </GDALImage>\n"
                                    "</map>\n").arg(url).toUtf8());
    QSettings map(QSettings::defaultFormat(), QSettings::UserScope, "VaporViewImprove", "Map3D");
    map.setValue("lastEarthFile", earth);
    map.setValue("baseMapSource", "local:natural_earth");
    map.setValue("demSource", "local:srtm");
    map.setValue("osmSource", "local:osm");
    map.setValue("buildingsSource", "local:osg_tiles");
    for (const char* key : {"digitalElevation", "buildings3D", "roadNetwork", "hydrography"})
        map.setValue(QStringLiteral("layers/%1Visible").arg(QLatin1String(key)), false);
    map.sync();
    require(map.status() == QSettings::NoError, "Cannot set up isolated map settings");
}

Map3DWindow* openMap(MainWindow& main)
{
    for (auto* action : main.findChildren<QAction*>()) {
        if (action->text() != QStringLiteral("三维地图") && action->text() != "3D Map") continue;
        action->trigger();
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* map = qobject_cast<Map3DWindow*>(widget);
            if (map && map->isVisible()) return map;
        }
        break;
    }
    throw std::runtime_error("The 3D Map menu action did not open a map window");
}

OsgEarthViewWidget* waitForLocalFrame(Map3DWindow& map, const QString& earth)
{
    OsgEarthViewWidget* view = nullptr;
    waitFor([&] {
        view = map.findChild<OsgEarthViewWidget*>("map3DView");
        return view && view->isRenderingStarted();
    }, 5000, "Real map renderer did not start");
    int presentedFrames = 0;
    QObject observer;
    QObject::connect(view, &QOpenGLWidget::frameSwapped, &observer, [&] {
        const auto diag = view->earthLoadDiagnostics();
        const bool ready = view->isVisible() && view->context() && view->context()->isValid() &&
            !view->framebufferSize().isEmpty() && diag.loaded && diag.foundMapNode &&
            QFileInfo(diag.requestedPath) == QFileInfo(earth) && diag.layerCount == 1 && diag.openLayerCount == 1 &&
            view->baseMapSource() == QStringLiteral("local:natural_earth") &&
            view->layerVisible(VaporView::Map3D::Map3DLayer::BaseMap) && view->activeSatelliteImagerySource().isEmpty() &&
            view->pendingLocal3DTilesPath().isEmpty();
        presentedFrames = ready ? presentedFrames + 1 : 0;
        if (presentedFrames == 1) view->update();
    });
    view->update();
    waitFor([&] { return presentedFrames >= 2 && view->pendingLocal3DTilesPath().isEmpty(); },
            8000, "Sandbox Natural Earth base map did not present two ready frames with local 3D Tiles idle");
    return view;
}

void appendSample(Map3DWindow& map, int index, double latitude)
{
    VaporView::Geo::NavSample sample;
    sample.recordTimestampUs = 1000000LL + 40000LL * index;
    sample.latDeg = latitude;
    sample.lonDeg = 116.3;
    sample.heightM = 50.0;
    sample.heightReference = VaporView::Geo::HeightReference::Wgs84Ellipsoid;
    map.appendSample(sample);
}

bool inBenchmarkRange(double meters)
{
    return meters >= 8000.0 && meters <= 15000.0;
}

qint64 spanCount(const QJsonObject& bucket, const char* tag)
{
    // Zero calls legitimately leave no entry in the tracer's sparse span table.
    return bucket.value("spans").toObject().value(QLatin1String(tag)).toObject().value("count").toInteger();
}

void logStage(bool verbose, const char* transition, const QString& stage)
{
    if (verbose) std::cerr << transition << ' ' << stage.toStdString() << '\n';
}

struct Load {
    MainWindow& main;
    const Buttons& buttons;
    Pointer& pointer;
    bool verbose;
    Map3DWindow* map = nullptr;
    OsgEarthViewWidget* view = nullptr;
    int sample = 0;
    int moves = 0;

    QJsonObject measure(MapTraceBucket bucket, const QString& key, int repeats, int duration)
    {
        logStage(verbose, "enter", key);
        const bool minimized = key == "map_minimized";
        const QString traceKey = minimized ? QStringLiteral("map_closed") : key;
        UiStallTracer::setMapBucket(bucket);
        UiStallTracer::resetMetrics();
        QJsonArray rounds;
        QJsonObject aggregate, previous;
        qint64 dropped = 0;
        for (int round = 0; round < repeats; ++round) {
            const int initialMoves = moves;
            const int initialSamples = sample;
            const int initialReceived = view ? view->sampleCount() : 0;
            QEventLoop loop;
            QTimer inputTimer;
            inputTimer.setTimerType(Qt::PreciseTimer);
            std::exception_ptr inputError;
            QElapsedTimer timer;
            timer.start();
            const auto step = [&] {
                QWidget* foreground = bucket == MapTraceBucket::MapActive
                    ? static_cast<QWidget*>(map) : static_cast<QWidget*>(&main);
                require(QApplication::activeWindow() == foreground, "Unexpected foreground during " + key);
                if (map) require(map->isMinimized() == minimized && map->isVisible(),
                                 "Unexpected map visibility during " + key);
                if (!minimized) {
                    pointer.move((moves++ % 2 == 0) ? *buttons.title : *buttons.side);
                    if (map) {
                        ++sample;
                        appendSample(*map, sample, 39.9 + sample * 0.000001);
                    }
                }
            };
            // Dispatch inputs inside the normal event loop, including synchronous map work in busy slices.
            QObject::connect(&inputTimer, &QTimer::timeout, &loop, [&] {
                try {
                    step();
                } catch (...) {
                    inputError = std::current_exception();
                    loop.quit();
                }
            });
            inputTimer.start(36);
            QTimer::singleShot(duration, Qt::PreciseTimer, &loop, &QEventLoop::quit);
            loop.exec();
            inputTimer.stop();
            if (inputError) std::rethrow_exception(inputError);
            const qint64 elapsed = timer.elapsed();
            const auto summary = UiStallTracer::flushAndBuildSummary();
            aggregate = summary.value("buckets").toObject().value(traceKey).toObject();
            dropped = summary.value("dropped_events").toInteger();
            require(aggregate.value("event_loop").isObject() && aggregate.value("spans").isObject()
                    && aggregate.value("hover").isObject(), "Incomplete tracer bucket " + traceKey);
            const auto hoverCount = [](const QJsonObject& data) {
                return data.value("hover").toObject().value("input_to_end_ms").toObject().value("count").toInteger();
            };
            const qint64 completed = hoverCount(aggregate) - hoverCount(previous);
            if (!minimized) require(completed > 0, "No measured input-to-paint transitions in " + key);
            const auto delta = [&](const char* tag) { return spanCount(aggregate, tag) - spanCount(previous, tag); };
            QJsonObject row{{"round", round + 1}, {"elapsed_ms", elapsed}, {"cursor_moves", moves - initialMoves},
                            {"samples_sent", sample - initialSamples}, {"hover_paints", completed},
                            {"samples_received", view ? view->sampleCount() - initialReceived : 0},
                            {"paintGL", delta("paintGL")}, {"selectBestAvailableMap", delta("selectBestAvailableMap")}};
            if (view && !minimized) {
                const double range = view->earthCameraRangeM();
                row["camera_range_m"] = range;
                require(inBenchmarkRange(range), "Camera left the 8-15 km benchmark range");
            }
            rounds.append(row);
            previous = aggregate;
        }
        // Successive rounds share one bucket and reset only at scenario boundaries.
        // Thus every percentile uses pooled samples, even when rounds have different counts.
        logStage(verbose, "exit", key);
        return {{"rounds", rounds}, {"aggregate", aggregate}, {"dropped_events", dropped}};
    }
};

void snapshot(MainWindow& main, const QString& directory, const char* name)
{
    if (directory.isEmpty()) return;
    require(QDir().mkpath(directory) && main.grab().save(QDir(directory).filePath(QLatin1String(name))),
            QStringLiteral("Could not export %1").arg(QLatin1String(name)));
}

QJsonObject stress(MainWindow& main, Map3DWindow& map, const Buttons& buttons, Pointer& pointer, int cycles,
                   const QString& snapshots)
{
    const QPoint beside = map.pos();
    int stale = 0, missing = 0;
    QJsonObject byState;
    const auto check = [&](const QString& state, QWidget* expected) {
        const int residuals = buttons.residuals(expected);
        stale += residuals;
        byState[state] = byState.value(state).toInt() + residuals;
        if (expected && !Buttons::hovered(*expected)) ++missing;
    };
    for (int i = 0; i < cycles; ++i) {
        activate(main);
        runLoop(18);
        pointer.move(*buttons.title);
        runLoop(18);
        check("active", buttons.title);
        if (!i) snapshot(main, snapshots, "01-main-active-hover.png");
        activate(map);
        runLoop(18);
        pointer.move(*buttons.side);
        runLoop(18);
        require(QApplication::activeWindow() == &map, "Sidebar hover changed the active window");
        check("inactive", buttons.side);
        if (!i) snapshot(main, snapshots, "02-main-inactive-hover.png");
        pointer.move(*buttons.title);
        runLoop(18);
        check("before_cover", buttons.title);
        const QPoint titlePoint = center(*buttons.title);
        // Place a client-area point over the button, including any native frame offset.
        map.move(map.pos() + (titlePoint - map.mapToGlobal(QPoint(50, 12))));
        map.raise();
        runLoop(24);
        require(hit(map, titlePoint), "Map did not cover the stationary cursor over the title button");
        if (pointer.native) {
            require(QCursor::pos() == titlePoint, "Cursor moved while the title button was covered");
            QEvent deactivateWindow(QEvent::WindowDeactivate);
            QCoreApplication::sendEvent(&main, &deactivateWindow);
        } else {
            QEvent leave(QEvent::Leave);
            QCoreApplication::sendEvent(buttons.title, &leave);
            pointer.previous.clear();
        }
        runLoop(18);
        check("covered", nullptr);
        if (!i) snapshot(main, snapshots, "03-title-covered.png");
        map.move(beside);
        runLoop(18);
        require(hit(*buttons.title, titlePoint), "Moving the map did not uncover the title button");
        if (pointer.native) {
            // Re-evaluate the stationary cursor even if Win32 omitted the enter on uncover.
            require(QCursor::pos() == titlePoint, "Cursor moved while the title button was uncovered");
            QEvent activationChange(QEvent::ActivationChange);
            QCoreApplication::sendEvent(&main, &activationChange);
        } else {
            pointer.move(*buttons.title);
        }
        runLoop(18);
        check("uncovered", buttons.title);
        pointer.move(*buttons.side);
        runLoop(18);
        check("before_application_deactivate", buttons.side);
        QEvent deactivate(QEvent::ApplicationDeactivate);
        QCoreApplication::sendEvent(qApp, &deactivate);
        runLoop(18);
        check("application_deactivate", nullptr);
        QEvent reactivate(QEvent::ApplicationActivate);
        QCoreApplication::sendEvent(qApp, &reactivate);
        // Deliver the leave through the window system, without clearing any hover property here.
        pointer.move(*map.centralWidget());
        runLoop(18);
        check("left_controls", nullptr);
        if (!i) snapshot(main, snapshots, "04-title-sidebar-leave.png");
    }
    // Exercise a real sidebar button after snapshots, so changing page cannot affect the workload.
    activate(main);
    auto* button = qobject_cast<QPushButton*>(buttons.side);
    int clicks = 0;
    QObject observer;
    QObject::connect(button, &QPushButton::clicked, &observer, [&] { ++clicks; });
    pointer.move(*button);
    const QPoint global = center(*button);
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, button->mapFromGlobal(global), main.mapFromGlobal(global), global,
                          Qt::LeftButton, type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(button, &event);
    }
    return {{"cycles", cycles}, {"residual_gray_count", stale}, {"residual_by_state", byState},
            {"missing_hover_count", missing}, {"sidebar_clicks", clicks}};
}

QJsonArray stage1Failures(const QJsonObject& scenarios, const QJsonObject& states)
{
    QJsonArray failures;
    for (const QString& key : scenarios.keys()) {
        const auto scene = scenarios.value(key).toObject();
        const auto aggregate = scene.value("aggregate").toObject();
        const auto hover = aggregate.value("hover").toObject().value("input_to_end_ms").toObject();
        if (scene.value("dropped_events").toInteger() != 0)
            failures.append(key + ": trace dropped events");
        if (key == "map_minimized") {
            if (spanCount(aggregate, "paintGL") != 0) failures.append(key + ": paintGL while minimized");
            continue;
        }
        if (hover.value("count").toInteger() <= 0) failures.append(key + ": no completed hover paint");
        if (key != "map_active" && hover.value("p95").toDouble() >= 50.0)
            failures.append(key + ": hover p95 >= 50 ms");
        const double maximum = key == "map_active" ? 200.0 : 100.0;
        if (hover.value("max").toDouble() >= maximum)
            failures.append(key + QStringLiteral(": hover max >= %1 ms").arg(maximum));
        if (key == "map_closed") continue;
        const auto scans = spanCount(aggregate, "selectBestAvailableMap");
        if (key == "map_inactive" && scans > 1) failures.append(key + ": repeated map scan at fixed near range");
        if (key == "map_active" && scans != 0) failures.append(key + ": map scan after near-range result was cached");
        for (const auto& item : scene.value("rounds").toArray()) {
            const auto round = item.toObject();
            const auto count = round.value("paintGL").toInteger();
            const auto ms = round.value("elapsed_ms").toInteger();
            if (key == "map_inactive" && count > (ms + 99) / 100 + 1)
                failures.append(key + ": exceeded 100 ms refresh cadence (one boundary frame allowed)");
            if (key == "map_active" && count == 0) failures.append(key + ": no paintGL under live load");
            if (round.value("samples_received").toInteger() != round.value("samples_sent").toInteger())
                failures.append(key + ": live track count mismatch");
        }
    }
    if (states.value("residual_gray_count").toInt() != 0) failures.append("residual hover after transition");
    if (states.value("missing_hover_count").toInt() != 0) failures.append("expected hover missing");
    if (states.value("sidebar_clicks").toInt() != 1) failures.append("sidebar click lost or duplicated");
    return failures;
}

QJsonObject benchmark(QApplication& app, bool full, int repeats, const QString& snapshots, bool verbose)
{
    const auto& temp = *VaporViewTest::SettingsSandbox::directory;
    configureOffline(temp);
    Session session;
    UiStallTracer::enable(&app, temp.filePath("trace.json"));
    MainWindow main;
    const QRect desktop = main.screen()->availableGeometry();
    main.resize(1280, 800);
    main.move(desktop.topLeft());
    main.show();
    activate(main);
    runLoop(100);
    Buttons buttons(main);
    Pointer pointer;
    Load load{main, buttons, pointer, verbose};
    QJsonObject scenarios;
    const int duration = full ? 1200 : 800;
    scenarios["map_closed"] = load.measure(MapTraceBucket::MapClosed, "map_closed", repeats, duration);

    logStage(verbose, "enter", "map_startup");
    QPointer<Map3DWindow> map(openMap(main));
    // New windows enable satellite imagery by default. This benchmark uses only the local Natural Earth layer.
    auto* satellite = map->findChild<QAction*>(QStringLiteral("map3DLayer_satelliteImagery"));
    require(satellite, "Satellite imagery action is missing");
    if (satellite->isChecked()) satellite->trigger();
    const QString earth = temp.filePath("benchmark.earth");
    // Let the native render host present the loaded scene before changing its geometry.
    auto* view = waitForLocalFrame(*map, earth);
    logStage(verbose, "exit", "map_startup");
    logStage(verbose, "enter", "map_layout");
    map->resize(680, 500);
    // Put the map on the left. On narrow desktops the right edge of the main window
    // can extend past the screen, but the two target buttons remain fully exposed.
    map->move(desktop.topLeft());
    main.move(map->frameGeometry().topRight() + QPoint(2, 0));
    activate(main);
    require(!main.frameGeometry().intersects(map->frameGeometry()), "Could not place the windows side by side");
    waitForLocalFrame(*map, earth);
    logStage(verbose, "exit", "map_layout");
    logStage(verbose, "enter", "camera_focus");
    // The two endpoints span 6.66 km. Three bounding-sphere radii give a 9.99 km view.
    appendSample(*map, ++load.sample, 39.96);
    appendSample(*map, ++load.sample, 39.90);
    require(view->flyToTrack(), "Could not focus the live track");
    waitFor([&] { return inBenchmarkRange(view->earthCameraRangeM()); },
            1000, "Camera did not reach the 8-15 km benchmark range");
    runLoop(350); // Let the camera settle before sampling.
    logStage(verbose, "exit", "camera_focus");
    load.map = map;
    load.view = view;
    scenarios["map_inactive"] = load.measure(MapTraceBucket::MapInactive, "map_inactive", repeats, duration);
    activate(*map);
    scenarios["map_active"] = load.measure(MapTraceBucket::MapActive, "map_active", repeats, duration);
    map->showMinimized();
    activate(main);
    waitFor([&] { return map->isMinimized(); }, 1000, "Map did not minimize");
    runLoop(50);
    scenarios["map_minimized"] = load.measure(MapTraceBucket::MapClosed, "map_minimized", repeats, 600);
    map->showNormal();
    waitFor([&] { return !map->isMinimized() && map->isVisible(); }, 1000, "Map did not restore");
    logStage(verbose, "enter", "state_stress");
    const auto states = stress(main, *map, buttons, pointer, full ? 100 : 10, snapshots);
    logStage(verbose, "exit", "state_stress");
    map->close();
    main.close();
    const auto failures = stage1Failures(scenarios, states);
    return {{"repeats", repeats}, {"pointer_mode", pointer.native ? "native" : "synthetic_crossings"},
            {"scenarios", scenarios}, {"state_stress", states},
            {"stage1_failures", failures}};
}
} // namespace

int main(int argc, char** argv)
{
    qunsetenv("VAPORVIEW_MAP3D_HEADLESS_TEST");
    qputenv("OSGEARTH_HTTP_DISABLE", "1");
    qputenv("OSGEARTH_CACHE_PATH", VaporViewTest::SettingsSandbox::directory->filePath("map-cache").toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("VaporViewBenchmark"));
    app.setApplicationName(QStringLiteral("main_window_map3d_hover_benchmark_test"));
    app.setQuitOnLastWindowClosed(false);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOptions({
        {"smoke", "Quick workload with 10 state cycles (default)."},
        {"baseline", "Full workload with 100 state cycles and 3 rounds by default."},
        {"enforce-stage1", "Run the full workload and return failure for missed Stage 1 gates."},
        {"repeats", "Number of rounds per scenario.", "N"},
        {"json-out", "Write the measurement summary.", "path"},
        {"snapshot-dir", "Export four state snapshots.", "dir"},
        {"verbose", "Log benchmark stage entry and exit to stderr."}
    });
    parser.process(app);
    try {
        const bool enforce = parser.isSet("enforce-stage1");
        const bool full = enforce || parser.isSet("baseline");
        require(!parser.isSet("smoke") || !full, "--smoke conflicts with full workload options");
        require(parser.positionalArguments().isEmpty(), "Unexpected positional argument");
        bool valid = true;
        const int repeats = parser.isSet("repeats") ? parser.value("repeats").toInt(&valid) : (full ? 3 : 1);
        require(valid && repeats > 0, "--repeats requires a positive integer");
        auto result = benchmark(app, full, repeats, parser.value("snapshot-dir"), parser.isSet("verbose"));
        result["mode"] = enforce ? "enforce-stage1" : (full ? "baseline" : "smoke");
        if (parser.isSet("json-out"))
            writeFile(parser.value("json-out"), QJsonDocument(result).toJson(QJsonDocument::Indented));
        const auto scenarios = result.value("scenarios").toObject();
        for (auto it = scenarios.begin(); it != scenarios.end(); ++it) {
            const auto aggregate = it.value().toObject().value("aggregate").toObject();
            const auto hover = aggregate.value("hover").toObject().value("input_to_end_ms").toObject();
            const auto loop = aggregate.value("event_loop").toObject();
            std::cout << it.key().toStdString() << "  hover n=" << hover.value("count").toInteger()
                      << " p50/p95/p99/max ms=" << hover.value("p50").toDouble() << '/'
                      << hover.value("p95").toDouble() << '/' << hover.value("p99").toDouble()
                      << '/' << hover.value("max").toDouble() << "  paintGL=" << spanCount(aggregate, "paintGL")
                      << "  selectBestAvailableMap=" << spanCount(aggregate, "selectBestAvailableMap")
                      << "  attributed/busy>30ms=" << loop.value("attributed_over_30ms").toInteger()
                      << '/' << loop.value("busy_over_30ms").toInteger() << '\n';
        }
        std::cout << QJsonDocument(result.value("state_stress").toObject()).toJson(QJsonDocument::Compact).constData()
                  << "\nStage 1 findings: "
                  << QJsonDocument(result.value("stage1_failures").toArray()).toJson(QJsonDocument::Compact).constData()
                  << std::endl;
        return enforce && !result.value("stage1_failures").toArray().isEmpty() ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
