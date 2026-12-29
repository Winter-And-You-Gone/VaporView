#include "CalibrationViewerControls.h"
#include "SessionViewerWidgets.h"
#include "ground/calibration/CalibrationFile.h"
#include "shared/WaterCalibrationUnits.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/session/CalibrationWaves.h"
#include "shared/theme/SingleLevelPopupComboBox.h"

#include <QUuid>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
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

CalibrationViewerControls::CalibrationViewerControls(QString filename, CalibrationProject project, SessionWaveformWidget* waves, SessionDeviceDataWidget* table, QWidget *parent)
    : QWidget(parent), project_(std::move(project)), filename_(filename), waves_(waves), table_(table)
{
    const QDir dir = QFileInfo(filename).absoluteDir();
    directories_ = {dir.filePath("evidence"), dir.absolutePath(), QDir(CalibrationFileStore().directory()).filePath("evidence")};
    const auto lastDirectory = QSettings("VaporViewImprove", "SessionViewer").value("calibration_evidence_directory").toString();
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

    status_ = new QLabel(this);
    status_->setObjectName("calibrationViewerCycleStatus");
    status_->setWordWrap(true);
    locate_ = new QPushButton(this);
    controls->addWidget(locate_);
    controls->addWidget(status_, 1);
    connect(stage_, &QComboBox::currentIndexChanged, this, &CalibrationViewerControls::selectStage);
    connect(wave_, &QComboBox::currentIndexChanged, this, &CalibrationViewerControls::selectStage);
    connect(component_, &QComboBox::currentIndexChanged, this, &CalibrationViewerControls::displayComponent);
    connect(table_, &SessionDeviceDataWidget::rowSelected, this, &CalibrationViewerControls::selectRow);
    auto navigate = [this](int frame) { selectRow(frame - 1); };
    connect(waves_, &SessionWaveformWidget::frameSliderChanged,this,navigate);
    previewTimer_.setSingleShot(true);
    previewTimer_.setInterval(90);
    connect(&previewTimer_, &QTimer::timeout, this, &CalibrationViewerControls::selectCycle);
    connect(waves_, &SessionWaveformWidget::frameSliderMoved, this, [this](int frame) { navigateRow(frame - 1, true); });
    connect(waves_, &SessionWaveformWidget::frameSpinChanged,this,navigate);
    connect(locate_, &QPushButton::clicked, this, [this] {
        const auto dir = QFileDialog::getExistingDirectory(this, locate_->text(), directories_.first());
        if (!dir.isEmpty()) setEvidenceDirectory(dir);
    });
}

void CalibrationViewerControls::setEvidenceDirectory(const QString& directory)
{
    directories_.removeAll(directory);
    directories_.prepend(directory);
    indices_.clear();
    QSettings settings("VaporViewImprove", "SessionViewer");
    setPersistentSetting(settings, QStringLiteral("calibration_evidence_directory"), directory);
    selectCycle();
}

void CalibrationViewerControls::setEnglish(bool english)
{
    english_ = english;
    const int previousStage = stage_->currentIndex(), previousWave = wave_->currentIndex();
    const int previousRow = row_;
    const QSignalBlocker stageBlock(stage_), waveBlock(wave_);
    stage_->clear();
    wave_->clear();
    for (int i = 0; i < project_.stages.size(); ++i)
        stage_->addItem(QString(english ? "Stage %1 · %2 %3" : "阶段 %1 · 标气 %2 %3")
            .arg(i + 1).arg(project_.stages[i].concentration).arg(project_.stageUnit()));
    if (project_.wavelengths().contains(1368))
        wave_->addItem(WaterCalibrationUnits::opticalChannel(0, english), 1368);
    stage_->setVisible(stage_->count() > 0);
    stage_->setCurrentIndex(std::max(previousStage, 0));
    wave_->setCurrentIndex(std::max(previousWave, 0));
    locate_->setText(english ? "Locate waveform folder…" : "定位波形目录…");
    selectStage();
    if (previousRow > 0) selectRow(previousRow);
}

