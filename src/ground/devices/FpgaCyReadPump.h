#pragma once

#include "FpgaCyReadQueue.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace VaporView::Ground::Devices
{
// The pump owns every CyAPI IN operation, including abort/finish on shutdown.
// Never call Qt consumers from this thread: a slow parser must not stall rearming.
template<class Endpoint>
class FpgaCyReadPump
{
    using Queue = FpgaCyReadQueue<Endpoint>;
    static constexpr int transferSize = 16 * 1024;
public:
    static constexpr int capacity = 16 * 1024 * 1024;
    struct Stats {
        typename Queue::Timing timing;
        typename Queue::FinishGap recentFinishGap;
        qint64 fullWaits = 0;
        int buffered = 0, highWater = 0;
    };

    ~FpgaCyReadPump() { stop(); }
    bool start(Endpoint& in, QString& error)
    {
        stop();
        ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ready_ || !cancel_) {
            error = QStringLiteral("Cypress bulk IN event creation failed (%1)").arg(GetLastError());
            stop();
            return false;
        }
        ring_.resize(capacity);
        try {
            worker_ = std::thread([this, &in] { run(in); });
        } catch (const std::system_error& e) {
            error = QStringLiteral("Cypress bulk IN worker failed: %1").arg(QString::fromLocal8Bit(e.what()));
            stop();
            return false;
        }
        return true;
    }

    void stop()
    {
        if (worker_.joinable()) {
            {
                std::lock_guard lock(mutex_);
                SetEvent(cancel_);
            }
            space_.notify_one();
            worker_.join();
        }
        if (cancel_) CloseHandle(cancel_);
        if (ready_) CloseHandle(ready_);
        cancel_ = ready_ = nullptr;
        head_ = 0;
        stats_ = {};
        error_.clear();
        ring_.clear();
    }

    HANDLE readyEvent() const { return ready_; }
    Stats stats() const { std::lock_guard lock(mutex_); return stats_; }

    bool take(QByteArray& out, int limit, QString& error)
    {
        std::unique_lock lock(mutex_);
        const int count = qMin(limit, stats_.buffered);
        if (!count) {
            error = error_;
            lock.unlock();
            out.resize(0);
            return error.isEmpty();
        }
        // Single consumer: these bytes remain counted as buffered, so the
        // producer can keep appending while we allocate and copy outside the lock.
        const char* ring = ring_.constData();
        const int first = qMin(count, capacity - head_);
        lock.unlock();
        out.resize(count);
        std::memcpy(out.data(), ring + head_, first);
        std::memcpy(out.data() + first, ring, count - first);
        lock.lock();
        head_ = (head_ + count) % capacity;
        stats_.buffered -= count;
        // An error follows all previously completed bytes, never overtakes them.
        if (!stats_.buffered && error_.isEmpty()) ResetEvent(ready_);
        lock.unlock();
        space_.notify_one();
        return true;
    }

private:
    void run(Endpoint& in)
    {
        preferPerformanceCoresForCurrentThread();
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        Queue queue;
        QByteArray data;
        data.reserve(transferSize);
        QString error;
        while (error.isEmpty()) {
            const HANDLE events[] = {cancel_, queue.pendingHeadEvent()};
            if (events[1]) {
                const DWORD result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
                if (result == WAIT_OBJECT_0) break;
                if (result != WAIT_OBJECT_0 + 1) {
                    error = QStringLiteral("Cypress bulk IN wait failed (%1)").arg(GetLastError());
                    break;
                }
            } else if (WaitForSingleObject(cancel_, 0) == WAIT_OBJECT_0) break;
            // A failed resubmit can still return the preceding successful completion.
            if (!queue.read(in, data, transferSize, error) && data.isEmpty()) break;
            std::unique_lock lock(mutex_);
            stats_.timing = queue.timing;
            stats_.recentFinishGap = queue.recentFinishGap();
            if (data.isEmpty()) continue;
            const int count = int(data.size());
            if (count > capacity - stats_.buffered) {
                ++stats_.fullWaits;
                // Bounded backpressure, never overwrite an unread packet.
                while (count > capacity - stats_.buffered && WaitForSingleObject(cancel_, 0) != WAIT_OBJECT_0)
                    space_.wait(lock);
                if (WaitForSingleObject(cancel_, 0) == WAIT_OBJECT_0) break;
            }
            const int tail = (head_ + stats_.buffered) % capacity;
            const int first = qMin(count, capacity - tail);
            std::memcpy(ring_.data() + tail, data.constData(), first);
            std::memcpy(ring_.data(), data.constData() + first, count - first);
            stats_.buffered += count;
            stats_.highWater = qMax(stats_.highWater, stats_.buffered);
            if (stats_.buffered == count) SetEvent(ready_);
        }
        if (!error.isEmpty()) {
            std::lock_guard lock(mutex_);
            error_ = error;
            SetEvent(ready_);
        }
        queue.close(in);
    }

    HANDLE cancel_ = nullptr, ready_ = nullptr;
    mutable std::mutex mutex_;
    std::condition_variable space_;
    QByteArray ring_;
    int head_ = 0;
    Stats stats_;
    QString error_;
    std::thread worker_;
};
} // namespace VaporView::Ground::Devices
