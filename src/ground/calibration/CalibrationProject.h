#pragma once

#include "WaterCalibration.h"
#include <QSet>
#include <functional>
#include <memory>
#include <QJsonArray>
#include "FpgaWaveformAssembler.h"

namespace VaporView::Ground::Calibration
{
using CalibrationReadObserver = std::function<void(const char *phase)>;
struct PeakRecord
{
    HarmonicPeakFeature feature;
    QJsonObject rawWave;
    std::shared_ptr<const FpgaWave::CompletedStream> incomingWave; // Only while in the acquisition mailbox.
    // Live preview from SkyCore. These transient fields are not calibration-stage inputs.
    bool remotePreview = false;
    QString waterFileSha, waterStatus;
    double waterIntegral = std::numeric_limits<double>::quiet_NaN();
    QString taskId, stageId; // Original acquisition provenance, retained in revisions.
    Environment environment;
    // Compact immutable sensor provenance; a large review project need not keep
    // a separate Qt JSON object tree for every source of every sample.
    QByteArray sensorReadingsJson = "{}";
    QJsonObject sensorReadings() const;
    void setSensorReadings(const QJsonObject&);
    QString alignment = QStringLiteral("unavailable");
    QJsonObject toJson() const;
    static PeakRecord fromJson(const QJsonObject&, QString *error);
};
struct ExclusionOperation
{
    QString recordId, reason, utc;
    bool excluded = false;
    int revision = 0;
    QJsonObject toJson() const;
};
struct StageStatistics
{
    int raw = 0, valid = 0, invalid = 0, excluded = 0, used = 0;
    double mean = 0, standardDeviation = 0, minimum = 0, maximum = 0;
    QJsonObject toJson() const;
};
struct ConcentrationStage
{
    QJsonArray evidenceRuns, adcFiles, acquisitionSettings;
    QString sourceDraft;
    QString id, note, status = QStringLiteral("pending"), startedUtc, completedUtc;
    double concentration = 0;
    quint64 configuredMs = 600000, effectiveMs = 0, wallMs = 0;
    QMap<int, QVector<PeakRecord>> samples;
    QVector<ExclusionOperation> operations;
    bool isExcluded(const QString& recordId) const;
    StageStatistics statistics(int wavelength, quint64 fromHostTimeUs = 0) const;
    QJsonObject toJson() const;
    static ConcentrationStage create(double concentration, quint64 durationMs = 600000);
};
struct StageFit
{
    Fit parameters; // Numerical model bridge only; no Dataset is persisted in native files.
    int revision = 0;
    QString warning;
    QVector<QString> stageIds;
    QVector<double> deviations;
    QJsonObject toJson() const;
};
struct CalibrationProject
{
    QString id, name, unit = QStringLiteral("ppmv"), createdUtc, softwareVersion;
    QString origin = QStringLiteral("live_acquisition"), parentFileId;
    QJsonObject hardwareMapping{{"816", 0x31}, {"1368", 0x30}};
    double cellPathM = 0.0;
    int replayFirst = 0, replayEnd = 0; // Half-open point range. End zero means full cycle.
    bool legacyColumnOnly = false; // Original integrated-column files fitted 1368 nm in ppmv.
    int wavelengthNm = 0; // Absent in historical dual-wavelength documents.
    QList<int> wavelengths() const;
    int revision = 1;
    bool reviewComplete = false, fileGenerated = false; // Current draft revision and fits only.
    QVector<ConcentrationStage> stages;
    QMap<int, StageFit> fits;
    QVector<Fit> legacyFits;
    static CalibrationProject create(const QString& name, const QString& unit, double cellPathM = 0);
    QString manualFormula;
    static CalibrationProject fromManualFormula(const QString& name, int wavelength, const QString& formula, QString *error, QPair<QString, QString> *coefficients = nullptr);
    QString stageUnit() const;
    QString outputUnit(int wavelength) const;
    double referenceConcentration(int wavelength, const ConcentrationStage& stage) const;
    bool hasCurrentFitGroup(const QMap<int, StageFit>& group) const;
    int stageIndex(const QString& stageId) const;
    QString validate(bool requireFits = false) const;
    bool exclude(const QString& stageId, int wavelength, const QSet<QString>& records,
                 bool excluded, const QString& reason, QString *error);
    bool allStagesCollected() const;
    void invalidateFits();
    QMap<int, QString> fit(const QSet<QString>& stagesToFit = {},
                           const std::function<void(int, int)>& progress = {});
    Fit calculationFit(int wavelength) const;
    QJsonObject toJson() const;
    static CalibrationProject fromJson(QJsonObject, QString *error, const CalibrationReadObserver& observer = {});
    // Legacy stages are deliberately absent; immutable original fits retain provenance.
    static CalibrationProject importLegacy(const Fit& fit816, const Fit& fit1368, QString *error);
};
QString calibrationUtcNow();
QString calibrationUuid();
QByteArray calibrationDigest(const QJsonObject&);
}
