#include "ground/calibration/CalibrationService.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "LogContext.h"
#include "shared/diagnostics/UiStallTracer.h"
#include "shared/theme/SingleLevelPopupComboBox.h"

#include <QFormLayout>
#include <QFutureWatcher>
#include <QPointer>
#include <QtConcurrentRun>
#include <QProgressBar>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
constexpr auto kRecordingCalibrationDialog = "recordingCalibrationDialog";
using CalibrationService = VaporView::Ground::Calibration::CalibrationService;

using VaporView::Session::RecordingSelection;

RecordingSelection recordingPreference()
{
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    const auto json = QJsonDocument::fromJson(settings.value("recording_selection").toByteArray());
    const auto selection = RecordingSelection::fromJson(json.object());
    return selection.any() ? selection : RecordingSelection{};
}

void saveRecordingPreference(const RecordingSelection& selection)
{
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    settings.setValue("recording_selection", QJsonDocument(selection.toJson()).toJson(QJsonDocument::Compact));
}

class RecordingSelectionPanel final : public QWidget
{
public:
    RecordingSelectionPanel(QWidget *parent, bool english, const RecordingSelection& initial)
        : QWidget(parent)
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *header = new QHBoxLayout;
        layout->addLayout(header);
        header->addWidget(new QLabel(english ? QStringLiteral("Recording content") : QStringLiteral("记录内容"), this));
        header->addStretch();
        auto addButton = [&](const QString& text, bool checked) {
            auto *button = new QPushButton(text, this);
            button->setObjectName(checked ? "recordingSelectAll" : "recordingClearAll");
            button->setAutoDefault(false);
            header->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, checked] {
                for (auto *box : boxes_) box->setChecked(checked);
            });
        };
        addButton(english ? QStringLiteral("Select all") : QStringLiteral("全选"), true);
        addButton(english ? QStringLiteral("Clear") : QStringLiteral("清空"), false);

        auto *scroll = new QScrollArea(this);
        scroll->setObjectName("recordingSelectionScroll");
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidgetResizable(true);
        auto *body = new QWidget;
        auto *grid = new QGridLayout(body);
        grid->setVerticalSpacing(4);
        int row = 0, column = 0;
        auto group = [&](const QString& title) {
            if (column) ++row;
            column = 0;
            auto *label = new QLabel(title, body);
            auto font = label->font();
            font.setBold(true);
            label->setFont(font);
            grid->addWidget(label, row++, 0, 1, 2);
        };
        const auto values = initial.toJson();
        auto add = [&](const QString& key, const QString& text) {
            auto *box = new QCheckBox(text, body);
            box->setObjectName(QStringLiteral("recordingSelection_") + key);
            box->setChecked(values.value(key).toBool());
            boxes_.insert(key, box);
            grid->addWidget(box, row, column);
            if (++column == 2) { ++row; column = 0; }
        };
        group("FPGA");
        add("adc0", english ? "1368 nm raw ADC waveform" : "1368 nm ADC 原始波形");
        add("adc1", english ? "816 nm raw ADC waveform" : "816 nm ADC 原始波形");
        add("harmonics0", "1368 nm H1/H2");
        add("harmonics1", "816 nm H1/H2");
        add("features0", english ? "1368 nm normalized peak" : "1368 nm 归一化峰值");
        add("features1", english ? "816 nm normalized peak" : "816 nm 归一化峰值");
        add("concentration", english ? "Calibrated concentration" : "定标浓度结果");
        add("fpgaSnapshots", english ? "FPGA snapshots" : "FPGA 快照");
        group(english ? "Direct TCP" : "直连 TCP");
        add("tcpWave", english ? "Waveforms" : "波形");
        add("tcpPeaks", english ? "Peaks" : "峰值");
        group(english ? "Sensors and navigation" : "传感器与导航");
        add("sensors", english ? "Sensor summary" : "传感器汇总");
        add("navigationStatus", english ? "Navigation status" : "导航状态");
        add("observations", english ? "Raw GNSS observations" : "卫星原始观测");
        group(english ? "Temperature control status" : "温控状态");
        add("laserStatus", english ? "TEC103 controller" : "TEC103 温控");
        add("ai8Status", english ? "AI-8 (Sky only)" : "AI-8（天空端）");
        group(english ? "Raw device frames" : "设备原始帧");
        add("rawEpsilon", "EPSILON");
        add("rawPtb", "PTB210");
        add("rawHc2a", "HC2A");
        add("rawLidar", english ? "SDFM300 rangefinder" : "SDFM300 测距仪");
        add("rawLaser", "TEC103");
        add("rawAi8", "AI-8");
        group(english ? "Diagnostics" : "诊断");
        add("logs", english ? "Logs" : "日志");
        grid->setRowStretch(row + 1, 1);
        scroll->setWidget(body);
        scroll->viewport()->setAutoFillBackground(false);
        body->setAutoFillBackground(false);
        layout->addWidget(scroll, 1);
        auto *note = new QLabel(english
            ? QStringLiteral("Select at least one item and a calibration file. Calibration snapshots, session information and error logs are always saved.")
            : QStringLiteral("至少选择一项。定标文件为必选项，定标快照、会话信息和错误日志始终保存。"), this);
        note->setWordWrap(true);
        layout->addWidget(note);
    }

    RecordingSelection selection() const
    {
        QJsonObject values;
        for (auto it = boxes_.cbegin(); it != boxes_.cend(); ++it)
            values.insert(it.key(), it.value()->isChecked());
        return RecordingSelection::fromJson(values);
    }

    void validateWith(const std::function<void()>& update)
    {
        for (auto *box : boxes_) connect(box, &QCheckBox::toggled, this, update);
        update();
    }

private:
    QMap<QString, QCheckBox*> boxes_;
};

// Once the user confirms, commit the selection and wait for its result before
// dismissing the dialog. No Session lock is taken until the start callback runs.
class RecordingCalibrationDialog final : public QDialog
{
public:
    using QDialog::QDialog;
    void reject() override
    {
        if (!applying) QDialog::reject();
    }
    bool applying = false;
    QString startError;
    QMap<int, QComboBox*> selectors;
};

RecordingCalibrationDialog *activeRecordingConfirmation(const QWidget *window)
{
    for (auto *dialog : window->findChildren<QDialog*>(QString::fromLatin1(kRecordingCalibrationDialog)))
        if (dialog->isVisible()) return static_cast<RecordingCalibrationDialog*>(dialog);
    return nullptr;
}

QDialog *showRecordingCalibrationDialog(QWidget *parent,
                                         const std::shared_ptr<CalibrationService>& service,
                                         bool english, bool dark, std::function<QString(const RecordingSelection&)> start)
{
    auto *dialog = new RecordingCalibrationDialog(parent);
    dialog->setObjectName(QString::fromLatin1(kRecordingCalibrationDialog));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(english ? QStringLiteral("Recording content and calibration")
                                   : QStringLiteral("记录内容与定标文件"));
    dialog->setMinimumWidth(420);
    // The custom title bar reparents top-level items. Keep the form and stretch inside one widget.
    auto *outer = new QVBoxLayout(dialog);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *body = new QWidget(dialog);
    outer->addWidget(body);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto makeLabel = [body, layout](const QString& text = QString()) {
        auto *label = new QLabel(text, body);
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        layout->addWidget(label);
        return label;
    };
    auto *form = new QFormLayout;
    layout->addLayout(form);
    for (int wave : {1368, 816}) {
        const QString label = wave == 1368
            ? (english ? QStringLiteral("CH0 · 1368 nm in situ") : QStringLiteral("CH0 · 1368 nm 原位"))
            : (english ? QStringLiteral("CH1 · 816 nm remote") : QStringLiteral("CH1 · 816 nm 遥测"));
        auto *combo = new VaporView::SingleLevelPopupComboBox(body);
        combo->setObjectName(QStringLiteral("recordingCalibrationFile%1").arg(wave));
        combo->setAccessibleName(label);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(24);
        combo->addItem(english ? QStringLiteral("Not selected") : QStringLiteral("未选用"));
        combo->setEnabled(false);
        form->addRow(label, combo);
        dialog->selectors.insert(wave, combo);
    }
    auto *panel = new RecordingSelectionPanel(body, english, recordingPreference());
    layout->addWidget(panel, 1);
    auto *status = makeLabel();
    status->setObjectName(QStringLiteral("recordingCalibrationStatus"));
    status->setStyleSheet(QStringLiteral("color: %1;").arg(appThemeColorName(AppThemeColor::Warning, dark)));
    status->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, body);
    auto *confirm = buttons->button(QDialogButtonBox::Ok);
    auto *cancel = buttons->button(QDialogButtonBox::Cancel);
    confirm->setObjectName(QStringLiteral("recordingCalibrationConfirm"));
    confirm->setText(english ? QStringLiteral("Confirm and start") : QStringLiteral("确认并开始记录"));
    cancel->setObjectName(QStringLiteral("recordingCalibrationCancel"));
    cancel->setText(english ? QStringLiteral("Cancel") : QStringLiteral("取消"));
    cancel->setAutoDefault(false);
    layout->addWidget(buttons);

    using VaporView::Ground::Calibration::RecordingCalibrationFile;
    constexpr int shaRole = Qt::UserRole + 1;
    constexpr int dualRole = Qt::UserRole + 2;
    confirm->setEnabled(false);
    status->setText(english ? QStringLiteral("Loading calibration files…") : QStringLiteral("正在读取定标文件…"));
    status->show();
    const auto shown = service->view();
    auto *watcher = new QFutureWatcher<QList<RecordingCalibrationFile>>(dialog);
    QObject::connect(watcher, &QFutureWatcherBase::finished, dialog, [=] {
        const auto options = watcher->result();
        watcher->deleteLater();
        bool missing = false;
        for (int wave : {1368, 816}) {
            auto *combo = dialog->selectors[wave];
            const auto& current = shown.fileFor(wave);
            for (const auto& option : options) {
                if (option.wavelengthNm && option.wavelengthNm != wave) continue;
                const bool dual = !option.wavelengthNm;
                QString label = QFileInfo(option.filename).fileName();
                if (dual) label += english ? QStringLiteral(" (both channels)") : QStringLiteral("（双波长）");
                combo->addItem(label, option.filename);
                const int index = combo->count() - 1;
                combo->setItemData(index, option.sha256, shaRole);
                combo->setItemData(index, dual, dualRole);
                if (current.filename == option.filename && current.sha256 == option.sha256)
                    combo->setCurrentIndex(index);
            }
            missing |= current.valid && current.project.wavelengths().contains(wave) && combo->currentIndex() == 0;
            combo->setEnabled(true);
        }
        status->setText(missing
            ? (english ? QStringLiteral("A previously selected file is missing or has changed. Review the selection.")
                       : QStringLiteral("原选用文件已变化或缺失，请核对后重新选用。"))
            : (english ? QStringLiteral("No compatible calibration files in the library.")
                       : QStringLiteral("文件库中没有可用的定标文件。")));
        status->setVisible(missing || options.isEmpty());
        auto updateConfirm = [=] {
            confirm->setEnabled(panel->selection().any() &&
                (dialog->selectors[1368]->currentIndex() > 0 || dialog->selectors[816]->currentIndex() > 0));
        };
        panel->validateWith(updateConfirm);
        for (int wave : {1368, 816}) {
            auto *combo = dialog->selectors[wave];
            auto *other = dialog->selectors[wave == 1368 ? 816 : 1368];
            QObject::connect(combo, &QComboBox::currentIndexChanged, dialog, [=] {
                const QSignalBlocker block(other);
                if (combo->currentData(dualRole).toBool())
                    other->setCurrentIndex(other->findData(combo->currentData()));
                else if (other->currentData(dualRole).toBool())
                    other->setCurrentIndex(0);
                status->hide();
                updateConfirm();
            });
        }
    });
    watcher->setFuture(QtConcurrent::run(&CalibrationService::recordingFiles, shown.files));
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (dialog->applying) return;
        QMap<int, RecordingCalibrationFile> choices;
        for (auto it = dialog->selectors.cbegin(); it != dialog->selectors.cend(); ++it) {
            auto *combo = it.value();
            if (combo->currentIndex() > 0)
                choices.insert(it.key(), {combo->currentData().toString(), combo->currentData(shaRole).toString()});
        }
        const auto selection = panel->selection();
        if (choices.isEmpty() || !selection.any()) return;
        panel->setEnabled(false);
        dialog->applying = true;
        confirm->setEnabled(false);
        cancel->setEnabled(false);
        for (auto *combo : dialog->selectors) combo->setEnabled(false);
        status->setText(english ? QStringLiteral("Checking calibration files…") : QStringLiteral("正在校验定标文件…"));
        status->show();
        service->selectRecordingFiles(choices, [context = service.get(), guard = QPointer<RecordingCalibrationDialog>(dialog),
                                               confirm, cancel, status, start, panel, selection](const QString& error) {
            QMetaObject::invokeMethod(context, [=] {
                if (!guard) return;
                const QString failure = error.isEmpty() ? start(selection) : error;
                if (!guard) return;
                guard->applying = false;
                if (failure.isEmpty()) {
                    saveRecordingPreference(selection);
                    guard->accept();
                    return;
                }
                panel->setEnabled(true);
                confirm->setEnabled(true);
                cancel->setEnabled(true);
                for (auto *combo : guard->selectors) combo->setEnabled(true);
                status->setText(failure);
            }, Qt::QueuedConnection);
        });
    });
    VaporView::installCustomTitleBar(dialog, false);
    dialog->resize(QSize(english ? 620 : 530, 610).boundedTo(parent->screen()->availableGeometry().size() * 0.9));
    dialog->open();
    return dialog;
}

