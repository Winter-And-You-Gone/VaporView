#pragma once

#include "FpgaWaveformAssembler.h"
#include <QJsonObject>
#include <atomic>

namespace VaporView::Session
{
inline bool startsFpgaSegment(const QJsonObject& snapshot)
{
    const auto event = snapshot.value("event");
    if (event == "firmware_event" || event == "upload_monitor") return false;
    // A synthetic pause/resume can copy fields from the preceding snapshot.
    return !((event == "operation_completed" || event == "operation_failed") &&
             snapshot.value("status_refresh").toBool());
}

// Admission is serialized by each recorder. Status readers only need the counters.
class FpgaRecordingContinuity
{
    struct Lane {
        quint64 segment = 0;
        quint32 last = 0;
        std::atomic<quint64> missing{0}, rejected{0};
    } lanes_[4];

    Lane* lane(quint16 source)
    {
        switch (source) {
        case 0x20: return &lanes_[0];
        case 0x21: return &lanes_[1];
        case 0x30: return &lanes_[2];
        case 0x31: return &lanes_[3];
        default: return nullptr;
        }
    }
public:
    void reset()
    {
        for (auto& l : lanes_) {
            l.segment = 0;
            l.missing = 0;
            l.rejected = 0;
        }
    }

    bool crossesBoundary(const FpgaWave::CompletedStream& stream, quint64 startUs)
    {
        if (!stream.firstHostTimeUs || stream.firstHostTimeUs >= startUs) return false;
        if (auto* l = lane(stream.source)) ++l->rejected;
        return true;
    }

    void admitted(const FpgaWave::CompletedStream& stream, quint64 segment)
    {
        auto* l = lane(stream.source);
        if (!l) return;
        if (l->segment == segment) {
            const quint32 delta = stream.cycleId - l->last; // Includes 32-bit wrap.
            if (!delta || delta >= 0x80000000u) return; // Duplicate or late arrival.
            if (delta > 1) l->missing += delta - 1;
        }
        l->segment = segment;
        l->last = stream.cycleId;
    }

    QJsonObject statistics() const
    {
        static constexpr const char* names[] = {"adc0", "adc1", "dlia0", "dlia1"};
        QJsonObject result;
        for (int i=0; i<4; ++i) {
            result.insert(QLatin1String(names[i]), QJsonObject{
                {"missing_cycles", QString::number(lanes_[i].missing.load())},
                {"boundary_rejects", QString::number(lanes_[i].rejected.load())}});
        }
        return result;
    }
};
} // namespace VaporView::Session
