#include "UiStallTracer.h"

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace VaporView::Diagnostics {
namespace {
using Ns = std::int64_t;
using Bucket = MapTraceBucket;
using Tracer = UiStallTracer;
constexpr std::size_t capacity = 8192;
constexpr int heartbeatMs = 16;
constexpr double nsPerMs = 1'000'000.0;
constexpr const char* bucketNames[] = {"map_closed", "map_inactive", "map_active"};
constexpr const char* hoverNames[] = {
    "input_to_prop_ms", "prop_to_paint_ms", "paint_to_end_ms", "input_to_paint_ms", "input_to_end_ms"
};
enum HoverMetric { InputToProp, PropToPaint, PaintToEnd, InputToPaint, InputToEnd };
enum class Kind { Span, Busy, Heartbeat, Hover };
enum class Command { None, Flush, Reset, Stop };

struct Event {
    Kind kind;
    Bucket bucket;
    double ms;
    const char* tag;
    int detail; // Attribution flag for busy slices, metric index for hover.
};
static_assert(std::is_trivial_v<Event> && std::is_standard_layout_v<Event>);

// Exact nearest-rank percentiles. Only the writer touches these distributions.
struct Distribution {
    std::map<double, qint64> frequencies;
    double total = 0;
    qint64 count = 0, over30 = 0, over100 = 0;

    void add(double ms)
    {
        ++frequencies[ms];
        ++count;
        total += ms;
        over30 += ms > 30;
        over100 += ms > 100;
    }

    QJsonObject json(bool span) const
    {
        constexpr std::array<int, 3> percentages{50, 95, 99};
        std::array<double, 3> values{};
        std::size_t next = 0;
        qint64 seen = 0;
        for (const auto& sample : frequencies) {
            seen += sample.second;
            while (next < values.size() && seen >= (count * percentages[next] + 99) / 100)
                values[next++] = sample.first;
            if (next == values.size()) break;
        }
        const double max = frequencies.empty() ? 0 : frequencies.rbegin()->first;
        if (span) {
            return {{"count", count}, {"total_ms", total}, {"p50_ms", values[0]},
                    {"p95_ms", values[1]}, {"p99_ms", values[2]}, {"max_ms", max},
                    {"over_30ms", over30}, {"over_100ms", over100}};
        }
        return {{"count", count}, {"p50", values[0]}, {"p95", values[1]},
                {"p99", values[2]}, {"max", max}};
    }
};

struct LoopStats {
    qint64 over16 = 0, over30 = 0, over100 = 0, over500 = 0;
    double max = 0;

    void add(double ms)
    {
        over16 += ms > 16.7;
        over30 += ms > 30;
        over100 += ms > 100;
        over500 += ms > 500;
        max = std::max(max, ms);
    }
};

struct Metrics {
    LoopStats busy, heartbeat;
    qint64 attributed = 0;
    std::map<const char*, Distribution> spans; // Keys are interned for the session.
    std::array<Distribution, 5> hover;

    void add(const Event& e)
    {
        switch (e.kind) {
        case Kind::Span: spans[e.tag].add(e.ms); break;
        case Kind::Busy: busy.add(e.ms); attributed += e.ms > 30 && e.detail; break;
        case Kind::Heartbeat: heartbeat.add(e.ms); break;
        case Kind::Hover: hover[static_cast<std::size_t>(e.detail)].add(e.ms); break;
        }
    }

    QJsonObject json() const
    {
        QJsonObject spanJson, hoverJson;
        for (const auto& span : spans)
            spanJson.insert(QString::fromUtf8(span.first), span.second.json(true));
        for (std::size_t i = 0; i < hover.size(); ++i)
            hoverJson.insert(QLatin1String(hoverNames[i]), hover[i].json(false));
        const QJsonObject loop{
            {"busy_over_16_7ms", busy.over16}, {"busy_over_30ms", busy.over30},
            {"busy_over_100ms", busy.over100}, {"busy_over_500ms", busy.over500},
            {"heartbeat_over_16_7ms", heartbeat.over16}, {"heartbeat_over_30ms", heartbeat.over30},
            {"heartbeat_over_100ms", heartbeat.over100}, {"heartbeat_over_500ms", heartbeat.over500},
            {"max_busy_ms", busy.max}, {"max_heartbeat_gap_ms", heartbeat.max},
            {"attributed_over_30ms", attributed}, {"unattributed_over_30ms", busy.over30 - attributed},
            {"attribution_rate", busy.over30 ? static_cast<double>(attributed) / static_cast<double>(busy.over30) : 0.0}
        };
        return {{"event_loop", loop}, {"spans", spanJson}, {"hover", hoverJson}};
    }
};

using Buckets = std::array<Metrics, 3>;
QJsonObject summary(const Buckets& metrics, bool enabled, qint64 dropped, const QString& path)
{
    QJsonObject buckets;
    for (std::size_t i = 0; i < metrics.size(); ++i)
        buckets.insert(QLatin1String(bucketNames[i]), metrics[i].json());
    return {{"enabled", enabled}, {"dropped_events", dropped}, {"output_path", path}, {"buckets", buckets}};
}

struct Hover {
    std::uintptr_t key = 0;
    Ns nextInput = 0;
    Bucket nextBucket = Bucket::MapClosed;
    Ns input = 0, property = 0, paint = 0;
    Bucket bucket = Bucket::MapClosed;
};

struct State {
    // Control calls serialize here. Neither the writer nor the recording path takes this lock.
    std::mutex control;
    std::thread writer;
    QTimer* timer = nullptr;
    std::vector<QMetaObject::Connection> connections;

    std::mutex mutex;
    std::condition_variable changed;
    Command command = Command::None;
    bool ready = false;
    QString path;
    QJsonObject lastSummary;
    std::vector<Event> ring;
    std::size_t tail = 0, count = 0;
    qint64 dropped = 0;
    std::set<std::string, std::less<>> tags;
    QThread* gui = nullptr;
    quint64 session = 0;
    Ns since = 0, latestSpanStart = 0, heartbeat = 0, awake = 0, outer = 0, covered = 0, longest = 0;
    unsigned depth = 0;
    Bucket busyBucket = Bucket::MapClosed;
    std::array<Hover, 128> hovers{};

    void reset()
    {
        heartbeat = Tracer::nowNs();
        // A clock tick can span both reset and begin. Old scopes must never use retired tag pointers.
        since = std::max(heartbeat, latestSpanStart + 1);
        awake = outer = covered = longest = 0;
        depth = 0;
        count = 0;
        dropped = 0;
        hovers = {};
    }

    void push(Event e)
    {
        if (count == capacity) {
            ++dropped;
            return;
        }
        ring[tail] = e;
        tail = (tail + 1) % capacity;
        ++count;
    }

    const char* intern(const char* tag)
    {
        auto it = tags.lower_bound(std::string_view(tag));
        if (it == tags.end() || *it != tag) it = tags.emplace_hint(it, tag);
        return it->c_str();
    }

    void coverUntil(Ns end)
    {
        if (!awake || !outer) return;
        const Ns overlap = end - std::max(awake, outer);
        covered += overlap;
        longest = std::max(longest, overlap);
    }

    Hover* lookup(std::uintptr_t key)
    {
        for (auto& h : hovers)
            if (h.key == key) return &h;
        return nullptr;
    }

    Hover& entry(std::uintptr_t key)
    {
        if (auto* existing = lookup(key)) return *existing;
        auto* available = lookup(0);
        if (!available) {
            available = &*std::min_element(hovers.begin(), hovers.end(), [](const Hover& a, const Hover& b) {
                return std::max(a.nextInput, a.property) < std::max(b.nextInput, b.property);
            });
            ++dropped;
        }
        *available = {};
        available->key = key;
        return *available;
    }

    void measure(const Hover& h, HoverMetric metric, Ns start, Ns end)
    {
        if (start) push({Kind::Hover, h.bucket, static_cast<double>(end - start) / nsPerMs, nullptr, metric});
    }
};

State& state()
{
    static State s;
    return s;
}

// Resolve existing ancestors too, so a symlink into a checkout cannot place logs there.
bool insideCheckout(QString directory)
{
    while (!QFileInfo::exists(directory)) {
        const QString parent = QFileInfo(directory).absolutePath();
        if (parent == directory) return false;
        directory = parent;
    }
    QDir dir(QFileInfo(directory).canonicalFilePath());
    do {
        if (dir.exists(QStringLiteral(".git"))) return true;
    } while (dir.cdUp());
    return false;
}

QString resolvePath(const QString& requested)
{
    const QDir temp(QDir::tempPath());
    if (!requested.isEmpty()) {
        const QString path = QDir::cleanPath(temp.absoluteFilePath(requested));
        const QFileInfo target(path);
        if (!target.isSymLink() && !insideCheckout(target.absolutePath())) return path;
    }
    if (insideCheckout(temp.absolutePath())) return {};
    const auto path = temp.filePath(QStringLiteral("vaporview_ui_stall_trace_%1.json").arg(QCoreApplication::applicationPid()));
    return QFileInfo(path).isSymLink() ? QString() : path;
}

bool writeSummary(const QString& path, const QJsonObject& json)
{
    QSaveFile file(path);
    const QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Compact);
    if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath()) ||
        !file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        qWarning() << "UiStallTracer could not save summary" << path << file.errorString();
        return false;
    }
    return true;
}