bool prepareRemoteCalibration(const std::shared_ptr<VaporView::Ground::Calibration::CalibrationService>& service,
                              bool resuming, const RecordingSelection& selection, QByteArray& payload, QString *error)
{
    // SkyCore owns the paused session and its snapshot, even after a Ground restart.
    if (resuming) return true;
    QJsonObject snapshot;
    if(!service->prepare(snapshot,error))return false;
    snapshot.remove("companion_document");
    snapshot.remove("companion_filename");
    snapshot.remove("vcal_document"); // The complete numerical snapshot fits a bounded command; raw task data stays in .vcal.
    // Legacy Sky must not mistake a filtered request for an ordinary full recording.
    const QJsonObject request = selection.all() ? snapshot : QJsonObject{
        {"recording_selection", selection.toJson()}, {"calibration", snapshot}};
    payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
    return true;
}

void publishPendingUiLogDropNotice(quint64 dropped)
{
    if (dropped == 0)
    {
        return;
    }

    VaporView::LogService::withCurrentInstance([dropped](VaporView::LogService& logService) {
        logService.publish(VaporView::LogLevel::Info,
                           QStringLiteral("Ground"),
                           QStringLiteral("ui.log"),
                           QStringLiteral("桌面日志 UI 队列已满，已丢弃部分待显示记录。"),
                           {{QStringLiteral("event"), QStringLiteral("ui_log_pending_queue_dropped")},
                            {QStringLiteral("ui_visibility"), QStringLiteral("hidden")},
                            {QStringLiteral("dropped_count"), static_cast<qulonglong>(dropped)},
                            {QStringLiteral("pending_limit"), kMaxPendingUiLogRecords}});
    });
}

}  // namespace

void MainWindow::publishGroundLog(VaporView::LogLevel level,
                                  const QString& category,
                                  const QString& event,
                                  const QString& message,
                                  QVariantMap fields, const char *file, const char *function, int line)
{
    bool hasProgressCurrent = false;
    bool hasProgressTotal = false;
    const int progressCurrent = fields.value(QStringLiteral("epsilon_progress_current"))
        .toInt(&hasProgressCurrent);
    const int progressTotal = fields.value(QStringLiteral("epsilon_progress_total"))
        .toInt(&hasProgressTotal);
    if (hasProgressCurrent && hasProgressTotal && progressTotal > 0)
    {
        setEpsilonReconfigureProgress(
            progressCurrent,
            progressTotal,
            fields.value(QStringLiteral("epsilon_progress_stage")).toString());
    }

    fields.insert(QStringLiteral("event"), event);
    fields.insert(QStringLiteral("ui_visible"), true);
    if (!fields.contains(QStringLiteral("ui_visibility")))
    {
        fields.insert(QStringLiteral("ui_visibility"),
                      level >= VaporView::LogLevel::Warning ? QStringLiteral("attention")
                                                            : QStringLiteral("details"));
    }

    VaporView::LogRecord record;
    record.level = level;
    record.source = QStringLiteral("Ground");
    record.category = category;
    record.message = message;
    if (const auto *context = VaporView::currentLogContext())
    {
        record.correlation_id = context->correlationId;
        record.session_id = context->sessionId;
    }
    else if (category.startsWith(QStringLiteral("session.")) &&
             !isRemoteSkyMode() && state_->recording_service_)
        record.session_id = VaporView::Ground::Session::recordingSessionIdForLog(
            state_->recording_service_->status(), event,
            fields.value(QStringLiteral("session_directory")).toString());
    record.fields = std::move(fields);
    VaporView::LogService::addCallLocation(record, file, function, line);

    const bool published = VaporView::LogService::withCurrentInstance([&](VaporView::LogService& logService) {
        logService.publish(record);
    });
    if (!published)
    {
        enqueueUiLogRecord(record);
    }
    state_->has_inline_progress_log_ = false;
}

void MainWindow::startEpsilonReconfigureProgress(int totalSteps)
{
    if (!state_->epsilon_reconfigure_progress_row_ ||
        !state_->epsilon_reconfigure_progress_label_ ||
        !state_->epsilon_reconfigure_progress_bar_)
    {
        return;
    }

    state_->epsilon_reconfigure_progress_visible_ = true;
    state_->epsilon_reconfigure_progress_current_ = 0;
    state_->epsilon_reconfigure_progress_total_ = std::max(1, totalSteps);
    state_->epsilon_reconfigure_progress_stage_.clear();
    state_->epsilon_reconfigure_progress_elapsed_.start();
    state_->epsilon_reconfigure_progress_bar_->setRange(0, 100);
    state_->epsilon_reconfigure_progress_bar_->setValue(0);
    state_->epsilon_reconfigure_progress_row_->setVisible(true);
    updateEpsilonReconfigureProgress();
    if (state_->epsilon_reconfigure_progress_timer_)
    {
        state_->epsilon_reconfigure_progress_timer_->start();
    }
}

void MainWindow::setEpsilonReconfigureProgress(int currentStep,
                                                int totalSteps,
                                                const QString& stage)
{
    if (!state_->epsilon_reconfigure_progress_visible_ ||
        !state_->epsilon_reconfigure_progress_bar_)
    {
        return;
    }

    state_->epsilon_reconfigure_progress_total_ = std::max(1, totalSteps);
    state_->epsilon_reconfigure_progress_current_ =
        std::clamp(currentStep, 0, state_->epsilon_reconfigure_progress_total_);
    if (!stage.isEmpty())
    {
        state_->epsilon_reconfigure_progress_stage_ = stage;
    }
    const int percentage = static_cast<int>(std::lround(
        100.0 * state_->epsilon_reconfigure_progress_current_ /
        state_->epsilon_reconfigure_progress_total_));
    state_->epsilon_reconfigure_progress_bar_->setRange(0, 100);
    state_->epsilon_reconfigure_progress_bar_->setValue(std::clamp(percentage, 0, 100));
    updateEpsilonReconfigureProgress();
}

void MainWindow::updateEpsilonReconfigureProgress()
{
    if (!state_->epsilon_reconfigure_progress_visible_ ||
        !state_->epsilon_reconfigure_progress_label_)
    {
        return;
    }

    const qint64 elapsedMs = state_->epsilon_reconfigure_progress_elapsed_.isValid()
        ? state_->epsilon_reconfigure_progress_elapsed_.elapsed()
        : 0;
    const qint64 elapsedSeconds = elapsedMs / 1000;
    const QString elapsedText = QStringLiteral("%1:%2")
        .arg(elapsedSeconds / 60, 2, 10, QLatin1Char('0'))
        .arg(elapsedSeconds % 60, 2, 10, QLatin1Char('0'));
    const int percentage = state_->epsilon_reconfigure_progress_total_ > 0
        ? static_cast<int>(std::lround(
            100.0 * state_->epsilon_reconfigure_progress_current_ /
            state_->epsilon_reconfigure_progress_total_))
        : 0;
    const QString stage = state_->epsilon_reconfigure_progress_stage_;
    state_->epsilon_reconfigure_progress_label_->setText(
        state_->is_english_
            ? (stage.isEmpty()
                ? QStringLiteral("Configuring EPSILON output (%1%, elapsed %2)")
                      .arg(percentage).arg(elapsedText)
                : QStringLiteral("Configuring EPSILON output (%1%, %2, elapsed %3)")
                      .arg(percentage).arg(stage).arg(elapsedText))
            : (stage.isEmpty()
                ? QStringLiteral("正在重配 EPSILON 输出（%1%，已用时 %2）")
                      .arg(percentage).arg(elapsedText)
                : QStringLiteral("正在重配 EPSILON 输出（%1%，%2，已用时 %3）")
                      .arg(percentage).arg(stage).arg(elapsedText)));
}

void MainWindow::stopEpsilonReconfigureProgress()
{
    state_->epsilon_reconfigure_progress_visible_ = false;
    if (state_->epsilon_reconfigure_progress_timer_)
    {
        state_->epsilon_reconfigure_progress_timer_->stop();
    }
    if (state_->epsilon_reconfigure_progress_row_)
    {
        state_->epsilon_reconfigure_progress_row_->setVisible(false);
    }
    if (state_->epsilon_reconfigure_progress_bar_)
    {
        state_->epsilon_reconfigure_progress_bar_->setRange(0, 100);
        state_->epsilon_reconfigure_progress_bar_->setValue(0);
    }
    state_->epsilon_reconfigure_progress_current_ = 0;
    state_->epsilon_reconfigure_progress_total_ = 100;
    state_->epsilon_reconfigure_progress_stage_.clear();
}

void MainWindow::publishTemperatureCommandLog(VaporView::LogLevel level,
                                              const QString& event,
                                              const QString& message,
                                              QVariantMap fields, const char *file, const char *function, int line)
{
    fields.insert(QStringLiteral("device"), fields.value(QStringLiteral("device"), QStringLiteral("TEC103")));
    fields.insert(QStringLiteral("device_id"),
                  fields.value(QStringLiteral("device_id"), QStringLiteral("temperature_controller")));
    publishGroundLog(level,
                     QStringLiteral("device.temperature.command"),
                     event,
                     message,
                     std::move(fields), file, function, line);
}

void MainWindow::enqueueUiLogRecord(const VaporView::LogRecord& record)
{
    if (record.category == QStringLiteral("ui.progress") ||
        VaporView::Ground::Main::uiLogEvent(record) == QStringLiteral("ui_log_pending_queue_dropped"))
    {
        return;
    }
    if (state_->pending_ui_log_records_.size() >= kMaxPendingUiLogRecords)
    {
        const int dropRow = VaporView::Ground::Main::uiLogPendingDropRow(
            state_->pending_ui_log_records_, record);
        ++state_->pending_ui_log_records_dropped_;
        if (dropRow < 0)
        {
            return;
        }
        state_->pending_ui_log_records_.removeAt(dropRow);
    }
    state_->pending_ui_log_records_.append(record);
    if (state_->log_flush_timer_)
    {
        if (!state_->log_flush_timer_->isActive())
        {
            state_->log_flush_timer_->start();
        }
        return;
    }
    flushPendingUiLogRecords();
}

void MainWindow::flushPendingUiLogRecords()
{
    if (state_->pending_ui_log_records_.isEmpty() || !state_->log_model_)
    {
        return;
    }

    if (state_->log_flush_timer_)
    {
        state_->log_flush_timer_->stop();
    }

    const bool wasNearBottom = isLogViewNearBottom();
    const bool shouldFollow = state_->log_auto_follow_enabled_ && wasNearBottom;
    const quint64 droppedPendingRecords = std::exchange(state_->pending_ui_log_records_dropped_, 0ULL);
    QVector<VaporView::LogRecord> records;
    records.swap(state_->pending_ui_log_records_);
    publishPendingUiLogDropNotice(droppedPendingRecords);

    int visibleInCurrentView = 0;
    int warningCount = 0;
    int errorCount = 0;
    int statusCount = 0;
    for (const VaporView::LogRecord& record : records)
    {
        if (VaporView::Ground::Main::uiLogRecordVisibleInMode(record, state_->log_view_mode_))
        {
            ++visibleInCurrentView;
        }
        const auto decision = VaporView::Ground::Main::uiLogVisibilityForRecord(record);
        if (decision.explicitVisibility &&
            decision.visibility == VaporView::Ground::Main::LogUiVisibility::Hidden)
        {
            continue;
        }
        if (record.level >= VaporView::LogLevel::Error)
        {
            ++errorCount;
        }
        else if (record.level == VaporView::LogLevel::Warning)
        {
            ++warningCount;
        }
        else if (record.level == VaporView::LogLevel::Info &&
                 decision.visibility == VaporView::Ground::Main::LogUiVisibility::Attention)
        {
            ++statusCount;
        }
    }

    state_->log_model_->appendRecords(records);

    if (shouldFollow)
    {
        scheduleLogViewBottomFollow();
        clearLogUnreadState();
    }
    else if (visibleInCurrentView > 0)
    {
        state_->log_new_visible_count_ += visibleInCurrentView;
        state_->log_unread_warning_count_ += warningCount;
        state_->log_unread_error_count_ += errorCount;
        state_->log_unread_status_count_ += statusCount;
        updateLogUnreadUi();
    }
}

bool MainWindow::shouldShowLogRecord(const VaporView::LogRecord& record) const
{
    return VaporView::Ground::Main::uiLogRecordVisibleInMode(record, state_->log_view_mode_);
}

void MainWindow::renderLogView()
{
    if (!state_->log_filter_proxy_)
    {
        return;
    }

    state_->log_filter_proxy_->setViewMode(state_->log_view_mode_);
    state_->log_filter_proxy_->setSearchText(state_->log_search_edit_ ? state_->log_search_edit_->text() : QString());
    state_->has_inline_progress_log_ = false;
    if (state_->log_auto_follow_enabled_)
    {
        scheduleLogViewBottomFollow();
        clearLogUnreadState();
    }
    updateLogFilterAction();
    updateLogUnreadUi();
}

void MainWindow::setLogViewMode(VaporView::Ground::Main::LogUiViewMode mode)
{
    if (state_->log_view_mode_ == mode)
    {
        renderLogView();
        return;
    }
    state_->log_view_mode_ = mode;
    renderLogView();
}

void MainWindow::setDefaultLogViewMode(VaporView::Ground::Main::LogUiViewMode mode)
{
    state_->default_log_view_mode_ = mode;
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    VaporView::setPersistentSetting(settings,
                                    QStringLiteral("default_log_view_mode"),
                                    VaporView::Ground::Main::uiLogViewModeToSetting(mode));
    setLogViewMode(mode);
    discardTitleApplicationMenuPanel();
}

bool MainWindow::isLogViewNearBottom() const
{
    if (!state_->log_list_view_)
    {
        return true;
    }
    QScrollBar *scrollBar = state_->log_list_view_->verticalScrollBar();
    if (!scrollBar)
    {
        return true;
    }
    return scrollBar->maximum() - scrollBar->value() <= scalePixels(32);
}

void MainWindow::scrollLogViewToBottom()
{
    settleLogViewAtBottom();
    scheduleLogViewBottomFollow();
    clearLogUnreadState();
}

