#include "CalibrationViewerPage.h"
#include "SessionViewerWidgets.h"
#include "ground/calibration/CalibrationFile.h"
#include "shared/WaterCalibrationUnits.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/session/CalibrationWaves.h"
#include "shared/theme/SingleLevelPopupComboBox.h"

#include <QAbstractTableModel>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTableView>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>

namespace VaporView::Ground::SessionUi
{
using namespace Calibration;

namespace
{
using Stream = FpgaWave::CompletedStream;
using Point = Stream::DliaPoint;
struct Component { const char *name; qint32 Point::*word; };
constexpr Component components[] = {{"H2", &Point::h2}, {"H1", &Point::h1},
    {"I1", &Point::i1}, {"Q1", &Point::q1}, {"I2", &Point::i2}, {"Q2", &Point::q2}};

// Fragment spans are in original cycle coordinates. Older complete frames have no spans.
bool validSpans(const Stream& stream)
{
    if (!stream.totalPoints || stream.totalPoints > (1u << 20) || stream.dliaPoints.isEmpty() ||
        stream.fragmentFirstPoints.size() != stream.fragmentPointCounts.size()) return false;
    if (stream.fragmentFirstPoints.isEmpty()) return stream.totalPoints == stream.dliaPoints.size();
    quint64 end = 0, stored = 0;
    for (qsizetype i = 0; i < stream.fragmentFirstPoints.size(); ++i) {
        const quint64 first = stream.fragmentFirstPoints[i], count = stream.fragmentPointCounts[i];
        if (first < end || first + count > stream.totalPoints) return false;
        end = first + count;
        stored += count;
    }
    return stored == quint64(stream.dliaPoints.size());
}

Stream readCycle(const QStringList& directories, const PeakRecord& record)
{
    const auto& f = record.feature;
    for (const auto& dir : directories) {
        Stream stream;
        QString error;
        if (Session::CalibrationWaves::read(dir, record.rawWave, f.hostTimeUs, stream, error) &&
            stream.source == f.channel && stream.cycleId == f.cycleId && stream.timestamp == f.fpgaTick &&
            stream.totalPoints == f.originalPoints && validSpans(stream)) return stream;
    }
    return {};
}
}

class CalibrationCycleModel final : public QAbstractTableModel
{
public:
    using QAbstractTableModel::QAbstractTableModel;
    void select(const ConcentrationStage* stage, int wave, bool english)
    {
        beginResetModel();
        english_ = english;
        rows_ = stage ? stage->samples.value(wave) : QVector<PeakRecord>{};
        excluded_.clear();
        if (stage) for (const auto& op : stage->operations) {
            if (op.excluded) excluded_.insert(op.recordId);
            else excluded_.remove(op.recordId);
        }
        endResetModel();
    }
    const PeakRecord& record(int row) const { return rows_.at(row); }
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows_.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 4; }
    QVariant headerData(int section, Qt::Orientation direction, int role) const override
    {
        if (direction != Qt::Horizontal || role != Qt::DisplayRole) return {};
        const QStringList headers = english_ ? QStringList{"Cycle ID", "Time (UTC)", "Peak R", "Review"}
                                             : QStringList{"周期编号", "采集时间 (UTC)", "峰值 R", "审核状态"};
        return headers.value(section);
    }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || role != Qt::DisplayRole) return {};
        const auto& f = record(index.row()).feature;
        switch (index.column()) {
        case 0: return f.cycleId;
        case 1: return QDateTime::fromMSecsSinceEpoch(f.hostTimeUs / 1000, Qt::UTC).toString(Qt::ISODateWithMs);
        case 2: return std::isfinite(f.peak) ? QString::number(f.peak, 'g', 9) : QStringLiteral("—");
        case 3:
            if (!f.invalidReason().isEmpty()) return english_ ? "Invalid" : "质量无效";
            if (excluded_.contains(f.id)) return english_ ? "Excluded" : "人工排除";
            return english_ ? "Valid" : "有效";
        }
        return {};
    }
private:
    QVector<PeakRecord> rows_;
    QSet<QString> excluded_;
    bool english_ = false;
};