void runWriter(QString requested)
{
    auto& s = state();
    const QString path = resolvePath(requested);
    Buckets metrics;
    std::vector<Event> batch(capacity);
    std::unique_lock lock(s.mutex);
    s.path = path;
    s.ready = true;
    s.changed.notify_all();
    bool needsWrite = true;
    for (;;) {
        s.changed.wait_for(lock, std::chrono::milliseconds(250), [&] { return s.command != Command::None; });
        const auto command = s.command;
        const auto count = s.count;
        if (!needsWrite && !count && command == Command::None) continue;
        const auto start = (s.tail + capacity - count) % capacity;
        const auto dropped = s.dropped;
        batch.swap(s.ring);
        s.count = 0;
        lock.unlock();

        if (command == Command::Reset) metrics = {};
        for (std::size_t i = 0; i < count; ++i) {
            const auto& e = batch[(start + i) % capacity];
            metrics[static_cast<std::size_t>(e.bucket)].add(e);
        }
        const auto json = summary(metrics, command != Command::Stop, dropped, path);
        needsWrite = !writeSummary(path, json);

        lock.lock();
        s.lastSummary = json;
        // A request may have arrived during a periodic write. Only acknowledge a captured request.
        if (command != Command::None) {
            s.command = Command::None;
            s.changed.notify_all();
        }
        if (command == Command::Stop) return;
    }
}