void MainWindow::settleLogViewAtBottom()
{
    if (state_->log_list_view_)
    {
        QListView *logListView = state_->log_list_view_;
        logListView->doItemsLayout();
        if (QAbstractItemModel *model = logListView->model())
        {
            const int lastRow = model->rowCount() - 1;
            if (lastRow >= 0)
            {
                logListView->scrollTo(model->index(lastRow, 0),
                                      QAbstractItemView::PositionAtBottom);
            }
        }
        logListView->scrollToBottom();
        if (QScrollBar *scrollBar = logListView->verticalScrollBar())
        {
            scrollBar->setValue(scrollBar->maximum());
        }
        if (logListView->viewport())
        {
            logListView->viewport()->update();
        }
    }
}

void MainWindow::scheduleLogViewBottomFollow()
{
    if (!state_->log_list_view_ || state_->log_bottom_follow_scheduled_)
    {
        return;
    }
    state_->log_bottom_follow_scheduled_ = true;
    QTimer::singleShot(0, this, [this]() {
        settleLogViewAtBottom();
        QTimer::singleShot(0, this, [this]() {
            settleLogViewAtBottom();
            state_->log_bottom_follow_scheduled_ = false;
        });
    });
}

void MainWindow::updateLogFollowState()
{
    if (isLogViewNearBottom() && !state_->log_side_panel_collapsed_)
    {
        clearLogUnreadState();
    }
}

void MainWindow::clearLogUnreadState()
{
    state_->log_new_visible_count_ = 0;
    state_->log_unread_warning_count_ = 0;
    state_->log_unread_error_count_ = 0;
    state_->log_unread_status_count_ = 0;
    if (state_->log_model_)
    {
        state_->log_model_->clearUnread();
    }
    updateLogUnreadUi();
}

void MainWindow::updateLogUnreadUi()
{
    if (state_->log_new_entries_btn_)
    {
        const int count = state_->log_new_visible_count_;
        state_->log_new_entries_btn_->setVisible(count > 0);
        state_->log_new_entries_btn_->setText(state_->is_english_
            ? QStringLiteral("%1 new").arg(count)
            : QStringLiteral("%1 条新日志").arg(count));
    }
    if (state_->log_new_entries_row_)
    {
        state_->log_new_entries_row_->setVisible(state_->log_new_visible_count_ > 0);
    }
    if (state_->log_inline_title_lbl_)
    {
        const int severe = state_->log_unread_error_count_ + state_->log_unread_warning_count_;
        const int status = state_->log_unread_status_count_;
        QString text = state_->is_english_ ? QStringLiteral("Log") : QStringLiteral("日志");
        if (severe > 0)
        {
            text += QStringLiteral("  !%1").arg(severe);
        }
        else if (status > 0)
        {
            text += QStringLiteral("  %1").arg(status);
        }
        state_->log_inline_title_lbl_->setText(text);
    }
}

void MainWindow::updateLogFilterAction()
{
    if (!state_->log_filter_btn_)
    {
        return;
    }

    const QIcon checkIcon = createMenuCheckIcon(state_->dark_theme_enabled_);
    QStringList filterTexts = state_->is_english_
        ? QStringList{
              QStringLiteral("Attention"),
              QStringLiteral("All"),
              QStringLiteral("Debug"),
              QStringLiteral("Auto follow"),
              QStringLiteral("Hide source/category")}
        : QStringList{
              QStringLiteral("关注"),
              QStringLiteral("全部"),
              QStringLiteral("调试"),
              QStringLiteral("自动跟随"),
              QStringLiteral("过滤[来源/分类]")};
    const QFontMetrics filterTextMetrics(qApp ? qApp->font() : font());
    int filterTextWidth = 0;
    for (const QString& text : filterTexts)
    {
        filterTextWidth = std::max(filterTextWidth, filterTextMetrics.horizontalAdvance(text));
    }
    const int rowLeftPadding = scalePixels(18);
    const int rowRightPadding = scalePixels(14);
    const int rowSpacing = scalePixels(6);
    const int checkSlotWidth = scalePixels(18);
    const int rowHeight = scalePixels(36);
    const int menuItemWidth = rowLeftPadding + filterTextWidth + rowSpacing + checkSlotWidth + rowRightPadding;

    const auto updateAction = [this, &checkIcon, filterTextWidth, checkSlotWidth, menuItemWidth, rowHeight, rowLeftPadding, rowRightPadding, rowSpacing](QAction *action,
                                                             bool checked,
                                                             const QString& englishText,
                                                             const QString& chineseText,
                                                             const QString& englishDetail,
                                                             const QString& chineseDetail) {
        if (!action)
        {
            return;
        }
        const QString text = state_->is_english_ ? englishText : chineseText;
        const QString detail = state_->is_english_ ? englishDetail : chineseDetail;
        action->setText(text);
        action->setToolTip(detail);

        auto *widgetAction = qobject_cast<QWidgetAction *>(action);
        auto *row = widgetAction ? qobject_cast<SingleLevelPopupMenuRow *>(widgetAction->defaultWidget()) : nullptr;
        if (!row)
        {
            action->setIcon(checked ? checkIcon : QIcon());
            return;
        }

        row->setHorizontalPadding(rowLeftPadding, rowRightPadding);
        row->setRowSpacing(rowSpacing);
        row->setCheckSlotWidth(checkSlotWidth);
        row->setCheckIconSize(QSize(scalePixels(16), scalePixels(16)));
        row->setRowHeight(rowHeight);
        row->setMinimumRowWidth(menuItemWidth);
        row->setFixedWidth(menuItemWidth);
        row->setTextFixedWidth(filterTextWidth);
        row->setText(text);
        row->setToolTip(detail);
        row->setCheckIcon(checkIcon);
        row->setChecked(checked);
        row->refreshTheme();
    };

    updateAction(state_->log_filter_ack_action_,
                 state_->log_view_mode_ == VaporView::Ground::Main::LogUiViewMode::Attention,
                 QStringLiteral("Attention"),
                 QStringLiteral("关注"),
                 QStringLiteral("Show warnings, errors, critical records, and Info records explicitly marked for attention"),
                 QStringLiteral("只显示警告、错误、严重日志，以及显式标记需要关注的 Info"));
    updateAction(state_->log_filter_config_action_,
                 state_->log_view_mode_ == VaporView::Ground::Main::LogUiViewMode::All,
                 QStringLiteral("All"),
                 QStringLiteral("全部"),
                 QStringLiteral("Show Info and higher records, while keeping Debug hidden"),
                 QStringLiteral("显示 Info 及以上日志，Debug 仍保持隐藏"));
    updateAction(state_->log_filter_connection_action_,
                 state_->log_view_mode_ == VaporView::Ground::Main::LogUiViewMode::Debug,
                 QStringLiteral("Debug"),
                 QStringLiteral("调试"),
                 QStringLiteral("Show Debug diagnostics together with Info, Warning, Error, and Critical records"),
                 QStringLiteral("显示 Debug 诊断以及 Info、Warning、Error、Critical 日志"));
    updateAction(state_->log_filter_recording_action_,
                 state_->log_auto_follow_enabled_,
                 QStringLiteral("Auto follow"),
                 QStringLiteral("自动跟随"),
                 QStringLiteral("Follow new logs only while the view is already near the bottom"),
                 QStringLiteral("仅在当前接近底部时跟随新日志"));
    updateAction(state_->log_filter_source_category_action_,
                 state_->log_hide_source_category_enabled_,
                 QStringLiteral("Hide source/category"),
                 QStringLiteral("过滤[来源/分类]"),
                 QStringLiteral("Hide source/category in displayed rows while keeping full fields in log files"),
                 QStringLiteral("隐藏每条显示日志中的来源/分类，日志文件仍保留完整字段"));

    if (state_->log_filter_menu_)
    {
        state_->log_filter_menu_->setTitle(state_->is_english_ ? QStringLiteral("Log View")
                                               : QStringLiteral("日志视图"));
        state_->log_filter_menu_->refreshTheme();
        state_->log_filter_menu_->setPanelContentWidth(menuItemWidth);
    }
    if (state_->log_filter_btn_)
    {
        state_->log_filter_btn_->setIcon(createLogFilterIcon());
        state_->log_filter_btn_->setToolTip(state_->is_english_ ? QStringLiteral("Log view")
                                                 : QStringLiteral("日志视图"));
    }
    if (state_->log_search_btn_)
    {
        state_->log_search_btn_->setIcon(createLogSearchIcon());
        state_->log_search_btn_->setToolTip(state_->is_english_ ? QStringLiteral("Search logs")
                                                : QStringLiteral("搜索日志"));
    }
    if (state_->log_search_edit_)
    {
        state_->log_search_edit_->setPlaceholderText(state_->is_english_
            ? QStringLiteral("Search logs")
            : QStringLiteral("搜索日志"));
    }
}