CalibrationViewerPage::CalibrationViewerPage(QString filename, CalibrationProject project, bool english, QWidget *parent)
    : QWidget(parent), project_(std::move(project)), english_(english)
{
    const QDir dir = QFileInfo(filename).absoluteDir();
    directories_ = {dir.filePath("evidence"), dir.absolutePath(), QDir(CalibrationFileStore().directory()).filePath("evidence")};
    const auto lastDirectory = QSettings("VaporView", "SessionViewer").value("calibration_evidence_directory").toString();
    if (!lastDirectory.isEmpty()) directories_.append(lastDirectory);
    directories_.removeDuplicates();
    auto *layout = new QVBoxLayout(this);
    summary_ = new QLabel(this);
    summary_->setTextFormat(Qt::PlainText);
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    auto *controls = new QHBoxLayout;
    stage_ = new SingleLevelPopupComboBox(this);
    wave_ = new SingleLevelPopupComboBox(this);
    component_ = new SingleLevelPopupComboBox(this);
    stage_->setObjectName("calibrationViewerStage");
    wave_->setObjectName("calibrationViewerWavelength");
    component_->setObjectName("calibrationViewerComponent");
    for (auto *box : {stage_, wave_, component_}) controls->addWidget(box);
    controls->addStretch();
    layout->addLayout(controls);

    peakTitle_ = new QLabel(this);
    layout->addWidget(peakTitle_);
    peakPlot_ = createSessionPeakPlotWidget(this);
    peakPlot_->setObjectName("calibrationViewerPeakTrend");
    peakPlot_->setPlotMode(SessionPeakPlotWidget::PlotMode::Polyline);
    layout->addWidget(peakPlot_);
    plot_ = createSessionWavePlotWidget(this);
    plot_->setObjectName("calibrationViewerWaveform");
    layout->addWidget(plot_);
    auto *statusRow = new QHBoxLayout;
    status_ = new QLabel(this);
    status_->setObjectName("calibrationViewerCycleStatus");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    locate_ = new QPushButton(this);
    statusRow->addWidget(status_, 1);
    statusRow->addWidget(locate_);
    layout->addLayout(statusRow);
    cycles_ = new QTableView(this);
    cycles_->setObjectName("calibrationViewerCycles");
    model_ = new CalibrationCycleModel(this);
    cycles_->setModel(model_);
    cycles_->setSelectionBehavior(QAbstractItemView::SelectRows);
    cycles_->setSelectionMode(QAbstractItemView::SingleSelection);
    cycles_->verticalHeader()->hide();
    cycles_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    layout->addWidget(cycles_, 1);
    connect(stage_, &QComboBox::currentIndexChanged, this, &CalibrationViewerPage::selectStage);
    connect(wave_, &QComboBox::currentIndexChanged, this, &CalibrationViewerPage::selectStage);
    connect(component_, &QComboBox::currentIndexChanged, this, &CalibrationViewerPage::displayComponent);
    connect(cycles_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &CalibrationViewerPage::selectCycle);
    connect(locate_, &QPushButton::clicked, this, [this] {
        const auto dir = QFileDialog::getExistingDirectory(this, locate_->text(), directories_.first());
        if (!dir.isEmpty()) setEvidenceDirectory(dir);
    });
    setEnglish(english);
}

void CalibrationViewerPage::setEvidenceDirectory(const QString& directory)
{
    directories_.removeAll(directory);
    directories_.prepend(directory);
    QSettings settings("VaporView", "SessionViewer");
    setPersistentSetting(settings, QStringLiteral("calibration_evidence_directory"), directory);
    selectCycle();
}

void CalibrationViewerPage::setEnglish(bool english)
{
    english_ = english;
    const int previousStage = stage_->currentIndex(), previousWave = wave_->currentIndex();
    const int previousRow = cycles_->currentIndex().row();
    const QSignalBlocker stageBlock(stage_), waveBlock(wave_);
    stage_->clear();
    wave_->clear();
    for (int i = 0; i < project_.stages.size(); ++i)
        stage_->addItem(QString(english ? "Stage %1 · %2 %3" : "阶段 %1 · 标气 %2 %3")
            .arg(i + 1).arg(project_.stages[i].concentration).arg(project_.stageUnit()));
    for (int nm : project_.wavelengths())
        wave_->addItem(WaterCalibrationUnits::opticalChannel(nm == 1368 ? 0 : 1, english), nm);
    stage_->setVisible(stage_->count() > 0);
    stage_->setCurrentIndex(std::max(previousStage, 0));
    wave_->setCurrentIndex(std::max(previousWave, 0));
    locate_->setText(english ? "Locate waveform folder…" : "定位波形目录…");
    peakTitle_->setText(english ? "Peak R trend" : "峰值 R 趋势");
    plot_->setEnglish(english);
    peakPlot_->setEnglish(english);
    selectStage();
    if (previousRow > 0) cycles_->selectRow(previousRow);
}

