#pragma once

#include <QJsonObject>

namespace VaporView::Session {

struct RecordingSelection {
    bool adc0 = true;
    bool adc1 = true;
    bool harmonics0 = true;
    bool harmonics1 = true;
    bool features0 = true;
    bool features1 = true;
    bool concentration = true;
    bool tcpWave = true;
    bool tcpPeaks = true;
    bool sensors = true;
    bool navigationStatus = true;
    bool observations = true;
    bool laserStatus = true;
    bool ai8Status = true;
    bool rawEpsilon = true;
    bool rawPtb = true;
    bool rawHc2a = true;
    bool rawLidar = true;
    bool rawLaser = true;
    bool rawAi8 = true;
    bool fpgaSnapshots = true;
    bool logs = true;

private:
    struct Field {
        const char *key;
        bool RecordingSelection::*member;
    };

    static const auto &fields()
    {
        static constexpr Field list[] = {
            {"adc0", &RecordingSelection::adc0},
            {"adc1", &RecordingSelection::adc1},
            {"harmonics0", &RecordingSelection::harmonics0},
            {"harmonics1", &RecordingSelection::harmonics1},
            {"features0", &RecordingSelection::features0},
            {"features1", &RecordingSelection::features1},
            {"concentration", &RecordingSelection::concentration},
            {"tcpWave", &RecordingSelection::tcpWave},
            {"tcpPeaks", &RecordingSelection::tcpPeaks},
            {"sensors", &RecordingSelection::sensors},
            {"navigationStatus", &RecordingSelection::navigationStatus},
            {"observations", &RecordingSelection::observations},
            {"laserStatus", &RecordingSelection::laserStatus},
            {"ai8Status", &RecordingSelection::ai8Status},
            {"rawEpsilon", &RecordingSelection::rawEpsilon},
            {"rawPtb", &RecordingSelection::rawPtb},
            {"rawHc2a", &RecordingSelection::rawHc2a},
            {"rawLidar", &RecordingSelection::rawLidar},
            {"rawLaser", &RecordingSelection::rawLaser},
            {"rawAi8", &RecordingSelection::rawAi8},
            {"fpgaSnapshots", &RecordingSelection::fpgaSnapshots},
            {"logs", &RecordingSelection::logs},
        };
        return list;
    }

    bool contains(bool value) const
    {
        for (const auto &field : fields()) {
            if ((this->*field.member) == value)
                return true;
        }
        return false;
    }
public:
    bool all() const { return !contains(false); }
    bool any() const { return contains(true); }

    QJsonObject toJson() const
    {
        QJsonObject result;
        for (const auto &field : fields())
            result.insert(QLatin1String(field.key), this->*field.member);
        return result;
    }

    static RecordingSelection fromJson(const QJsonObject &object)
    {
        RecordingSelection result;
        for (const auto &field : fields())
            result.*field.member = object.value(QLatin1String(field.key)).toBool(true);
        return result;
    }
};

} // namespace VaporView::Session