void MainWindow::updateRecordingStatusLabel()
{
    const auto withFpgaStatistics = [this](QString text, const QJsonObject &statistics) {
        if (!isFpgaRelayPath()) return text;
        const QString prefix = state_->is_english_ ? QStringLiteral("Wave features:") : QStringLiteral("波形特征：");
        const int start = text.indexOf(prefix);
        if (start < 0) return text;
        const int end = text.indexOf(QLatin1Char('\n'), start);
        const QString counts = QString(state_->is_english_
            ? "H1/H2 cycles: %1\nNormalized peak records: %2"
            : "H1/H2 周期：%1\n归一化峰值记录：%2")
            .arg(statistics.value("waveform_frames").toString(QStringLiteral("0")),
                 statistics.value("normalized_features").toString(QStringLiteral("0")));
        text.replace(start, (end < 0 ? text.size() : end) - start, counts);
        return text;
    };
    const auto continuityDetails = [this](const QJsonObject& statistics) {
        const auto lanes = statistics.value("continuity").toObject();
        if (lanes.isEmpty()) return QString{};
        QString text = state_->is_english_ ? QStringLiteral("\nCycle ID gaps / boundary rejects:")
                                           : QStringLiteral("\n段内缺失周期 / 跨段拒收：");
        for (auto it=lanes.begin(); it!=lanes.end(); ++it) {
            const auto lane = it.value().toObject();
            text += QStringLiteral("\n%1: %2 / %3").arg(it.key().toUpper(), lane["missing_cycles"].toString(),
                                                      lane["boundary_rejects"].toString());
        }
        return text;
    };
    if (state_->recording_status_title_lbl_)
    {
        state_->recording_status_title_lbl_->setText(
            state_->is_english_
                ? (isUiTestMode() ? QStringLiteral("Recording Status (Test)")
                                  : QStringLiteral("Recording Status"))
                : (isUiTestMode() ? QStringLiteral("记录状态（测试）")
                                  : QStringLiteral("记录状态")));
    }
    if (!state_->recording_status_view_)
    {
        return;
    }

    const bool localFpga = isFpgaRelayPath() && !isRemoteSkyMode() && !isUiTestMode();
    state_->recording_channel_details_->setVisible(localFpga);
    state_->recording_channel_details_->setText(state_->is_english_ ? "View channel details ›" : "查看通道明细 ›");
    state_->recording_status_view_->setToolTip({});
    auto applyRecordingStatusText = [this](const QString& plainText) {
        state_->recording_status_view_->setStatusText(plainText);
        if (state_->log_side_panel_)
        {
            state_->log_side_panel_->setMinimumWidth(minimumLogSidePanelWidth());
        }
    };

    if (isUiTestMode())
    {
        const qint64 elapsedMs = state_->ui_test_recording_state_ == 0
            ? 0
            : std::max<qint64>(uiTestRecordingElapsedMs(), 5000);
        const auto countAtRate = [elapsedMs](qint64 rateHz) {
            return static_cast<qulonglong>(std::max<qint64>(0, elapsedMs) * rateHz / 1000);
        };
        const qulonglong rawNavigation = countAtRate(100);
        const qulonglong rawPressure = countAtRate(10);
        const qulonglong rawTemperatureHumidity = countAtRate(2);
        const qulonglong rawDistance = countAtRate(20);
        const qulonglong rawWaveform = countAtRate(10);
        const qulonglong rawLaserTemperatureController = countAtRate(4);
        const qulonglong rawSystemTemperatureController = countAtRate(8);
        const qulonglong rawTotal =
            rawNavigation + rawPressure + rawTemperatureHumidity + rawDistance +
            rawWaveform + rawLaserTemperatureController + rawSystemTemperatureController;
        const char *visual = state_->ui_test_recording_state_ == 1
            ? "connected" : state_->ui_test_recording_state_ == 2 ? "connecting" : "disconnected";
        const QString stateText = state_->ui_test_recording_state_ == 1
            ? (state_->is_english_ ? QStringLiteral("Recording (Local): On (Test)")
                                   : QStringLiteral("记录（本地）：进行中（测试）"))
            : state_->ui_test_recording_state_ == 2
                ? (state_->is_english_ ? QStringLiteral("Recording (Local): Paused (Test)")
                                       : QStringLiteral("记录（本地）：已暂停（测试）"))
                : (state_->is_english_ ? QStringLiteral("Recording (Local): Off (Test)")
                                       : QStringLiteral("记录（本地）：未记录（测试）"));
        const QString session = state_->ui_test_recording_state_ == 0
            ? QStringLiteral("--")
            : QStringLiteral("UI-TEST-SESSION");
        const QString detail = state_->is_english_
            ? QStringLiteral("Session:\n%1\nElapsed: %2\nExternal device records: %3 rows\nWave features: remote only\nWaveform frames: %4 frames\nRecorded RAW EPSILON: %5 records\nRecorded RAW PTB210: %6 records\nRecorded RAW HC2A: %7 records\nRecorded SDFM300: %8 records\nRecorded RAW WAVE: %9 records\nRecorded RAW TEC103: %10 records\nRecorded RAW AI-8288: %11 records\nRecorded RAW total: %12 records\nFile output: none (memory only)")
                  .arg(session)
                  .arg(formatElapsedCompact(static_cast<quint64>(std::max<qint64>(0, elapsedMs))))
                  .arg(countAtRate(20))
                  .arg(countAtRate(10))
                  .arg(rawNavigation)
                  .arg(rawPressure)
                  .arg(rawTemperatureHumidity)
                  .arg(rawDistance)
                  .arg(rawWaveform)
                  .arg(rawLaserTemperatureController)
                  .arg(rawSystemTemperatureController)
                  .arg(rawTotal)
            : QStringLiteral("会话：\n%1\n时长：%2\n外部设备记录：%3 行\n波形特征：仅远程有效\n波形帧数：%4 帧\n已记录条数\nRAW EPSILON：%5 条\nRAW PTB210：%6 条\nRAW HC2A：%7 条\nSDFM300：%8 条\nRAW WAVE：%9 条\nRAW TEC103：%10 条\nRAW AI-8288：%11 条\nRAW 记录总数：%12 条\n文件写入：无（仅内存模拟）")
                  .arg(session)
                  .arg(formatElapsedCompact(static_cast<quint64>(std::max<qint64>(0, elapsedMs))))
                  .arg(countAtRate(20))
                  .arg(countAtRate(10))
                  .arg(rawNavigation)
                  .arg(rawPressure)
                  .arg(rawTemperatureHumidity)
                  .arg(rawDistance)
                  .arg(rawWaveform)
                  .arg(rawLaserTemperatureController)
                  .arg(rawSystemTemperatureController)
                  .arg(rawTotal);
        QJsonObject simulatedStatistics;
        simulatedStatistics.insert("waveform_frames", QString::number(countAtRate(10)));
        simulatedStatistics.insert("normalized_features", QString::number(countAtRate(10)));
        const QString text = QStringLiteral("%1\n%2").arg(stateText, withFpgaStatistics(detail, simulatedStatistics));
        setSectionTitleIconName(state_->recording_status_title_lbl_,
                                state_->ui_test_recording_state_ == 1
                                    ? QStringLiteral("pencil-sparkles")
                                    : QStringLiteral("pencil"),
                                state_->dark_theme_enabled_);
        const QString visualStatus = QString::fromLatin1(visual);
        const bool visualChanged = state_->recording_status_view_->property("status").toString() != visualStatus;
        applyRecordingStatusText(text);
        state_->recording_status_view_->setProperty("status", visualStatus);
        if (state_->recording_status_card_)
        {
            state_->recording_status_card_->setProperty("status", visualStatus);
        }
        if (visualChanged)
        {
            if (state_->recording_status_card_)
            {
                state_->recording_status_card_->style()->unpolish(state_->recording_status_card_);
                state_->recording_status_card_->style()->polish(state_->recording_status_card_);
            }
            state_->recording_status_view_->style()->unpolish(state_->recording_status_view_);
            state_->recording_status_view_->style()->polish(state_->recording_status_view_);
        }
        updateRecordingActionStates();
        return;
    }

    auto setVisualStatus = [this](const char *status) {
        const QString statusValue = QString::fromLatin1(status);
        state_->recording_status_view_->setProperty("status", statusValue);
        if (state_->recording_status_card_)
        {
            state_->recording_status_card_->setProperty("status", statusValue);
        }
    };
    auto polishVisualStatus = [this]() {
        state_->recording_status_view_->style()->unpolish(state_->recording_status_view_);
        state_->recording_status_view_->style()->polish(state_->recording_status_view_);
        if (state_->recording_status_card_)
        {
            state_->recording_status_card_->style()->unpolish(state_->recording_status_card_);
            state_->recording_status_card_->style()->polish(state_->recording_status_card_);
        }
    };
    auto localDetailText = [this](const QString& session,
                                  const QString& elapsed,
                                  qlonglong sensorRows,
                                  qlonglong waveformFrames,
                                  qulonglong rawEpsilon,
                                  qulonglong rawPtb,
                                  qulonglong rawHc2a,
                                  qulonglong rawLidar,
                                  qulonglong rawWaveform,
                                  qulonglong rawLaserTemperature,
                                  qulonglong rawSystemTemperature,
                                  qulonglong rawTotal) {
        return state_->is_english_
            ? QStringLiteral("Session:\n%1\nElapsed: %2\nExternal device records: %3 rows\nWave features: remote only\nWaveform frames: %4 frames\nRecorded RAW EPSILON: %5 records\nRecorded RAW PTB210: %6 records\nRecorded RAW HC2A: %7 records\nRecorded SDFM300: %8 records\nRecorded RAW WAVE: %9 records\nRecorded RAW TEC103: %10 records\nRecorded RAW AI-8288: %11 records\nRecorded RAW total: %12 records")
                  .arg(session)
                  .arg(elapsed)
                  .arg(sensorRows)
                  .arg(waveformFrames)
                  .arg(rawEpsilon)
                  .arg(rawPtb)
                  .arg(rawHc2a)
                  .arg(rawLidar)
                  .arg(rawWaveform)
                  .arg(rawLaserTemperature)
                  .arg(rawSystemTemperature)
                  .arg(rawTotal)
            : QStringLiteral("会话：\n%1\n时长：%2\n外部设备记录：%3 行\n波形特征：仅远程有效\n波形帧数：%4 帧\n已记录条数\nRAW EPSILON：%5 条\nRAW PTB210：%6 条\nRAW HC2A：%7 条\nSDFM300：%8 条\nRAW WAVE：%9 条\nRAW TEC103：%10 条\nRAW AI-8288：%11 条\nRAW 记录总数：%12 条")
                  .arg(session)
                  .arg(elapsed)
                  .arg(sensorRows)
                  .arg(waveformFrames)
                  .arg(rawEpsilon)
                  .arg(rawPtb)
                  .arg(rawHc2a)
                  .arg(rawLidar)
                  .arg(rawWaveform)
                  .arg(rawLaserTemperature)
                  .arg(rawSystemTemperature)
                  .arg(rawTotal);
    };
    auto fpgaCount = [](const QJsonObject& statistics, const QString& source) {
        return statistics.value("data_records").toObject().value(source).toString().toULongLong();
    };
    auto appendFpgaCounts = [this, &fpgaCount](QString text, const QJsonObject& statistics, quint64 total) {
        if (total==0) return text;
        text += QString(state_->is_english_
            ? "\nRAW BMP390: %1 records\nRAW SHT45: %2 records\nRecorded RAW FPGA: %3 records"
            : "\nRAW BMP390：%1 条\nRAW SHT45：%2 条\nRAW FPGA 归档记录：%3 条")
            .arg(fpgaCount(statistics,QStringLiteral("67")))
            .arg(fpgaCount(statistics,QStringLiteral("68"))).arg(total);
        return text;
    };
    auto appendScheduledLine = [this](const QString& text) {
        const QString scheduledLine = state_->recording_schedule_controller_
            ? state_->recording_schedule_controller_->statusLine(state_->is_english_)
            : QString();
        return scheduledLine.isEmpty() ? text : QStringLiteral("%1\n%2").arg(text, scheduledLine);
    };
    auto setRecordingTitleIcon = [this](bool recordingActive) {
        setSectionTitleIconName(state_->recording_status_title_lbl_,
                                recordingActive ? QStringLiteral("pencil-sparkles") : QStringLiteral("pencil"),
                                state_->dark_theme_enabled_);
    };

    if (isRemoteSkyMode())
    {
        const bool useLastRemoteStatus =
            state_->remote_status_.session_name.isEmpty() &&
            state_->remote_status_.telemetry_record_count == 0 &&
            state_->remote_status_.raw_waveform_record_count == 0 &&
            state_->has_last_remote_recording_status_;
        const VaporView::TelemetryStatus& displayStatus = useLastRemoteStatus
            ? state_->last_remote_recording_status_
            : state_->remote_status_;
        const auto fpgaStatistics=state_->fpga_session_.remoteStatus.value("recording_statistics").toObject();
        const quint64 fpgaTotal=state_->fpga_session_.remoteStatus.value("archived_records").toString().toULongLong();
        const quint64 rawTotal = fpgaTotal +
            displayStatus.raw_navigation_record_count +
            displayStatus.raw_pressure_record_count +
            displayStatus.raw_temperature_humidity_record_count +
            displayStatus.raw_distance_record_count +
            displayStatus.raw_waveform_record_count +
            displayStatus.raw_laser_temperature_controller_record_count +
            displayStatus.raw_system_temperature_controller_record_count;
        const QString elapsed = formatElapsedCompact(displayStatus.recording_elapsed_ms);
        const QString session = displayStatus.session_name.isEmpty()
            ? QStringLiteral("--")
            : displayStatus.session_name;
        const QString detail = state_->is_english_
            ? QStringLiteral("Session:\n%1\nElapsed: %2\nExternal device records: %3 rows\nWave features: %4 features\nWaveform frames: %5 frames\nRecorded RAW EPSILON: %6 records\nRecorded RAW PTB210: %7 records\nRecorded RAW HC2A: %8 records\nRecorded SDFM300: %9 records\nRecorded RAW WAVE: %10 records\nRecorded RAW TEC103: %11 records\nRecorded RAW AI-8288: %12 records\nRecorded RAW total: %13 records")
                  .arg(session)
                  .arg(elapsed)
                  .arg(displayStatus.telemetry_record_count)
                  .arg(displayStatus.waveform_feature_record_count)
                  .arg(displayStatus.waveform_snapshot_record_count + (fpgaStatistics.value("format")=="harmonics_v1" ? 0 : fpgaStatistics.value("waveform_frames").toString().toULongLong()))
                  .arg(displayStatus.raw_navigation_record_count + fpgaCount(fpgaStatistics,QStringLiteral("66")))
                  .arg(displayStatus.raw_pressure_record_count + fpgaCount(fpgaStatistics,QStringLiteral("64")))
                  .arg(displayStatus.raw_temperature_humidity_record_count + fpgaCount(fpgaStatistics,QStringLiteral("65")))
                  .arg(displayStatus.raw_distance_record_count + fpgaCount(fpgaStatistics,QStringLiteral("69")))
                  .arg(displayStatus.raw_waveform_record_count + fpgaCount(fpgaStatistics,QStringLiteral("waveform")))
                  .arg(displayStatus.raw_laser_temperature_controller_record_count)
                  .arg(displayStatus.raw_system_temperature_controller_record_count + fpgaCount(fpgaStatistics,QStringLiteral("70")))
                  .arg(rawTotal)
            : QStringLiteral("会话：\n%1\n时长：%2\n外部设备记录：%3 行\n波形特征：%4 条\n波形帧数：%5 帧\n已记录条数\nRAW EPSILON：%6 条\nRAW PTB210：%7 条\nRAW HC2A：%8 条\nSDFM300：%9 条\nRAW WAVE：%10 条\nRAW TEC103：%11 条\nRAW AI-8288：%12 条\nRAW 记录总数：%13 条")
                  .arg(session)
                  .arg(elapsed)
                  .arg(displayStatus.telemetry_record_count)
                  .arg(displayStatus.waveform_feature_record_count)
                  .arg(displayStatus.waveform_snapshot_record_count + (fpgaStatistics.value("format")=="harmonics_v1" ? 0 : fpgaStatistics.value("waveform_frames").toString().toULongLong()))
                  .arg(displayStatus.raw_navigation_record_count + fpgaCount(fpgaStatistics,QStringLiteral("66")))
                  .arg(displayStatus.raw_pressure_record_count + fpgaCount(fpgaStatistics,QStringLiteral("64")))
                  .arg(displayStatus.raw_temperature_humidity_record_count + fpgaCount(fpgaStatistics,QStringLiteral("65")))
                  .arg(displayStatus.raw_distance_record_count + fpgaCount(fpgaStatistics,QStringLiteral("69")))
                  .arg(displayStatus.raw_waveform_record_count + fpgaCount(fpgaStatistics,QStringLiteral("waveform")))
                  .arg(displayStatus.raw_laser_temperature_controller_record_count)
                  .arg(displayStatus.raw_system_temperature_controller_record_count + fpgaCount(fpgaStatistics,QStringLiteral("70")))
                  .arg(rawTotal);
        if (isFpgaRelayPath()) state_->recording_status_view_->setToolTip(continuityDetails(fpgaStatistics).trimmed());
        const QString detailWithSchedule = appendScheduledLine(appendFpgaCounts(withFpgaStatistics(detail, fpgaStatistics),fpgaStatistics,fpgaTotal));
        if (state_->remote_recording_state_ == 1)
        {
            setRecordingTitleIcon(true);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Remote): On\n%1" : "记录（远程）：进行中\n%1")
                    .arg(detailWithSchedule));
            setVisualStatus("connected");
        }
        else if (state_->remote_recording_state_ == 2)
        {
            setRecordingTitleIcon(false);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Remote): Paused\n%1" : "记录（远程）：已暂停\n%1")
                    .arg(detailWithSchedule));
            setVisualStatus("connecting");
        }
        else
        {
            setRecordingTitleIcon(false);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Remote): Off\n%1" : "记录（远程）：未记录\n%1")
                    .arg(detailWithSchedule));
            setVisualStatus("disconnected");
        }
        polishVisualStatus();
        updateRecordingActionStates();
        return;
    }

    const auto recordingStatus = state_->recording_service_->status();
    const QString session = recordingStatus.sessionName.isEmpty()
        ? QStringLiteral("--")
        : recordingStatus.sessionName;
    const quint64 rawTotal =
        recordingStatus.rawNavigationRecords +
        recordingStatus.rawPressureRecords +
        recordingStatus.rawTemperatureHumidityRecords +
        recordingStatus.rawDistanceRecords +
        recordingStatus.rawWaveformRecords +
        recordingStatus.rawLaserTemperatureControllerRecords +
        recordingStatus.rawSystemTemperatureControllerRecords +
        recordingStatus.rawFpgaRecords;
    QString detail = localDetailText(
        session,
        formatElapsedCompact(recordingStatus.recordingElapsedMs),
        static_cast<qlonglong>(recordingStatus.sensorRows),
        static_cast<qlonglong>(recordingStatus.waveformFrames),
        static_cast<qulonglong>(recordingStatus.rawNavigationRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("66"))),
        static_cast<qulonglong>(recordingStatus.rawPressureRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("64"))),
        static_cast<qulonglong>(recordingStatus.rawTemperatureHumidityRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("65"))),
        static_cast<qulonglong>(recordingStatus.rawDistanceRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("69"))),
        static_cast<qulonglong>(recordingStatus.rawWaveformRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("waveform"))),
        static_cast<qulonglong>(recordingStatus.rawLaserTemperatureControllerRecords),
        static_cast<qulonglong>(recordingStatus.rawSystemTemperatureControllerRecords + fpgaCount(recordingStatus.fpgaStatistics,QStringLiteral("70"))),
        rawTotal);
    detail=appendFpgaCounts(withFpgaStatistics(detail, recordingStatus.fpgaStatistics),recordingStatus.fpgaStatistics,recordingStatus.rawFpgaRecords);
    if (localFpga) {
        const bool en = state_->is_english_;
        const auto &stats = recordingStatus.fpgaStatistics;
        state_->recording_status_view_->setToolTip(detail + continuityDetails(stats));
        state_->recording_channel_details_->setEnabled(!recordingStatus.sessionOpen && !recordingStatus.sessionDirectory.isEmpty());
        const auto adc = stats.value("adc_frames").toString().toLongLong();
        const auto harmonic = stats.value("waveform_frames").toString().toLongLong();
        const auto peaks = stats.value("normalized_features").toString().toLongLong();
        detail = QString(en ? "%1\nElapsed: %2\nSession wave frames: %3 frames\n  ADC raw: %4 frames\n  H1/H2: %5 frames"
                            : "%1\n录制时长：%2\n波形总数：%3 帧\n  ADC 原始波形：%4 帧\n  H1/H2 波形：%5 帧")
            .arg(session, formatElapsedCompact(recordingStatus.recordingElapsedMs)).arg(recordingStatus.waveformFrames).arg(adc).arg(harmonic);
        const auto other = recordingStatus.waveformFrames - adc - harmonic;
        if (other > 0) detail += QString(en ? "\n  Other waveforms: %1 frames" : "\n  其他波形：%1 帧").arg(other);
        detail += QString(en ? "\nNormalized peaks: %1 records\nSensor summary: %2 rows"
                             : "\n归一化峰值：%1 条\n传感器汇总表：%2 行").arg(peaks).arg(recordingStatus.sensorRows);
    }
    if (recordingStatus.sessionOpen)
    {
        if (recordingStatus.writeFailed)
        {
            setRecordingTitleIcon(false);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Local): Write failed\n%1" : "记录（本地）：写入失败\n%1")
                    .arg(appendScheduledLine(detail)));
            setVisualStatus("error");
        }
        else if (recordingStatus.paused)
        {
            setRecordingTitleIcon(false);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Local): Paused\n%1" : "记录（本地）：已暂停\n%1")
                    .arg(appendScheduledLine(detail)));
            setVisualStatus("connecting");
        }
        else
        {
            setRecordingTitleIcon(true);
            applyRecordingStatusText(
                QString(state_->is_english_ ? "Recording (Local): On\n%1" : "记录（本地）：进行中\n%1")
                    .arg(appendScheduledLine(detail)));
            setVisualStatus("connected");
        }
    }
    else
    {
        const QString status = recordingStatus.writeFailed ? (state_->is_english_ ? "Write failed" : "写入失败")
            : !recordingStatus.sessionDirectory.isEmpty() ? (state_->is_english_ ? "Saved" : "已保存")
            : (state_->is_english_ ? "Not recorded" : "尚未录制");
        applyRecordingStatusText(QString(state_->is_english_ ? "Local · %1\n%2" : "本地 · %1\n%2").arg(status, appendScheduledLine(detail)));
        setRecordingTitleIcon(false);
        setVisualStatus(recordingStatus.writeFailed ? "error" : "disconnected");
    }

    polishVisualStatus();
    updateRecordingActionStates();
}

