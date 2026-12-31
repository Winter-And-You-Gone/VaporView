#pragma once

#include <QByteArray>
#include <QString>
#include <array>
#include <chrono>
#include <cstring>
#include <vector>
#include <windows.h>

namespace VaporView::Ground::Devices
{
// CyAPI retains the buffer and OVERLAPPED addresses until FinishDataXfer.
// Consume in submission order, regardless of the order of event notifications.
template<class Endpoint>
class FpgaCyReadQueue
{
    using Clock = std::chrono::steady_clock;
    struct Request {
        QByteArray data;
        OVERLAPPED ov{};
        PUCHAR context = nullptr;
        bool pending = false;
        Clock::time_point submitted;
        PUCHAR buffer() { return reinterpret_cast<PUCHAR>(data.data()); }
    };
public:
    // Short packets terminate a transfer early. At 25 MB/s and ~2016 bytes
    // per completion, 1024 posted reads cover ~82 ms, not 1024 * 16 KiB.
    static constexpr int Depth = 1024;
    FpgaCyReadQueue() : queue(Depth) {}
    FpgaCyReadQueue(const FpgaCyReadQueue&) = delete;
    FpgaCyReadQueue& operator=(const FpgaCyReadQueue&) = delete;

    // Pending = this slot's submit to finish (including time queued behind
    // other slots). Rearm = finish to resubmit of that slot, not a bus gap.
    struct Timing {
        qint64 reads=0, bytes=0, rearmNs=0, pendingNs=0, maxRearmNs=0, maxPendingNs=0, retries=0;
        int depth = 0;
        DWORD depthLimitError = ERROR_SUCCESS;
    } timing;

    // Finish-to-finish includes worker scheduling and processing, not just bus time.
    struct FinishGap { qint64 second = 0, peakUs = 0; bool tailReady = false; };
    FinishGap recentFinishGap() const
    {
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
        FinishGap peak;
        for (const auto& slot : finishGaps)
            if (now - slot.second < 4 && slot.peakUs > peak.peakUs) peak = slot;
        return peak;
    }

    bool read(Endpoint& in, QByteArray& result, LONG limit, QString& error)
    {
        result.resize(0);
        if (!remainder.isEmpty()) {
            result = remainder.left(limit);
            remainder.remove(0, result.size());
            return true;
        }
        if (!queue[head].context) {
            for (auto& req : queue) {
                req.data.resize(qMin<LONG>(limit, 16384));
                req.ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
                const DWORD status = req.ov.hEvent ? submit(in, req) : GetLastError();
                if (status != ERROR_SUCCESS) {
                    // Preserve the already posted reads on a driver/OS quota limit.
                    // Never mask a device fault or run below the previous depth.
                    if (timing.depth >= 64 && resourceLimit(status)) {
                        timing.depthLimitError = status;
                        break;
                    }
                    error = QStringLiteral("Cypress bulk IN queue creation failed (%1)").arg(status);
                    return false;
                }
                ++timing.depth;
            }
        }
        auto& req = queue[head];
        if (req.pending) {
            const DWORD wait = WaitForSingleObject(req.ov.hEvent, 0);
            if (wait == WAIT_TIMEOUT) return true; // Leave the entire queue posted.
            if (wait != WAIT_OBJECT_0) {
                error = QStringLiteral("Cypress bulk IN wait failed (%1)").arg(GetLastError());
                return false;
            }
        }
        LONG length = LONG(req.data.size());
        SetLastError(ERROR_SUCCESS);
        const bool ok = in.FinishDataXfer(req.buffer(), length, &req.ov, req.context);
        const DWORD status = GetLastError();
        req.context = nullptr;
        const auto finished = Clock::now();
        if (timing.reads) {
            const auto second = std::chrono::duration_cast<std::chrono::seconds>(finished.time_since_epoch()).count();
            auto& slot = finishGaps[second % finishGaps.size()];
            if (slot.second != second) slot = {second, 0};
            const auto gapUs = std::chrono::duration_cast<std::chrono::microseconds>(finished-lastFinish).count();
            if (gapUs > slot.peakUs) {
                // Sample the newest request before rearming. Its manual-reset
                // event is a backlog indicator, not proof of loss or USB order.
                const auto& tail = queue[(head + timing.depth - 1) % timing.depth];
                slot.peakUs = gapUs;
                slot.tailReady = !tail.pending || WaitForSingleObject(tail.ov.hEvent, 0) == WAIT_OBJECT_0;
            }
        }
        lastFinish = finished;
        if (!ok) {
            if (length != 0 || in.NtStatus != 0xc0000120UL || in.UsbdStatus != 0xc0010000UL || ++cancelled > 3) {
                error = QStringLiteral("Cypress bulk IN failed (Win32=%1, NT=0x%2, USBD=0x%3, bytes=%4)")
                    .arg(status).arg(in.NtStatus,8,16,QLatin1Char('0')).arg(in.UsbdStatus,8,16,QLatin1Char('0')).arg(length);
                return false;
            }
            ++timing.retries;
        }
        if (length < 0 || length > req.data.size()) {
            error = QStringLiteral("Cypress invalid read length");
            return false;
        }
        if (length) cancelled = 0;
        const auto pending = std::chrono::duration_cast<std::chrono::nanoseconds>(finished-req.submitted).count();
        // Copy before recycling: no Qt implicit sharing with a driver-owned buffer.
        const LONG returned = qMin(length, limit);
        result.resize(returned);
        if (returned) std::memcpy(result.data(), req.data.constData(), returned);
        if (length > returned) remainder = QByteArray(req.data.constData()+returned, length-returned);
        const DWORD rearmStatus = submit(in, req);
        if (rearmStatus != ERROR_SUCCESS) {
            error = QStringLiteral("Cypress bulk IN resubmit failed (%1)").arg(rearmStatus);
            return false;
        }
        head = (head+1) % timing.depth;
        const auto rearm = std::chrono::duration_cast<std::chrono::nanoseconds>(req.submitted-finished).count();
        ++timing.reads; timing.bytes+=length;
        timing.pendingNs+=pending; timing.maxPendingNs=qMax<qint64>(timing.maxPendingNs,pending);
        timing.rearmNs+=rearm; timing.maxRearmNs=qMax<qint64>(timing.maxRearmNs,rearm);
        return true;
    }