void request(State& s, std::unique_lock<std::mutex>& lock, Command command)
{
    s.command = command;
    s.changed.notify_all();
    s.changed.wait(lock, [&] { return s.command == Command::None; });
}

enum class Tick { Awake, Block, Heartbeat };
void tick(quint64 session, Tick tickType)
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!Tracer::isEnabled() || s.session != session) return;
    const Ns now = Tracer::nowNs();
    switch (tickType) {
    case Tick::Awake:
        if (!s.awake) {
            s.awake = now;
            s.busyBucket = Tracer::mapBucket();
        }
        break;
    case Tick::Block:
        if (s.awake) {
            s.coverUntil(now);
            const Ns busy = now - s.awake;
            const bool attributed = s.covered >= busy - s.covered || s.longest >= 15'000'000;
            s.push({Kind::Busy, s.busyBucket, static_cast<double>(busy) / nsPerMs, nullptr, attributed});
            s.awake = s.covered = s.longest = 0;
        }
        break;
    case Tick::Heartbeat:
        s.push({Kind::Heartbeat, Tracer::mapBucket(), static_cast<double>(now - s.heartbeat) / nsPerMs, nullptr, 0});
        s.heartbeat = now;
        break;
    }
}
// Called on the application thread with control held, including for enable() from a worker.
void installMonitor(QCoreApplication* app, quint64 session)
{
    auto& s = state();
    if (!Tracer::isEnabled() || s.session != session) return;
    s.timer = new QTimer(app);
    s.timer->setTimerType(Qt::PreciseTimer);
    if (auto* dispatcher = QAbstractEventDispatcher::instance(app->thread())) {
        s.connections.push_back(QObject::connect(dispatcher, &QAbstractEventDispatcher::awake, s.timer,
            [session] { tick(session, Tick::Awake); }));
        s.connections.push_back(QObject::connect(dispatcher, &QAbstractEventDispatcher::aboutToBlock, s.timer,
            [session] { tick(session, Tick::Block); }));
    }
    s.connections.push_back(QObject::connect(s.timer, &QTimer::timeout, s.timer,
        [session] { tick(session, Tick::Heartbeat); }));
    s.timer->start(heartbeatMs);
}
} // namespace