void CalibrationViewerControls::selectStage()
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
    const auto *current = stage >= 0 ? &project_.stages.at(stage) : nullptr;
    rows_ = current && wave == 1368 ? current->samples.value(wave) : QVector<PeakRecord>{};
    rows_.removeIf([](const PeakRecord& row) { return row.feature.channel != 0x30; });
    QVector<float> peaks;
    QVector<quint64> times;
    QVector<double> temperatures, humidity, pressures;
    QVector<QStringList> cells;
    auto number = [](double n){return std::isfinite(n) ? QString::number(n,'g',9) : QStringLiteral("—");};
    cycleIds_.clear();
    for (const auto& record : rows_) {
        cycleIds_.append(record.feature.cycleId);
        const auto& f = record.feature;
        peaks << f.peak;
        times << f.hostTimeUs;
        double t = record.environment.temperatureC, h = NAN, p = record.environment.pressureHpa;
        const auto readings = record.sensorReadings();
        for (const auto& sensor : readings) {
            const auto values = sensor.toObject();
            if (!std::isfinite(t)) t = values["temperature_c"].toDouble(NAN);
            h = values["humidity_rh"].toDouble(values["humidity_pct"].toDouble(values["humidity_percent"].toDouble(h)));
            if (!std::isfinite(p)) p = values["pressure_hpa"].toDouble(values["pressure_pa"].toDouble(NAN)/100.);
        }
        temperatures << t; humidity << h; pressures << p;
        const QString review = !f.invalidReason().isEmpty() ? (english_ ? "Invalid" : "质量无效") :
            current->isExcluded(f.id) ? (english_ ? "Excluded" : "人工排除") : (english_ ? "Valid" : "有效");
        cells.append({QString::number(f.cycleId), QDateTime::fromMSecsSinceEpoch(f.hostTimeUs / 1000,Qt::UTC)
            .toString(Qt::ISODateWithMs), number(f.peak),review,number(t),number(h),number(p)});
    }
    const QStringList headers = english_ ? QStringList{"Cycle ID","Time (UTC)","Peak R","Review","Temperature (°C)","Humidity (%RH)","Pressure (hPa)"} :
        QStringList{"周期编号","采集时间 (UTC)","峰值 R","审核状态","温度 (°C)","湿度 (%RH)","气压 (hPa)"};
    table_->setRows(headers,std::move(cells),true);
    table_->setInfoText(english_ ? "Acquired cycles" : "周期明细");
    waves_->configureFrames(rows_.size());
    waves_->setPeakValues(peaks,times);
    waves_->setEnvironmentSeries(temperatures,humidity,pressures,times);
    row_ = -1;
    if (rows_.isEmpty()) selectCycle(); else selectRow(0);
}

void CalibrationViewerControls::selectRow(int row)
{
    navigateRow(row, false);
}

void CalibrationViewerControls::navigateRow(int row, bool preview)
{
    if (row < 0 || row >= rows_.size() || (row == row_ && !previewTimer_.isActive())) return;
    row_ = row;
    table_->selectRowSilently(row);
    waves_->setFrameValueSilently(row + 1);
    waves_->setFrameTimestamp(rows_[row].feature.hostTimeUs);
    waves_->setCurrentPeakFrame(row);
    waves_->setEnvironmentCurrentIndex(row,english_);
    waves_->setFrameInfoText(QString(english_ ? "Cycle %1" : "周期 %1").arg(rows_[row].feature.cycleId));
    if (preview && !usingSky_) {
        ++request_;
        pendingLocalRead_ = false;
        previewTimer_.start();
    } else selectCycle();
}

