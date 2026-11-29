#pragma once
#include "geo/TrajectoryHeatmap.h"
#include <QJsonObject>
#include <QJsonArray>
#include <QString>
#include <cstdint>
#include <vector>
#include <functional>
#include <limits>

namespace VaporView::Ground::Calibration
{
struct RecordedConcentrations
{
    bool success = false;
    QString error;
    QJsonObject snapshot;
    QJsonArray rows;
    quint64 recordCount = 0;
    // A bounded Session preview is exported by rescanning its source.
    QString sessionSource;
    QString packageSource;
    QByteArray packageDigest;
    bool legacySnapshot = false;
};
// Prefix for display only. The source and its digest have not been verified.
QJsonArray readUnverifiedConcentrationPreview(const QString& filename, qsizetype limit);

// Reads only the parameters embedded in the historical Session/export. Never
// consults the current selection or the source .vcal file.
RecordedConcentrations readRecordedConcentrations(const QString& filename, qsizetype previewLimit = -1);

enum class ConcentrationStatus { Ok, Cancelled, Corrupt, IoError };
struct ConcentrationScan {
    ConcentrationStatus status = ConcentrationStatus::Ok;
    QString error;
    QJsonObject snapshot;
    quint64 records = 0;
};
using ConcentrationVisitor = std::function<bool(quint64 ordinal, const QJsonObject&)>;
ConcentrationScan visitSessionConcentrations(const QString& source, const ConcentrationVisitor& visitor,
    quint64 firstUs = 0, quint64 lastUs = std::numeric_limits<quint64>::max());
ConcentrationScan exportSessionConcentrations(const QString& source, const QString& destination,
    quint64 firstUs = 0, quint64 lastUs = std::numeric_limits<quint64>::max());
bool exportRecordedConcentrations(const QString& filename,const RecordedConcentrations&,QString *error);
bool attachRecordedConcentrationsToSamples(
    const QString& sessionDir,
    const std::vector<quint64>& sampleRecordTimestampsUs,
    std::vector<VaporView::Geo::TrajectoryRenderSample>& samples,
    QString& waterUnit,
    QString& warning,
    quint64 maxDeltaUs = 2'000'000ULL,
    std::uint32_t calibrationEpoch = 1, QString *inSituUnit = nullptr);
}