std::atomic<bool> UiStallTracer::s_enabled_{false};
std::atomic<std::uint8_t> UiStallTracer::s_bucket_{0};

UiStallTracer::UiStallTracer() { (void)state(); }
UiStallTracer::~UiStallTracer() { disableAndFlush(); }

UiStallTracer& UiStallTracer::instance()
{
    static UiStallTracer tracer;
    return tracer;
}

void UiStallTracer::installFromEnvironment(QCoreApplication* app)
{
    const auto value = qgetenv("VAPORVIEW_UI_STALL_TRACE").trimmed().toLower();
    if (value == "1" || value == "true" || value == "yes" || value == "on")
        enable(app, qEnvironmentVariable("VAPORVIEW_UI_STALL_TRACE_OUT"));
}

void UiStallTracer::enable(QCoreApplication* app, const QString& outputPath)
{
    if (!app) return;
    (void)instance();
    auto& s = state();
    std::lock_guard control(s.control);
    if (isEnabled()) return;
    std::unique_lock lock(s.mutex);
    s.reset();
    s.ring.resize(capacity);
    s.ready = false;
    s.gui = app->thread();
    const auto session = ++s.session;
    s.writer = std::thread(runWriter, outputPath.isEmpty() ? qEnvironmentVariable("VAPORVIEW_UI_STALL_TRACE_OUT") : outputPath);
    s.changed.wait(lock, [&] { return s.ready; });
    s.connections.push_back(QObject::connect(app, &QCoreApplication::aboutToQuit, app, &UiStallTracer::disableAndFlush));
    s.connections.push_back(QObject::connect(app, &QObject::destroyed, app, &UiStallTracer::disableAndFlush));
    s.heartbeat = nowNs();
    s_enabled_.store(true, std::memory_order_relaxed);
    lock.unlock();
    if (QThread::currentThread() == app->thread()) {
        installMonitor(app, session);
    } else {
        QMetaObject::invokeMethod(app, [app, session] {
            std::lock_guard guard(state().control);
            installMonitor(app, session);
        }, Qt::QueuedConnection);
    }
}

void UiStallTracer::disableAndFlush()
{
    auto& s = state();
    std::lock_guard control(s.control);
    std::unique_lock lock(s.mutex);
    if (!s_enabled_.exchange(false, std::memory_order_relaxed)) return;
    lock.unlock();
    if (s.timer) {
        if (s.timer->thread() == QThread::currentThread()) s.timer->stop();
        s.timer->deleteLater(); // Off-thread teardown unregisters the timer on its own thread.
        s.timer = nullptr;
    }
    for (const auto& c : s.connections) QObject::disconnect(c);
    s.connections.clear();
    lock.lock();
    request(s, lock, Command::Stop);
    lock.unlock();
    s.writer.join();
    s.tags.clear();
    s.ring = std::vector<Event>();
}

void UiStallTracer::resetMetrics()
{
    auto& s = state();
    std::lock_guard control(s.control);
    std::unique_lock lock(s.mutex);
    s.reset();
    if (isEnabled()) request(s, lock, Command::Reset);
    else s.lastSummary = {};
}