qint64 MainWindow::uiTestRecordingElapsedMs() const
{
    qint64 elapsedMs = state_->ui_test_recording_elapsed_ms_;
    if (state_->ui_test_recording_state_ == 1 && state_->ui_test_recording_started_ms_ > 0)
    {
        elapsedMs += std::max<qint64>(
            0, QDateTime::currentMSecsSinceEpoch() - state_->ui_test_recording_started_ms_);
    }
    return elapsedMs;
}

void MainWindow::startOrResumeUiTestRecording()
{
    if (state_->ui_test_recording_state_ == 0)
    {
        state_->tcp_wave_panel_->clearWaterProfiles();
        state_->ui_test_recording_elapsed_ms_ = 0;
    }
    state_->ui_test_recording_started_ms_ = QDateTime::currentMSecsSinceEpoch();
    state_->ui_test_recording_state_ = 1;
}

void MainWindow::pauseUiTestRecording()
{
    if (state_->ui_test_recording_state_ != 1)
    {
        return;
    }
    state_->ui_test_recording_elapsed_ms_ = uiTestRecordingElapsedMs();
    state_->ui_test_recording_started_ms_ = 0;
    state_->ui_test_recording_state_ = 2;
}

void MainWindow::resetUiTestRecording()
{
    state_->ui_test_recording_state_ = 0;
    state_->ui_test_recording_started_ms_ = 0;
    state_->ui_test_recording_elapsed_ms_ = 0;
}

QString MainWindow::defaultRecordingDirectory() const
{
    return VaporView::Ground::Session::GroundRecordingService::defaultRecordingDirectory();
}

QString MainWindow::configuredRecordingDirectory() const
{
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    const QString configured = QDir::fromNativeSeparators(
        settings.value(QStringLiteral("recording_directory")).toString().trimmed());
    return configured.isEmpty() || !QFileInfo(configured).isDir()
        ? defaultRecordingDirectory()
        : QDir::cleanPath(configured);
}

