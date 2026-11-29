#pragma once

#include <QJsonObject>
#include <QString>
#include <atomic>
#include <cstdint>

class QCoreApplication;

namespace VaporView::Diagnostics {

enum class MapTraceBucket : std::uint8_t {
    MapClosed = 0,
    MapInactive = 1,
    MapActive = 2
};

class UiStallTracer {
public:
    static UiStallTracer& instance();

    static inline bool isEnabled() noexcept {
        return s_enabled_.load(std::memory_order_relaxed);
    }

    static void installFromEnvironment(QCoreApplication* app);
    static void enable(QCoreApplication* app, const QString& outputPath = QString());
    static void disableAndFlush();
    static void resetMetrics();

    static void setMapBucket(MapTraceBucket bucket) noexcept;
    static MapTraceBucket mapBucket() noexcept;

    static std::int64_t nowNs() noexcept;

    class ScopedSpan {
    public:
        explicit ScopedSpan(const char* tag) noexcept {
            if (!UiStallTracer::isEnabled()) return;
            begin(tag);
        }
        ~ScopedSpan() noexcept {
            if (active_) end();
        }
        ScopedSpan(const ScopedSpan&) = delete;
        ScopedSpan& operator=(const ScopedSpan&) = delete;

    private:
        void begin(const char* tag) noexcept;
        void end() noexcept;

        const char* tag_ = nullptr;
        std::int64_t start_ns_ = 0;
        bool active_ = false;
    };

    static void recordExternalDurationMs(const char* tag, double durationMs) noexcept;

    static void recordHoverInput(std::uintptr_t widgetKey) noexcept;
    static void recordHoverPropertyChanged(std::uintptr_t widgetKey, bool hovered) noexcept;
    static void recordHoverPaintStart(std::uintptr_t widgetKey) noexcept;
    static void recordHoverPaintEnd(std::uintptr_t widgetKey) noexcept;
    static bool hasPendingHoverPaint(std::uintptr_t widgetKey) noexcept;

    static QJsonObject flushAndBuildSummary();
    static QString outputFilePath();

private:
    UiStallTracer();
    ~UiStallTracer();

    static std::atomic<bool> s_enabled_;
    static std::atomic<std::uint8_t> s_bucket_;
};

} // namespace VaporView::Diagnostics

#define VV_UI_STALL_CONCAT_IMPL(a, b) a##b
#define VV_UI_STALL_CONCAT(a, b) VV_UI_STALL_CONCAT_IMPL(a, b)
#define VV_UI_STALL_SPAN(tagLiteral) \
    ::VaporView::Diagnostics::UiStallTracer::ScopedSpan VV_UI_STALL_CONCAT(vvUiStallSpan_, __LINE__)(tagLiteral)