void CalibrationViewerPage::selectStage()
{
    const int wave = wave_->currentData().toInt();
    const auto& fit = project_.fits.value(wave).parameters;
    QStringList details{project_.name};
    if (!project_.manualFormula.isEmpty()) details << project_.manualFormula;
    else {
        details << QString("%1 R %2 %3  (%4)").arg(fit.a, 0, 'g', 9)
            .arg(fit.b < 0 ? "−" : "+").arg(std::abs(fit.b), 0, 'g', 9).arg(project_.outputUnit(wave));
        details << QString("R² %1   RMSE %2").arg(std::isfinite(fit.rSquared) ? QString::number(fit.rSquared, 'g', 7) : "—")
            .arg(fit.rmse, 0, 'g', 7);
    }
    summary_->setText(details.join("   ·   "));
    const int stage = stage_->currentIndex();
    model_->select(stage >= 0 ? &project_.stages.at(stage) : nullptr, wave, english_);
    QVector<float> peaks;
    QVector<quint64> times;
    const int count = model_->rowCount();
    peaks.reserve(count);
    times.reserve(count);
    for (int row = 0; row < count; ++row) {
        const auto& feature = model_->record(row).feature;
        peaks.append(feature.peak);
        times.append(feature.hostTimeUs);
    }
    peakPlot_->setPeakValues(peaks, times);
    peakPlot_->setVisible(count > 0);
    peakTitle_->setVisible(count > 0);
    if (model_->rowCount()) cycles_->selectRow(0);
    else selectCycle();
}

void CalibrationViewerPage::selectCycle()
{
    const auto request = ++request_;
    stream_ = {};
    plot_->setSamples({});
    component_->setEnabled(false);
    locate_->hide();
    const int row = cycles_->currentIndex().row();
    peakPlot_->setCurrentFrame(row);
    plot_->hide();
    if (row < 0 || row >= model_->rowCount()) {
        status_->setText(english_ ? "No acquired cycles." : "没有采集周期。");
        component_->hide();
        return;
    }
    const auto& record = model_->record(row);
    if (record.rawWave.isEmpty()) {
        status_->setText(english_ ? "Only the peak was saved for this cycle." : "此周期只保存了峰值，没有原始波形。");
        component_->hide();
        return;
    }
    status_->setText(english_ ? "Reading waveform…" : "正在读取原始波形…");
    if (reading_) return;
    reading_ = true;
    auto *watcher = new QFutureWatcher<Stream>(this);
    connect(watcher, &QFutureWatcher<Stream>::finished, this, [this, watcher, request] {
        reading_ = false;
        watcher->deleteLater();
        if (request != request_) { selectCycle(); return; }
        stream_ = watcher->result();
        if (stream_.dliaPoints.isEmpty()) {
            const auto run = model_->record(cycles_->currentIndex().row()).rawWave.value("run").toString();
            status_->setText(QString(english_ ? "Waveform missing or verification failed · %1.waves"
                                              : "找不到波形附件或周期校验失败 · %1.waves").arg(run));
            locate_->show();
            component_->hide();
            return;
        }
        {
            const QSignalBlocker block(component_);
            component_->clear();
            for (int i = 0; i < 6; ++i) {
                if (i < 2 ? stream_.format != 1 : stream_.format != 0)
                    component_->addItem(components[i].name, i);
            }
            component_->setCurrentIndex(std::max(0, component_->findText(preferredComponent_)));
        }
        component_->show();
        component_->setEnabled(true);
        displayComponent();
    });
    watcher->setFuture(QtConcurrent::run(readCycle, directories_, record));
}

void CalibrationViewerPage::displayComponent()
{
    if (stream_.dliaPoints.isEmpty() || component_->currentIndex() < 0) return;
    preferredComponent_ = component_->currentText();
    const auto word = components[component_->currentData().toInt()].word;
    QVector<float> samples(stream_.totalPoints, std::numeric_limits<float>::quiet_NaN());
    qsizetype stored = 0;
    qint32 minimum = std::numeric_limits<qint32>::max(), maximum = std::numeric_limits<qint32>::min();
    const auto copy = [&](quint32 start, quint32 count) {
        for (quint32 i = 0; i < count; ++i) {
            const auto value = stream_.dliaPoints.at(stored++).*word;
            samples[start + i] = float(value);
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
    };
    if (stream_.fragmentFirstPoints.isEmpty()) copy(0, stream_.totalPoints);
    else for (qsizetype i = 0; i < stream_.fragmentFirstPoints.size(); ++i)
        copy(stream_.fragmentFirstPoints[i], stream_.fragmentPointCounts[i]);
    plot_->setSamples(samples);
    plot_->show();
    status_->setText(QString(english_ ? "Cycle %1 · %2 · %3/%4 points · range %5 … %6"
                                      : "周期 %1 · %2 · %3/%4 点 · 范围 %5 … %6")
        .arg(stream_.cycleId).arg(preferredComponent_).arg(stored).arg(stream_.totalPoints).arg(minimum).arg(maximum));
}
}
