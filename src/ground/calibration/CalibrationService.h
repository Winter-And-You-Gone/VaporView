#pragma once
#include "CalibrationFile.h"
#include "shared/session/CalibrationWaves.h"
#include "RealtimePeakBus.h"
#include "shared/session/SessionRecovery.h"
#include "ground/session/SessionCalibrationPolicy.h"
#include <condition_variable>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <QScopeGuard>

namespace VaporView::Ground::Calibration
{
struct LiveWaterChannelReading
{
    bool valid = false;
    double value = std::numeric_limits<double>::quiet_NaN();
    quint64 hostTimeUs = 0; // Source host timestamp; may use a remote wall clock.
    qint64 ageMs = -1;    // Local monotonic reception age of a valid reading.
    QString id, status, unit, origin;
};
struct LiveWaterSnapshot
{
    bool connected = false, calibrationSelected = false, calibrationValid = false;
    QString calibrationSha256, calibrationName, unit, inSituUnit, warning;
    LiveWaterChannelReading inSitu1368; // DLIA 0 (0x30)
    LiveWaterChannelReading column816;  // DLIA 1 (0x31)
};
struct RecordingCalibrationFile
{
    QString filename, sha256;
    int wavelengthNm = 0; // Historical files can cover both wavelengths.
};
struct CalibrationView
{
    CalibrationProject project;
    CalibrationFile selected, companion;
    const CalibrationFile& fileFor(int wavelength) const {
        return companion.valid && companion.project.wavelengthNm == wavelength ? companion : selected;
    }
    QString selectionKey() const { return selected.sha256 + companion.sha256; }
    QString selectionNames() const;
    QStringList files, drafts;
    QMap<QString, int> measurementWavelengths;
    QMap<QString, QString> draftCreatedUtc;
    QMap<int, ConcentrationResult> live;
    QMap<int, qint64> liveAgeMs;
    Environment compensationEnvironment;
    QMap<int, double> recentPeaks;
    QMap<QPair<QString, QString>, QString> selectionFileErrors;
    quint64 messageRevision = 0;
    QString message, nextSelectionName;
    bool connected = false, acquiring = false, locked = false, error = false;
    int activeStage = -1;
};
// Owns acquisition and file work independently of any page. One worker drains a
// bounded peak mailbox and serializes commands; no file/fit work runs in UI slots.
class CalibrationService final : public QObject, public Session::SessionCalibrationPolicy
{
    Q_OBJECT
public:
    using Clock = std::function<quint64()>;
    explicit CalibrationService(QString installationDirectory = {}, Clock clock = {}, QObject *parent = nullptr);
    ~CalibrationService() override;
    CalibrationView view() const;
    LiveWaterSnapshot liveSnapshot() const;
    QJsonObject previewRuntime() const;
    QJsonObject diagnostics() const;
    void offer(const PeakRecord&);
    void setDevice(bool connected, const QString& transport);
    // Seed a valid double-wavelength file for a fresh local FPGA simulator.
    void ensureSimulationFile();
    void setExternalSessionOpen(bool open);
    void setEnvironment(const Environment&, const QString& alignment);
    bool recordingSensorDetails(bool remote) const;
    void noteSensor(const QString& source, const QJsonObject& reading);
    void createProject(const QString& name, const QString& unit, int wavelengthNm, double cellPathM);
    void addStage(double concentration, quint64 durationMs = 600000, const QString& note = {});
    void editStage(const QString& stageId, double concentration, quint64 durationMs, const QString& note);
    void moveStage(const QString& stageId, int delta);
    void removeStage(const QString& stageId);
    void recordAdc(quint64 host, const FpgaWave::CompletedStream& stream);
    void noteConfiguration(bool remote, const QJsonObject& configuration);
    void replayWaves(const QString& directory, int first, int end);
    void startStage(int index, const QString& confirmedStageId = {});
    void pauseStage(bool stopped = false);
    void exclude(const QString& stage, int wavelength, const QSet<QString>& ids, bool excluded, const QString& reason);
    void confirmReview();
    void fitProject(const QSet<QString>& stages = {});
    void combineDrafts(const QStringList& filenames, const QString& request = {});
    bool generateManualFile(const QString& name, int wavelength, const QString& formula, const QString& request = {});
    struct FitSelection {
        QString taskId;
        int revision = 0;
        QMap<int, StageFit> fits;
    };
    bool generateFile(const QString& name, std::optional<FitSelection> selection = {}, const QString& request = {});
    void openProject(const QString& filename, bool draft, const QString& request = {});
    // If supplied, completion receives the error (or an empty string) and may run on the worker.
    void selectFile(const QString& filename,
                    std::function<void(const QString&)> completion = {}, const QString& expectedSha256 = {});
    static QList<RecordingCalibrationFile> recordingFiles(const QStringList& paths);
    void selectRecordingFiles(const QMap<int, RecordingCalibrationFile>& choices,
                              std::function<void(const QString&)> completion);
    void copyFile(const QString& filename, const QString& name);
    void removeFile(const QString& filename, bool archive);
    void importLegacy(const QString& libraryFilename, const QString& fit816, const QString& fit1368);
    void refreshFiles();
    QString storageDirectory() const { return store_.directory(); }
    QString storageLockReason(const QString& category, const QString& name) const;
    void selectWaveFile(int wavelength, const QString& path, std::function<void(const QString&)> completion);
    // Accepted requests emit inspectionFinished once, including on validation failure.
    bool inspectFile(const QString& filename, const QString& request, bool announce);
    // Flushes all earlier work; deterministic tests inject a monotonic clock.
    void synchronize();
    bool prepare(QJsonObject& snapshot, QString *error) override;
    bool bindSession(const QString& directory, QString *error) override;
    void finish() override;
    QJsonObject concentration(quint64 host, quint64 sequence,
        const VaporView::Session::HarmonicLayout&, const FpgaWave::NormalizedFeature&) override;
signals:
    void changed();
    void fittedFileFinished(QString request, QString filename);
    void manualFileFinished(QString request, QString filename);
    void inspectionFinished(QString request, QJsonObject summary, QString sourceSha256, QString error);
    void localRecordingRaw(bool required);
    void remoteWaveControl(const QJsonObject& command);
    void draftProgress(QString request, QString detail);
    void draftFinished(QString request, QString detail, bool error);
    void fitProgress(int done, int total);
    void waterSample(int wavelength, QString selectionKey, QString id, quint64 timeUs, double value, QString invalidReason);
private:
    struct PendingPeak { PeakRecord record; quint64 time = 0, offeredNs = 0, serial = 0; QString stageId, run; };
    struct Command { std::function<void()> work; quint64 throughPeak = 0; };
    CalibrationFileStore store_;
    Clock clock_;
    QString evidenceDirectory() const;
    bool beginEvidence(int stage);
    void endEvidence(const QString& event, const QString& reason = {});
    bool evidenceEvent(QJsonObject event);
    void recordAcquisitionSettings(const QJsonObject& acquisition);
    void waveControl(bool enabled);
    QString runId_;
    int evidenceStage_ = -1;
    bool remoteEvidence_ = false, remoteReady_ = false, journalFailed_ = false;
    quint64 closeAfter_ = 0;
    QString closingEvent_, closingReason_;
    quint64 leaseSent_ = 0, waveQueueBytes_ = 0;
    QFile journal_;
    QJsonObject localConfiguration_, remoteConfiguration_;
    VaporView::Session::CalibrationWaves waves_;
    mutable std::recursive_mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<PendingPeak> peaks_;
    std::deque<Command> commands_;
    std::thread worker_;
    bool stopping_ = false, dirty_ = false, overflowed_ = false, externalSessionOpen_ = false;
    CalibrationView state_;
    QString activeDraftName_; // Protected by mutex_ alongside state_.project.
    bool remoteTransport_ = false;
    QSet<QString> recordedIds_;
    QMap<int, quint64> latestValid_; // Peak freshness for stage acquisition, including its start baseline.
    QMap<int, quint64> liveReceivedMs_; // Actual monotonic receipt of each selected file's latest result.
    qint64 liveAgeMs(int wavelength, quint64 now) const;
    QString checkSelectedFile(const QString& path, const CalibrationFile& actual, QString error);
    void setSelectedFile(const CalibrationFile& file);
    bool waitingForValidCycle_ = false;
    quint64 cursor_ = 0, wallCursor_ = 0, lastSave_ = 0, lastNotify_ = 0;
    Environment environment_;
    QString alignment_ = QStringLiteral("unavailable");
    QJsonObject sensorReadings_;
    QJsonObject sessionSnapshot_;
    VaporView::Session::SessionRecovery recovery_;
    CalibrationFile nextPrimary_, nextCompanion_;
    void applyNextSelectionWhenIdle();
    quint64 inputCount_ = 0, processedCount_ = 0, droppedCount_ = 0, duplicateCount_ = 0;
    quint64 admittedSerial_ = 0;
    quint64 validCount_ = 0, invalidCount_ = 0, recordedCount_ = 0, abandonedCount_ = 0;
    quint64 queuePeak_ = 0, maximumLatencyNs_ = 0, totalLatencyNs_ = 0, maximumAdmissionNs_ = 0;
    quint64 saveCount_ = 0, saveFailureCount_ = 0, maximumSaveNs_ = 0;
    quint64 lastSaveAttempt_ = 0, autoPauseCount_ = 0;
    QString lastAutoPauseReason_;
    QMap<int, quint64> laneMaximumLatencyNs_, laneProcessedCount_;
    QString sessionDirectory_;
    bool submit(std::function<void()>);
    void run();
    void process(const PendingPeak&);
    void tick();
    bool persist(bool acquisitionProgress = false);
    void pause(const QString&, bool stopped = false, bool automatic = true);
    void message(const QString&, bool error = false);
    bool editable();
    QString preflight() const;
    QString recoveryMarker() const;
    void restoreSelection();
    void submitDraft(const QString& request, std::function<void()> job);
    void listFiles();
    void updateMeasurementFiles(const QStringList& paths);
    QMap<QString, QPair<qint64, qint64>> measurementFileStamps_;
    QString selectFileImpl(const QString& filename, const QString& expectedSha256, int wavelength);
    QString applyRecordingFiles(const QMap<int, RecordingCalibrationFile>& choices);
    QString saveSelection(const CalibrationFile& file, const CalibrationFile& other);
    bool prepareImpl(QJsonObject&,QString *error);
    template<class Work> auto outsideStateLock(Work work)
    {
        mutex_.unlock();const auto relock=qScopeGuard([this]{mutex_.lock();});return work();
    }
};
}