void CalibrationViewerControls::selectCycle()
{
    previewTimer_.stop();
    const auto request = ++request_;
    usingSky_ = false;
    pendingLocalRead_ = false;
    if (row_ < 0) {
        component_->hide();
        locate_->hide();
        waves_->setCalibrationSamples("H1",{},"H2",{},{},false,false,english_);
        status_->setText(english_ ? "No acquired cycles." : "没有采集周期。");
        return;
    }
    const auto record = rows_.at(row_);
    const auto& stage = project_.stages.at(stage_->currentIndex());
    const auto run = record.rawWave["run"].toString(stage.evidenceRuns.size() == 1 ? stage.evidenceRuns.first().toString() : QString());
    QString path;
    for (const auto& dir : directories_) {
        for (const auto suffix : {".waves",".adc.dat"}) {
            const auto candidate = QDir(dir).filePath(run + suffix);
            if (!QUuid(run).isNull() && QFileInfo(candidate).isFile()) {path = candidate; break;}
        }
        if (!path.isEmpty()) break;
    }
    if (filename_.endsWith(".waves") || filename_.endsWith(".adc.dat")) path = filename_;
    if ((preferSky || path.isEmpty()) && requestSkyCycle && !QUuid(run).isNull() &&
        requestSkyCycle(run, record.feature.cycleId,row_)) {
        usingSky_ = true;
        status_->setText(QString(english_ ? "Sky waveform · Cycle %1" : "天空端波形 · 周期 %1").arg(record.feature.cycleId));
        locate_->setVisible(path.isEmpty());
        return;
    }
    status_->setText(english_ ? "Reading waveform…" : "正在读取原始波形…");
    if (reading_) {
        pendingLocalRead_ = true;
        return;
    }
    reading_ = true;
    using Archive = VaporView::Session::CalibrationWaves;
    struct Result { Archive::Index index; Stream stream; QVector<double> adc; };
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher,&QFutureWatcher<Result>::finished,this,[this,watcher,request,path,record,run] {
        reading_ = false;
        auto result = watcher->result();
        watcher->deleteLater();
        if (result.index.valid) indices_.insert(path,result.index);
        if (request != request_) {
            if (pendingLocalRead_) selectCycle();
            return;
        }
        adc_ = std::move(result.adc);
        stream_ = std::move(result.stream);
        hasAdc_ = !result.index.adc.isEmpty();
        if (stream_.dliaPoints.isEmpty()) {
            component_->hide();
            const bool missing = !record.rawWave.isEmpty();
            status_->setText(missing ? QString(english_ ? "Waveform missing or verification failed · %1.waves" :
                "找不到波形附件或周期校验失败 · %1.waves").arg(run) :
                english_ ? "Only the peak or ADC was saved for this cycle." : "本周期没有 DLIA 波形。");
            locate_->setVisible(missing || path.isEmpty());
            waves_->setCalibrationSamples("H1",{},"H2",{},adc_,hasAdc_,missing || !result.index.dlia.isEmpty(),english_);
            return;
        }
        {
            const QSignalBlocker block(component_);
            component_->clear();
            if (stream_.format != 1) component_->addItem("H1 & H2",0);
            if (stream_.format != 0) { component_->addItem("I1 & Q1",1); component_->addItem("I2 & Q2",2); }
            component_->setCurrentIndex(std::max(0,component_->findText(preferredComponent_)));
        }
        locate_->hide();
        component_->show();
        displayComponent();
    });
    const auto dirs = directories_;
    const bool bare = filename_.endsWith(".waves") || filename_.endsWith(".adc.dat");
    watcher->setFuture(QtConcurrent::run([record, path, dirs, cached = indices_.value(path), bare] {
        Result result;
        result.index = cached.valid ? cached : Archive::scan(path);
        const auto& f = record.feature;
        if (const auto *frame = result.index.lookup(f.channel - 0x10, f.cycleId))
            Archive::readAdc(*frame,result.adc);
        if (!record.rawWave.isEmpty()) result.stream = readCycle(dirs,record);
        else if (bare) {
            const auto *frame = result.index.lookup(f.channel,f.cycleId);
            if (frame && (!Archive::readDlia(*frame,result.stream) || !validSpans(result.stream))) result.stream = {};
        }
        return result;
    }));
}

void CalibrationViewerControls::displayComponent()
{
    if (stream_.dliaPoints.isEmpty()) return;
    preferredComponent_ = component_->currentText();
    const int pair = component_->currentData().toInt();
    const auto& first = components[pair == 0 ? 1 : pair * 2];
    const auto& second = components[pair == 0 ? 0 : pair * 2 + 1];
    QVector<double> a(stream_.totalPoints,NAN), b(stream_.totalPoints,NAN);
    qsizetype used = 0;
    auto copy = [&](int pos, int count) {
        for (int i = 0; i < count; ++i) {
            const auto& point = stream_.dliaPoints.at(used++);
            a[pos+i] = point.*first.word;
            b[pos+i] = point.*second.word;
        }
    };
    if (stream_.fragmentFirstPoints.isEmpty()) copy(0,stream_.totalPoints);
    else for (int i = 0; i < stream_.fragmentFirstPoints.size(); ++i) copy(stream_.fragmentFirstPoints[i],stream_.fragmentPointCounts[i]);
    waves_->setCalibrationSamples(first.name,a,second.name,b,adc_,hasAdc_,true,english_);
    double low = NAN, high = NAN;
    for (double v : b) { low = std::fmin(low,v); high = std::fmax(high,v); }
    status_->setText(QString(english_ ? "Cycle %1 · %2 · %3/%4 points · range %5 … %6" :
        "周期 %1 · %2 · %3/%4 点 · 范围 %5 … %6").arg(stream_.cycleId).arg(preferredComponent_).arg(used)
        .arg(stream_.totalPoints).arg(low).arg(high));
}
}
