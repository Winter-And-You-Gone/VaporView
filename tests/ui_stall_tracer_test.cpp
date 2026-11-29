#include "shared/diagnostics/UiStallTracer.h"

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <thread>

namespace {
using Tracer = VaporView::Diagnostics::UiStallTracer;
using Bucket = VaporView::Diagnostics::MapTraceBucket;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error( \
    QStringLiteral("line %1: %2").arg(__LINE__).arg(QStringLiteral(#condition)).toStdString()); } while (false)

QJsonObject readSummary(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QJsonObject bucket(const QJsonObject& json, const char* name)
{
    return json.value("buckets").toObject().value(QLatin1String(name)).toObject();
}

QJsonObject spans(const QJsonObject& json, const char* name = "map_closed")
{
    return bucket(json, name).value("spans").toObject();
}

void disabled(QCoreApplication& app, const QString& path)
{
    const auto timers = app.findChildren<QTimer*>().size();
    qunsetenv("VAPORVIEW_UI_STALL_TRACE");
    qputenv("VAPORVIEW_UI_STALL_TRACE_OUT", path.toUtf8());
    Tracer::installFromEnvironment(&app);
    qputenv("VAPORVIEW_UI_STALL_TRACE", "false");
    Tracer::installFromEnvironment(&app);
    {
        VV_UI_STALL_SPAN("off");
        Tracer::recordExternalDurationMs("ignored", 999);
        Tracer::recordHoverInput(1);
        Tracer::recordHoverPropertyChanged(1, true);
    }
    CHECK(!Tracer::isEnabled());
    CHECK(!Tracer::hasPendingHoverPaint(1));
    CHECK(Tracer::outputFilePath().isEmpty());
    CHECK(app.findChildren<QTimer*>().size() == timers);
    const auto json = Tracer::flushAndBuildSummary();
    CHECK(!json.value("enabled").toBool(true));
    CHECK(json.value("buckets").toObject().size() == 3);
    CHECK(spans(json).isEmpty());
    CHECK(!QFile::exists(path));
}

void externalAndPeriodicWrite(QCoreApplication& app, const QString& path)
{
    qputenv("VAPORVIEW_UI_STALL_TRACE", "YeS");
    Tracer::installFromEnvironment(&app);
    CHECK(Tracer::isEnabled());
    CHECK(Tracer::outputFilePath() == path);
    for (int i = 1; i <= 101; ++i)
        Tracer::recordExternalDurationMs("external", i);
    Tracer::setMapBucket(Bucket::MapInactive);
    Tracer::recordExternalDurationMs("external", 6);
    Tracer::setMapBucket(Bucket::MapActive);
    Tracer::recordExternalDurationMs("external", 9);
    // No event pumping or explicit flush: this file can only come from the periodic writer.
    QElapsedTimer timeout;
    timeout.start();
    QJsonObject json;
    do {
        json = readSummary(path);
        if (spans(json, "map_active").contains("external")) break;
        QThread::msleep(10);
    } while (timeout.elapsed() < 4000);
    CHECK(json.value("enabled").toBool());
    const auto ext = spans(json).value("external").toObject();
    CHECK(ext.value("count").toInt() == 101);
    CHECK(ext.value("total_ms").toDouble() == 5151);
    CHECK(ext.value("p50_ms").toDouble() == 51);
    CHECK(ext.value("p95_ms").toDouble() == 96);
    CHECK(ext.value("p99_ms").toDouble() == 100);
    CHECK(ext.value("max_ms").toDouble() == 101);
    CHECK(ext.value("over_30ms").toInt() == 71);
    CHECK(ext.value("over_100ms").toInt() == 1);
    for (const auto name : {"map_inactive", "map_active"})
        CHECK(spans(json, name).value("external").toObject().value("count").toInt() == 1);
    CHECK(spans(json, "map_inactive").value("external").toObject().value("max_ms").toInt() == 6);
    CHECK(spans(json, "map_active").value("external").toObject().value("max_ms").toInt() == 9);
    CHECK(json.value("dropped_events").toInteger(-1) == 0);
}

void hoverPipeline()
{
    Tracer::resetMetrics();
    Tracer::setMapBucket(Bucket::MapInactive);
    Tracer::recordHoverInput(1);
    Tracer::recordHoverInput(2);
    Tracer::setMapBucket(Bucket::MapActive);
    QThread::msleep(3);
    Tracer::recordHoverPropertyChanged(1, false);
    CHECK(Tracer::hasPendingHoverPaint(1));
    CHECK(!Tracer::hasPendingHoverPaint(2));
    Tracer::recordHoverInput(1);
    QThread::msleep(4);
    Tracer::recordHoverPaintStart(1);
    Tracer::recordHoverPaintStart(1);
    QThread::msleep(5);
    Tracer::recordHoverPaintEnd(1);
    Tracer::recordHoverPaintEnd(1);
    CHECK(!Tracer::hasPendingHoverPaint(1));

    const auto json = Tracer::flushAndBuildSummary();
    const auto hover = bucket(json, "map_inactive").value("hover").toObject();
    constexpr std::array<const char*, 5> keys{
        "input_to_prop_ms", "prop_to_paint_ms", "paint_to_end_ms", "input_to_paint_ms", "input_to_end_ms"
    };
    std::array<double, 5> ms{};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto metric = hover.value(QLatin1String(keys[i])).toObject();
        CHECK(metric.value("count").toInt() == 1);
        ms[i] = metric.value("max").toDouble();
        CHECK(ms[i] > 0);
        for (const auto percentile : {"p50", "p95", "p99"})
            CHECK(metric.value(QLatin1String(percentile)).toDouble() == ms[i]);
    }
    CHECK(std::abs(ms[0] + ms[1] - ms[3]) < 0.000001);
    CHECK(std::abs(ms[3] + ms[2] - ms[4]) < 0.000001);
    CHECK(bucket(json, "map_active").value("hover").toObject().value("input_to_end_ms")
              .toObject().value("count").toInt(-1) == 0);

    // Bracket each timestamp from outside the API and check the ranks of 101 independent hovers.
    std::array<double, 101> lower{}, upper{};
    for (std::size_t i = 0; i < lower.size(); ++i) {
        const auto beforeInput = Tracer::nowNs();
        Tracer::recordHoverInput(3);
        const auto afterInput = Tracer::nowNs();
        Tracer::recordHoverPropertyChanged(3, true);
        Tracer::recordHoverPaintStart(3);
        if (i >= 94) QThread::msleep(static_cast<unsigned long>(i - 93));
        const auto beforeEnd = Tracer::nowNs();
        Tracer::recordHoverPaintEnd(3);
        const auto afterEnd = Tracer::nowNs();
        lower[i] = static_cast<double>(beforeEnd - afterInput) / 1e6;
        upper[i] = static_cast<double>(afterEnd - beforeInput) / 1e6;
    }
    std::sort(lower.begin(), lower.end());
    std::sort(upper.begin(), upper.end());
    const auto distribution = bucket(Tracer::flushAndBuildSummary(), "map_active").value("hover")
                                  .toObject().value("input_to_end_ms").toObject();
    CHECK(distribution.value("count").toInt() == 101);
    const std::array<const char*, 4> ranks{"p50", "p95", "p99", "max"};
    const std::array<std::size_t, 4> indices{50, 95, 99, 100};
    for (std::size_t i = 0; i < ranks.size(); ++i) {
        const auto observed = distribution.value(QLatin1String(ranks[i])).toDouble(-1);
        CHECK(lower[indices[i]] <= observed && observed <= upper[indices[i]]);
    }
}

void dispatcherSignal(const char* name)
{
    CHECK(QMetaObject::invokeMethod(QAbstractEventDispatcher::instance(), name, Qt::DirectConnection));
}

void eventLoop()
{
    Tracer::resetMetrics();
    Tracer::setMapBucket(Bucket::MapClosed);
    // Emit the actual dispatcher signals at controlled boundaries, including inside an open span.
    {
        VV_UI_STALL_SPAN("outer");
        dispatcherSignal("awake");
        {
            VV_UI_STALL_SPAN("inner");
            QThread::msleep(40);
        }
        dispatcherSignal("aboutToBlock");
    }
    dispatcherSignal("awake");
    {
        VV_UI_STALL_SPAN("whole_slice");
        QThread::msleep(40);
    }
    dispatcherSignal("aboutToBlock");
    const auto positive = Tracer::flushAndBuildSummary();
    auto loop = bucket(positive, "map_closed").value("event_loop").toObject();
    CHECK(loop.value("busy_over_30ms").toInt() == 2);
    CHECK(loop.value("attributed_over_30ms").toInt() == 2);
    CHECK(loop.value("attribution_rate").toDouble() >= 0.90);
    CHECK(spans(positive).value("inner").toObject().value("count").toInt() == 1);
    CHECK(spans(positive).value("outer").toObject().value("count").toInt() == 1);

    Tracer::resetMetrics();
    dispatcherSignal("awake");
    {
        VV_UI_STALL_SPAN("short_outer");
        VV_UI_STALL_SPAN("short_inner");
        const auto until = Tracer::nowNs() + 11'000'000;
        while (Tracer::nowNs() < until) std::this_thread::yield();
    }
    QThread::msleep(24);
    dispatcherSignal("aboutToBlock");
    const auto nested = Tracer::flushAndBuildSummary();
    loop = bucket(nested, "map_closed").value("event_loop").toObject();
    const auto outerMs = spans(nested).value("short_outer").toObject().value("max_ms").toDouble();
    const bool shouldAttribute = outerMs >= 15 || outerMs * 2 >= loop.value("max_busy_ms").toDouble();
    CHECK(loop.value("busy_over_30ms").toInt() == 1);
    CHECK(loop.value("attributed_over_30ms").toInt(-1) == static_cast<int>(shouldAttribute));

    Tracer::resetMetrics();
    dispatcherSignal("awake");
    {
        VV_UI_STALL_SPAN("long_overlap");
        QThread::msleep(20);
    }
    QThread::msleep(55);
    dispatcherSignal("aboutToBlock");
    loop = bucket(Tracer::flushAndBuildSummary(), "map_closed").value("event_loop").toObject();
    CHECK(loop.value("attributed_over_30ms").toInt() == 1);

    // A long span on another thread cannot explain a GUI stall.
    dispatcherSignal("awake");
    std::thread worker([] {
        VV_UI_STALL_SPAN("background");
        QThread::msleep(510);
    });
    worker.join();
    dispatcherSignal("aboutToBlock");
    // Deliver the overdue real 16 ms heartbeat via the application's event dispatcher.
    QEventLoop events;
    QTimer::singleShot(40, &events, &QEventLoop::quit);
    events.exec();
    loop = bucket(Tracer::flushAndBuildSummary(), "map_closed").value("event_loop").toObject();
    for (const auto key : {"busy_over_16_7ms", "busy_over_30ms", "busy_over_100ms", "busy_over_500ms",
                           "heartbeat_over_30ms", "heartbeat_over_100ms", "heartbeat_over_500ms",
                           "unattributed_over_30ms"})
        CHECK(loop.value(QLatin1String(key)).toInt() > 0);
    CHECK(loop.value("max_busy_ms").toDouble() > 500);
    CHECK(loop.value("max_heartbeat_gap_ms").toDouble() > 500);
}

void overflow(const QString& path)
{
    Tracer::resetMetrics();
    constexpr int samples = 100000;
    for (int i = 0; i < samples; ++i) Tracer::recordExternalDurationMs("burst", 1);
    Tracer::disableAndFlush();
    const auto json = readSummary(path);
    CHECK(json == Tracer::flushAndBuildSummary());
    CHECK(!json.value("enabled").toBool(true));
    CHECK(json.value("output_path").toString() == path);
    const auto dropped = json.value("dropped_events").toInteger();
    CHECK(dropped > 0);
    CHECK(spans(json).value("burst").toObject().value("count").toInteger() + dropped == samples);
}

void lifecycle(QCoreApplication& app, const QString& path)
{
    Tracer::setMapBucket(Bucket::MapClosed);
    for (const auto value : {"1", "TrUe", "ON", "yes"}) {
        qputenv("VAPORVIEW_UI_STALL_TRACE", value);
        Tracer::installFromEnvironment(&app);
        Tracer::enable(&app, path);
        CHECK(Tracer::isEnabled());
        {
            VV_UI_STALL_SPAN("before_reset");
            Tracer::resetMetrics();
        }
        {
            VV_UI_STALL_SPAN("old_session");
            std::thread stop([] { Tracer::disableAndFlush(); });
            stop.join();
            std::thread start([&app, &path] { Tracer::enable(&app, path); });
            start.join();
            CHECK(Tracer::isEnabled());
        }
        QCoreApplication::processEvents();
        {
            VV_UI_STALL_SPAN("new_session");
        }
        Tracer::disableAndFlush();
        Tracer::disableAndFlush();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const auto recorded = spans(readSummary(path));
        CHECK(recorded.size() == 1 && recorded.contains("new_session"));
        CHECK(!Tracer::isEnabled());
    }

    Tracer::enable(&app, path);
    Tracer::recordExternalDurationMs("quit", 42);
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
    CHECK(app.exec() == 0);
    CHECK(!Tracer::isEnabled());
    CHECK(spans(readSummary(path)).value("quit").toObject().value("max_ms").toInt() == 42);
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    try {
        CHECK(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("trace.json"));
        disabled(app, path);
        externalAndPeriodicWrite(app, path);
        hoverPipeline();
        eventLoop();
        overflow(path);
        lifecycle(app, path);
    } catch (const std::exception& error) {
        qCritical() << error.what();
        Tracer::disableAndFlush();
        return 1;
    }
    return 0;
}