void UiStallTracer::setMapBucket(Bucket bucket) noexcept
{
    if (bucket <= Bucket::MapActive)
        s_bucket_.store(static_cast<std::uint8_t>(bucket), std::memory_order_relaxed);
}

Bucket UiStallTracer::mapBucket() noexcept
{
    return static_cast<Bucket>(s_bucket_.load(std::memory_order_relaxed));
}

Ns UiStallTracer::nowNs() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void UiStallTracer::ScopedSpan::begin(const char* tag) noexcept
{
    if (!tag || !*tag) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!isEnabled()) return;
    tag_ = s.intern(tag);
    start_ns_ = s.latestSpanStart = std::max(nowNs(), s.since);
    active_ = true;
    if (QThread::currentThread() == s.gui && s.depth++ == 0) s.outer = start_ns_;
}

void UiStallTracer::ScopedSpan::end() noexcept
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!isEnabled() || start_ns_ < s.since) return;
    const Ns now = nowNs();
    if (QThread::currentThread() == s.gui && --s.depth == 0) {
        s.coverUntil(now);
        s.outer = 0;
    }
    s.push({Kind::Span, mapBucket(), static_cast<double>(now - start_ns_) / nsPerMs, tag_, 0});
}

void UiStallTracer::recordExternalDurationMs(const char* tag, double durationMs) noexcept
{
    if (!isEnabled() || !tag || !*tag || !std::isfinite(durationMs) || durationMs < 0) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (isEnabled()) s.push({Kind::Span, mapBucket(), durationMs, s.intern(tag), 0});
}

void UiStallTracer::recordHoverInput(std::uintptr_t key) noexcept
{
    if (!isEnabled() || !key) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!isEnabled()) return;
    auto& h = s.entry(key);
    // Keep the current paint pair intact until the new input actually changes a property.
    h.nextInput = nowNs();
    h.nextBucket = mapBucket();
}

void UiStallTracer::recordHoverPropertyChanged(std::uintptr_t key, bool /*hovered*/) noexcept
{
    if (!isEnabled() || !key) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!isEnabled()) return;
    auto& h = s.entry(key);
    h.input = h.nextInput;
    h.bucket = h.input ? h.nextBucket : mapBucket();
    h.nextInput = 0;
    h.property = nowNs();
    h.paint = 0;
    s.measure(h, InputToProp, h.input, h.property);
}

bool UiStallTracer::hasPendingHoverPaint(std::uintptr_t key) noexcept
{
    if (!isEnabled() || !key) return false;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto* h = s.lookup(key);
    return isEnabled() && h && h->property;
}

void UiStallTracer::recordHoverPaintStart(std::uintptr_t key) noexcept
{
    if (!isEnabled() || !key) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    auto* h = s.lookup(key);
    if (!isEnabled() || !h || !h->property || h->paint) return;
    h->paint = nowNs();
    s.measure(*h, PropToPaint, h->property, h->paint);
    s.measure(*h, InputToPaint, h->input, h->paint);
}

void UiStallTracer::recordHoverPaintEnd(std::uintptr_t key) noexcept
{
    if (!isEnabled() || !key) return;
    auto& s = state();
    std::lock_guard lock(s.mutex);
    auto* h = s.lookup(key);
    if (!isEnabled() || !h || !h->paint) return;
    const Ns now = nowNs();
    s.measure(*h, PaintToEnd, h->paint, now);
    s.measure(*h, InputToEnd, h->input, now);
    if (!h->nextInput) *h = {};
    else h->input = h->property = h->paint = 0;
}

QJsonObject UiStallTracer::flushAndBuildSummary()
{
    auto& s = state();
    std::lock_guard control(s.control);
    std::unique_lock lock(s.mutex);
    if (isEnabled()) request(s, lock, Command::Flush);
    return s.lastSummary.isEmpty() ? summary({}, false, 0, s.path) : s.lastSummary;
}

QString UiStallTracer::outputFilePath()
{
    auto& s = state();
    std::lock_guard lock(s.mutex);
    return s.path;
}
} // namespace VaporView::Diagnostics