bool MainWindow::startRecordingSession(const RecordingSelection& selection, bool scheduled)
{
    if (isUiTestMode())
    {
        startOrResumeUiTestRecording();
        updateRecordingStatusLabel();
        publishUiTestEvent(QStringLiteral("ui_test_recording_started"),
                           state_->is_english_ ? QStringLiteral("Simulated recording started; no directory or file was created")
                                               : QStringLiteral("模拟记录已开始；未创建目录或文件"));
        return true;
    }
    const bool resuming = state_->recording_service_->isSessionOpen() && state_->recording_service_->isPaused();
    const QString operationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const VaporView::LogContext operationContext{operationId, resuming
        ? state_->recording_service_->status().sessionDirectory : QString()};
    VaporView::Ground::Session::GroundRecordingOptions options;
    if (!resuming) options.selection = selection;
    if(state_->rtk_config_dialog_)
        options.imuToMainAntennaBodyM = state_->rtk_config_dialog_->mainAntennaLeverArm();
    const auto& deviceSettings = state_->epsilon_settings_device_values_;
    if (deviceSettings.count("GNSS_L_IMU_ANT1_X") &&
        deviceSettings.count("GNSS_L_IMU_ANT1_Y") &&
        deviceSettings.count("GNSS_L_IMU_ANT1_Z"))
    {
        options.imuToMainAntennaBodyM = {deviceSettings.at("GNSS_L_IMU_ANT1_X"),
                                       deviceSettings.at("GNSS_L_IMU_ANT1_Y"),
                                       deviceSettings.at("GNSS_L_IMU_ANT1_Z")};
    }
    options.baseDirectory = state_->recording_directory_.trimmed();
    if (options.baseDirectory.isEmpty())
    {
        options.baseDirectory = defaultRecordingDirectory();
    }
    if (state_->virtual_fpga_port_)
        options.baseDirectory = QDir(options.baseDirectory).filePath(QStringLiteral("virtual_fpga_sessions"));
    else if (!isRemoteSkyMode() && isFpgaRelayPath() && state_->fpga_config_.backend == QStringLiteral("simulator"))
        options.baseDirectory = QDir(options.baseDirectory).filePath(QStringLiteral("simulated_sessions"));
    options.exportRateHz = state_->recording_export_rate_hz_;
    if (isFpgaRelayPath()) options.fpgaConfiguration = state_->fpga_config_.toJson();
    options.deviceConfig.waveformHost = state_->tcp_wave_panel_
        ? state_->tcp_wave_panel_->host()
        : QStringLiteral("127.0.0.1");
    options.deviceConfig.waveformPort = state_->tcp_wave_panel_ ? state_->tcp_wave_panel_->port() : 8888;
    auto serialConfig = [](const VaporView::Ground::Devices::LocalSerialDeviceSettings& settings,
                           const QString& rateText) {
        VaporView::Ground::Session::GroundRecordingSerialConfig config;
        config.port = settings.port;
        config.baud = settings.baudText;
        config.rateHz = rateText;
        return config;
    };
    const auto& localConfig = state_->local_device_config_;
    options.deviceConfig.epsilon = serialConfig(localConfig.epsilon, QString::number(localConfig.epsilon.sampleRateHz));
    options.deviceConfig.ptb = serialConfig(localConfig.ptb, localConfig.ptbRateText);
    options.deviceConfig.hc2a = serialConfig(localConfig.hc2a, localConfig.hc2aRateText);
    options.deviceConfig.lidar = serialConfig(localConfig.lidar, localConfig.lidarRateText);
    options.deviceConfig.laserTemperatureController =
        serialConfig(localConfig.temperatureController, localConfig.temperatureRateText);
    options.deviceConfig.laserTemperatureController.slaveAddress =
        QString::number(rememberedTemperatureSlaveAddress());
    options.deviceConfig.systemTemperatureController =
        serialConfig(localConfig.ai8TemperatureController, localConfig.ai8RateText);
    options.deviceConfig.systemTemperatureController.slaveAddress =
        QString::number(state_->ai8_temperature_controller_panel_
                            ? state_->ai8_temperature_controller_panel_->currentPageData().global.address
                            : 1);

    VaporView::Ground::Session::GroundRecordingStartError startError =
        VaporView::Ground::Session::GroundRecordingStartError::None;
    QString errorMessage;
    bool started = false;
    {
        const VaporView::ScopedLogContext logContext(operationContext);
        started = state_->recording_service_->start(options, &startError, &errorMessage);
    }
    if (!started)
    {
        using StartError = VaporView::Ground::Session::GroundRecordingStartError;
        QString message;
        QString errorCode;
        switch (startError)
        {
        case StartError::CreateSessionLayout:
            message = state_->is_english_ ? QStringLiteral("Failed to create session directories")
                                  : QStringLiteral("无法创建会话目录结构");
            errorCode = QStringLiteral("SESSION_LAYOUT_CREATE_FAILED");
            break;
        case StartError::OpenSessionFiles:
            message = state_->is_english_ ? QStringLiteral("Failed to open session files for writing")
                                  : QStringLiteral("无法打开会话文件进行写入");
            errorCode = QStringLiteral("SESSION_FILES_OPEN_FAILED");
            break;
        case StartError::WriteSessionMetadata:
            message = state_->is_english_ ? QStringLiteral("Failed to save session metadata")
                                  : QStringLiteral("无法保存会话元数据");
            errorCode = QStringLiteral("SESSION_METADATA_WRITE_FAILED");
            break;
        case StartError::None:
            message = state_->is_english_ ? QStringLiteral("Failed to start recording session")
                                  : QStringLiteral("启动记录会话失败");
            errorCode = QStringLiteral("SESSION_RECORDING_START_FAILED");
            break;
        }
        QVariantMap fields{{QStringLiteral("error_code"), errorCode}};
        if (!errorMessage.isEmpty())
        {
            fields.insert(QStringLiteral("system_error"), errorMessage);
        }
        {
            const VaporView::ScopedLogContext logContext(operationContext);
            publishGroundLog(VaporView::LogLevel::Error,
                             QStringLiteral("session.recording"),
                             QStringLiteral("session_recording_start_failed"),
                             QStringLiteral("启动记录会话失败。"),
                             fields);
        }
        const QString detail = errorMessage.isEmpty() ? message : message + QLatin1Char('\n') + errorMessage;
        if (auto *dialog = activeRecordingConfirmation(this); dialog && dialog->applying)
            dialog->startError = detail;
        else if (!scheduled)
            QMessageBox::warning(this, state_->is_english_ ? QStringLiteral("Error") : QStringLiteral("错误"), detail);
        return false;
    }

    const auto status = state_->recording_service_->status();
    if (state_->fpga_ready_ && state_->fpga_session_.controller())
        QMetaObject::invokeMethod(state_->fpga_session_.controller(), &VaporView::Ground::Devices::FpgaDeviceController::snapshotConfiguration, Qt::QueuedConnection);
    if (state_->combination_navigation_page_)
        state_->combination_navigation_page_->refreshStatus();
    updateRecordingStatusLabel();
    if (!resuming) {
        state_->pending_profile_.clear();
        state_->tcp_wave_panel_->clearWaterProfiles();
    }
    const VaporView::ScopedLogContext completedContext({operationId, status.sessionDirectory});
    if (resuming)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("session.recording"),
                         QStringLiteral("session_recording_resumed"),
                         QStringLiteral("已继续记录会话。"),
                         {{QStringLiteral("session_directory"), status.sessionDirectory},
                          {QStringLiteral("resumed"), true},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("session.recording"),
                         QStringLiteral("session_recording_started"),
                         QStringLiteral("已开始记录会话。"),
                         {{QStringLiteral("session_directory"), status.sessionDirectory},
                          {QStringLiteral("resumed"), false},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    return true;
}
void MainWindow::onChooseRecordingDirectoryClicked()
{
    if (!isUiTestMode())
    {
        state_->recording_directory_ = configuredRecordingDirectory();
    }
    const QString currentDirectory = state_->recording_directory_.isEmpty() ? defaultRecordingDirectory() : state_->recording_directory_;
    const QString selectedDirectory = QFileDialog::getExistingDirectory(
        this,
        state_->is_english_ ? "Select Recording Folder" : "选择记录目录",
        currentDirectory,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selectedDirectory.isEmpty())
    {
        return;
    }

    state_->recording_directory_ = QDir::fromNativeSeparators(selectedDirectory);
    QSettings settings("VaporView", "MainWindow");
    VaporView::setPersistentSetting(settings, QStringLiteral("recording_directory"), state_->recording_directory_);
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("configuration.apply"),
                     QStringLiteral("recording_directory_updated"),
                     QStringLiteral("记录目录已更新。"),
                     {{QStringLiteral("recording_directory"), state_->recording_directory_},
                      {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
}

void MainWindow::updateScheduledRecordingAction()
{
    if (!state_->scheduled_recording_action_ || !state_->recording_schedule_controller_)
    {
        return;
    }

    const bool active = state_->recording_schedule_controller_->isActive();
    state_->scheduled_recording_action_->setText(state_->is_english_ ? "Scheduled Recording" : "定时记录");
    state_->scheduled_recording_action_->setToolTip(
        active ? state_->recording_schedule_controller_->summary(state_->is_english_)
               : (state_->is_english_ ? QStringLiteral("Configure scheduled recording")
                              : QStringLiteral("配置定时记录")));
    state_->scheduled_recording_action_->setCheckable(false);
    state_->scheduled_recording_action_->setChecked(false);
}

QString MainWindow::scheduledRecordingStartBlockReason() const
{
    if (isUiTestMode())
    {
        const std::array devices{VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb,
                                 VaporView::SkyDeviceId::Hc2a, VaporView::SkyDeviceId::Lidar,
                                 VaporView::SkyDeviceId::TemperatureController, VaporView::SkyDeviceId::WaveTcp};
        const bool connected = std::any_of(devices.cbegin(), devices.cend(),
            [this](VaporView::SkyDeviceId device) {
                return state_->ui_test_model_->deviceState(device) == VaporView::DeviceState::Connected;
            });
        return connected ? QString() : (state_->is_english_
            ? QStringLiteral("No simulated device is connected.")
            : QStringLiteral("没有已连接的模拟设备。"));
    }
    if (isRemoteSkyMode())
    {
        if (!state_->remote_sky_controller_)
        {
            return state_->is_english_
                ? QStringLiteral("Remote Sky telemetry service is not initialized.")
                : QStringLiteral("天空端数传服务未初始化。");
        }
        if (!state_->remote_sky_controller_->isOpen())
        {
            return state_->is_english_
                ? QStringLiteral("Remote Sky telemetry is not connected.")
                : QStringLiteral("天空端数传未连接。");
        }
        if (state_->epsilon_reconfigure_in_progress_ ||
            (state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending()))
        {
            return state_->is_english_
                ? QStringLiteral("Wait for the EPSILON device operation to finish before starting recording.")
                : QStringLiteral("请等待 EPSILON 设备操作完成，再开始记录。");
        }
        if (state_->remote_recording_state_ == 1)
        {
            const QString sessionName = state_->has_last_remote_recording_status_ &&
                                            !state_->last_remote_recording_status_.session_name.isEmpty()
                                        ? state_->last_remote_recording_status_.session_name
                                        : QString();
            if (!sessionName.isEmpty())
            {
                return state_->is_english_
                    ? QStringLiteral("Remote Sky is already recording session %1.").arg(sessionName)
                    : QStringLiteral("天空端已经在记录中，会话：%1。").arg(sessionName);
            }
            return state_->is_english_
                ? QStringLiteral("Remote Sky is already recording.")
                : QStringLiteral("天空端已经在记录中。");
        }
        return QString();
    }

    const bool tcpConnected = state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected();
    const bool recordingSourceAvailable = state_->is_connected_ || state_->fpga_ready_ || tcpConnected;
    if (!recordingSourceAvailable)
    {
        return state_->is_english_
            ? QStringLiteral("No local recording source is connected.")
            : QStringLiteral("本地记录源未连接。");
    }
    if (state_->fpgaUiBusy())
        return state_->is_english_ ? QStringLiteral("Wait for the FPGA operation to finish.") : QStringLiteral("请等待 FPGA 当前操作完成。");
    if (state_->connection_attempt_in_progress_)
    {
        return state_->is_english_
            ? QStringLiteral("A connection attempt is still in progress.")
            : QStringLiteral("连接流程正在进行。");
    }
    if (state_->port_detection_in_progress_)
    {
        return state_->is_english_
            ? QStringLiteral("Serial-port auto detection is still in progress.")
            : QStringLiteral("串口自动识别正在进行。");
    }
    if (state_->epsilon_reconfigure_in_progress_)
    {
        return state_->is_english_
            ? QStringLiteral("EPSILON reconfiguration is still in progress.")
            : QStringLiteral("EPSILON 配置流程正在进行。");
    }
    if (state_->recording_service_->isActive())
    {
        return state_->is_english_
            ? QStringLiteral("A local recording session is already running.")
            : QStringLiteral("本地记录已经在进行中。");
    }
    return QString();
}

bool MainWindow::scheduledRecordingSessionOpen() const
{
    if (isUiTestMode())
    {
        return state_->ui_test_recording_state_ != 0;
    }
    if (isRemoteSkyMode())
    {
        return state_->remote_recording_state_ == 1 || state_->remote_recording_state_ == 2;
    }
    return state_->recording_service_->isSessionOpen();
}

bool MainWindow::tryStartScheduledRecording(QString *failureReason)
{
    if (activeRecordingConfirmation(this))
    {
        if (failureReason) *failureReason = state_->is_english_
            ? QStringLiteral("A manual recording start is in progress.")
            : QStringLiteral("正在确认或开始手动记录。");
        return false;
    }
    const QString blockReason = scheduledRecordingStartBlockReason();
    if (!blockReason.isEmpty())
    {
        if (failureReason)
        {
            *failureReason = blockReason;
        }
        return false;
    }

    if (isUiTestMode())
    {
        return startRecordingSession();
    }

    if (isRemoteSkyMode())
    {
        QByteArray calibrationPayload;QString calibrationError;
        if (!prepareRemoteCalibration(state_->calibration_service_, state_->remote_recording_state_ == 2,
                                      state_->scheduled_recording_selection_, calibrationPayload, &calibrationError)) {
            if(failureReason)*failureReason=calibrationError;return false;
        }
        QString correlationId;
        const quint16 seq = state_->remote_sky_controller_
            ? state_->remote_sky_controller_->sendCommand(VaporView::CommandId::StartRecording,calibrationPayload, &correlationId)
            : 0;
        if(!seq && state_->remote_recording_state_!=2)state_->calibration_service_->finish();
        if (seq != 0)
        {
            const VaporView::ScopedLogContext logContext({correlationId, {}});
            publishGroundLog(VaporView::LogLevel::Info,
                             QStringLiteral("session.recording"),
                             QStringLiteral("scheduled_recording_start_command_sent"),
                             QStringLiteral("定时记录开始命令已发送。"),
                             {{QStringLiteral("execution_path"), QStringLiteral("remote_sky")},
                              {QStringLiteral("command"), VaporView::commandIdName(VaporView::CommandId::StartRecording)},
                              {QStringLiteral("command_seq"), seq},
                              {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        }
        else if (failureReason)
        {
            *failureReason = state_->is_english_
                ? QStringLiteral("Failed to send the remote start command.")
                : QStringLiteral("远程开始记录命令发送失败。");
        }
        return seq != 0;
    }

    const bool started = startRecordingSession(state_->scheduled_recording_selection_, true) &&
                         state_->recording_service_->isActive();
    if (!started && failureReason)
    {
        *failureReason = state_->is_english_
            ? QStringLiteral("Local recording session failed to open.")
            : QStringLiteral("本地记录会话打开失败。");
    }
    return started;
}

bool MainWindow::tryStopScheduledRecording()
{
    if (isUiTestMode())
    {
        resetUiTestRecording();
        updateRecordingStatusLabel();
        publishUiTestEvent(QStringLiteral("ui_test_scheduled_recording_stopped"),
                           state_->is_english_ ? QStringLiteral("Simulated scheduled recording stopped")
                                               : QStringLiteral("模拟定时记录已停止"));
        return true;
    }
    if (isRemoteSkyMode())
    {
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
        {
            return false;
        }
        QString correlationId;
        const quint16 seq = state_->remote_sky_controller_->sendCommand(VaporView::CommandId::StopRecording, {}, &correlationId);
        if (seq != 0)
        {
            const VaporView::ScopedLogContext logContext({correlationId, {}});
            publishGroundLog(VaporView::LogLevel::Info,
                             QStringLiteral("session.recording"),
                             QStringLiteral("scheduled_recording_stop_command_sent"),
                             QStringLiteral("定时记录停止命令已发送。"),
                             {{QStringLiteral("execution_path"), QStringLiteral("remote_sky")},
                              {QStringLiteral("command"), VaporView::commandIdName(VaporView::CommandId::StopRecording)},
                              {QStringLiteral("command_seq"), seq},
                              {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        }
        return seq != 0;
    }

    if (state_->recording_service_->isSessionOpen())
    {
        stopRecording(true);
    }
    return true;
}

void MainWindow::onScheduledRecordingTick()
{
    if (state_->recording_schedule_controller_)
    {
        state_->recording_schedule_controller_->tick();
    }
}

void MainWindow::onScheduledRecordingClicked()
{
    QDialog dialog(this);
    dialog.setWindowTitle(state_->is_english_ ? QStringLiteral("Scheduled Recording")
                                      : QStringLiteral("定时记录"));

    auto *dialogLayout = new QVBoxLayout(&dialog);
    dialogLayout->setContentsMargins(0, 0, 0, 0);
    dialogLayout->setSpacing(0);

    auto *bodyWidget = new QWidget(&dialog);
    auto *rootLayout = new QVBoxLayout(bodyWidget);
    rootLayout->setContentsMargins(16, 14, 16, 14);
    rootLayout->setSpacing(12);
    dialogLayout->addWidget(bodyWidget);

    if (state_->recording_schedule_controller_ && state_->recording_schedule_controller_->isActive())
    {
        auto *summaryLabel = new QLabel(state_->recording_schedule_controller_->summary(state_->is_english_), bodyWidget);
        summaryLabel->setWordWrap(true);
        summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rootLayout->addWidget(summaryLabel);
    }

    const int scheduledLabelWidth = scalePixels(state_->is_english_ ? 142 : 84);
    auto createScheduledRowLabel = [scheduledLabelWidth](const QString& text, QWidget *parent) {
        auto *label = new QLabel(text, parent);
        label->setFixedWidth(scheduledLabelWidth);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        return label;
    };
    auto createScheduledRow = [&createScheduledRowLabel](QWidget *parent,
                                                         const QString& labelText,
                                                         QWidget *field,
                                                         bool expandField = true) {
        auto *row = new QWidget(parent);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        layout->addWidget(createScheduledRowLabel(labelText, row), 0, Qt::AlignVCenter);
        if (expandField)
        {
            QSizePolicy policy = field->sizePolicy();
            policy.setHorizontalPolicy(QSizePolicy::Expanding);
            field->setSizePolicy(policy);
            layout->addWidget(field, 1);
        }
        else
        {
            layout->addWidget(field, 0, Qt::AlignLeft | Qt::AlignVCenter);
            layout->addStretch(1);
        }
        return row;
    };

    auto *modeCombo = new VaporView::SingleLevelPopupComboBox(bodyWidget);
    modeCombo->addItem(state_->is_english_ ? QStringLiteral("Interval schedule") : QStringLiteral("周期执行"));
    modeCombo->addItem(state_->is_english_ ? QStringLiteral("Start at local time") : QStringLiteral("指定时间点"));
    modeCombo->setMaxVisibleItems(2);
    for (int i = 0; i < modeCombo->count(); ++i)
    {
        modeCombo->setItemData(i, QSize(0, scalePixels(42)), Qt::SizeHintRole);
    }
    auto applyModeComboPopupStyle = [this, modeCombo]() {
        configureComboPopup(modeCombo);
    };
    applyModeComboPopupStyle();
    rootLayout->addWidget(createScheduledRow(bodyWidget,
                                             state_->is_english_ ? QStringLiteral("Mode:") : QStringLiteral("模式:"),
                                             modeCombo));

    auto makeScheduledSpinStyle = []() {
        return QStringLiteral(
            "QSpinBox::up-button:hover, QSpinBox::down-button:hover, QDateTimeEdit::up-button:hover, QDateTimeEdit::down-button:hover, "
            "QSpinBox::up-button:pressed, QSpinBox::down-button:pressed, QDateTimeEdit::up-button:pressed, QDateTimeEdit::down-button:pressed, "
            "QSpinBox::up-button:disabled, QSpinBox::down-button:disabled, QDateTimeEdit::up-button:disabled, QDateTimeEdit::down-button:disabled { background-color: transparent; }");
    };
    const QString scheduledSpinStyle = makeScheduledSpinStyle();
    auto createDurationInput = [this, scheduledSpinStyle](QWidget *parent, QSpinBox *&hours, QSpinBox *&minutes, QSpinBox *&seconds) {
        auto *widget = new QWidget(parent);
        auto *layout = new QHBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        hours = new QSpinBox(widget);
        minutes = new QSpinBox(widget);
        seconds = new QSpinBox(widget);
        for (QSpinBox *spin : {hours, minutes, seconds})
        {
            spin->setButtonSymbols(QAbstractSpinBox::UpDownArrows);
            spin->setAlignment(Qt::AlignRight);
            spin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            spin->setStyleSheet(scheduledSpinStyle);
        }
        hours->setRange(0, 999);
        minutes->setRange(0, 59);
        seconds->setRange(0, 59);
        hours->setSuffix(state_->is_english_ ? QStringLiteral(" h") : QStringLiteral(" 时"));
        minutes->setSuffix(state_->is_english_ ? QStringLiteral(" m") : QStringLiteral(" 分"));
        seconds->setSuffix(state_->is_english_ ? QStringLiteral(" s") : QStringLiteral(" 秒"));
        layout->addWidget(hours, 1);
        layout->addWidget(minutes, 1);
        layout->addWidget(seconds, 1);
        return widget;
    };

    QSpinBox *durationHours = nullptr;
    QSpinBox *durationMinutes = nullptr;
    QSpinBox *durationSeconds = nullptr;
    rootLayout->addWidget(createScheduledRow(bodyWidget,
                                             state_->is_english_ ? QStringLiteral("Record duration:")
                                                         : QStringLiteral("记录时长:"),
                                             createDurationInput(bodyWidget, durationHours, durationMinutes, durationSeconds)));

    auto setDurationValue = [](QSpinBox *hours, QSpinBox *minutes, QSpinBox *seconds, int totalSeconds) {
        totalSeconds = std::max(0, totalSeconds);
        if (hours) hours->setValue(totalSeconds / 3600);
        if (minutes) minutes->setValue((totalSeconds % 3600) / 60);
        if (seconds) seconds->setValue(totalSeconds % 60);
    };
    auto readDurationValue = [](QSpinBox *hours, QSpinBox *minutes, QSpinBox *seconds) {
        return (hours ? hours->value() : 0) * 3600 +
               (minutes ? minutes->value() : 0) * 60 +
               (seconds ? seconds->value() : 0);
    };
    setDurationValue(durationHours,
                     durationMinutes,
                     durationSeconds,
                     state_->recording_schedule_controller_->durationSeconds());

    auto *stack = new QStackedWidget(bodyWidget);

    auto *intervalPage = new QWidget(stack);
    auto *intervalLayout = new QVBoxLayout(intervalPage);
    intervalLayout->setContentsMargins(0, 0, 0, 0);
    intervalLayout->setSpacing(12);
    auto makeScheduledToggleStyle = [this]() {
        const QString textColor = appThemeColorName(state_->dark_theme_enabled_ ? AppThemeColor::TextStrong : AppThemeColor::Text,
                                                    state_->dark_theme_enabled_);
        return QStringLiteral(
            "QToolButton { background-color: transparent; border: 0px; border-radius: 0px; color: %1; padding: 2px 4px; margin: 0px; }"
            "QToolButton:checked, QToolButton:pressed, QToolButton:focus { background-color: transparent; border: 0px; }"
            "QToolButton:hover { background-color: %2; border-radius: 6px; }"
            "QToolButton::menu-indicator { image: none; width: 0px; height: 0px; }")
                .arg(textColor, appThemeColorName(AppThemeColor::TitleBarHover, state_->dark_theme_enabled_));
    };
    const QString scheduledToggleStyle = makeScheduledToggleStyle();
    auto updateScheduledToggleIcon = [this](QToolButton *button) {
        if (!button)
        {
            return;
        }
        button->setIcon(createLucideIcon(button->isChecked()
            ? QStringLiteral("square-check-big")
            : QStringLiteral("square"),
            appThemeColor(AppThemeColor::Primary, state_->dark_theme_enabled_)));
        button->setIconSize(QSize(26, 26));
    };
    auto createScheduledToggle = [scheduledToggleStyle, updateScheduledToggleIcon](const QString& text, QWidget *parent) {
        auto *button = new QToolButton(parent);
        button->setText(text);
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        button->setStyleSheet(scheduledToggleStyle);
        updateScheduledToggleIcon(button);
        QObject::connect(button, &QToolButton::toggled, button, [button, updateScheduledToggleIcon]() {
            updateScheduledToggleIcon(button);
        });
        return button;
    };

    QSpinBox *intervalHours = nullptr;
    QSpinBox *intervalMinutes = nullptr;
    QSpinBox *intervalSeconds = nullptr;
    intervalLayout->addWidget(createScheduledRow(intervalPage,
                                                 state_->is_english_ ? QStringLiteral("Interval:")
                                                             : QStringLiteral("间隔时长:"),
                                                 createDurationInput(intervalPage, intervalHours, intervalMinutes, intervalSeconds)));
    setDurationValue(intervalHours,
                     intervalMinutes,
                     intervalSeconds,
                     state_->recording_schedule_controller_->intervalSeconds());

    auto *immediateCheck = createScheduledToggle(state_->is_english_ ? QStringLiteral("Start first round immediately")
                                                             : QStringLiteral("首次立即开始"),
                                                 intervalPage);
    immediateCheck->setObjectName("scheduledRecordingImmediate");
    immediateCheck->setChecked(true);
    intervalLayout->addWidget(createScheduledRow(intervalPage, QString(), immediateCheck, false));

    auto *countWidget = new QWidget(intervalPage);
    auto *countLayout = new QHBoxLayout(countWidget);
    countLayout->setContentsMargins(0, 0, 0, 0);
    countLayout->setSpacing(10);
    auto *loopCheck = createScheduledToggle(state_->is_english_ ? QStringLiteral("Loop until canceled")
                                                        : QStringLiteral("循环直到取消"),
                                            countWidget);
    auto *fixedCheck = createScheduledToggle(state_->is_english_ ? QStringLiteral("Fixed count")
                                                         : QStringLiteral("固定次数"),
                                             countWidget);
    auto *countGroup = new QButtonGroup(countWidget);
    countGroup->setExclusive(true);
    countGroup->addButton(loopCheck);
    countGroup->addButton(fixedCheck);
    auto *countSpin = new QSpinBox(countWidget);
    countSpin->setRange(1, 999);
    countSpin->setValue(std::clamp(state_->recording_schedule_controller_->totalRuns(), 1, 999));
    countSpin->setEnabled(state_->recording_schedule_controller_->fixedCountEnabled());
    countSpin->setStyleSheet(scheduledSpinStyle);
    loopCheck->setChecked(!state_->recording_schedule_controller_->fixedCountEnabled());
    fixedCheck->setChecked(state_->recording_schedule_controller_->fixedCountEnabled());
    QObject::connect(fixedCheck, &QToolButton::toggled, countSpin, &QWidget::setEnabled);
    countLayout->addWidget(loopCheck);
    countLayout->addWidget(fixedCheck);
    countLayout->addWidget(countSpin);
    countLayout->addStretch(1);
    intervalLayout->addWidget(createScheduledRow(intervalPage,
                                                 state_->is_english_ ? QStringLiteral("Repeat:")
                                                             : QStringLiteral("重复:"),
                                                 countWidget));
    intervalLayout->addStretch(1);
    stack->addWidget(intervalPage);

    auto *fixedTimePage = new QWidget(stack);
    auto *fixedTimeLayout = new QVBoxLayout(fixedTimePage);
    fixedTimeLayout->setContentsMargins(0, 0, 0, 0);
    fixedTimeLayout->setSpacing(12);
    auto *fixedTimeEdit = new QDateTimeEdit(fixedTimePage);
    fixedTimeEdit->setCalendarPopup(true);
    fixedTimeEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    fixedTimeEdit->setDateTime(state_->recording_schedule_controller_->mode() == RecordingScheduleController::Mode::FixedTime &&
                                   state_->recording_schedule_controller_->nextStartTime().isValid()
                               ? state_->recording_schedule_controller_->nextStartTime()
                               : QDateTime::currentDateTime().addSecs(5 * 60));
    fixedTimeEdit->setStyleSheet(scheduledSpinStyle);
    fixedTimeLayout->addWidget(createScheduledRow(fixedTimePage,
                                                  state_->is_english_ ? QStringLiteral("Start time:")
                                                              : QStringLiteral("开始时间:"),
                                                  fixedTimeEdit));
    fixedTimeLayout->addStretch(1);
    stack->addWidget(fixedTimePage);
    rootLayout->addWidget(stack);

    auto applyScheduledDialogLocalStyle = [applyModeComboPopupStyle,
                                           makeScheduledSpinStyle,
                                           makeScheduledToggleStyle,
                                           durationHours,
                                           durationMinutes,
                                           durationSeconds,
                                           intervalHours,
                                           intervalMinutes,
                                           intervalSeconds,
                                           countSpin,
                                           fixedTimeEdit,
                                           immediateCheck,
                                           loopCheck,
                                           fixedCheck,
                                           updateScheduledToggleIcon]() {
        applyModeComboPopupStyle();

        const QString spinStyle = makeScheduledSpinStyle();
        for (QSpinBox *spin : {durationHours, durationMinutes, durationSeconds,
                               intervalHours, intervalMinutes, intervalSeconds,
                               countSpin})
        {
            if (spin)
            {
                spin->setStyleSheet(spinStyle);
            }
        }
        if (fixedTimeEdit)
        {
            fixedTimeEdit->setStyleSheet(spinStyle);
        }

        const QString toggleStyle = makeScheduledToggleStyle();
        for (QToolButton *button : {immediateCheck, loopCheck, fixedCheck})
        {
            if (button)
            {
                button->setStyleSheet(toggleStyle);
                updateScheduledToggleIcon(button);
            }
        }
    };
    applyScheduledDialogLocalStyle();
    if (state_->theme_toggle_action_)
    {
        QObject::connect(state_->theme_toggle_action_, &QAction::changed, &dialog,
                         [applyScheduledDialogLocalStyle]() {
                             applyScheduledDialogLocalStyle();
                         });
    }

    modeCombo->setCurrentIndex(
        state_->recording_schedule_controller_->mode() == RecordingScheduleController::Mode::FixedTime ? 1 : 0);
    stack->setCurrentIndex(modeCombo->currentIndex());
    QObject::connect(modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     stack, &QStackedWidget::setCurrentIndex);

    auto *panel = new RecordingSelectionPanel(bodyWidget, state_->is_english_,
        state_->recording_schedule_controller_->isActive() ? state_->scheduled_recording_selection_ : recordingPreference());
    rootLayout->addWidget(panel, 1);
    auto *buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, bodyWidget);
    panel->validateWith([panel, buttonBox] {
        buttonBox->button(QDialogButtonBox::Ok)->setEnabled(panel->selection().any());
    });
    if (!state_->is_english_)
    {
        if (auto *okButton = buttonBox->button(QDialogButtonBox::Ok))
        {
            okButton->setText(QStringLiteral("确定"));
        }
        if (auto *cancelButton = buttonBox->button(QDialogButtonBox::Cancel))
        {
            cancelButton->setText(QStringLiteral("取消"));
        }
    }
    QPushButton *cancelScheduleButton = nullptr;
    if (state_->recording_schedule_controller_->isActive())
    {
        cancelScheduleButton = buttonBox->addButton(state_->is_english_ ? QStringLiteral("Cancel Schedule")
                                                                : QStringLiteral("取消定时"),
                                                    QDialogButtonBox::DestructiveRole);
        QObject::connect(cancelScheduleButton, &QPushButton::clicked, &dialog, [this, &dialog]() {
            state_->recording_schedule_controller_->cancel(true);
            dialog.reject();
        });
    }
    QObject::connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttonBox, &QDialogButtonBox::accepted, &dialog, [this,
                                                                       &dialog,
                                                                       panel,
                                                                       modeCombo,
                                                                       durationHours,
                                                                       durationMinutes,
                                                                       durationSeconds,
                                                                       intervalHours,
                                                                       intervalMinutes,
                                                                       intervalSeconds,
                                                                       immediateCheck,
                                                                       fixedCheck,
                                                                       countSpin,
                                                                       fixedTimeEdit,
                                                                       readDurationValue]() {
        const auto selection = panel->selection();
        if (!selection.any()) return;
        const int recordDuration = readDurationValue(durationHours, durationMinutes, durationSeconds);
        if (recordDuration <= 0)
        {
            QMessageBox::warning(&dialog,
                                 state_->is_english_ ? QStringLiteral("Scheduled Recording") : QStringLiteral("定时记录"),
                                 state_->is_english_ ? QStringLiteral("Record duration must be at least 1 second.")
                                             : QStringLiteral("记录时长至少需要 1 秒。"));
            return;
        }

        const QDateTime now = QDateTime::currentDateTime();
        auto configure = [&](const RecordingScheduleController::Configuration& configuration) {
            state_->scheduled_recording_selection_ = selection;
            saveRecordingPreference(selection);
            state_->recording_schedule_controller_->configure(configuration, now);
        };
        if (modeCombo->currentIndex() == 0)
        {
            const int intervalDuration = readDurationValue(intervalHours, intervalMinutes, intervalSeconds);
            if (intervalDuration <= 0)
            {
                QMessageBox::warning(&dialog,
                                     state_->is_english_ ? QStringLiteral("Scheduled Recording") : QStringLiteral("定时记录"),
                                     state_->is_english_ ? QStringLiteral("Interval must be at least 1 second.")
                                                 : QStringLiteral("间隔时长至少需要 1 秒。"));
                return;
            }
            RecordingScheduleController::Configuration configuration;
            configuration.mode = RecordingScheduleController::Mode::Interval;
            configuration.durationSeconds = recordDuration;
            configuration.intervalSeconds = intervalDuration;
            configuration.fixedCountEnabled = fixedCheck && fixedCheck->isChecked();
            configuration.totalRuns = countSpin ? countSpin->value() : 1;
            configuration.firstStartTime = immediateCheck && immediateCheck->isChecked()
                ? now
                : now.addSecs(intervalDuration);
            configure(configuration);
            state_->recording_schedule_controller_->tick(now);
            dialog.accept();
            return;
        }

        const QDateTime startTime = fixedTimeEdit ? fixedTimeEdit->dateTime() : QDateTime();
        if (!startTime.isValid() || startTime < now)
        {
            QMessageBox::warning(&dialog,
                                 state_->is_english_ ? QStringLiteral("Scheduled Recording") : QStringLiteral("定时记录"),
                                 state_->is_english_ ? QStringLiteral("Start time must be in the future.")
                                             : QStringLiteral("开始时间必须晚于当前时间。"));
            return;
        }
        RecordingScheduleController::Configuration configuration;
        configuration.mode = RecordingScheduleController::Mode::FixedTime;
        configuration.durationSeconds = recordDuration;
        configuration.intervalSeconds = 1;
        configuration.fixedCountEnabled = true;
        configuration.totalRuns = 1;
        configuration.firstStartTime = startTime;
        configure(configuration);
        dialog.accept();
    });

    rootLayout->addWidget(buttonBox);
    VaporView::installCustomTitleBar(&dialog, false);
    dialog.resize(QSize(scalePixels(state_->is_english_ ? 620 : 530), scalePixels(740))
                      .boundedTo(screen()->availableGeometry().size() * 0.9));
    dialog.exec();
    updateScheduledRecordingAction();
}

QString MainWindow::prepareGatewayListenerCommand(VaporView::CommandId command, QByteArray& payload, QString& detail)
{
    if (isUiTestMode() || !isRemoteSkyMode() || !state_->remote_sky_controller_ ||
        !state_->remote_sky_controller_->isOpen())
        return QStringLiteral("disconnected");

    if (command != VaporView::CommandId::StartRecording)
        return {};
    if (activeRecordingConfirmation(this) ||
        state_->remote_recording_state_ == 1 || state_->epsilon_reconfigure_in_progress_ ||
        (state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending()))
        return QStringLiteral("device-busy");

    if (!prepareRemoteCalibration(state_->calibration_service_, state_->remote_recording_state_ == 2,
                                  recordingPreference(), payload, &detail))
    {
        publishGroundLog(VaporView::LogLevel::Warning, QStringLiteral("session.recording"),
                         QStringLiteral("calibration_start_rejected"), detail);
        return QStringLiteral("calibration-required");
    }
    return {};
}

void MainWindow::onStartRecordingClicked()
{
    if (isUiTestMode())
    {
        startRecordingSession();
        return;
    }
    if (activeRecordingConfirmation(this)) return;

    const bool remote = isRemoteSkyMode();
    bool resuming = false;
    quint64 remoteGeneration = 0;
    if (remote)
    {
        if (state_->epsilon_reconfigure_in_progress_ ||
            (state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending()))
        {
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("session.recording"),
                             QStringLiteral("session_recording_rejected_epsilon_operation"),
                             QStringLiteral("EPSILON 设备操作尚未完成，暂时不能开始记录。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("DEVICE_BUSY")}});
            return;
        }
        if (!state_->remote_sky_controller_ || !state_->remote_sky_controller_->isOpen())
        {
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("session.recording"),
                             QStringLiteral("session_recording_rejected_dependency_unavailable"),
                             QStringLiteral("开始记录前请先连接天空端数传。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("DEPENDENCY_UNAVAILABLE")},
                              {QStringLiteral("dependency"), QStringLiteral("remote_sky_telemetry")},
                              {QStringLiteral("mode"), QStringLiteral("remote_sky")},
                              {QStringLiteral("ui_dedupe_key"), QStringLiteral("recording:remote_sky:not_connected")}});
            return;
        }
        if (state_->remote_recording_state_ == 1) return;
        remoteGeneration = state_->remote_sky_controller_->linkGeneration();
        resuming = state_->remote_recording_state_ == 2;
    }
    else
    {
        const bool tcpConnected = state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected();
        if (!state_->is_connected_ && !state_->fpga_ready_ && !tcpConnected)
        {
            publishGroundLog(VaporView::LogLevel::Warning,
                             QStringLiteral("session.recording"),
                             QStringLiteral("session_recording_rejected_no_source"),
                             QStringLiteral("开始记录前，至少需要一个串口设备在线或 TCP 波形链路已连接。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("NO_RECORDING_SOURCE_CONNECTED")},
                              {QStringLiteral("mode"), QStringLiteral("local")},
                              {QStringLiteral("serial_connected"), state_->is_connected_},
                              {QStringLiteral("tcp_wave_connected"), tcpConnected},
                              {QStringLiteral("ui_dedupe_key"), QStringLiteral("recording:local:no_source")}});
            return;
        }
        if (state_->recording_service_->isSessionOpen() && !state_->recording_service_->isPaused()) return;
        resuming = state_->recording_service_->isSessionOpen();
    }

    auto start = [this, remote, remoteGeneration, resuming](const RecordingSelection& selection) -> QString {
        const QString stateChanged = state_->is_english_
            ? QStringLiteral("The recording source or session state changed. Check the connection and try again.")
            : QStringLiteral("记录数据源或会话状态已变化，请检查连接后重试。");
        if (remote != isRemoteSkyMode()) return stateChanged;
        if (!remote)
        {
            if (state_->recording_service_->isSessionOpen() != resuming ||
                state_->recording_service_->isPaused() != resuming ||
                !(state_->is_connected_ || state_->fpga_ready_ ||
                  (state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected())) ||
                state_->fpgaUiBusy() || state_->connection_attempt_in_progress_ ||
                state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_)
                return stateChanged;
            if (startRecordingSession(selection)) return {};
            if (const auto *dialog = activeRecordingConfirmation(this); dialog && !dialog->startError.isEmpty())
                return dialog->startError;
            return state_->is_english_ ? QStringLiteral("Local recording could not start. See the recording log.")
                                       : QStringLiteral("无法启动本地记录，请查看记录日志。");
        }

        auto *controller = state_->remote_sky_controller_.get();
        if (!controller || !controller->isOpen() ||
            controller->linkGeneration() != remoteGeneration ||
            state_->remote_recording_state_ != (resuming ? 2 : 0) ||
            state_->epsilon_reconfigure_in_progress_ ||
            (state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending()))
            return stateChanged;

        QByteArray calibrationPayload;
        QString calibrationError;
        if (!prepareRemoteCalibration(state_->calibration_service_, resuming, selection, calibrationPayload, &calibrationError))
        {
            publishGroundLog(VaporView::LogLevel::Warning, QStringLiteral("session.recording"),
                             QStringLiteral("calibration_start_rejected"), calibrationError);
            return calibrationError;
        }
        const quint16 sequence = controller->sendCommand(VaporView::CommandId::StartRecording, calibrationPayload);
        if (!sequence)
        {
            if (!resuming) state_->calibration_service_->finish();
            return state_->is_english_ ? QStringLiteral("Failed to send the remote start command.")
                                       : QStringLiteral("远程开始记录命令发送失败。");
        }

        return {};
    };

    if (resuming)
    {
        const QString error = start({});
        if (!error.isEmpty())
            publishGroundLog(VaporView::LogLevel::Warning, QStringLiteral("session.recording"),
                             QStringLiteral("calibration_start_rejected"), error);
        return;
    }
    const auto calibration = state_->calibration_service_->view();
    if (calibration.locked || calibration.acquiring)
    {
        publishGroundLog(VaporView::LogLevel::Warning, QStringLiteral("session.recording"),
                         QStringLiteral("calibration_start_rejected"),
                         QStringLiteral("录制前请先结束定标采集或未结束的 Session。"));
        return;
    }
    auto *dialog = showRecordingCalibrationDialog(this, state_->calibration_service_, state_->is_english_,
                                                   state_->dark_theme_enabled_, std::move(start));
    connect(dialog, &QDialog::finished, this, [this] { updateRecordingActionStates(); });
    updateRecordingActionStates();
}

void MainWindow::onPauseRecordingClicked()
{
    if (isUiTestMode())
    {
        if (state_->ui_test_recording_state_ == 1)
        {
            pauseUiTestRecording();
            updateRecordingStatusLabel();
            publishUiTestEvent(QStringLiteral("ui_test_recording_paused"),
                               state_->is_english_ ? QStringLiteral("Simulated recording paused")
                                                   : QStringLiteral("模拟记录已暂停"));
        }
        return;
    }
    if (isRemoteSkyMode())
    {
        if (state_->remote_sky_controller_) state_->remote_sky_controller_->sendCommand(VaporView::CommandId::PauseRecording);
        return;
    }
    pauseRecordingSession(true);
}

void MainWindow::onStopRecordingClicked()
{
    if (isUiTestMode())
    {
        resetUiTestRecording();
        updateRecordingStatusLabel();
        publishUiTestEvent(QStringLiteral("ui_test_recording_stopped"),
                           state_->is_english_ ? QStringLiteral("Simulated recording stopped")
                                               : QStringLiteral("模拟记录已停止"));
        return;
    }
    if (isRemoteSkyMode())
    {
        if (state_->remote_sky_controller_) state_->remote_sky_controller_->sendCommand(VaporView::CommandId::StopRecording);
        return;
    }
    stopRecording(true);
}

void MainWindow::pauseRecordingSession(bool announce)
{
    const QString sessionDirectory = state_->recording_service_->status().sessionDirectory;
    const VaporView::ScopedLogContext logContext({QUuid::createUuid().toString(QUuid::WithoutBraces), sessionDirectory});
    if (!state_->recording_service_->pause())
    {
        return;
    }
    updateRecordingStatusLabel();
    if (announce)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("session.recording"),
                         QStringLiteral("session_recording_paused"),
                         QStringLiteral("已暂停记录会话。"),
                         {{QStringLiteral("session_directory"), sessionDirectory},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::stopRecording(bool announce)
{
    VV_UI_STALL_SPAN("Recording::stop");
    const auto beforeStop = state_->recording_service_->status();
    const VaporView::LogContext operationContext{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                                 beforeStop.sessionOpen ? beforeStop.sessionDirectory : QString()};
    const VaporView::ScopedLogContext logContext(operationContext);
    if (beforeStop.sessionOpen)
    {
        if (!state_->recording_service_->appendEvent(QStringLiteral("info"), QStringLiteral("Recording stop requested.")))
        {
            VaporView::LogService::withCurrentInstance([&](VaporView::LogService& logService) {
                logService.publish(VaporView::LogLevel::Error,
                                   QStringLiteral("Ground"),
                                   QStringLiteral("session.write"),
                                   QStringLiteral("无法写入记录停止摘要。"),
                                   {{QStringLiteral("event"), QStringLiteral("recording_stop_summary_append_failed")},
                                    {QStringLiteral("error_code"), QStringLiteral("RECORDING_STOP_SUMMARY_APPEND_FAILED")}},
                                   operationContext.correlationId, beforeStop.sessionDirectory);
            });
        }
    }
    if (beforeStop.sessionOpen && isFpgaRelayPath() && state_->recording_status_view_) {
        state_->recording_status_view_->setStatusText(state_->is_english_ ? "Local · Saving…" : "本地 · 正在保存…");
        state_->recording_status_view_->repaint();
    }
    const auto summary = state_->recording_service_->stop();
    updateRecordingStatusLabel();
    if (announce && summary.hadOpenSession)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("session.recording"),
                         QStringLiteral("session_recording_stopped"),
                         QStringLiteral("记录会话已结束。"),
                         {{QStringLiteral("sensor_rows"), static_cast<qulonglong>(summary.sensorRows)},
                          {QStringLiteral("waveform_frames"), static_cast<qulonglong>(summary.waveformFrames)},
                          {QStringLiteral("session_directory"), summary.sessionDirectory},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}
void MainWindow::onTcpRawWaveFrameReady(quint64 timestampUs,
                                        QByteArray rawSignalPayload,
                                        QByteArray harmonicPayload,
                                        VaporView::TcpFloatEncoding floatEncoding)
{
    if (isUiTestMode())
    {
        return;
    }
    state_->recording_service_->recordTcpWaveFrame(timestampUs,
                                           rawSignalPayload,
                                           harmonicPayload,
                                           floatEncoding);
}
void MainWindow::updateRecordingActionStates()
{
    if (isUiTestMode())
    {
        const std::array devices{VaporView::SkyDeviceId::Epsilon, VaporView::SkyDeviceId::Ptb,
                                 VaporView::SkyDeviceId::Hc2a, VaporView::SkyDeviceId::Lidar,
                                 VaporView::SkyDeviceId::TemperatureController, VaporView::SkyDeviceId::WaveTcp};
        const bool anyConnected = std::any_of(devices.cbegin(), devices.cend(),
            [this](VaporView::SkyDeviceId device) {
                return state_->ui_test_model_->deviceState(device) == VaporView::DeviceState::Connected;
            });
        if (state_->start_recording_btn_) state_->start_recording_btn_->setEnabled(anyConnected && state_->ui_test_recording_state_ != 1);
        if (state_->pause_recording_btn_) state_->pause_recording_btn_->setEnabled(state_->ui_test_recording_state_ == 1);
        if (state_->stop_recording_btn_) state_->stop_recording_btn_->setEnabled(state_->ui_test_recording_state_ != 0);
        updateScheduledRecordingAction();
        return;
    }
    const bool starting = activeRecordingConfirmation(this);
    if (isRemoteSkyMode())
    {
        const bool linkOpen = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
        const bool recordingActive = state_->remote_recording_state_ == 1;
        const bool recordingPaused = state_->remote_recording_state_ == 2;
        const bool epsilonBusy = state_->epsilon_reconfigure_in_progress_ ||
            (state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending());
        if (state_->start_recording_btn_) state_->start_recording_btn_->setEnabled(linkOpen && !recordingActive && !epsilonBusy && !starting);
        if (state_->pause_recording_btn_) state_->pause_recording_btn_->setEnabled(linkOpen && recordingActive);
        if (state_->stop_recording_btn_) state_->stop_recording_btn_->setEnabled(linkOpen && (recordingActive || recordingPaused));
        updateScheduledRecordingAction();
        return;
    }

    const bool tcpConnected = state_->tcp_wave_panel_ && state_->tcp_wave_panel_->isConnected();
    const bool recordingSourceAvailable = state_->is_connected_ || state_->fpga_ready_ || tcpConnected;
    const bool sessionOpen = state_->recording_service_->isSessionOpen();
    const bool recordingPaused = state_->recording_service_->isPaused();
    const bool recordingActive = state_->recording_service_->isActive();
    const bool uiBusy = state_->fpgaUiBusy() || state_->connection_attempt_in_progress_ || state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_;
    const bool canStart = recordingSourceAvailable && !uiBusy && !starting && (!sessionOpen || recordingPaused);
    const bool canPause = !uiBusy && recordingActive;
    const bool canStop = sessionOpen && !uiBusy;

    if (state_->start_recording_btn_)
    {
        state_->start_recording_btn_->setEnabled(canStart);
    }
    if (state_->pause_recording_btn_)
    {
        state_->pause_recording_btn_->setEnabled(canPause);
    }
    if (state_->stop_recording_btn_)
    {
        state_->stop_recording_btn_->setEnabled(canStop);
    }
    updateScheduledRecordingAction();
}