    HANDLE pendingHeadEvent() const
    {
        const auto& req = queue[head];
        return remainder.isEmpty() && req.context && req.pending ? req.ov.hEvent : nullptr;
    }

    void waitForHead(DWORD milliseconds) const
    {
        if (const auto event = pendingHeadEvent()) WaitForSingleObject(event, milliseconds);
    }

    void close(Endpoint& in)
    {
        for (auto& req : queue) {
            if (req.context && req.pending) { in.Abort(); break; }
        }
        for (auto& req : queue) {
            if (req.context) {
                if (req.pending) WaitForSingleObject(req.ov.hEvent, INFINITE);
                LONG length = LONG(req.data.size());
                in.FinishDataXfer(req.buffer(), length, &req.ov, req.context);
            }
            if (req.ov.hEvent) CloseHandle(req.ov.hEvent);
            req = {};
        }
        head = cancelled = 0;
        timing = {};
        finishGaps = {};
        remainder.clear();
    }
private:
    static bool resourceLimit(DWORD status)
    {
        return status == ERROR_NOT_ENOUGH_MEMORY || status == ERROR_OUTOFMEMORY ||
               status == ERROR_NO_SYSTEM_RESOURCES || status == ERROR_NOT_ENOUGH_QUOTA ||
               status == ERROR_WORKING_SET_QUOTA || status == ERROR_INVALID_USER_BUFFER;
    }
    static DWORD submit(Endpoint& in, Request& req)
    {
        const HANDLE event = req.ov.hEvent;
        req.ov = {};
        req.ov.hEvent = event;
        if (!ResetEvent(event)) return GetLastError();
        req.submitted = Clock::now();
        SetLastError(ERROR_SUCCESS);
        req.context = in.BeginDataXfer(req.buffer(), LONG(req.data.size()), &req.ov);
        if (!req.context) {
            const DWORD status = GetLastError();
            return status && status != ERROR_IO_PENDING ? status : ERROR_GEN_FAILURE;
        }
        const DWORD status = in.LastError;
        req.pending = status == ERROR_IO_PENDING;
        if (req.pending || status == ERROR_SUCCESS) return ERROR_SUCCESS;
        // CyAPI can allocate a context even when DeviceIoControl rejects the IRP.
        LONG length = LONG(req.data.size());
        in.FinishDataXfer(req.buffer(), length, &req.ov, req.context);
        req.context = nullptr;
        return status;
    }
    std::array<FinishGap, 4> finishGaps{};
    Clock::time_point lastFinish;
    std::vector<Request> queue; // Fixed size: never move a posted OVERLAPPED.
    int head = 0, cancelled = 0;
    QByteArray remainder;
};
} // namespace VaporView::Ground::Devices
