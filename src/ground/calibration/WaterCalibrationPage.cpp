#include "ground/widgets/LayoutRefresh.h"
#include <tuple>
#include "ground/widgets/NavigationTabs.h"
#include <optional>
#include "WaterCalibrationPage.h"
#include "shared/WaterCalibrationUnits.h"
#include "CalibrationService.h"
#include "CalibrationReviewPlot.h"
#include "ground/widgets/CustomTitleBar.h"
#include "ground/widgets/LabelTextSelection.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/TopLevelCardStyle.h"
#include "LogService.h"
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QTimeZone>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QFileDialog>
#include <QFile>
#include <QTimer>
#include <QPersistentModelIndex>
#include <QDir>
#include <QCoreApplication>
#include <climits>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QListWidgetItem>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QScopeGuard>
#include <QStackedWidget>
#include <QStyle>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QResizeEvent>
#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <cmath>

namespace VaporView::Ground::Calibration
{
namespace
{
class StageSecondsBox final : public QDoubleSpinBox
{
protected:
    QString textFromValue(double value) const override
    {
        auto text = QDoubleSpinBox::textFromValue(value);
        if (text.contains(locale().decimalPoint())) {
            while (text.endsWith(locale().zeroDigit())) text.chop(1);
            if (text.endsWith(locale().decimalPoint())) text.chop(locale().decimalPoint().size());
        }
        return text;
    }
};

QPushButton *button(const QString& text,const char *id,QLayout *row,std::function<void()> action)
{
    auto *b=new QPushButton(text);b->setObjectName(QLatin1String(id));row->addWidget(b);
    QObject::connect(b,&QPushButton::clicked,b,[action]{action();});return b;
}
class StageHeader final : public QHeaderView
{
public:
    explicit StageHeader(QWidget *parent) : QHeaderView(Qt::Horizontal, parent)
    {
        setSectionResizeMode(QHeaderView::Fixed);
        connect(this, &QHeaderView::sectionResized, this, [this](int col) {
            if (col == 6 || col == 7) resizeNote();
        });
    }

    void setNoteMinimumWidth(int width)
    {
        noteMinimumWidth_ = width;
        resizeNote();
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QHeaderView::resizeEvent(event);
        resizeNote();
    }

private:
    void resizeNote()
    {
        const int note = count() - 1;
        if (note >= 0)
            resizeSection(note, qMax(noteMinimumWidth_, viewport()->width() - sectionPosition(note)));
    }

    int noteMinimumWidth_ = 96;
};

QTableWidget *table(const QStringList& columns,QWidget *parent)
{
    auto *t=new QTableWidget(0,columns.size(),parent);t->setHorizontalHeaderLabels(columns);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setAlternatingRowColors(true);t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    t->horizontalHeader()->setStretchLastSection(true);t->verticalHeader()->setVisible(false);return t;
}
void cell(QTableWidget *t,int r,int c,const QString& text) {t->setItem(r,c,new QTableWidgetItem(text));}
QString durationSeconds(quint64 ms)
{
    return ms % 1000 ? QString::number(ms / 1000.0, 'f', 3).remove(QRegularExpression("0+$"))
                     : QString::number(ms / 1000);
}
QString statusText(const QString& s)
{
    static const QMap<QString,QString> names{{"pending",QStringLiteral("待采集")},{"acquiring",QStringLiteral("采集中")},
        {"paused",QStringLiteral("已暂停")},{"complete",QStringLiteral("完成")},{"incomplete",QStringLiteral("未完成")},{"abandoned",QStringLiteral("已废弃")}};
    return names.value(s,s);
}
struct StepGuide
{
    QString title;
    QString instructions;
};
const std::array<StepGuide, 6> StepGuides{{
    {QStringLiteral("创建任务"),
     QStringLiteral("在任务与采集填写任务名称，选择本次定标波长，填写本次气室有效光程（m），再点创建新任务。\n"
                    "继续之前保存的任务时，在草稿列表中选中对应任务，再点恢复草稿。")},
    {QStringLiteral("添加浓度阶段"),
     QStringLiteral("填写标气瓶上的已知浓度（积分定标使用 ppmv）、有效采集时长和备注，点添加阶段。按计划逐个添加，再检查浓度和顺序。\n"
                    "添加任一阶段后，此点即完成。拟合需要至少两个不同浓度，建议三个或更多；每阶段默认采满 600 秒有效时间。")},
    {QStringLiteral("逐阶段采集"),
     QStringLiteral("正常连接设备，等所选波长的最近 R 更新，并确认普通 Session 已停止。\n"
                    "选择对应阶段，换入标气，等气路和信号稳定后勾选确认，再点开始 / 继续采集。\n"
                    "等所选波长有效采集达到目标、阶段显示完成，再换下一档。暂停后核对数据与标气，重新确认稳定后继续。")},
    {QStringLiteral("审核采集数据"),
     QStringLiteral("在审核页逐阶段查看所选波长的趋势与样本。有异常点时，选点后点击排除选中点，原因可选。\n"
                    "核对各个阶段后，点确认审核完成。采集或排除记录变更后，重新核对数据。")},
    {QStringLiteral("波长拟合"),
     QStringLiteral("勾选阶段后点击拟合（阶段均值等权），核对所选波长的公式、残差、R²、RMSE 和标气覆盖范围。\n"
                    "至少需要两个不同的已完成浓度水平，并且各阶段要有可用样本。补采或修改审核记录后需要重新拟合。")},
    {QStringLiteral("生成定标文件"),
     QStringLiteral("在定标文件管理填写文件名，点击生成 .vcal。确认页面提示文件已生成。\n"
                    "正式测量时可在开始记录前核对或切换所用定标文件。")},
}};

std::array<bool, StepGuides.size()> completedSteps(const CalibrationProject& project)
{
    const bool hasStage = std::any_of(project.stages.cbegin(), project.stages.cend(), [](const auto& stage) {
        return stage.status != QStringLiteral("abandoned");
    });
    const auto waves = project.wavelengths();
    const bool fitted = std::all_of(waves.cbegin(), waves.cend(), [&](int wave) {
        const auto it = project.fits.constFind(wave);
        return it != project.fits.cend() && it->revision == project.revision;
    });
    return {!project.id.isEmpty(), hasStage, project.allStagesCollected(), project.reviewComplete,
            fitted, fitted && project.fileGenerated};
}

QPixmap stepIndicator(QToolButton *button, bool completed, bool dark)
{
    const int size = button->iconSize().width();
    const qreal dpr = button->devicePixelRatioF();
    QPixmap icon(qRound(size * dpr), qRound(size * dpr));
    icon.setDevicePixelRatio(dpr);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto color = appThemeColor(AppThemeColor::Primary, dark);
    painter.scale(size / 24.0, size / 24.0);
    painter.setPen(QPen(color, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    // Paths from the bundled Lucide check.svg and x.svg (24-unit view box).
    if (completed) {
        painter.drawPolyline(QPolygonF{{20, 6}, {9, 17}, {4, 12}});
    } else {
        painter.drawLine(18, 6, 6, 18);
        painter.drawLine(6, 6, 18, 18);
    }
    return icon;
}

QString stageRsd(const ConcentrationStage& stage, int wave)
{
    const auto& rows = stage.samples.value(wave);
    quint64 latest = 0;
    for (const auto& row : rows) latest = std::max(latest, row.feature.hostTimeUs);
    constexpr quint64 windowUs = 30'000'000;
    const auto stats = stage.statistics(wave, latest > windowUs ? latest - windowUs : 0);
    QString result = QStringLiteral("—");
    if (stats.used >= 2 && stats.mean != 0) {
        const double rsd = 100 * stats.standardDeviation / std::abs(stats.mean);
        if (std::isfinite(rsd)) result = QString::number(rsd, rsd >= 1e5 ? 'g' : 'f', rsd >= 1e5 ? 3 : 2) + '%';
    }
    return QStringLiteral("%1 nm · 30 秒 RSD %2").arg(wave).arg(result);
}
QString draftLabel(const CalibrationView& view, const QString& path)
{
    const auto created = QDateTime::fromString(view.draftCreatedUtc.value(path), Qt::ISODateWithMs).toLocalTime();
    const auto time = created.isValid() ? created.toString("yyyy-MM-dd HH:mm:ss.zzz") : QStringLiteral("未知");
    return QStringLiteral("创建于 %1 · %2").arg(time, QFileInfo(path).fileName());
}
QString formatFitFormula(const QJsonObject& fit)
{
    if (fit.isEmpty()) return QStringLiteral("—");
    const double a = fit.value(QStringLiteral("a")).toDouble();
    const double b = fit.value(QStringLiteral("b")).toDouble();
    return QStringLiteral("C = %1 × R %2 %3")
        .arg(a, 0, 'g', 9)
        .arg(b < 0 ? QStringLiteral("−") : QStringLiteral("+"))
        .arg(std::abs(b), 0, 'g', 9);
}

QString fitNumber(const QJsonValue& value, int precision = 7)
{
    return value.isDouble() ? QString::number(value.toDouble(), 'g', precision) : QStringLiteral("—");
}

QString recommendedStem(QString name, const QString& fitUtc)
{
    const auto time = QDateTime::fromString(fitUtc, Qt::ISODateWithMs).toLocalTime();
    name = name.trimmed();
    name.remove(QRegularExpression(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f\x7f])")));
    name.remove(QRegularExpression(QStringLiteral("(?:\\.vcal)+$"), QRegularExpression::CaseInsensitiveOption));
    name.remove(QRegularExpression(QStringLiteral("^(?:(?:816|1368)nm_)+"), QRegularExpression::CaseInsensitiveOption));
    name = name.left(10).trimmed();
    return name.isEmpty() ? time.toString("yyMMdd-HHmm") : name + '_' + time.toString("MMdd-HHmm");
}

QJsonObject pendingDocument(const CalibrationProject& project, const QMap<int, StageFit>& selection)
{
    QJsonObject fits, units;
    for (auto it = selection.cbegin(); it != selection.cend(); ++it) {
        const auto key = QString::number(it.key());
        fits.insert(key, it->toJson());
        units.insert(key, project.outputUnit(it.key()));
    }
    QJsonArray stages;
    for (const auto& stage : project.stages)
        stages.append(QJsonObject{{"id",stage.id},{"concentration",stage.concentration}});
    QJsonObject fields{{"name",project.name},{"wavelength_nm",project.wavelengthNm},{"fits",fits},
                       {"unit",project.unit},{"channel_units",units},{"stage_unit",project.stageUnit()},{"stages",stages}};
    if (project.unit == WaterCalibrationUnits::integratedColumn) fields.insert("cell_effective_path_m",project.cellPathM);
    return {{"project",fields},{"created_utc",QStringLiteral("生成写盘时确定")}};
}

QStringList documentStageLabels(const QJsonObject& document)
{
    QStringList values;
    const auto project = document.value(QStringLiteral("project")).toObject();
    QSet<QString> fittedStages;
    const auto fits = project["fits"].toObject();
    for (const auto& fit : fits)
        for (const auto& id : fit.toObject()["stage_ids"].toArray()) fittedStages.insert(id.toString());
    for (const auto& stage : project.value(QStringLiteral("stages")).toArray()) {
        const auto object = stage.toObject();
        if (!fittedStages.contains(object["id"].toString())) continue;
        values << QStringLiteral("%1 %2").arg(object.value(QStringLiteral("concentration")).toDouble(), 0, 'g', 8)
                                              .arg(project.value(QStringLiteral("stage_unit")).toString(
                                                  project.value(QStringLiteral("unit")).toString()));
    }
    return values;
}

// Chips keep their natural widths. The workspace scroll area uses heightForWidth
// to grow vertically only when the wrapped stages actually need it.
class ChipLayout final : public QLayout
{
public:
    explicit ChipLayout(QWidget *parent) : QLayout(parent) { setContentsMargins(0, 0, 0, 0); setSpacing(6); }
    ~ChipLayout() override { while (auto *item = takeAt(0)) delete item; }
    void addItem(QLayoutItem *item) override { items_.append(item); }
    int count() const override { return int(items_.size()); }
    QLayoutItem *itemAt(int index) const override { return items_.value(index); }
    QLayoutItem *takeAt(int index) override { return index >= 0 && index < count() ? items_.takeAt(index) : nullptr; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize minimumSize() const override {
        QSize hint;
        for (auto *item : items_) hint = hint.expandedTo(item->minimumSize());
        return hint;
    }
    QSize sizeHint() const override {
        QSize size(0, 0);
        for (auto *item : items_) {
            if (item->isEmpty()) continue;
            const auto hint = item->sizeHint();
            size.rwidth() += hint.width() + (size.width() ? spacing() : 0);
            size.setHeight(qMax(size.height(), hint.height()));
        }
        return size;
    }
    void setGeometry(const QRect& rect) override { QLayout::setGeometry(rect); arrange(rect, true); }
private:
    int arrange(const QRect& rect, bool position) const {
        int x = 0, y = 0, lineHeight = 0;
        for (auto *item : items_) {
            if (item->isEmpty()) continue;
            const auto hint = item->sizeHint();
            if (x && x + hint.width() > rect.width()) { x = 0; y += lineHeight + spacing(); lineHeight = 0; }
            if (item->alignment().testFlag(Qt::AlignRight)) x = std::max(x, rect.width() - hint.width());
            if (position) item->setGeometry(QRect(rect.topLeft() + QPoint(x, y), hint));
            x += hint.width() + spacing();
            lineHeight = qMax(lineHeight, hint.height());
        }
        return y + lineHeight;
    }
    QList<QLayoutItem *> items_;
};

class CalibrationDetailsHeader final : public QWidget
{
public:
    explicit CalibrationDetailsHeader(QWidget *parent) : QWidget(parent)
    {
        layout_ = new QBoxLayout(QBoxLayout::TopToBottom, this);
        layout_->setContentsMargins(0, 0, 0, 0);
        layout_->setSpacing(8);
        title_ = new QWidget(this);
        titleLayout_ = new QHBoxLayout(title_);
        titleLayout_->setContentsMargins(0, 0, 0, 0);
        actions_ = new QWidget(this);
        actionLayout_ = new ChipLayout(actions_);
        actionLayout_->setContentsMargins(0, 0, 0, 0);
        actionLayout_->setSpacing(4);
        layout_->addWidget(title_, 1);
        layout_->addWidget(actions_, 0, Qt::AlignLeft);
    }
    QHBoxLayout *titleLayout() const { return titleLayout_; }
    QLayout *actionLayout() const { return actionLayout_; }
    void reflow() {
        const int idealWidth = actionLayout_->sizeHint().width();
        const int available = qMin(width(), idealWidth);
        actions_->setFixedSize(available, actionLayout_->heightForWidth(available));
        const bool wrap = width() < idealWidth + fontMetrics().height() * 14;
        layout_->setDirection(wrap ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    }
protected:
    void resizeEvent(QResizeEvent *event) override { QWidget::resizeEvent(event); reflow(); }
private:
    QBoxLayout *layout_;
    QWidget *title_, *actions_;
    QHBoxLayout *titleLayout_;
    ChipLayout *actionLayout_;
};

class MetadataGrid final : public QWidget
{
public:
    explicit MetadataGrid(QWidget *parent) : QWidget(parent), grid_(new QGridLayout(this)) {
        grid_->setContentsMargins(4, 6, 4, 6);
        grid_->setHorizontalSpacing(12);
        grid_->setVerticalSpacing(8);
    }
    void addField(QWidget *field) {
        fields_.append(field);
        grid_->addWidget(field, (fields_.size()-1)/2, (fields_.size()-1)%2);
    }
    int uiScale = 100;
    void reflow() {
        const int columns = width() >= qRound(660 * uiScale / 100.0) ? 4 : 2;
        if (columns == columns_) return;
        columns_ = columns;
        for (int i = 0; i < fields_.size(); ++i) {
            grid_->removeWidget(fields_[i]);
            grid_->addWidget(fields_[i], i / columns, i % columns);
        }
        for (int i = 0; i < 4; ++i) grid_->setColumnStretch(i, i < columns ? 1 : 0);
        if (isVisible()) VaporView::activateLayoutChain(this);
    }
protected:
    void resizeEvent(QResizeEvent *event) override { QWidget::resizeEvent(event); reflow(); }
private:
    QGridLayout *grid_;
    QList<QWidget *> fields_;
    int columns_ = 0;
};

class ElidedLabel final : public QLabel
{
public:
    explicit ElidedLabel(QWidget *parent = nullptr, Qt::TextElideMode elide = Qt::ElideRight) : QLabel(parent), elide_(elide) { setTextFormat(Qt::PlainText); setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); }
    QSize minimumSizeHint() const override { return QSize(0, QLabel::minimumSizeHint().height()); }
    QSize sizeHint() const override { return QSize(fontMetrics().horizontalAdvance(fullText_), QLabel::sizeHint().height()); }
    void setFullText(const QString& text, const QString& filename = {})
    {
        if (text == fullText_ && filename == filename_) return;
        fullText_ = text;
        filename_ = filename;
        updateText();
        updateGeometry();
    }
    std::function<void(const QString&)> updateItemTip;
protected:
    void resizeEvent(QResizeEvent *event) override { QLabel::resizeEvent(event); updateText(); }
    void changeEvent(QEvent *event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange) { updateText(); updateGeometry(); }
    }
private:
    void updateText()
    {
        const auto elided = fontMetrics().elidedText(fullText_, elide_, contentsRect().width());
        QLabel::setText(elided);
        const auto tip = filename_.isEmpty() ? fullText_ : (elided == fullText_ ? QString{} : filename_);
        setToolTip(tip);
        if (updateItemTip) updateItemTip(tip);
    }
    QString fullText_, filename_;
    Qt::TextElideMode elide_;
};

void showVerifiedFileName(const QString& fileName, int wavelength, QLabel *pill, ElidedLabel *name)
{
    const auto prefix = QString::number(wavelength) + QStringLiteral("nm");
    const bool matches = wavelength > 0 && fileName.startsWith(prefix + '_');
    name->setFullText(matches ? fileName.mid(prefix.size() + 1) : fileName, fileName);
    pill->setVisible(matches);
    if (!matches) return;
    pill->setText(prefix);
    if (pill->property("wavelength").toInt() != wavelength) {
        pill->setProperty("wavelength", wavelength);
        pill->style()->unpolish(pill);
        pill->style()->polish(pill);
    }
}

constexpr std::array<int,2> CompensationWavelengths{816,1368};
}
struct WaterCalibrationPage::State
{
    std::shared_ptr<CalibrationService> service;
    CalibrationView view;
    QTabWidget *tabs;
    std::array<QToolButton*, StepGuides.size()> stepNodes{};
    QPushButton *confirmReview, *applyFit;
    std::array<QFrame*, StepGuides.size() - 1> stepLinks{};
    bool dark = false;
    QLineEdit *name,*note,*reason,*filename;
    QComboBox *taskWave,*wave,*fitWave,*files,*drafts,*reviewStage;
    QDoubleSpinBox *concentration,*cellPath,*seconds;
    QCheckBox *stable;
    QTableWidget *stages;
    QHBoxLayout *stageRow;
    std::array<QLabel*, 5> kpi;
    QLabel *concentrationUnit,*progressText,*currentFile,*connectionBadge,*compensationBadge;
    QProgressBar *progress, *fitProgress, *draftProgress;
    ElidedLabel *status;
    std::array<QLabel*, 2> readouts{};
    QPushButton *recoverDraft, *combineDrafts;
    QString draftRequest;
    double columnPathM = WaterCalibrationUnits::defaultCellPathM;
    QPushButton *fitButton, *previousFit, *nextFit;
    std::optional<std::tuple<QString, int, int, QString, bool>> renderedMetrics;
    QComboBox *comparison;
    QTableWidget *stageMetrics;
    QLabel *metricsContext, *fitState, *fitWarning;
    ElidedLabel *fitFormulaLine;
    QMap<int, QVector<StageFit>> curves;
    QMap<QString, QMap<int, StageStatistics>> stageStats;
    QStringList selectableStages;
    QStringList displayedFiles, displayedDrafts;
    QMap<QString, QString> displayedDraftDates;
    int statisticsRevision = -1;
    QListWidget *fileList = nullptr;
    VaporView::LayoutRefresh fileLayoutRefresh;
    CalibrationDetailsHeader *fileHeader = nullptr;
    QPushButton *selectFile = nullptr;
    QPushButton *inspectFile, *deleteFile;
    std::array<QPushButton *,2> verifiedFileActions{};
    QWidget *detailPanel = nullptr;
    ElidedLabel *detailFileName = nullptr;
    QLabel *detailWavelengthPill = nullptr;
    QLabel *detailCurrentPill = nullptr;
    QLabel *detailEmpty = nullptr;
    QFrame *fitCard = nullptr;
    QGridLayout *fitCardLayout = nullptr;
    MetadataGrid *metadataContainer = nullptr;
    QWidget *stageContainer = nullptr;
    ElidedLabel *metadataTask = nullptr;
    ElidedLabel *metadataCreated = nullptr;
    ElidedLabel *metadataUnit = nullptr;
    ElidedLabel *metadataPath = nullptr;
    QLabel *stageCaption = nullptr;
    QWidget *stagePills = nullptr;
    ChipLayout *stagePillsLayout = nullptr;
    QLabel *acquisitionRsd, *secondAcquisitionRsd, *selectedCount;
    QCheckBox *useCompensationExample;
    QWidget *compensationExampleFields;
    QDoubleSpinBox *exampleTemperature,*examplePressure;
    std::array<QDoubleSpinBox*,2> exampleConcentrations{};
    QLabel *compensationEnvironment;
    std::array<QLabel*,2> initialConcentrations{}, compensatedConcentrations{};
    CalibrationReviewPlot *review;
    CalibrationFitPlot *fitPlot;
    CalibrationReviewPlot *trend816,*trend1368;
    QPushButton *previousPoint, *nextPoint, *excludePoints, *restorePoints;
    QLabel *pointPosition, *pointStatus, *pointQuality;
    QLabel *pointPeak;
    ElidedLabel *pointCycle, *pointTime, *pointId, *pointReason;
    QVector<PeakRecord> reviewRows;
    QSet<QString> selectedIds;
    QVector<int> boxRows;
    int focusRow = -1;
    int boxPosition = 0;

    void reconcileSelection(const QString& focusId) {
        QSet<QString> retained;
        boxRows.clear();
        boxPosition = 0;
        focusRow = -1;
        for (int row = 0; row < reviewRows.size(); ++row) {
            const auto& id = reviewRows.at(row).feature.id;
            if (id == focusId) focusRow = row;
            if (selectedIds.contains(id)) {
                retained.insert(id);
                if (id == focusId) boxPosition = boxRows.size();
                boxRows.append(row);
            }
        }
        selectedIds = std::move(retained);
        if (!boxRows.isEmpty()) {
            focusRow = boxRows.at(boxPosition);
            if (boxRows.size() == 1) boxRows.clear();
        } else if (focusRow < 0 && !reviewRows.isEmpty()) {
            focusRow = 0;
            selectedIds.insert(reviewRows.first().feature.id);
        }
    }

    void showPoint() const {
        const bool hasPoint = focusRow >= 0;
        const int position = boxRows.isEmpty() ? focusRow : boxPosition;
        const int count = boxRows.isEmpty() ? reviewRows.size() : boxRows.size();
        previousPoint->setEnabled(position > 0);
        nextPoint->setEnabled(position + 1 < count);
        pointPosition->setText(hasPoint ? QStringLiteral("#%1 (%2/%3)").arg(focusRow+1).arg(position+1).arg(count)
                                        : QStringLiteral("0/0"));
        review->setSelection(selectedIds, focusRow);
        selectedCount->setText(QStringLiteral("已选 %1 条").arg(selectedIds.size()));
        excludePoints->setEnabled(!selectedIds.isEmpty());
        restorePoints->setEnabled(!selectedIds.isEmpty());

        const QString empty = QStringLiteral("—");
        QString peak, status, quality, cycle, time, id, reason;
        if (hasPoint) {
            const auto& f = reviewRows.at(focusRow).feature;
            id = f.id;
            if (std::isfinite(f.peak)) peak = QString::number(f.peak,'g',10);
            reason = f.invalidReason();
            const bool valid = reason.isEmpty();
            quality = valid ? QStringLiteral("有效") : QStringLiteral("无效");
            status = valid ? QStringLiteral("保留") : QStringLiteral("质量无效");
            const auto& history = view.project.stages.at(stageIndex).operations;
            const auto op = std::find_if(history.crbegin(),history.crend(),[&](const auto& entry){ return entry.recordId == id; });
            if (op != history.crend()) {
                status = op->excluded ? QStringLiteral("人工排除") : QStringLiteral("保留");
                reason = op->reason;
            }
            cycle = QStringLiteral("%1 / %2").arg(f.cycleId).arg(f.fpgaTick);
            time = QDateTime::fromMSecsSinceEpoch(qint64(f.hostTimeUs/1000),QTimeZone::fromSecondsAheadOfUtc(8*3600))
                       .toString("yyyy-MM-dd HH:mm:ss.zzz");
        }
        pointPeak->setText(QStringLiteral("峰值 R %1").arg(peak.isEmpty() ? empty : peak));
        pointStatus->setText(hasPoint ? QStringLiteral("● ") + status : empty);
        pointQuality->setText(hasPoint ? QStringLiteral("质量") + quality : empty);
        const QString tone = status == QStringLiteral("人工排除") ? "warning"
            : status == QStringLiteral("质量无效") ? "invalid" : hasPoint ? "kept" : "neutral";
        for (QLabel *label : {pointStatus, pointQuality, static_cast<QLabel *>(pointReason)}) {
            const QString role = label == pointQuality ? (quality == QStringLiteral("无效") ? "invalid" : "neutral") : tone;
            if (label->property("tone").toString() != role) {
                label->setProperty("tone", role);
                label->style()->unpolish(label);
                label->style()->polish(label);
            }
        }
        pointCycle->setFullText(hasPoint ? cycle : empty);
        pointTime->setFullText(hasPoint ? time : empty);
        pointId->setFullText(hasPoint ? id : empty);
        pointReason->setFullText(reason.isEmpty() ? empty : reason);
    }

    void stepPoint(int delta) {
        if (boxRows.isEmpty()) {
            focusRow += delta;
            selectedIds = {reviewRows.at(focusRow).feature.id};
        } else {
            boxPosition += delta;
            focusRow = boxRows.at(boxPosition);
        }
        showPoint();
    }
    QString reviewFingerprint,lastMessage;
    QStackedWidget *filePages;
    QPushButton *manualButton, *manualLoad, *generate;
    QButtonGroup *manualWave;
    QLineEdit *slope, *intercept;
    QLabel *manualFormula, *manualCheck, *manualHeading;
    QString normalFilename, manualRequest, generatedCandidate, fittedRequest, recommendation;
    QMap<int, StageFit> explicitFits;
    QPushButton *pendingRow;
    QLabel *pendingStatus;
    bool followFittedRequest = false;
    QString selectedStageId;
    QLabel *savedHeading, *pendingWave, *pendingPill;
    ElidedLabel *pendingName;
    QWidget *deleteGroup;
    bool preferPending = true;
    QString pendingDigest;
    QJsonObject pendingSummary;
    QMap<int, StageFit> pendingFits() const {
        const auto& project = view.project;
        if (explicitFits.isEmpty() && project.fileGenerated) return {};
        const auto& group = explicitFits.isEmpty() ? project.fits : explicitFits;
        return project.hasCurrentFitGroup(group) ? group : QMap<int, StageFit>{};
    }
    void syncFittedControls() const {
        const bool idle = fittedRequest.isEmpty();
        if (filePages->currentIndex() == 0) {
            generate->setEnabled(idle && !view.locked && !view.acquiring && !pendingFits().isEmpty());
            filename->setEnabled(idle);
        }
        manualButton->setEnabled(idle);
        pendingRow->setEnabled(idle);
        files->setEnabled(idle);
        fileList->setEnabled(idle);
    }
    QString inspectedFilePath, inspectionRequest, inspectionError, displayedDocumentDigest;
    struct FileStamp {
        QString path;
        QDateTime modified;
        qint64 size = -1;
        static FileStamp read(const QString& path) {
            const QFileInfo info(path);
            return {info.canonicalFilePath(), info.lastModified(), info.size()};
        }
        bool operator==(const FileStamp& other) const {
            return path == other.path && modified == other.modified && size == other.size;
        }
    };
    struct FilePreview {
        QString path, sourceSha256;
        QJsonObject document;
        FileStamp stamp;
        int wavelength() const { return document["project"].toObject()["wavelength_nm"].toInt(); }
    };
    FileStamp requestedStamp;
    FilePreview candidate;
    QHash<QString, FilePreview> inspectedFiles;
    QTimer *loadingDelay = nullptr;
    int fileRowHeight = 36;
    QStringList listedPaths;
    QString activeFile, companionFile, selectionKey;
    int stageIndex=-1;
};
WaterCalibrationPage::WaterCalibrationPage(QWidget *parent,const QString& root,std::shared_ptr<CalibrationService> service)
    :QWidget(parent),state_(std::make_unique<State>())
{
    auto& s=*state_;s.service=service?std::move(service):std::make_shared<CalibrationService>(root);
    setObjectName("waterCalibrationPage");auto *rootLayout=new QVBoxLayout(this);
    auto *card=new QFrame(this);card->setObjectName("calibrationPageCard");configureTopLevelCard(card);rootLayout->addWidget(card);
    auto *cardLayout=new QVBoxLayout(card);cardLayout->setContentsMargins(1,0,1,1);cardLayout->setSpacing(0);
    auto *header=new QWidget(card);header->setObjectName("calibrationCardHeader");auto *rows = new QVBoxLayout(header);
    rows->setContentsMargins(10, 3, 10, 4);
    rows->setSpacing(2);
    auto *headerLayout = new QHBoxLayout;
    headerLayout->setSpacing(6);
    rows->addLayout(headerLayout);
    auto *readings = new QHBoxLayout;
    readings->setSpacing(6);
    rows->addLayout(readings);
    auto *steps = new QWidget(header);
    steps->setObjectName(QStringLiteral("calibrationStepPath"));
    auto *stepsLayout = new QHBoxLayout(steps);
    stepsLayout->setContentsMargins(0, 0, 0, 0);
    stepsLayout->setSpacing(0);
    for (size_t i = 0; i < s.stepNodes.size(); ++i) {
        if (i > 0) {
            s.stepLinks[i - 1] = new QFrame(steps);
            stepsLayout->addWidget(s.stepLinks[i - 1], 0, Qt::AlignVCenter);
        }
        auto *node = new QToolButton(steps);
        node->setObjectName(QStringLiteral("calibrationStep%1").arg(i + 1));
        node->setProperty("_vv_tooltip_pinnable", true);
        node->setFocusPolicy(Qt::TabFocus);
        node->setCursor(Qt::PointingHandCursor);
        node->setToolTipDuration(20000);
        s.stepNodes[i] = node;
        stepsLayout->addWidget(node, 0, Qt::AlignVCenter);
    }
    headerLayout->addWidget(steps, 0, Qt::AlignVCenter);
    headerLayout->addStretch();
    cardLayout->addWidget(header);
    for (size_t i = 0; i < CompensationWavelengths.size(); ++i) {
        if (i) readings->addWidget(new QLabel(QStringLiteral("│")));
        auto *channel = new QLabel(QString::number(CompensationWavelengths[i]) + QStringLiteral("nm"));
        channel->setObjectName(i ? "header1368" : "header816");
        readings->addWidget(channel);
        s.readouts[i] = new QLabel;
        s.readouts[i]->setObjectName(i ? "calibrationLive1368" : "calibrationLive816");
        readings->addWidget(s.readouts[i]);
    }
    s.status = new ElidedLabel;
    s.status->setObjectName("calibrationStatus");
    s.status->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    s.status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    readings->addWidget(s.status, 1);
    s.status->setTextFormat(Qt::PlainText);
    s.draftProgress = new QProgressBar(card);
    s.draftProgress->setObjectName("calibrationDraftProgress");
    s.draftProgress->setRange(0, 0);
    s.draftProgress->hide();
    s.draftProgress->setFixedWidth(48);
    readings->addWidget(s.draftProgress);
    const auto startDraft = [this](const QString& text) {
        auto& s = *state_;
        s.draftRequest = calibrationUuid();
        s.status->setFullText(text);
        s.draftProgress->show();
        s.recoverDraft->setEnabled(false);
        s.combineDrafts->setEnabled(false);
        return s.draftRequest;
    };
    connect(s.service.get(), &CalibrationService::draftProgress, this, [this](const QString& request, const QString& detail) {
        if (!request.isEmpty() && request == state_->draftRequest) state_->status->setFullText(detail);
    }, Qt::QueuedConnection);
    connect(s.service.get(), &CalibrationService::draftFinished, this, [this](const QString& request, const QString& detail, bool error) {
        auto& s = *state_;
        if (request != s.draftRequest) return;
        s.draftRequest.clear();
        s.draftProgress->hide();
        s.recoverDraft->setEnabled(true);
        s.combineDrafts->setEnabled(true);
        refresh(!error);
        s.status->setFullText(error ? QStringLiteral("操作失败 · %1").arg(detail) : detail);
    }, Qt::QueuedConnection);
    auto *cardBody = new QWidget(card);
    cardBody->setObjectName("calibrationCardBody");
    cardLayout->addWidget(cardBody, 1);
    auto *cardBodyLayout = new QVBoxLayout(cardBody);
    auto *sectionNavigation = new QFrame(cardBody);
    sectionNavigation->setObjectName("calibrationSectionNavigation");
    sectionNavigation->setProperty("calibrationNavigation", true);
    sectionNavigation->setAttribute(Qt::WA_StyledBackground, true);
    auto *sectionNavigationLayout = new QHBoxLayout(sectionNavigation);
    headerLayout->insertWidget(0, sectionNavigation);
    auto *sections = new QStackedWidget(cardBody);
    auto *sectionButtons = new QButtonGroup(sections);
    const QStringList sectionNames{QStringLiteral("水汽定标"), QStringLiteral("温压补偿")};
    for (int i = 0; i < sectionNames.size(); ++i) {
        auto *selector = new VaporView::Ground::Widgets::NavigationButton(sectionNames[i], sectionNavigation);
        selector->setObjectName(QStringLiteral("calibrationSectionButton%1").arg(i + 1));
        selector->setCheckable(true);
        selector->setCursor(Qt::PointingHandCursor);
        selector->setFocusPolicy(Qt::TabFocus);
        sectionNavigationLayout->addWidget(selector);
        sectionButtons->addButton(selector, i);
    }
    new VaporView::Ground::Widgets::NavigationThumb(sectionNavigation);
    sectionButtons->button(0)->setChecked(true);
    cardBodyLayout->addWidget(sections, 1);
    auto *body = new QWidget(sections);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    sections->addWidget(body);
    s.currentFile = new QLabel;
    s.currentFile->setObjectName("calibrationCurrentFile");
    s.compensationBadge = new QLabel;
    s.compensationBadge->setObjectName("calibrationCompensationBadge");
    s.connectionBadge = new QLabel;
    s.connectionBadge->setObjectName("calibrationConnectionBadge");
    for (auto *badge : {s.currentFile, s.compensationBadge, s.connectionBadge})
        headerLayout->addWidget(badge, 0, Qt::AlignVCenter);
    auto *navigation=new QFrame(body);navigation->setObjectName("calibrationNavigationBar");navigation->setProperty("calibrationNavigation", true);navigation->setAttribute(Qt::WA_StyledBackground,true);
    auto *navigationLayout=new QHBoxLayout(navigation);
    auto *pageButtons=new QButtonGroup(this);pageButtons->setExclusive(true);
    const QStringList pageNames{QStringLiteral("任务与采集"),QStringLiteral("审核"),QStringLiteral("拟合"),QStringLiteral("定标文件管理")};
    for(int i=0;i<pageNames.size();++i){auto *selector=new VaporView::Ground::Widgets::NavigationButton(pageNames[i],navigation);selector->setObjectName(QStringLiteral("calibrationPageSelectorButton%1").arg(i+1));selector->setCheckable(true);selector->setCursor(Qt::PointingHandCursor);selector->setFocusPolicy(Qt::TabFocus);navigationLayout->addWidget(selector);pageButtons->addButton(selector,i);}
    new VaporView::Ground::Widgets::NavigationThumb(navigation);
    layout->addWidget(navigation,0,Qt::AlignLeft);
    auto *workspaceCard=new QFrame(body);workspaceCard->setObjectName("calibrationWorkspaceCard");workspaceCard->setAttribute(Qt::WA_StyledBackground,true);
    auto *workspaceLayout=new QVBoxLayout(workspaceCard);workspaceLayout->setContentsMargins(6,12,6,12);layout->addWidget(workspaceCard,1);
    s.tabs=new QTabWidget;s.tabs->setObjectName("calibrationWorkspaces");workspaceLayout->addWidget(s.tabs);
    connect(pageButtons,&QButtonGroup::idClicked,s.tabs,&QTabWidget::setCurrentIndex);
    connect(s.tabs,&QTabWidget::currentChanged,this,[pageButtons](int index){if(auto *selector=pageButtons->button(index))selector->setChecked(true);});
    auto *acquisition=new QWidget;auto *a=new QVBoxLayout(acquisition);
    a->setContentsMargins(2,8,2,8);
    auto *createRow=new QHBoxLayout;createRow->setSpacing(3);s.name=new QLineEdit;s.name->setObjectName("calibrationTaskName");s.name->setPlaceholderText(QStringLiteral("例如：实验室标准定标"));s.name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    auto *unit = new QLabel(QStringLiteral("ppmv·m"), acquisition);
    unit->setObjectName("calibrationUnit");
    createRow->addWidget(new QLabel(QStringLiteral("任务名称")));createRow->addWidget(s.name,3);
    createRow->addWidget(new QLabel(QStringLiteral("单位")));createRow->addWidget(unit);
    s.cellPath=new QDoubleSpinBox(acquisition);
    s.cellPath->setObjectName("calibrationCellPathM");
    s.cellPath->setDecimals(4);s.cellPath->setRange(0.0001,1e9);
    s.cellPath->setValue(WaterCalibrationUnits::defaultCellPathM);
    auto *taskWave = new VaporView::SingleLevelPopupComboBox(acquisition);
    taskWave->setShowSelectionCheck(false);
    s.taskWave = taskWave;
    s.taskWave->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);
    s.cellPath->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.taskWave->setObjectName("calibrationTaskWave");
    s.taskWave->addItem(QStringLiteral("816 nm 遥测"), 816);
    s.taskWave->addItem(QStringLiteral("1368 nm 原位"), 1368);
    connect(s.cellPath,&QDoubleSpinBox::valueChanged,this,[this](double meters) {
        if (state_->taskWave->currentData().toInt()==816) state_->columnPathM=meters;
    });
    connect(s.taskWave,&QComboBox::currentIndexChanged,this,[this] {
        auto& state=*state_;
        const bool inSitu=state.taskWave->currentData().toInt()==1368;
        state.cellPath->setValue(inSitu ? 0.10 : state.columnPathM);
        state.cellPath->setReadOnly(inSitu);
    });
    createRow->addWidget(new QLabel(QStringLiteral("波长")));createRow->addWidget(s.taskWave);
    auto *pathLabel = new QLabel(QStringLiteral("气室光程"));
    pathLabel->setToolTip(QStringLiteral("气室有效光程（m）"));
    createRow->addWidget(pathLabel);createRow->addWidget(s.cellPath,1);createRow->addWidget(new QLabel("m"));
    button(QStringLiteral("创建新任务"),"calibrationCreateTask",createRow,[this]{
        auto& s=*state_;s.service->createProject(s.name->text(),WaterCalibrationUnits::integratedColumn,s.taskWave->currentData().toInt(),s.cellPath->value());});
    a->addLayout(createRow);
    auto *draftRow = new QHBoxLayout;
    a->addLayout(draftRow);
    s.drafts=new VaporView::SingleLevelPopupComboBox;s.drafts->setObjectName("calibrationDrafts");s.drafts->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);draftRow->addWidget(s.drafts,1);
    s.recoverDraft = button(QStringLiteral("恢复草稿"), "calibrationRecoverDraft", draftRow, [this, startDraft] {
        const auto path = state_->drafts->currentData().toString();
        const auto request = startDraft(QStringLiteral("正在恢复 %1…").arg(QFileInfo(path).fileName()));
        state_->service->openProject(path, true, request);
    });
    s.stages=table({QStringLiteral("阶段"),QStringLiteral("浓度"),QStringLiteral("状态"),QStringLiteral("目标\n(秒)"),QStringLiteral("有效\n(秒)"),QStringLiteral("周期数"),QStringLiteral("峰值\n均值"),QStringLiteral("阶段\nRSD"),QStringLiteral("备注")},acquisition);
    s.stages->setObjectName("calibrationStages");s.stages->setSelectionMode(QAbstractItemView::SingleSelection);
    s.stages->setHorizontalHeader(new StageHeader(s.stages));
    for (int col : {6, 7})
        s.stages->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    s.stages->horizontalHeader()->setResizeContentsPrecision(-1);
    a->setSpacing(6);
    s.stageRow = new QHBoxLayout;
    s.stageRow->setSpacing(12);
    auto *stageEditor = new QVBoxLayout;
    stageEditor->setSpacing(5);
    auto *acquisitionColumn = new QVBoxLayout;
    acquisitionColumn->setSpacing(5);
    s.stageRow->addLayout(stageEditor);
    s.stageRow->addLayout(acquisitionColumn);
    a->addLayout(s.stageRow, 1);
    auto *stageForm=new QHBoxLayout;s.concentration=new QDoubleSpinBox;s.concentration->setObjectName("calibrationStageConcentration");s.concentration->setDecimals(8);s.concentration->setRange(0,1e12);
    s.seconds=new StageSecondsBox;s.seconds->setObjectName("calibrationStageSeconds");
    s.seconds->setDecimals(3);s.seconds->setRange(0.001,86400);s.seconds->setSingleStep(0.001);s.seconds->setValue(600);
    s.note=new QLineEdit;s.note->setPlaceholderText(QStringLiteral("阶段备注"));s.note->setObjectName("calibrationStageNote");
    s.concentrationUnit = new QLabel;
    stageForm->setSpacing(4);
    stageForm->addWidget(new QLabel(QStringLiteral("标气浓度")));
    stageForm->addWidget(s.concentration,2);
    stageForm->addWidget(s.concentrationUnit);
    stageForm->addWidget(new QLabel(QStringLiteral("时长")));
    stageForm->addWidget(s.seconds,1);
    stageForm->addWidget(new QLabel(QStringLiteral("秒")));
    s.concentration->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.concentration->setMinimumWidth(90);
    s.seconds->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.seconds->setMinimumWidth(s.seconds->sizeHint().width());
    s.note->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.note->setMinimumWidth(52);
    stageForm->addWidget(s.note, 2);
    stageEditor->addLayout(stageForm);
    auto *editRow=new ChipLayout(nullptr);
    button(QStringLiteral("添加阶段"),"calibrationAddStage",editRow,[this]{auto& s=*state_;s.service->addStage(s.concentration->value(),qRound64(s.seconds->value()*1000),s.note->text());});
    button(QStringLiteral("修改待采阶段"),"calibrationEditStage",editRow,[this]{
        auto& s = *state_;
        s.stable->setChecked(false);
        s.service->editStage(s.selectedStageId, s.concentration->value(), qRound64(s.seconds->value()*1000), s.note->text());
    });
    button(QStringLiteral("上移"),"calibrationStageUp",editRow,[this]{state_->service->moveStage(state_->selectedStageId,-1);});
    button(QStringLiteral("下移"),"calibrationStageDown",editRow,[this]{state_->service->moveStage(state_->selectedStageId,1);});stageEditor->addLayout(editRow);
    auto *removeStage = button(QStringLiteral("删除 / 废弃"),"calibrationRemoveStage",editRow,[this]{state_->service->removeStage(state_->selectedStageId);});
    editRow->setAlignment(removeStage,Qt::AlignRight);
    stageEditor->addWidget(s.stages, 1);
    s.stages->setWordWrap(false);
    auto *runCard = new QFrame(acquisition);
    runCard->setObjectName("calibrationRunCard");
    auto *runLayout = new QVBoxLayout(runCard);
    runLayout->setContentsMargins(10, 8, 10, 8);
    runLayout->setSpacing(6);
    acquisitionColumn->addWidget(runCard);
    auto *stabilityRow = new ChipLayout(nullptr);
    runLayout->addLayout(stabilityRow);
    auto *runRow=new ChipLayout(nullptr);runRow->setSpacing(4);
    s.stable=new QCheckBox(QStringLiteral("已换标气，气路和信号稳定"));s.stable->setObjectName("calibrationStableConfirmed");stabilityRow->addWidget(s.stable);
    auto *startStage=button(QStringLiteral("开始 / 继续采集"),"calibrationStartStage",runRow,[this]{
        state_->service->startStage(state_->stageIndex, state_->selectedStageId);state_->stable->setChecked(false);});
    startStage->setEnabled(false);
    connect(s.stable,&QCheckBox::toggled,startStage,&QPushButton::setEnabled);
    button(QStringLiteral("暂停"),"calibrationPauseStage",runRow,[this]{state_->service->pauseStage();});
    button(QStringLiteral("停止并保留"),"calibrationStopStage",runRow,[this]{state_->service->pauseStage(true);});runLayout->addLayout(runRow);
    s.progress=new QProgressBar;s.progress->setMinimumWidth(42);s.progress->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);s.progress->setRange(0,1000);s.progress->setObjectName("calibrationProgress");runLayout->addWidget(s.progress);
    s.progressText=new QLabel;s.progressText->setObjectName("calibrationProgressText");s.progressText->setWordWrap(true);
    runLayout->addWidget(s.progressText);
    s.acquisitionRsd = new QLabel;
    s.secondAcquisitionRsd = new QLabel;
    s.acquisitionRsd->setObjectName("calibrationAcquisitionRsd");
    for (auto *reading : {s.acquisitionRsd, s.secondAcquisitionRsd}) {
        reading->setProperty("acquisitionRsd", true);
        reading->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        stabilityRow->addWidget(reading);
    }
    auto *trends=new QHBoxLayout;s.trend816=new CalibrationReviewPlot(CalibrationReviewPlot::Mode::Acquisition);s.trend1368=new CalibrationReviewPlot(CalibrationReviewPlot::Mode::Acquisition);
    s.trend816->setMinimumHeight(150);
    s.trend1368->setMinimumHeight(150);
    s.trend816->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    s.trend1368->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    s.trend816->setStage({},816);s.trend1368->setStage({},1368);
    trends->addWidget(s.trend816);trends->addWidget(s.trend1368);acquisitionColumn->addLayout(trends,1);
    const auto workspaceScroll = [](QWidget *content) {
        content->setObjectName("calibrationWorkspace");
        auto *scroll = new QScrollArea;
        scroll->setObjectName("calibrationWorkspaceScroll");
        scroll->viewport()->setObjectName("calibrationWorkspaceViewport");
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(content);
        return scroll;
    };
    const auto workspace = [&](QWidget *content, const QString& name) { s.tabs->addTab(workspaceScroll(content), name); };
    workspace(acquisition,QStringLiteral("任务与采集"));

    auto *review=new QWidget;auto *r=new QVBoxLayout(review);
    r->setContentsMargins(6,6,6,6);
    r->setSpacing(4);
    auto *reviewRow=new QHBoxLayout;s.wave=new VaporView::SingleLevelPopupComboBox;s.wave->setObjectName("calibrationReviewWave");s.wave->addItems({"816 nm 遥测 · DLIA1 / 0x31","1368 nm 原位 · DLIA0 / 0x30"});reviewRow->addWidget(s.wave);reviewRow->addStretch();
    s.reviewStage=new SingleLevelPopupComboBox;s.reviewStage->setObjectName("calibrationReviewStage");reviewRow->insertWidget(0,s.reviewStage,1);
    s.selectedCount = new QLabel(QStringLiteral("已选 0 条"),review);
    s.selectedCount->setObjectName("calibrationSelectedCount");
    reviewRow->addWidget(s.selectedCount);
    s.reviewStage->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.reviewStage->setMinimumWidth(90);
    s.wave->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.wave->setMinimumWidth(125);
    reviewRow->setStretchFactor(s.reviewStage,3);
    reviewRow->setStretchFactor(s.wave,2);
    r->addLayout(reviewRow);
    s.review=new CalibrationReviewPlot;s.review->setObjectName("calibrationReviewPlot");
    r->addWidget(s.review,1);
    auto *pointStrip = new QFrame(review);
    pointStrip->setObjectName("calibrationPointDetails");
    auto *layers = new QVBoxLayout(pointStrip);
    layers->setContentsMargins(3,2,3,2);
    layers->setSpacing(2);
    auto *pointLayout = new QHBoxLayout;
    layers->addLayout(pointLayout);
    pointLayout->setContentsMargins(6,3,6,3);
    pointLayout->setSpacing(6);
    s.previousPoint = button(QStringLiteral("← 上一个"),"calibrationPreviousPoint",pointLayout,[this]{ state_->stepPoint(-1); });
    s.pointPosition = new QLabel(pointStrip);
    s.pointPosition->setObjectName("calibrationPointPosition");
    pointLayout->addWidget(s.pointPosition);
    s.nextPoint = button(QStringLiteral("下一个 →"),"calibrationNextPoint",pointLayout,[this]{ state_->stepPoint(1); });
    for (auto *nav : {s.previousPoint,s.nextPoint}) {
        nav->setAccessibleName(nav->text());
        nav->setToolTip(nav->text());
    }
    s.pointPeak = new QLabel(pointStrip);
    s.pointPeak->setObjectName("calibrationPointPeak");
    s.pointStatus = new QLabel(pointStrip);
    s.pointStatus->setObjectName("calibrationPointStatus");
    s.pointQuality = new QLabel(pointStrip);
    s.pointQuality->setObjectName("calibrationPointQuality");
    for (auto *chip : {s.pointPeak, s.pointStatus, s.pointQuality}) {
        chip->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        pointLayout->addWidget(chip);
    }
    pointLayout->addStretch(3);
    pointLayout->addWidget(new QLabel(QStringLiteral("原因："), pointStrip));
    s.pointReason = new ElidedLabel(pointStrip);
    s.pointReason->setObjectName("calibrationPointReason");
    pointLayout->addWidget(s.pointReason, 2);

    auto *metadata = new QFrame(pointStrip);
    metadata->setObjectName("calibrationPointMetadata");
    auto *meta = new QHBoxLayout(metadata);
    meta->setContentsMargins(6,2,6,2);
    layers->addWidget(metadata);
    const auto separator = [](QHBoxLayout *row) {
        auto *line = new QFrame;
        line->setObjectName("calibrationReviewSeparator");
        line->setFixedWidth(1);
        row->addWidget(line);
    };
    const auto addMetadata = [&](const QString& title, const char *name, int stretch) {
        auto *caption = new QLabel(title, metadata);
        caption->setProperty("pointCaption", true);
        meta->addWidget(caption);
        auto *value = new ElidedLabel(metadata);
        value->setObjectName(name);
        meta->addWidget(value, stretch);
        return value;
    };
    s.pointCycle = addMetadata(QStringLiteral("周期 / tick"), "calibrationPointCycle", 2);
    separator(meta);
    s.pointTime = addMetadata(QStringLiteral("北京时间"), "calibrationPointTime", 4);
    separator(meta);
    s.pointId = addMetadata(QStringLiteral("记录 ID"), "calibrationPointId", 4);
    r->addWidget(pointStrip);
    auto *excludeRow=new QHBoxLayout;s.reason=new QLineEdit;s.reason->setPlaceholderText(QStringLiteral("人工排除原因（可选）"));s.reason->setObjectName("calibrationExclusionReason");excludeRow->addWidget(s.reason,1);
    const auto exclude=[this](bool excluded){auto& s=*state_;if(s.stageIndex<0 || s.stageIndex>=s.view.project.stages.size())return;
        s.service->exclude(s.view.project.stages[s.stageIndex].id,s.wave->currentIndex()==0?816:1368,s.selectedIds,excluded,s.reason->text());};
    s.excludePoints=button(QStringLiteral("排除选中点"),"calibrationExclude",excludeRow,[exclude]{exclude(true);});
    s.restorePoints=button(QStringLiteral("恢复选中点"),"calibrationRestore",excludeRow,[exclude]{exclude(false);});r->addLayout(excludeRow);
    auto *reviewActions = new QHBoxLayout;
    auto *statistics = new QFrame(review);
    statistics->setObjectName("calibrationStageStatistics");
    auto *metricsRow = new QHBoxLayout(statistics);
    metricsRow->setContentsMargins(8,3,8,3);
    const QStringList titles{QStringLiteral("参与统计 / 原始"), QStringLiteral("无效 / 排除"),
                             QStringLiteral("均值"), QStringLiteral("标准差"), QStringLiteral("最小 / 最大")};
    for (int i = 0; i < titles.size(); ++i) {
        if (i) separator(metricsRow);
        auto *column = new QVBoxLayout;
        column->setSpacing(0);
        auto *caption = new QLabel(titles[i]);
        caption->setProperty("pointCaption", true);
        column->addWidget(caption);
        s.kpi[i] = new QLabel;
        s.kpi[i]->setObjectName(QStringLiteral("calibrationKpi%1").arg(i));
        s.kpi[i]->setProperty("metric", true);
        column->addWidget(s.kpi[i]);
        metricsRow->addLayout(column, i == 4 ? 2 : 1);
    }
    reviewActions->addWidget(statistics,1);
    s.confirmReview=button(QStringLiteral("确认审核完成"),"calibrationConfirmReview",reviewActions,[this]{state_->service->confirmReview();});
    r->addLayout(reviewActions);
    workspace(review,QStringLiteral("审核"));

    auto *fitting = new QWidget;
    auto *fitResults = new QVBoxLayout(fitting);
    s.fitWave = new VaporView::SingleLevelPopupComboBox(fitting);
    s.fitWave->setObjectName("calibrationFitWave");
    s.fitWave->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    for (int i=0; i<s.wave->count(); ++i) s.fitWave->addItem(s.wave->itemText(i));
    connect(s.fitWave,&QComboBox::currentIndexChanged,s.wave,&QComboBox::setCurrentIndex);
    connect(s.wave,&QComboBox::currentIndexChanged,s.fitWave,&QComboBox::setCurrentIndex);
    auto *sources = new QHBoxLayout;
    s.combineDrafts = button(QStringLiteral("跨草稿拟合…"), "calibrationCombineDrafts", sources, [this, startDraft] {
        auto& s = *state_;
        QDialog dialog(this);
        dialog.setObjectName(QStringLiteral("calibrationJointDraftDialog"));
        dialog.setWindowTitle(QStringLiteral("创建联合草稿"));
        auto *layout = new QVBoxLayout(&dialog);
        layout->addWidget(new QLabel(QStringLiteral("选择至少两份草稿，将已完成的阶段汇入新的联合草稿。")));
        auto *list = new QListWidget(&dialog);
        list->setObjectName("calibrationSourceDrafts");
        layout->addWidget(list);
        for (const auto& path : s.view.drafts) {
            auto *item = new QListWidgetItem(draftLabel(s.view, path), list);
            item->setData(Qt::UserRole, path);
            item->setCheckState(Qt::Unchecked);
        }
        auto *actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        auto *ok = actions->button(QDialogButtonBox::Ok);
        ok->setText(QStringLiteral("创建联合草稿"));
        ok->setEnabled(false);
        QStringList paths;
        connect(list, &QListWidget::itemChanged, &dialog, [&](QListWidgetItem*) {
            paths.clear();
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->checkState() == Qt::Checked) paths << list->item(i)->data(Qt::UserRole).toString();
            ok->setEnabled(paths.size() >= 2);
        });
        connect(actions, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(actions);
        actions->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        installCustomTitleBar(&dialog, false);
        dialog.resize(650, 340);
        if (dialog.exec() == QDialog::Accepted) {
            const auto request = startDraft(QStringLiteral("正在创建联合草稿，共 %1 份来源…").arg(paths.size()));
            s.service->combineDrafts(paths, request);
        }
    });

    auto *fitRow=new QHBoxLayout;
    s.fitButton = button(QStringLiteral("拟合所选阶段"), "calibrationFit", fitRow, [this] {
        auto& s = *state_;
        QSet<QString> ids;
        for (int i = 0; i < s.stageMetrics->rowCount(); ++i) {
            const auto *item = s.stageMetrics->item(i,0);
            if (item->checkState() == Qt::Checked) ids.insert(item->data(Qt::UserRole).toString());
        }
        if (ids.size() < 2) { s.status->setFullText(QStringLiteral("请选择至少两个不同浓度的已完成阶段")); return; }
        s.service->fitProject(ids);
    });
    fitRow->addLayout(sources);
    auto *fitDivider = new QFrame(fitting);
    fitDivider->setFrameShape(QFrame::VLine);
    fitRow->addWidget(fitDivider);
    auto *selector = new VaporView::SingleLevelPopupComboBox(fitting);
    selector->setObjectName("calibrationFitComparison");
    selector->setShowSelectionCheck(false);
    selector->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    selector->setPlaceholderText(QStringLiteral("暂无拟合组合"));
    s.comparison = selector;
    s.previousFit = button(QStringLiteral("←"), "calibrationPreviousFit", fitRow, [selector] {
        selector->setCurrentIndex(selector->currentIndex() - 1);
    });
    fitRow->addWidget(selector, 1);
    s.nextFit = button(QStringLiteral("→"), "calibrationNextFit", fitRow, [selector] {
        selector->setCurrentIndex(selector->currentIndex() + 1);
    });
    s.applyFit = button(QStringLiteral("采用选中组合"), "calibrationApplyFit", fitRow, [this] {
        auto& s = *state_;
        const int row = s.comparison->currentIndex();
        const auto& curves = s.curves.value(s.wave->currentIndex() == 0 ? 816 : 1368);
        if (row < 0 || row >= curves.size()) return;
        const auto& ids = curves[row].stageIds;
        for (int i = 0; i < s.stageMetrics->rowCount(); ++i) {
            auto *item = s.stageMetrics->item(i,0);
            item->setCheckState(ids.contains(item->data(Qt::UserRole).toString()) ? Qt::Checked : Qt::Unchecked);
        }
        s.service->fitProject(QSet<QString>(ids.begin(), ids.end()));
    });
    fitResults->addLayout(fitRow);
    s.fitProgress = new QProgressBar(fitting);
    s.fitProgress->setObjectName("calibrationFitProgress");
    s.fitProgress->setFormat(QStringLiteral("拟合进度 %p%"));
    s.fitProgress->setValue(0);
    connect(s.service.get(), &CalibrationService::fitProgress, this, [this](int done, int total) {
        state_->fitProgress->setRange(0, std::max(1, total));
        state_->fitProgress->setValue(done);
    }, Qt::QueuedConnection);

    s.fitPlot = new CalibrationFitPlot;
    s.fitPlot->setObjectName("calibrationFitPlot");
    s.fitPlot->setMinimumHeight(160);
    auto *plotHeader = new QHBoxLayout(s.fitPlot);
    plotHeader->setAlignment(Qt::AlignTop | Qt::AlignRight);
    s.fitProgress->setFixedWidth(108);
    s.fitWarning = new QLabel(QStringLiteral("质量提示"), s.fitPlot);
    s.fitWarning->setObjectName("calibrationFitWarning");
    plotHeader->addStretch();
    plotHeader->addWidget(s.fitWarning);
    plotHeader->addWidget(s.fitProgress);
    auto *formulaBar = new QFrame(fitting);
    formulaBar->setObjectName("calibrationFitStrip");
    auto *summaryRow = new QHBoxLayout(formulaBar);
    summaryRow->setContentsMargins(8,4,8,4);
    s.fitFormulaLine = new ElidedLabel(formulaBar);
    s.fitFormulaLine->setObjectName("calibrationFitLine");
    summaryRow->addWidget(s.fitFormulaLine, 1);
    s.fitState = new QLabel(formulaBar);
    s.fitState->setObjectName("calibrationFitState");
    s.metricsContext = new QLabel(formulaBar);
    s.metricsContext->setObjectName("calibrationFitMetricsContext");
    summaryRow->addWidget(s.metricsContext);
    summaryRow->addWidget(s.fitWave);
    summaryRow->addWidget(s.fitState);
    fitResults->addWidget(formulaBar);
    fitResults->addWidget(s.fitPlot, 1);
    fitResults->addWidget(new QLabel(QStringLiteral("阶段勾选与拟合指标"), fitting));
    s.stageMetrics = table({QStringLiteral("勾选 / 阶段"), QStringLiteral("本组参与"), QStringLiteral("参考值"),
                            QStringLiteral("预测值"), QStringLiteral("残差"), QStringLiteral("样本 RMSE"),
                            QStringLiteral("有效周期")}, fitting);
    s.stageMetrics->setObjectName("calibrationStageMetrics");
    s.stageMetrics->horizontalHeader()->setStretchLastSection(false);
    s.stageMetrics->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    s.stageMetrics->horizontalHeaderItem(3)->setToolTip(QStringLiteral("用所选曲线把阶段有效峰值均值换算为浓度"));
    s.stageMetrics->horizontalHeaderItem(4)->setToolTip(QStringLiteral("参考值减去预测值"));
    s.stageMetrics->horizontalHeaderItem(5)->setToolTip(QStringLiteral("每个审核后有效周期的预测浓度相对阶段参考值的均方根误差"));
    s.stageMetrics->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    fitResults->addWidget(s.stageMetrics);
    const auto chooseComparison = [this] {
        auto& s = *state_;
        refreshFitPreview();
        const int row = s.comparison->currentIndex();
        if (row < 0 || row >= s.fitPlot->curves.size()) return;
        const auto& ids = s.fitPlot->curves.at(row).stageIds;
        QMap<int, StageFit> fits;
        for (int wave : s.view.project.wavelengths()) {
            const auto& curves = s.curves.value(wave);
            auto it = std::find_if(curves.cbegin(), curves.cend(), [&](const StageFit& f){ return f.stageIds == ids; });
            if (it != curves.cend()) fits.insert(wave, *it);
        }
        s.explicitFits = fits;
    };
    connect(s.comparison, &QComboBox::currentIndexChanged, this, chooseComparison);
    connect(s.comparison, &QComboBox::activated, this, chooseComparison);
    workspace(fitting,QStringLiteral("拟合"));

    auto *files=new QWidget;
    auto *f=new QVBoxLayout(files);
    f->setContentsMargins(8, 8, 8, 8);
    f->setSpacing(8);
    auto *workspaceSplit = new QWidget(files);
    auto *columns = new QHBoxLayout(workspaceSplit);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(12);
    workspaceSplit->setObjectName(QStringLiteral("calibrationFileWorkspaceSplit"));
    auto *library = new QWidget(workspaceSplit);
    library->setMinimumWidth(275);
    library->setMaximumWidth(350);
    columns->addWidget(library, 28);
    library->setObjectName(QStringLiteral("calibrationFileLibrary"));
    auto *libraryLayout = new QVBoxLayout(library);
    auto *storageButton = new QPushButton(QStringLiteral("存储管理"), library);
    storageButton->setObjectName("calibrationStorageManagerButton");
    libraryLayout->addWidget(storageButton);
    connect(storageButton, &QPushButton::clicked, this, &WaterCalibrationPage::storageManagerRequested);
    libraryLayout->setContentsMargins(0, 0, 0, 0);
    libraryLayout->setSpacing(6);
    auto *fileRow=new QHBoxLayout;
    fileRow->setSpacing(5);
    s.filename=new QLineEdit;
    s.filename->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    s.filename->setToolTip(QStringLiteral("用于生成或复制 .vcal 的文件名"));
    s.filename->setObjectName("calibrationFilename");
    s.filename->setPlaceholderText(QStringLiteral("新建或复制文件名"));
    fileRow->addWidget(s.filename,1);
    s.generate = button(QStringLiteral("生成 .vcal"), "calibrationGenerate", fileRow, [this] {
        auto& s = *state_;
        if (s.filePages->currentIndex() == 0) {
            if (!s.fittedRequest.isEmpty()) return;
            const auto fits = s.pendingFits();
            if (fits.isEmpty() || s.view.locked || s.view.acquiring) return;
            if (!s.preferPending) {
                s.preferPending = true;
                refreshFileWorkspace();
            }
            const CalibrationService::FitSelection selection{s.view.project.id, s.view.project.revision, fits};
            const auto name = s.filename->text().trimmed().isEmpty() ? s.recommendation : s.filename->text();
            const auto request = calibrationUuid();
            if (s.service->generateFile(name, selection, request)) {
                s.fittedRequest = request;
                s.followFittedRequest = true;
                refreshFileWorkspace();
            } else s.status->setFullText(QStringLiteral("定标服务繁忙，请重试"));
            return;
        }
        const auto request = calibrationUuid();
        if (s.service->generateManualFile(s.filename->text().trimmed(), s.manualWave->checkedId(),
                                          s.manualFormula->text(), request)) {
            s.manualRequest = request;
            refreshManualPreview();
        } else s.status->setFullText(QStringLiteral("定标服务繁忙，请重试"));
    });
    auto *refreshFiles = button(QStringLiteral("↻"),"calibrationRefreshFiles",fileRow,[this]{
        setManualMode(false);
        state_->service->refreshFiles();
        refreshFileWorkspace(true);
    });
    refreshFiles->setMinimumWidth(28);
    refreshFiles->setAccessibleName(QStringLiteral("刷新文件"));
    refreshFiles->setToolTip(QStringLiteral("刷新定标文件库"));
    libraryLayout->addLayout(fileRow);

    auto *importRow = new QHBoxLayout;
    importRow->setSpacing(3);
    auto *browseButton = button(QStringLiteral("导入外部 .vcal"),"calibrationBrowseFile",importRow,[this]{const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("导入定标文件"),{},"Calibration (*.vcal)");if(!path.isEmpty())state_->service->copyFile(path,QFileInfo(path).fileName());});
    browseButton->setToolTip(QStringLiteral("将外部 .vcal 复制到本地定标文件库"));
    s.manualButton = button(QStringLiteral("导入手动公式"), "calibrationManualImport", importRow,
                            [this] { setManualMode(state_->manualButton->isChecked()); });
    s.manualButton->setCheckable(true);
    s.manualButton->setToolTip(QStringLiteral("使用线性公式直接生成 .vcal 文件"));
    auto *replayButton = button(QStringLiteral("波形重算"),"calibrationReplay",importRow,[this]{
        bool ok=false;
        const auto folder=QFileDialog::getExistingDirectory(this,QStringLiteral("选择包含 .waves 的原始记录目录"),QDir(QCoreApplication::applicationDirPath()).filePath("calibrations/evidence"));
        if(folder.isEmpty())return;
        const int end=QInputDialog::getInt(this,QStringLiteral("重算取峰窗口"),QStringLiteral("结束点（不含），0 表示全周期"),0,0,INT_MAX,1,&ok);
        if(!ok)return;
        const int first=end ? QInputDialog::getInt(this,QStringLiteral("重算取峰窗口"),QStringLiteral("起始点（含，从 0 开始）"),0,0,end-1,1,&ok) : 0;
        if(ok)state_->service->replayWaves(folder,first,end);
    });
    replayButton->setToolTip(QStringLiteral("从原始波形重算当前任务"));
    libraryLayout->addLayout(importRow);

    s.pendingRow = new QPushButton(library);
    s.pendingRow->setObjectName("calibrationPendingRow");
    s.pendingRow->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    auto *pendingLayout = new QHBoxLayout(s.pendingRow);
    pendingLayout->setContentsMargins(7,2,7,2);
    s.pendingWave = new QLabel(s.pendingRow);
    s.pendingWave->setObjectName("calibrationWavelengthPill");
    s.pendingName = new ElidedLabel(s.pendingRow);
    s.pendingPill = new QLabel(QStringLiteral("待生成"),s.pendingRow);
    s.pendingPill->setObjectName("calibrationPendingPill");
    for (QLabel *label : {s.pendingWave, static_cast<QLabel *>(s.pendingName), s.pendingPill})
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
    pendingLayout->addWidget(s.pendingWave);
    pendingLayout->addWidget(s.pendingName,1);
    pendingLayout->addWidget(s.pendingPill);
    libraryLayout->addWidget(s.pendingRow);
    s.savedHeading = new QLabel(QStringLiteral("已保存文件"),library);
    libraryLayout->addWidget(s.savedHeading);
    connect(s.pendingRow, &QPushButton::clicked, this, [this] {
        setManualMode(false);
        state_->preferPending = true;
        refreshFileWorkspace();
    });
    s.fileList = new QListWidget(library);
    s.fileList->setAccessibleName(QStringLiteral("定标文件库"));
    s.fileList->setObjectName(QStringLiteral("calibrationFileList"));
    s.fileList->setSelectionMode(QAbstractItemView::SingleSelection);
    s.fileList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    s.fileList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    libraryLayout->addWidget(s.fileList, 1);
    s.files=new VaporView::SingleLevelPopupComboBox(files);
    s.files->setObjectName("calibrationFiles");
    s.files->hide();

    s.filePages = new QStackedWidget(workspaceSplit);
    s.filePages->setObjectName("calibrationFilePages");
    s.filePages->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    columns->addWidget(s.filePages, 72);
    auto *fileDetails = new QWidget;
    s.filePages->addWidget(fileDetails);
    s.filePages->addWidget(createManualPanel());
    fileDetails->setObjectName(QStringLiteral("calibrationFileDetails"));
    fileDetails->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *detailsLayout = new QVBoxLayout(fileDetails);
    detailsLayout->setContentsMargins(8, 0, 0, 0);
    detailsLayout->setSpacing(8);
    auto *detailsHeader = new CalibrationDetailsHeader(fileDetails);
    s.fileHeader = detailsHeader;
    auto *headerTitle = new QWidget(detailsHeader);
    auto *headerTitleLayout = new QHBoxLayout(headerTitle);
    headerTitleLayout->setContentsMargins(0, 0, 0, 0);
    headerTitleLayout->setSpacing(6);
    s.detailWavelengthPill = new QLabel(headerTitle);
    s.detailWavelengthPill->setObjectName(QStringLiteral("calibrationDetailWavelengthPill"));
    s.detailWavelengthPill->hide();
    headerTitleLayout->addWidget(s.detailWavelengthPill, 0, Qt::AlignVCenter);
    s.detailFileName = new ElidedLabel(headerTitle);
    s.detailFileName->setObjectName(QStringLiteral("calibrationDetailFileName"));
    s.detailFileName->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    s.detailFileName->setMinimumWidth(0);
    headerTitleLayout->addWidget(s.detailFileName);
    s.detailCurrentPill = new QLabel(QStringLiteral("当前选用"), headerTitle);
    s.detailCurrentPill->setObjectName(QStringLiteral("calibrationDetailCurrentPill"));
    s.detailCurrentPill->hide();
    headerTitleLayout->addWidget(s.detailCurrentPill, 0, Qt::AlignVCenter);
    headerTitleLayout->addStretch(1);
    detailsHeader->titleLayout()->addWidget(headerTitle, 1);
    auto *detailActions = detailsHeader->actionLayout();
    s.pendingStatus = new QLabel(detailsHeader);
    s.pendingStatus->setObjectName("calibrationPendingStatus");
    detailActions->addWidget(s.pendingStatus);
    s.pendingStatus->hide();
    s.selectFile = button(QStringLiteral("选择用于测量 / 校验"),"calibrationSelectFile",detailActions,[this]{
        const auto& s = *state_;
        if (s.inspectionRequest.isEmpty() && !s.candidate.sourceSha256.isEmpty() &&
            s.files->currentData().toString() == s.inspectedFilePath)
            s.service->selectFile(s.inspectedFilePath, {}, s.candidate.sourceSha256);
    });
    s.selectFile->setEnabled(false);
    s.inspectFile = button(QStringLiteral("查看详情"),"calibrationInspectFile",detailActions,[this]{refreshFileWorkspace(true, true);});
    s.inspectFile->setToolTip(QStringLiteral("重新校验并刷新当前文件详情"));
    auto *revise = button(QStringLiteral("创建修订"),"calibrationRevise",detailActions,[this]{state_->service->openProject(state_->candidate.path,false);});
    auto *copy = button(QStringLiteral("复制 / 另存为"),"calibrationCopyFile",detailActions,[this]{state_->service->copyFile(state_->candidate.path,state_->filename->text());});
    auto *deleteGroup = new QWidget(detailsHeader);
    s.deleteGroup = deleteGroup;
    auto *deleteLayout = new QHBoxLayout(deleteGroup);
    deleteLayout->setContentsMargins(0, 0, 0, 0);
    deleteLayout->setSpacing(4);
    detailActions->addWidget(deleteGroup);
    auto *divider = new QFrame(deleteGroup);
    divider->setObjectName(QStringLiteral("calibrationActionDivider"));
    divider->setFixedWidth(1);
    deleteLayout->addWidget(divider);
    s.deleteFile = button(QStringLiteral("删除"), "calibrationDeleteFile", deleteLayout, [this] {
        const auto target = state_->candidate.path;
        const auto name = QFileInfo(target).fileName();
        const auto prompt = QStringLiteral("确认删除“%1”？活动 Session 使用的文件不能删除。").arg(name);
        if (QMessageBox::question(this, QStringLiteral("删除定标文件"), prompt, QMessageBox::Yes | QMessageBox::No,
                                   QMessageBox::No) == QMessageBox::Yes)
            state_->service->removeFile(target, false);
    });
    s.verifiedFileActions = {revise, copy};
    detailsLayout->addWidget(detailsHeader);

    s.detailPanel = new QWidget(fileDetails);
    s.detailPanel->setObjectName("calibrationDetails");
    auto *detailBody = new QVBoxLayout(s.detailPanel);
    detailBody->setContentsMargins(0, 0, 0, 0);
    detailBody->setSpacing(8);
    s.detailEmpty = new QLabel(QStringLiteral("选择左侧文件查看定标参数"), s.detailPanel);
    s.detailEmpty->setObjectName(QStringLiteral("calibrationDetailEmpty"));
    s.detailEmpty->setAlignment(Qt::AlignCenter);
    s.detailEmpty->setWordWrap(true);
    detailBody->addWidget(s.detailEmpty);
    s.fitCard = new QFrame(s.detailPanel);
    s.fitCard->setObjectName(QStringLiteral("calibrationFitCard"));
    s.fitCardLayout = new QGridLayout(s.fitCard);
    s.fitCardLayout->setContentsMargins(10, 8, 10, 8);
    s.fitCardLayout->setHorizontalSpacing(12);
    s.fitCardLayout->setVerticalSpacing(5);
    constexpr std::array columnWeights{42, 22, 12, 16};
    for (int col = 0; col < 4; ++col) s.fitCardLayout->setColumnStretch(col, columnWeights[col]);
    detailBody->addWidget(s.fitCard);
    s.metadataContainer = new MetadataGrid(s.detailPanel);
    s.metadataContainer->setObjectName("calibrationMetadata");
    auto metadataField = [&](const QString& label, ElidedLabel **value) {
        auto *cell = new QWidget(s.detailPanel);
        auto *layout = new QVBoxLayout(cell);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(1);
        auto *caption = new QLabel(label, cell);
        caption->setProperty("metadataCaption", true);
        *value = new ElidedLabel(cell);
        (*value)->setProperty("metadataValue", true);
        layout->addWidget(caption);
        layout->addWidget(*value);
        s.metadataContainer->addField(cell);
    };
    metadataField(QStringLiteral("任务名称"), &s.metadataTask);
    metadataField(QStringLiteral("创建时间（UTC）"), &s.metadataCreated);
    metadataField(QStringLiteral("输出单位"), &s.metadataUnit);
    metadataField(QStringLiteral("气室有效光程"), &s.metadataPath);
    s.metadataContainer->reflow();
    s.metadataCreated->setObjectName("calibrationCreatedUtc");
    s.metadataTask->setObjectName("calibrationMetadataTask");
    detailBody->addWidget(s.metadataContainer);
    auto *stageFrame = new QFrame(s.detailPanel);
    s.stageContainer = stageFrame;
    stageFrame->setObjectName(QStringLiteral("calibrationStagePillFrame"));
    auto *stageLayout = new QVBoxLayout(stageFrame);
    stageLayout->setContentsMargins(8, 6, 8, 6);
    stageLayout->setSpacing(4);
    s.stageCaption = new QLabel(QStringLiteral("浓度阶段（0）"), stageFrame);
    s.stageCaption->setProperty("metadataCaption", true);
    stageLayout->addWidget(s.stageCaption);
    s.stagePills = new QWidget(stageFrame);
    s.stagePillsLayout = new ChipLayout(s.stagePills);
    stageLayout->addWidget(s.stagePills);
    detailBody->addWidget(stageFrame);
    detailBody->addStretch(1);
    detailsLayout->addWidget(s.detailPanel, 1);

    f->addWidget(workspaceSplit, 1);
    connect(s.fileList, &QListWidget::itemClicked, this, [this] { state_->preferPending = false; setManualMode(false); refreshFileWorkspace(); });
    connect(s.fileList, &QListWidget::currentRowChanged, this, [this](int row) {
        auto& s = *state_;
        s.preferPending = false;
        s.followFittedRequest = false;
        setManualMode(false);
        s.files->setCurrentIndex(row);
        refreshFileWorkspace();
    });
    connect(s.files, &QComboBox::currentIndexChanged, this, [this] { state_->preferPending = false; state_->followFittedRequest = false; refreshFileWorkspace(); });
    auto *footer = new QWidget(files);
    footer->setObjectName("calibrationFileFooter");
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(0, 4, 0, 0);
    for (const auto& note : {QStringLiteral("验证用线性模型 C=aR+b；使用默认温压补偿。文件长期有效，不自动过期。"),
                             QStringLiteral("文件和草稿固定保存于程序安装目录 calibrations/，写入失败不会改存其他目录。")}) {
        auto *label = new QLabel(note, footer);
        label->setWordWrap(true);
        footerLayout->addWidget(label, 1);
    }
    f->addWidget(footer);
    workspace(files,QStringLiteral("定标文件管理"));
    auto *compensation = new QWidget;
    auto *compensationLayout = new QVBoxLayout(compensation);
    auto *formula = new QLabel(QStringLiteral("两路温压补偿系数均为 1，补偿后的积分浓度等于初始积分浓度。"));
    formula->setWordWrap(true);
    compensationLayout->addWidget(formula);
    const auto field = [this](QGridLayout *grid, int row, const QString& label, const char *name,
                              double minimum, double maximum, double value, const QString& suffix, int decimals = 2) {
        auto *editor = new QDoubleSpinBox;
        editor->setObjectName(QLatin1String(name));
        editor->setDecimals(decimals);
        editor->setRange(minimum, maximum);
        editor->setValue(value);
        editor->setSuffix(suffix);
        auto *caption = new QLabel(label);
        caption->setBuddy(editor);
        grid->addWidget(caption, row, 0);
        grid->addWidget(editor, row, 1);
        connect(editor, &QDoubleSpinBox::valueChanged, this, &WaterCalibrationPage::refreshCompensation);
        return editor;
    };
    s.useCompensationExample = new QCheckBox(QStringLiteral("使用示例数据"));
    s.useCompensationExample->setObjectName("calibrationCompensationExample");
    compensationLayout->addWidget(s.useCompensationExample);
    s.compensationExampleFields = new QWidget;
    auto *examples = new QGridLayout(s.compensationExampleFields);
    examples->setContentsMargins(0,0,0,0);
    examples->setColumnStretch(2, 1);
    s.exampleTemperature = field(examples,0,QStringLiteral("示例温度"),"calibrationExampleTemperature",-273.14,1000,30,QStringLiteral(" °C"));
    s.examplePressure = field(examples,1,QStringLiteral("示例气压"),"calibrationExamplePressure",0.01,20000,950,QStringLiteral(" hPa"));
    s.exampleConcentrations[0] = field(examples,2,QStringLiteral("816 nm 遥测 · 初始浓度"),"calibrationExample816",0,1e6,100,QStringLiteral(" ppmv·m"),6);
    s.exampleConcentrations[1] = field(examples,3,QStringLiteral("1368 nm 原位 · 初始浓度"),"calibrationExample1368",0,1e6,120,QStringLiteral(" ppmv·m"),6);
    compensationLayout->addWidget(s.compensationExampleFields);
    connect(s.useCompensationExample, &QCheckBox::toggled, this, &WaterCalibrationPage::refreshCompensation);
    s.compensationEnvironment = new QLabel;
    s.compensationEnvironment->setObjectName("calibrationCompensationEnvironment");
    s.compensationEnvironment->setWordWrap(true);
    compensationLayout->addWidget(s.compensationEnvironment);
    auto *results = new QGridLayout;
    results->setColumnStretch(1, 1);
    results->setColumnStretch(2, 1);
    results->addWidget(new QLabel(QStringLiteral("波长")), 0, 0);
    results->addWidget(new QLabel(QStringLiteral("初始浓度")), 0, 1);
    results->addWidget(new QLabel(QStringLiteral("补偿浓度")), 0, 2);
    for (size_t i = 0; i < CompensationWavelengths.size(); ++i) {
        const auto wave = QString::number(CompensationWavelengths[i]);
        results->addWidget(new QLabel(WaterCalibrationUnits::opticalChannel(CompensationWavelengths[i] == 816 ? 1 : 0)), int(i) + 1, 0);
        s.initialConcentrations[i] = new QLabel;
        s.initialConcentrations[i]->setObjectName(QStringLiteral("calibrationInitial%1").arg(wave));
        results->addWidget(s.initialConcentrations[i], int(i) + 1, 1);
        s.compensatedConcentrations[i] = new QLabel;
        s.compensatedConcentrations[i]->setObjectName(QStringLiteral("calibrationCompensated%1").arg(wave));
        s.compensatedConcentrations[i]->setTextInteractionFlags(Qt::TextSelectableByMouse);
        results->addWidget(s.compensatedConcentrations[i], int(i) + 1, 2);
    }
    compensationLayout->addLayout(results);
    compensationLayout->addStretch();
    sections->addWidget(workspaceScroll(compensation));
    connect(sectionButtons, &QButtonGroup::idClicked, sections, &QStackedWidget::setCurrentIndex);
    connect(sections, &QStackedWidget::currentChanged, this, [this, sectionButtons, steps](int index) {
        setManualMode(false);
        if (index != 0) state_->followFittedRequest = false;
        sectionButtons->button(index)->setChecked(true);
        steps->setVisible(index == 0);
    });
    refreshCompensation();
    s.tabs->tabBar()->hide();pageButtons->button(s.tabs->currentIndex())->setChecked(true);

    connect(s.tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == 3) state_->preferPending = true;
        else state_->followFittedRequest = false;
        setManualMode(false);
        refresh();
    });
    connect(s.service.get(),&CalibrationService::changed,this,[this]{refresh();},Qt::QueuedConnection);
    connect(s.service.get(), &CalibrationService::manualFileFinished, this,
            [this](const QString& request, const QString& path) {
        auto& s = *state_;
        if (request.isEmpty() || request != s.manualRequest) return;
        s.manualRequest.clear();
        if (path.isEmpty()) { refreshManualPreview(); return; }
        setManualMode(false);
        s.generatedCandidate = path;
        refresh();
    }, Qt::QueuedConnection);
    connect(s.service.get(), &CalibrationService::fittedFileFinished, this,
            [this](const QString& request, const QString& path) {
        auto& s = *state_;
        if (request.isEmpty() || request != s.fittedRequest) return;
        s.fittedRequest.clear();
        if (!path.isEmpty() && s.followFittedRequest) {
            s.explicitFits.clear();
            s.preferPending = false;
            s.generatedCandidate = path;
        }
        refreshManualPreview();
        refresh();
    }, Qt::QueuedConnection);
    s.loadingDelay = new QTimer(this);
    s.loadingDelay->setSingleShot(true);
    s.loadingDelay->setInterval(150);
    connect(s.loadingDelay, &QTimer::timeout, this, [this] { refreshFileWorkspace(); });
    connect(s.service.get(), &CalibrationService::inspectionFinished, this,
            [this](const QString& request, const QJsonObject& summary, const QString& sourceSha256, const QString& error) {
        auto& s = *state_;
        if (request != s.inspectionRequest) return;
        s.inspectionRequest.clear();
        s.loadingDelay->stop();
        s.inspectionError = error;
        s.candidate = {s.inspectedFilePath, sourceSha256, summary, s.requestedStamp};
        // A replacement during I/O must never inherit a previous read's cache stamp.
        if (!(s.requestedStamp == State::FileStamp::read(s.inspectedFilePath)))
            s.candidate.stamp = {};
        s.inspectedFiles.insert(QDir::cleanPath(s.inspectedFilePath), s.candidate);
        refreshFileWorkspace();
    }, Qt::QueuedConnection);
    connect(s.stages,&QTableWidget::itemSelectionChanged,this,[this]{
        state_->stageIndex = state_->stages->currentRow();
        refresh();
    });
    connect(s.wave,&QComboBox::currentIndexChanged,this,[this]{state_->reviewFingerprint.clear();state_->selectedIds.clear();refreshReview();});
    connect(s.reviewStage,&QComboBox::currentIndexChanged,this,[this](int i){state_->stageIndex=i;state_->reviewFingerprint.clear();state_->selectedIds.clear();refresh();});
    s.review->selectionChanged=[this](int clickedRow){
        auto& s=*state_;
        s.selectedIds=s.review->selection();
        s.boxRows.clear();
        s.boxPosition = 0;
        if (clickedRow >= 0) {
            s.focusRow = clickedRow;
        } else if (!s.selectedIds.isEmpty()) {
            s.reconcileSelection({});
        }
        s.showPoint();
    };
    for (const char *name : {"calibrationCreateTask","calibrationAddStage","calibrationEditStage","calibrationPauseStage",
                             "calibrationPreviousFit","calibrationNextFit","calibrationRestore","calibrationApplyFit","calibrationCombineDrafts"})
        findChild<QPushButton *>(name)->setProperty("calAction","secondary");
    for (const char *name : {"calibrationRecoverDraft","calibrationStageUp","calibrationStageDown","calibrationStopStage",
                             "calibrationPreviousPoint","calibrationNextPoint"})
        findChild<QPushButton *>(name)->setProperty("calAction","ghost");
    for (const char *name : {"calibrationRemoveStage","calibrationExclude"})
        findChild<QPushButton *>(name)->setProperty("calAction","danger");
    setTheme(false);refresh();
}
WaterCalibrationPage::~WaterCalibrationPage()=default;
void WaterCalibrationPage::hideEvent(QHideEvent *event)
{
    setManualMode(false);
    state_->followFittedRequest = false;
    QWidget::hideEvent(event);
}
void WaterCalibrationPage::showEvent(QShowEvent *event) {QWidget::showEvent(event);refresh();}
std::shared_ptr<CalibrationService> WaterCalibrationPage::service() const {return state_->service;}
void WaterCalibrationPage::refresh(bool reloadTaskInputs)
{
    auto& s=*state_;
    if (!s.draftRequest.isEmpty()) return;
    const auto oldTask=s.view.project.id;
    const QString selectedStageId = s.reviewStage->itemData(s.stageIndex).toString();
    const auto oldFits = s.view.project.fits;
    const auto previousMessageRevision = s.view.messageRevision;
    s.view=s.service->view();const auto& v=s.view;
    const auto waves = v.project.wavelengths();
    const bool fitChanged = std::any_of(waves.cbegin(), waves.cend(), [&](int wave) {
        return oldFits.value(wave).parameters.id != v.project.fits.value(wave).parameters.id;
    });
    const bool revisionChanged = oldTask != v.project.id || s.statisticsRevision != v.project.revision;
    if (revisionChanged || fitChanged) {
        s.explicitFits.clear();
        s.preferPending = true;
    }
    if (revisionChanged) {
        s.followFittedRequest = false;
        s.stageStats.clear();
        s.curves.clear();
        s.statisticsRevision = v.project.revision;
        s.fitProgress->setValue(0);
    }
    if (oldTask != v.project.id) { s.selectedIds.clear(); s.stable->setChecked(false); s.selectableStages.clear(); s.stageMetrics->setRowCount(0); s.reviewFingerprint.clear(); }
    if(oldTask!=v.project.id){s.name->setText(v.project.name);s.stageIndex=-1;}
    s.concentrationUnit->setText(v.project.stageUnit());
    const bool loadInputs = reloadTaskInputs || oldTask!=v.project.id;
    if(loadInputs && v.project.wavelengthNm){
        s.taskWave->setCurrentIndex(s.taskWave->findData(v.project.wavelengthNm));
        QSignalBlocker block(s.wave);s.wave->setCurrentIndex(v.project.wavelengthNm==816?0:1);
    }
    if (loadInputs && v.project.cellPathM>0) s.cellPath->setValue(v.project.cellPathM);
    s.fitWave->setCurrentIndex(s.wave->currentIndex());
    s.fitWave->setVisible(!v.project.wavelengthNm);
    s.wave->setEnabled(!v.project.wavelengthNm);
    s.trend816->setVisible(v.project.wavelengthNm!=1368);
    s.trend1368->setVisible(v.project.wavelengthNm!=816);
    if (v.messageRevision != previousMessageRevision) {
        s.status->setFullText(v.message);
        s.status->setProperty("calibrationError", v.error);
    }
    if(v.message!=s.lastMessage && !v.message.isEmpty()) {
        s.lastMessage=v.message;
        VaporView::LogService::withCurrentInstance([&](VaporView::LogService& log){log.publish(v.error?VaporView::LogLevel::Warning:VaporView::LogLevel::Info,
            QStringLiteral("water_calibration"),QStringLiteral("calibration"),v.message,{{QStringLiteral("event"),QStringLiteral("calibration_state")},{QStringLiteral("task_id"),v.project.id}});});
    }
    s.syncFittedControls();
    if(!isVisible())return;
    // Keep the selected stage when an earlier row is removed or the stages move.
    if (oldTask == v.project.id && !selectedStageId.isEmpty()) {
        for (int row = 0; row < v.project.stages.size(); ++row) {
            if (v.project.stages[row].id == selectedStageId) {
                s.stageIndex = row;
                break;
            }
        }
    }
    refreshSteps();
    s.currentFile->setToolTip(v.selected.valid?QStringLiteral("当前定标：%1 · %2 · %3").arg(v.selectionNames(),(v.selected.project.wavelengthNm ? QStringLiteral("%1 nm · ").arg(v.selected.project.wavelengthNm) : QString())+v.selected.project.name,v.locked?QStringLiteral("本次录制参数已固定"):QStringLiteral("可切换")):QStringLiteral("尚未选择有效 .vcal；正式录制前必须选择"));
    QString selectionError = v.selectionFileErrors.value({v.selected.filename, v.selected.sha256});
    if (selectionError.isEmpty()) selectionError = v.selectionFileErrors.value({v.companion.filename, v.companion.sha256});
    if (!selectionError.isEmpty()) s.currentFile->setToolTip(selectionError);
    if (!v.nextSelectionName.isEmpty())
        s.currentFile->setToolTip(s.currentFile->toolTip() + QStringLiteral(" · 下次录制：") + v.nextSelectionName);
    const auto badge = [](QLabel *label, const QString& text, const char *tone) {
        label->setText(text);
        if (label->property("tone").toString() == QLatin1String(tone)) return;
        label->setProperty("tone", tone);
        label->style()->unpolish(label);
        label->style()->polish(label);
    };
    badge(s.currentFile, !selectionError.isEmpty() ? QStringLiteral(".vcal 已失效") : v.selected.valid ? QStringLiteral(".vcal 已就绪") : QStringLiteral("未选 .vcal"),
          v.selected.valid && selectionError.isEmpty() ? "good" : "warning");
    badge(s.connectionBadge, v.connected ? QStringLiteral("● 在线") : QStringLiteral("● 离线"),
          v.connected ? "good" : "neutral");
    bool compensated = false;
    for (size_t i = 0; i < s.readouts.size(); ++i) {
        const int wave = CompensationWavelengths[i];
        const auto result = v.live.value(wave);
        compensated |= result.valid && result.compensated;
        const auto peak = v.recentPeaks.contains(wave) && std::isfinite(v.recentPeaks[wave]) ? QString::number(v.recentPeaks[wave], 'g', 8) : QStringLiteral("—");
        const auto concentration = result.valid ? QString::number(result.value, 'g', 8) + ' ' + result.unit : QStringLiteral("待定标");
        s.readouts[i]->setText(QStringLiteral("R=%1 · %2").arg(peak, concentration));
        s.readouts[i]->setToolTip(result.status);
    }
    badge(s.compensationBadge, compensated ? QStringLiteral("已温压补偿") : QStringLiteral("默认温压补偿"),
          compensated ? "good" : "neutral");
    const auto fill = [](QComboBox *combo, const QStringList& paths, const auto& label) {
        const auto previous = combo->currentData();
        const QSignalBlocker blocker(combo);
        combo->clear();
        for (const auto& path : paths) combo->addItem(label(path), path);
        const int index = combo->findData(previous);
        if (index >= 0) combo->setCurrentIndex(index);
    };
    if (s.displayedFiles != v.files) {
        fill(s.files, v.files, [](const QString& path) { return QFileInfo(path).fileName(); });
        s.displayedFiles = v.files;
        refreshManualPreview();
    }
    if (!s.generatedCandidate.isEmpty()) {
        const int index = s.files->findData(s.generatedCandidate);
        s.generatedCandidate.clear();
        if (index >= 0) s.files->setCurrentIndex(index);
    }
    refreshCompensation();
    if (s.tabs->currentIndex() == 3) { refreshFileWorkspace(); return; }
    if (s.displayedDrafts != v.drafts || s.displayedDraftDates != v.draftCreatedUtc) {
        fill(s.drafts, v.drafts, [&](const QString& path) { return draftLabel(v, path); });
        s.displayedDrafts = v.drafts;
        s.displayedDraftDates = v.draftCreatedUtc;
    }
    s.recoverDraft->setEnabled(!v.drafts.isEmpty());
    s.stages->horizontalHeaderItem(1)->setText(QStringLiteral("浓度\n(%1)").arg(v.project.stageUnit()));
    s.stages->horizontalHeaderItem(5)->setText(v.project.wavelengthNm ? QStringLiteral("%1 nm\n周期数").arg(v.project.wavelengthNm) : QStringLiteral("816/1368\n周期数"));
    s.stages->horizontalHeaderItem(5)->setToolTip(v.project.wavelengthNm ? WaterCalibrationUnits::opticalChannel(v.project.wavelengthNm == 816 ? 1 : 0) : QStringLiteral("816 遥测 / 1368 原位"));
    {QSignalBlocker block(s.stages);const int current=s.stageIndex;s.stages->setRowCount(v.project.stages.size());
        for(int i=0;i<v.project.stages.size();++i){const auto& st=v.project.stages[i];cell(s.stages,i,0,QString::number(i+1));cell(s.stages,i,1,QString::number(st.concentration,'g',10));cell(s.stages,i,2,statusText(st.status));cell(s.stages,i,3,durationSeconds(st.configuredMs));cell(s.stages,i,4,durationSeconds(st.effectiveMs));cell(s.stages,i,5,v.project.wavelengthNm ? QString::number(st.samples.value(v.project.wavelengthNm).size()) : QStringLiteral("%1 / %2").arg(st.samples.value(816).size()).arg(st.samples.value(1368).size()));
            QStringList means, rsds;
            for (int wave : v.project.wavelengths()) {
                auto& cache = s.stageStats[st.id];
                if (!cache.contains(wave) || cache[wave].raw != st.samples.value(wave).size()) cache[wave] = st.statistics(wave);
                const auto& stats = cache[wave];
                means << (stats.used ? QString::number(stats.mean, 'g', 8) : QStringLiteral("—"));
                rsds << (stats.used >= 2 && stats.mean != 0 ? QString::number(100 * stats.standardDeviation / std::abs(stats.mean), 'f', 2) + '%' : QStringLiteral("—"));
            }
            cell(s.stages,i,6,means.join(" / ")); cell(s.stages,i,7,rsds.join(" / ")); cell(s.stages,i,8,st.note);
            s.stages->item(i,8)->setToolTip(st.note);
        }
        s.stageIndex = s.stages->rowCount() ? qBound(0, current, s.stages->rowCount()-1) : -1;
        if (s.stageIndex >= 0) s.stages->selectRow(s.stageIndex);
    }
    const QString currentId = s.stageIndex >= 0 ? v.project.stages[s.stageIndex].id : QString();
    if (s.selectedStageId != currentId || oldTask != v.project.id) {
        s.selectedStageId = currentId;
        const auto stage = v.project.stages.value(s.stageIndex);
        s.concentration->setValue(stage.concentration);
        s.seconds->setValue(stage.configuredMs / 1000.0);
        s.note->setText(stage.note);
        s.stable->setChecked(false);
        s.selectedIds.clear();
        s.reviewFingerprint.clear();
    }
    const int active=v.acquiring?v.activeStage:s.stageIndex;
    if(active>=0 && active<v.project.stages.size()) {
        const auto& st=v.project.stages[active];s.progress->setValue(int(st.effectiveMs*1000/st.configuredMs));
        s.trend816->setStage(st,816);s.trend1368->setStage(st,1368);
        QStringList counts, rsdReadings;
        for(int wave:v.project.wavelengths()) {
            const auto stats=st.statistics(wave);
            rsdReadings << stageRsd(st, wave);
            counts << QStringLiteral("%1 有效 %2，质量无效 %3").arg(WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0)).arg(stats.valid).arg(stats.invalid);
        }
        s.acquisitionRsd->setText(rsdReadings.value(0));
        s.secondAcquisitionRsd->setText(rsdReadings.value(1));
        s.secondAcquisitionRsd->setVisible(rsdReadings.size() > 1);
        s.progressText->setText(QStringLiteral("%1 %2 · %3；有效 %4 / %5 秒，剩余 %6 秒，墙上耗时 %7 秒\n%8")
            .arg(st.concentration,0,'g',8).arg(v.project.stageUnit(),statusText(st.status),durationSeconds(st.effectiveMs),durationSeconds(st.configuredMs),durationSeconds(st.configuredMs-st.effectiveMs),durationSeconds(st.wallMs),counts.join(" / ")));
    }else{
        s.acquisitionRsd->setText(QStringLiteral("30 秒 RSD —"));
        s.secondAcquisitionRsd->hide();
        s.trend816->setStage({},816);s.trend1368->setStage({},1368);
        s.progress->setValue(0);s.progressText->setText(QStringLiteral("创建任务并添加浓度阶段；每阶段默认 600 秒，每个新任务采集一个波长。"));}
    {
        QSignalBlocker block(s.reviewStage);
        for (int row = 0; row < v.project.stages.size(); ++row) {
            const auto& stage = v.project.stages[row];
            const auto label = QStringLiteral("阶段 %1 · %2 %3 · %4").arg(row+1).arg(stage.concentration, 0, 'g', 8)
                .arg(v.project.stageUnit(), statusText(stage.status));
            if (s.reviewStage->itemData(row) != stage.id) {
                // Insert missing stages in order, removing obsolete rows ahead of existing ones.
                int existing = s.reviewStage->findData(stage.id);
                if (existing < row) s.reviewStage->insertItem(row, label, stage.id);
                else while (existing-- > row) s.reviewStage->removeItem(row);
            }
            if (s.reviewStage->itemText(row) != label) s.reviewStage->setItemText(row, label);
        }
        while (s.reviewStage->count() > v.project.stages.size())
            s.reviewStage->removeItem(s.reviewStage->count() - 1);
        if (s.reviewStage->currentIndex() != s.stageIndex)
            s.reviewStage->setCurrentIndex(s.stageIndex);
    }
    refreshReview();
}
void WaterCalibrationPage::refreshFileWorkspace(bool forceInspection, bool announce)
{
    auto& s = *state_;
    const auto& view = s.view;
    const auto fits = s.pendingFits();
    const bool hasPending = !fits.isEmpty() && s.filePages->currentIndex() == 0;
    const bool pending = hasPending && s.preferPending;
    QString suggestedFile;
    if (hasPending) {
        const int wave = view.project.wavelengthNm;
        const auto& timestamp = fits.value(s.fitWave->currentIndex() == 0 ? 816 : 1368, fits.first()).parameters.createdUtc;
        s.recommendation = recommendedStem(view.project.name, timestamp);
        const auto stem = s.filename->text().trimmed().isEmpty() ? s.recommendation : s.filename->text();
        suggestedFile = CalibrationFileStore::availableFilename(stem, wave,
            [&](const QString& candidate){ return s.files->findText(candidate, Qt::MatchFixedString) >= 0; });
        showVerifiedFileName(suggestedFile,wave,s.pendingWave,s.pendingName);
        s.pendingRow->setAccessibleName(QStringLiteral("待生成 · %1").arg(suggestedFile));
    }
    if (s.filePages->currentIndex() == 0)
        s.filename->setPlaceholderText(hasPending ? s.recommendation : QStringLiteral("新建或复制文件名"));
    s.pendingRow->setVisible(hasPending);
    s.savedHeading->setVisible(hasPending);
    s.syncFittedControls();
    s.pendingStatus->setVisible(pending);
    if (pending) {
        QStringList stages;
        for (const auto& id : fits.first().stageIds)
            stages.append(QString::number(view.project.stageIndex(id) + 1));
        s.pendingStatus->setText(stages.isEmpty() ? QStringLiteral("待生成预览 · 旧版双路拟合")
                                                  : QStringLiteral("待生成预览 · 组合 %1").arg(stages.join(" + ")));
    }
    for (auto *action : {s.selectFile,s.inspectFile,s.verifiedFileActions[0],s.verifiedFileActions[1]})
        action->setVisible(!pending);
    s.deleteGroup->setVisible(!pending);
    if (s.fitCard->property("pending").toBool() != pending) {
        s.fitCard->setProperty("pending",pending);
        s.fitCard->style()->unpolish(s.fitCard);
        s.fitCard->style()->polish(s.fitCard);
    }
    const auto currentCandidate = pending ? QString() : s.files->currentData().toString();
    const bool rebuild = s.listedPaths != view.files;
    if (rebuild) {
        const QSignalBlocker blockList(s.fileList);
        s.inspectedFiles.removeIf([&](QHash<QString, State::FilePreview>::iterator it) {
            return !view.files.contains(it.key());
        });
        s.listedPaths = view.files;
        s.fileList->clear();
        for (const auto& path : view.files) {
            const auto fileName = QFileInfo(path).fileName();
            auto *item = new QListWidgetItem(s.fileList);
            item->setData(Qt::UserRole, path);
            item->setData(Qt::AccessibleTextRole, fileName);
            item->setSizeHint(QSize(0, s.fileRowHeight));
            auto *row = new QWidget(s.fileList);
            row->setObjectName(QStringLiteral("calibrationFileRow"));
            auto *layout = new QHBoxLayout(row);
            layout->setContentsMargins(8, 3, 8, 3);
            layout->setSpacing(6);
            auto *pill = new QLabel(row);
            pill->setObjectName(QStringLiteral("calibrationWavelengthPill"));
            pill->hide();
            layout->addWidget(pill);
            auto *name = new ElidedLabel(row);
            name->setObjectName(QStringLiteral("calibrationFileName"));
            const QPersistentModelIndex index(s.fileList->indexFromItem(item));
            name->updateItemTip = [model = s.fileList->model(), index, row](const QString& tip) {
                row->setToolTip(tip);
                if (index.isValid() && index.data(Qt::ToolTipRole).toString() != tip)
                    model->setData(index, tip, Qt::ToolTipRole);
            };
            name->setFullText(fileName, fileName);
            layout->addWidget(name, 1);
            auto *selected = new QLabel(QStringLiteral("当前选用"), row);
            selected->setObjectName(QStringLiteral("calibrationCurrentPill"));
            selected->setProperty("currentPill", true);
            selected->hide();
            layout->addWidget(selected);
            // Give the main window's hover filter the actual row and its elided filename.
            // Mouse clicks from these plain row widgets propagate to the list viewport.
            for (auto *label : {pill, static_cast<QLabel *>(name), selected})
                label->setAttribute(Qt::WA_TransparentForMouseEvents);
            s.fileList->setItemWidget(item, row);
        }
    }
    const int selectedRow = pending ? -1 : s.files->currentIndex();
    if (s.fileList->currentRow() != selectedRow) {
        QSignalBlocker blocker(s.fileList);
        s.fileList->setCurrentRow(selectedRow);
    }
    s.inspectFile->setEnabled(!currentCandidate.isEmpty());
    if (forceInspection || currentCandidate != s.inspectedFilePath) {
        s.inspectedFilePath = currentCandidate;
        s.inspectionError.clear();
        s.inspectionRequest.clear();
        s.candidate = {};
        s.loadingDelay->stop();
        if (!currentCandidate.isEmpty()) {
            const auto key = QDir::cleanPath(currentCandidate);
            s.requestedStamp = State::FileStamp::read(currentCandidate);
            const auto cached = s.inspectedFiles.find(key);
            if (!forceInspection && cached != s.inspectedFiles.cend() && !cached->sourceSha256.isEmpty() &&
                !s.requestedStamp.path.isEmpty() && cached->stamp == s.requestedStamp) {
                s.candidate = *cached;
            } else {
                if (cached != s.inspectedFiles.end()) cached->stamp = {};
                const auto request = calibrationUuid();
                if (s.service->inspectFile(currentCandidate, request, announce)) {
                    s.inspectionRequest = request;
                    s.loadingDelay->start();
                } else {
                    s.inspectionError = QStringLiteral("定标服务不可用或操作队列繁忙，请稍后点击“查看详情”重试");
                    s.status->setFullText(s.inspectionError);
                }
            }
        }
    }
    QString previewKey;
    if (pending) {
        for (const auto& fit : fits) previewKey += fit.parameters.id;
        if (s.pendingDigest != previewKey) {
            s.pendingDigest = previewKey;
            s.pendingSummary = pendingDocument(view.project, fits);
        }
    }
    const auto& document = pending ? s.pendingSummary : s.candidate.document;
    const bool verified = !pending && !s.candidate.sourceSha256.isEmpty();
    const bool hasDocument = pending || verified;
    s.selectFile->setEnabled(verified);
    for (auto *action : s.verifiedFileActions) action->setEnabled(verified);
    // A failed inspection still identifies the file that the user may want to remove.
    s.deleteFile->setEnabled(!pending && !s.candidate.path.isEmpty());
    const bool holdFrame = !s.inspectionRequest.isEmpty() && s.loadingDelay->isActive() && !s.displayedDocumentDigest.isEmpty();
    const auto fileName = QFileInfo(currentCandidate).fileName();
    const auto project = document.value(QStringLiteral("project")).toObject();
    const auto digest = pending ? previewKey : document["sha256"].toString();
    const auto updateRow = [&](QListWidgetItem *item) {
        const auto path = item->data(Qt::UserRole).toString();
        const auto& active = view.selected.filename == path ? view.selected : view.companion;
        const bool activePath = active.valid && active.filename == path;
        const auto identity = s.inspectedFiles.constFind(QDir::cleanPath(path));
        const bool current = activePath && (identity == s.inspectedFiles.cend() || identity->sourceSha256 == active.sha256);
        const int wavelength = identity != s.inspectedFiles.cend() ? identity->wavelength() :
                               activePath ? active.project.wavelengthNm : 0;
        auto *row = s.fileList->itemWidget(item);
        showVerifiedFileName(item->data(Qt::AccessibleTextRole).toString(), wavelength, row->findChild<QLabel *>("calibrationWavelengthPill"),
                             static_cast<ElidedLabel *>(row->findChild<QLabel *>("calibrationFileName")));
        row->findChild<QLabel *>("calibrationCurrentPill")->setVisible(current);
        if (!holdFrame && item == s.fileList->currentItem()) {
            showVerifiedFileName(fileName, wavelength, s.detailWavelengthPill, s.detailFileName);
            s.detailCurrentPill->setVisible(current);
        }
    };
    if (pending) {
        showVerifiedFileName(suggestedFile,view.project.wavelengthNm,s.detailWavelengthPill,s.detailFileName);
        s.detailCurrentPill->hide();
    } else if (!s.fileList->currentItem()) {
        showVerifiedFileName(QStringLiteral("定标文件"), 0, s.detailWavelengthPill, s.detailFileName);
        s.detailCurrentPill->hide();
    }
    if (rebuild || view.selected.filename != s.activeFile || view.companion.filename != s.companionFile ||
        view.selectionKey() != s.selectionKey) {
        s.activeFile = view.selected.filename;
        s.companionFile = view.companion.filename;
        s.selectionKey = view.selectionKey();
        for (int i = 0; i < s.fileList->count(); ++i) updateRow(s.fileList->item(i));
    } else if (auto *item = s.fileList->currentItem()) updateRow(item);
    const auto settleLayout = qScopeGuard([this, &s] {
        s.fileLayoutRefresh.run(s.detailPanel, [this] {
            auto& s = *state_;
            s.fileHeader->reflow();
            VaporView::activateLayoutChain(s.fileHeader);
            if (s.metadataContainer->isVisible()) {
                s.metadataContainer->reflow();
                VaporView::activateLayoutChain(s.metadataContainer);
            }
        });
    });
    if (holdFrame) return;
    if (hasDocument && !digest.isEmpty() && digest == s.displayedDocumentDigest) return;
    const bool updates = s.detailPanel->updatesEnabled();
    if (updates) s.detailPanel->setUpdatesEnabled(false);
    const auto repaint = qScopeGuard([&] { if (updates) s.detailPanel->setUpdatesEnabled(true); });
    s.detailEmpty->setVisible(!hasDocument);
    s.fitCard->setVisible(hasDocument);
    s.metadataContainer->setVisible(hasDocument);
    s.stageContainer->setVisible(hasDocument);
    if (!hasDocument) {
        // Reserve one line while the delayed loading message is blank.
        s.detailEmpty->setMinimumHeight(s.inspectionRequest.isEmpty() ? 0 : s.detailEmpty->fontMetrics().height());
        s.detailEmpty->setText(currentCandidate.isEmpty() ? QStringLiteral("定标文件库为空")
            : !s.inspectionError.isEmpty() ? s.inspectionError
            : s.loadingDelay->isActive() ? QString() : QStringLiteral("正在读取定标参数…"));
        s.displayedDocumentDigest.clear();
        return;
    }
    s.displayedDocumentDigest = digest;

    const auto fitLabel = [](const QString& text, const char *name, QWidget *parent) {
        auto *label = new ElidedLabel(parent);
        label->setObjectName(QLatin1String(name));
        label->setFullText(text);
        return label;
    };
    const QStringList headings{QStringLiteral("通道与拟合公式"), QStringLiteral("标气 R 范围"),
                               QStringLiteral("R²"), QStringLiteral("RMSE")};
    if (s.fitCardLayout->isEmpty()) {
        for (int col = 0; col < headings.size(); ++col)
            s.fitCardLayout->addWidget(fitLabel(headings[col], "calibrationFitHeading", s.fitCard), 0, col);
    }
    int gridRow = 1;
    const auto documentFits = project.value(QStringLiteral("fits")).toObject();
    const auto wavelengths = project.value(QStringLiteral("wavelength_nm")).toInt()
        ? QList<int>{project.value(QStringLiteral("wavelength_nm")).toInt()} : QList<int>{816, 1368};
    QStringList units;
    for (const int wavelength : wavelengths) {
        auto fit = documentFits.value(QString::number(wavelength)).toObject().value(QStringLiteral("parameters")).toObject();
        if (fit.isEmpty()) {
            for (const auto& entry : project["legacy_fits"].toArray()) {
                const auto legacy = entry.toObject();
                if (legacy["dataset"].toObject()["wavelength_nm"].toInt() == wavelength) { fit = legacy; break; }
            }
        }
        if (fit.isEmpty()) continue;
        units << project["channel_units"].toObject().value(QString::number(wavelength)).toString(project["unit"].toString());
        // Reuse the channel stack and metric cells when browsing another document.
        if (!s.fitCardLayout->itemAtPosition(gridRow, 0)) {
            auto *divider = new QFrame(s.fitCard);
            divider->setObjectName(QStringLiteral("calibrationFitDivider"));
            divider->setFixedHeight(1);
            s.fitCardLayout->addWidget(divider, gridRow, 0, 1, 4);
            auto *channel = new QWidget(s.fitCard);
            auto *stack = new QVBoxLayout(channel);
            stack->setContentsMargins(0, 0, 0, 0);
            stack->setSpacing(2);
            stack->addWidget(fitLabel({}, "calibrationFitChannel", channel));
            stack->addWidget(fitLabel({}, "calibrationFormula", channel));
            s.fitCardLayout->addWidget(channel, gridRow + 1, 0);
            const std::array names{"calibrationRange", "calibrationR2", "calibrationRmse"};
            for (int col = 1; col < 4; ++col)
                s.fitCardLayout->addWidget(fitLabel({}, names[col - 1], s.fitCard), gridRow + 1, col);
        }
        ++gridRow;
        auto *channel = s.fitCardLayout->itemAtPosition(gridRow, 0)->widget()->layout();
        static_cast<ElidedLabel *>(channel->itemAt(0)->widget())->setFullText(WaterCalibrationUnits::opticalChannel(wavelength == 816 ? 1 : 0));
        const auto formula = project["origin"] == "manual_formula"
            ? project["manual_formula"].toString() : formatFitFormula(fit);
        static_cast<ElidedLabel *>(channel->itemAt(1)->widget())->setFullText(formula);
        const auto range = fit["r_min"].isDouble() && fit["r_max"].isDouble()
            ? fitNumber(fit["r_min"]) + QStringLiteral(" 至 ") + fitNumber(fit["r_max"]) : QStringLiteral("—");
        const std::array metrics{range, fitNumber(fit["r_squared"], 6), fitNumber(fit["rmse"], 6)};
        for (int col = 1; col < 4; ++col)
            static_cast<ElidedLabel *>(s.fitCardLayout->itemAtPosition(gridRow, col)->widget())->setFullText(metrics[col-1]);
        ++gridRow;
    }
    for (int i = s.fitCardLayout->count() - 1; i >= 0; --i) {
        int row, column, rows, columns;
        s.fitCardLayout->getItemPosition(i, &row, &column, &rows, &columns);
        if (row >= gridRow) {
            auto *item = s.fitCardLayout->takeAt(i);
            delete item->widget();
            delete item;
        }
    }
    const auto metadata = [&](ElidedLabel *label, const QString& value) { label->setFullText(value.isEmpty() ? QStringLiteral("—") : value); };
    metadata(s.metadataTask, project.value(QStringLiteral("name")).toString());
    metadata(s.metadataCreated, document.value(QStringLiteral("created_utc")).toString());
    units.removeDuplicates();
    metadata(s.metadataUnit, units.join(QStringLiteral(" / ")));
    metadata(s.metadataPath, project.contains(QStringLiteral("cell_effective_path_m"))
        ? QStringLiteral("%1 m").arg(project.value(QStringLiteral("cell_effective_path_m")).toDouble(), 0, 'g', 8) : QString());
    const auto stages = documentStageLabels(document);
    s.stageCaption->setText(QStringLiteral("浓度阶段（%1）").arg(stages.size()));
    while (s.stagePillsLayout->count()) {
        auto *item = s.stagePillsLayout->takeAt(0);
        delete item->widget();
        delete item;
    }
    if (stages.isEmpty()) {
        auto *empty = new QLabel(QStringLiteral("无标气阶段（0）"), s.stagePills);
        empty->setProperty("stagePill", true);
        s.stagePillsLayout->addWidget(empty);
    } else {
        for (const auto& value : stages) {
            auto *pill = new QLabel(value, s.stagePills);
            pill->setProperty("stagePill", true);
            s.stagePillsLayout->addWidget(pill);
        }
    }
}

QWidget *WaterCalibrationPage::createManualPanel()
{
    auto& s = *state_;
    auto *panel = new QWidget;
    panel->setObjectName("manualCalibrationPanel");
    auto *body = new QVBoxLayout(panel);
    body->setContentsMargins(8, 0, 0, 0);
    body->setSpacing(14);

    auto *header = new QHBoxLayout;
    auto *titles = new QVBoxLayout;
    auto *title = new QLabel(QStringLiteral("导入手动定标公式"));
    title->setObjectName("manualCalibrationTitle");
    titles->addWidget(title);
    auto *hint = new QLabel(QStringLiteral("填写下方系数后，直接点左侧「生成 .vcal」保存"));
    hint->setProperty("metadataCaption", true);
    hint->setWordWrap(true);
    titles->addWidget(hint);
    header->addLayout(titles, 1);
    auto *actions = new QHBoxLayout;
    header->addLayout(actions);
    s.manualLoad = button(QStringLiteral("从公式文本读取系数…"), "manualCalibrationLoad", actions, [this] {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("打开 UTF-8 公式文本"), {}, QStringLiteral("公式文本 (*.txt)"));
        if (path.isEmpty()) return;
        QFile file(path);
        QString error;
        QPair<QString, QString> coefficients;
        if (!file.open(QIODevice::ReadOnly)) {
            error = file.errorString();
        } else {
            const auto bytes = file.read(4097);
            if (bytes.size() > 4096) error = QStringLiteral("请选择不超过 4096 字节的公式文本");
            else CalibrationProject::fromManualFormula(QStringLiteral("手动定标"), 816, QString::fromUtf8(bytes), &error, &coefficients);
        }
        if (!error.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("读取公式文本"), error);
            return;
        }
        state_->slope->setText(coefficients.first);
        state_->intercept->setText(coefficients.second);
    });
    auto *divider = new QFrame;
    divider->setObjectName("calibrationActionDivider");
    divider->setFixedSize(1, 18);
    actions->addWidget(divider, 0, Qt::AlignVCenter);
    button(QStringLiteral("取消"), "manualCalibrationCancel", actions, [this] { setManualMode(false); });
    body->addLayout(header);

    auto *optics = new QHBoxLayout;
    optics->addWidget(new QLabel(QStringLiteral("定标光路")));
    s.manualWave = new QButtonGroup(panel);
    for (int wave : CompensationWavelengths) {
        auto *pill = new QPushButton(wave == 816 ? QStringLiteral("CH1 · 816 nm 遥测") : QStringLiteral("CH0 · 1368 nm 原位"));
        pill->setObjectName(QStringLiteral("manualCalibrationWave%1").arg(wave));
        pill->setCheckable(true);
        pill->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        s.manualWave->addButton(pill, wave);
        optics->addWidget(pill);
    }
    optics->addStretch();
    body->addLayout(optics);
    auto *fields = new QGridLayout;
    const auto coefficient = [&](int col, const QString& caption, const char *id, const QString& hint) {
        auto *label = new QLabel(caption);
        auto *edit = new QLineEdit;
        edit->setObjectName(QLatin1String(id));
        edit->setPlaceholderText(hint);
        auto *validator = new QDoubleValidator(edit);
        auto locale = QLocale::c();
        locale.setNumberOptions(QLocale::RejectGroupSeparator);
        validator->setLocale(locale);
        edit->setValidator(validator);
        label->setBuddy(edit);
        fields->addWidget(label, 0, col);
        fields->addWidget(edit, 1, col);
        fields->setColumnStretch(col, 1);
        return edit;
    };
    s.slope = coefficient(0, QStringLiteral("斜率 a"), "manualCalibrationSlope", QStringLiteral("例如 6895"));
    s.intercept = coefficient(1, QStringLiteral("截距 b"), "manualCalibrationIntercept", QStringLiteral("例如 -1364"));
    body->addLayout(fields);

    auto *card = new QFrame;
    card->setObjectName("manualCalibrationCard");
    auto *preview = new QGridLayout(card);
    preview->setContentsMargins(12, 10, 12, 10);
    preview->setHorizontalSpacing(12);
    s.manualHeading = new QLabel;
    s.manualHeading->setTextFormat(Qt::PlainText);
    s.manualHeading->setWordWrap(true);
    s.manualHeading->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    s.manualFormula = new QLabel;
    s.manualCheck = new QLabel;
    for (auto *value : {s.manualFormula, s.manualCheck}) {
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        value->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    }
    s.manualHeading->setObjectName("manualCalibrationHeading");
    s.manualFormula->setObjectName("manualCalibrationFormula");
    s.manualCheck->setObjectName("manualCalibrationCheck");
    s.manualHeading->setProperty("metadataCaption", true);
    auto *checkHeading = new QLabel(QStringLiteral("校验点检查"));
    checkHeading->setProperty("metadataCaption", true);
    preview->addWidget(s.manualHeading, 0, 0);
    preview->addWidget(s.manualFormula, 1, 0);
    preview->addWidget(checkHeading, 0, 1);
    preview->addWidget(s.manualCheck, 1, 1);
    preview->setColumnStretch(0, 6);
    preview->setColumnStretch(1, 5);
    body->addWidget(card);
    body->addStretch();
    connect(s.manualWave, &QButtonGroup::idToggled, this, [this] { refreshManualPreview(); });
    for (auto *edit : {s.slope, s.intercept, s.filename})
        connect(edit, &QLineEdit::textChanged, this, [this] { refreshManualPreview(); });
    return panel;
}

void WaterCalibrationPage::setManualMode(bool enabled)
{
    auto& s = *state_;
    if ((enabled && !s.fittedRequest.isEmpty()) || enabled == (s.filePages->currentIndex() == 1)) return;
    s.manualButton->setChecked(enabled);
    if (enabled) {
        s.normalFilename = s.filename->text();
        s.slope->clear();
        s.intercept->clear();
        s.manualWave->setExclusive(false);
        if (auto *checked = s.manualWave->checkedButton()) checked->setChecked(false);
        s.manualWave->setExclusive(true);
    }
    s.filePages->setCurrentIndex(enabled ? 1 : 0);
    s.filename->setPlaceholderText(enabled ? QStringLiteral("手动公式文件名") : QStringLiteral("新建或复制文件名"));
    s.filename->setProperty("manualMode", enabled);
    s.filename->style()->unpolish(s.filename);
    s.filename->style()->polish(s.filename);
    s.filename->setText(enabled && s.normalFilename.isEmpty() ? QStringLiteral("手动定标") : s.normalFilename);
    s.manualRequest.clear();
    refreshManualPreview();
    if (enabled) refreshFileWorkspace();
}

void WaterCalibrationPage::refreshManualPreview()
{
    auto& s = *state_;
    const bool editable = s.manualRequest.isEmpty() && s.fittedRequest.isEmpty();
    s.filename->setEnabled(editable);
    s.slope->setEnabled(editable);
    s.intercept->setEnabled(editable);
    s.manualLoad->setEnabled(editable);
    for (auto *wave : s.manualWave->buttons()) wave->setEnabled(editable);
    if (s.filePages->currentIndex() != 1) {
        s.syncFittedControls();
        if (s.loadingDelay && s.tabs->currentIndex() == 3) refreshFileWorkspace();
        return;
    }
    const auto name = s.filename->text().trimmed();
    const int wave = s.manualWave->checkedId();
    const bool ready = s.slope->hasAcceptableInput() && s.intercept->hasAcceptableInput();
    s.generate->setEnabled(editable && wave > 0 && !name.isEmpty() && ready);
    QString heading = QStringLiteral("实时公式预览");
    if (wave > 0 && !name.isEmpty()) {
        const auto filename = CalibrationFileStore::availableFilename(name, wave, [&](const QString& candidate) {
            return s.files->findText(candidate, Qt::MatchFixedString) >= 0;
        });
        heading += QStringLiteral("（将生成：%1）").arg(filename);
    }
    s.manualHeading->setText(heading);
    QString formula = QStringLiteral("CL = (aR + b) ppmv·m");
    QString check = QStringLiteral("—");
    if (ready) {
        auto offset = s.intercept->text();
        const bool negative = offset.startsWith('-');
        if (negative || offset.startsWith('+')) offset.remove(0, 1);
        formula = QStringLiteral("CL = (%1R %2 %3) ppmv·m").arg(s.slope->text(), negative ? QStringLiteral("−") : QStringLiteral("+"), offset);
        check = QStringLiteral("R = 1 时，CL = %1 ppmv·m").arg(std::fma(s.slope->text().toDouble(), 1.0, s.intercept->text().toDouble()), 0, 'g', 12);
    }
    s.manualFormula->setText(formula);
    s.manualCheck->setText(check);
}

void WaterCalibrationPage::refreshCompensation()
{
    auto& s = *state_;
    const bool example = s.useCompensationExample->isChecked();
    s.compensationExampleFields->setVisible(example);
    const auto& environment = s.view.compensationEnvironment;
    const double temperature = example ? s.exampleTemperature->value() : environment.temperatureC;
    const double pressure = example ? s.examplePressure->value() : environment.pressureHpa;
    const bool hasEnvironment = std::isfinite(temperature) && std::isfinite(pressure);
    s.compensationEnvironment->setText(hasEnvironment
        ? QStringLiteral("%1    温度 %2 °C    气压 %3 hPa")
              .arg(example ? QStringLiteral("示例数据") : environment.source)
              .arg(temperature,0,'f',2).arg(pressure,0,'f',2)
        : QStringLiteral("等待有效温度和气压。可勾选「使用示例数据」试算。"));
    for (size_t i = 0; i < CompensationWavelengths.size(); ++i) {
        const auto live = s.view.live.value(CompensationWavelengths[i]);
        const double initial = example ? s.exampleConcentrations[i]->value() : live.initial;
        const auto unit = example ? WaterCalibrationUnits::integratedColumn : live.unit;
        const bool valid = (example || live.valid) && std::isfinite(initial);
        const auto format = [&unit](double value) { return QString::number(value,'g',8) + ' ' + unit; };
        s.initialConcentrations[i]->setText(valid ? format(initial) : QStringLiteral("—"));
        s.compensatedConcentrations[i]->setText(s.initialConcentrations[i]->text());
    }
}
void WaterCalibrationPage::refreshReview()
{
    auto& s=*state_;const auto& p=s.view.project;const int w=s.wave->currentIndex()==0?816:1368;
    if (s.stageIndex<0 || s.stageIndex>=p.stages.size()) {
        s.reviewFingerprint.clear();
        s.reviewRows.clear();
        s.selectedIds.clear();
        s.boxRows.clear();
        s.focusRow = -1;
        for (auto *value : s.kpi) value->setText(QStringLiteral("—"));
        s.review->setStage({},w);
        s.showPoint();
    } else {
    const auto& stage = p.stages.at(s.stageIndex);
    const auto rows = stage.samples.value(w);
    const auto key = QStringLiteral("%1:%2:%3:%4").arg(stage.id).arg(p.revision).arg(rows.size()).arg(w);
    // A restored snapshot can replace the samples without changing the revision or row count.
    if (key != s.reviewFingerprint || !rows.isSharedWith(s.reviewRows)) {
        const auto focusId = !s.reviewFingerprint.isEmpty() && s.focusRow >= 0
            ? s.reviewRows.at(s.focusRow).feature.id : QString();
        s.reviewRows = rows;
        s.reconcileSelection(focusId);
        s.reviewFingerprint = key;
        s.review->setStage(stage,w);
        s.showPoint();
    }
    const auto st = stage.statistics(w);
    const auto colored = [](int value, const char *color) {
        return QStringLiteral("<span style='color:%1'>%2</span>").arg(color).arg(value);
    };
    s.kpi[0]->setText(QStringLiteral("%1 / %2").arg(colored(st.used, s.dark ? "#8BF0A8" : "#145F30")).arg(st.raw));
    s.kpi[1]->setText(QStringLiteral("%1 / %2")
        .arg(st.invalid ? colored(st.invalid, s.dark ? "#FFA6A6" : "#A12427") : QString::number(0))
        .arg(st.excluded ? colored(st.excluded, s.dark ? "#FFCE83" : "#784500") : QString::number(0)));
    s.kpi[2]->setText(st.used ? QString::number(st.mean,'g',8) : QStringLiteral("—"));
    s.kpi[3]->setText(st.used ? QString::number(st.standardDeviation,'g',8) : QStringLiteral("—"));
    s.kpi[4]->setText(st.used ? QStringLiteral("%1 / %2").arg(st.minimum,0,'g',7).arg(st.maximum,0,'g',7) : QStringLiteral("—"));
    }
    QStringList available;
    for (const auto& stage : p.stages) if (stage.status == "complete") available << stage.id;
    if (s.selectableStages != available || s.stageMetrics->rowCount() != available.size()) {
        QSet<QString> unchecked;
        for (int i = 0; i < s.stageMetrics->rowCount(); ++i) {
            const auto *item = s.stageMetrics->item(i,0);
            if (item->checkState() == Qt::Unchecked) unchecked.insert(item->data(Qt::UserRole).toString());
        }
        const bool initial = s.selectableStages.isEmpty();
        s.stageMetrics->setRowCount(0);
        for (int i = 0; i < p.stages.size(); ++i) {
            const auto& stage = p.stages[i];
            if (stage.status != "complete") continue;
            const int row = s.stageMetrics->rowCount();
            s.stageMetrics->insertRow(row);
            cell(s.stageMetrics, row, 0, QStringLiteral("阶段 %1").arg(i+1));
            auto *item = s.stageMetrics->item(row, 0);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setToolTip(stage.sourceDraft);
            item->setData(Qt::UserRole, stage.id);
            const bool selected = initial && p.fits.contains(w) ? p.fits[w].stageIds.contains(stage.id) : !unchecked.contains(stage.id);
            item->setCheckState(selected ? Qt::Checked : Qt::Unchecked);
        }
        s.selectableStages = available;
        s.renderedMetrics.reset();
    }
    for (auto fit = p.fits.cbegin(); fit != p.fits.cend(); ++fit) {
        auto& history = s.curves[fit.key()];
        auto it = std::find_if(history.begin(), history.end(), [&](const StageFit& f){ return f.stageIds == fit->stageIds; });
        if (it == history.end()) history.append(*fit); else *it = *fit;
    }
    const auto& curves = s.curves[w];
    auto *plot = s.fitPlot;
    plot->points.clear(); plot->deviations.clear();
    for (const auto& stage : p.stages) {
        const auto stats = s.stageStats.value(stage.id).value(w);
        if (stage.status != "complete" || !stats.used) continue;
        plot->points.append({stats.mean, p.referenceConcentration(w, stage)});
        plot->deviations.append(stats.standardDeviation);
    }
    QSignalBlocker comparisonSignals(s.comparison);
    int activeRow = -1;
    s.comparison->clear();
    for (int i = 0; i < curves.size(); ++i) {
        const auto& curve = curves[i]; const auto& fit = curve.parameters;
        QStringList stages;
        for (int j = 0; j < p.stages.size(); ++j) if (curve.stageIds.contains(p.stages[j].id)) stages << QString::number(j+1);
        const bool active = p.fits.value(w).parameters.id == fit.id;
        if (active) activeRow = i;
        s.comparison->addItem(QStringLiteral("组合 %1/%2 · [%3] · R²=%4 · RMSE=%5%6")
            .arg(i+1).arg(curves.size()).arg(stages.join("+")).arg(fit.rSquared,0,'f',4)
            .arg(fit.rmse,0,'f',3).arg(active ? QStringLiteral(" · ★已采用") : QString()));
    }
    plot->curves = curves; plot->unit = p.outputUnit(w); plot->wavelength = w;
    const auto chosen = s.explicitFits.constFind(w);
    int selectedRow = activeRow;
    if (chosen != s.explicitFits.cend()) {
        for (int i = 0; i < curves.size(); ++i)
            if (curves[i].parameters.id == chosen->parameters.id) selectedRow = i;
    }
    if (selectedRow >= 0 && s.comparison->currentIndex() != selectedRow)
        s.comparison->setCurrentIndex(selectedRow);
    else if (!curves.isEmpty() && s.comparison->currentIndex() < 0)
        s.comparison->setCurrentIndex(0);
    plot->activeCurve = activeRow;
    refreshFitPreview();
}
void WaterCalibrationPage::refreshFitPreview()
{
    auto& s = *state_;
    auto *plot = s.fitPlot;
    const int row = s.comparison->currentIndex();
    const bool selected = row >= 0 && row < plot->curves.size();
    plot->selectedCurve = selected ? row : -1;
    plot->invalidatePlot();
    s.applyFit->setEnabled(selected && row != plot->activeCurve && !s.view.locked && !s.view.acquiring);
    s.comparison->setEnabled(selected);
    s.previousFit->setEnabled(row > 0);
    s.nextFit->setEnabled(selected && row + 1 < plot->curves.size());
    const auto& p = s.view.project;
    const int wave = plot->wavelength;
    const StageFit *group = selected ? &plot->curves.at(row) : nullptr;
    s.fitWarning->setToolTip(group ? group->warning : QString{});
    s.fitWarning->setVisible(group && !group->warning.isEmpty());
    if (!selected) {
        s.fitFormulaLine->setFullText(QStringLiteral("尚未生成拟合结果 · 请在下方勾选 ≥ 2 个阶段并点击「拟合所选阶段」"));
        s.fitState->hide();
        s.metricsContext->clear();
    } else {
        const auto& f = *group;
        const auto& fit = f.parameters;
        const bool adopted = row == plot->activeCurve;
        s.fitState->setStyleSheet(adopted
            ? QStringLiteral("color:%1; background:%2;border-radius:8px;padding:2px 6px").arg(s.dark ? "#8BF0A8" : "#145F30", s.dark ? "#193422" : "#E6F6EB")
            : QStringLiteral("color:%1; background:%2;border-radius:8px;padding:2px 6px").arg(s.dark ? "#FFB398" : "#236ABD", s.dark ? "#493029" : "#E4EFFB"));
        s.fitState->setText(adopted ? QStringLiteral("已采用") : QStringLiteral("预览中"));
        s.fitState->show();
        s.fitFormulaLine->setFullText(formatFitFormula(f.toJson()["parameters"].toObject()));
        double maximumError = 0;
        for (const auto& point : plot->points)
            maximumError = std::max(maximumError, std::abs(std::fma(fit.a, point.x(), fit.b) - point.y()));
        s.metricsContext->setText(QStringLiteral("R² %1    RMSE %2    最大阶段误差 %3    参与 %4/%5 阶段")
            .arg(fit.rSquared,0,'g',5).arg(fit.rmse,0,'g',5).arg(plot->points.isEmpty() ? QStringLiteral("—") : QString::number(maximumError,'g',5))
            .arg(f.stageIds.size()).arg(s.selectableStages.size()));
    }
    const auto key = std::make_tuple(p.id, p.revision, wave, group ? group->parameters.id : QString{}, s.dark);
    if (s.renderedMetrics == key) return;
    s.renderedMetrics = key;
    auto *metrics = s.stageMetrics;
    metrics->setRowCount(s.selectableStages.size());
    int r = 0;
    for (int i = 0; i < p.stages.size(); ++i) {
        const auto& stage = p.stages[i];
        if (stage.status != "complete") continue;
        const auto stats = s.stageStats.value(stage.id).value(wave);
        const double reference = p.referenceConcentration(wave, stage);
        const bool included = group && group->stageIds.contains(stage.id);
        cell(metrics, r, 1, group ? (included ? QStringLiteral("参与") : QStringLiteral("未参")) : QStringLiteral("—"));
        metrics->item(r,1)->setTextAlignment(Qt::AlignCenter);
        if (group) {
            auto *host = new QWidget(metrics);
            auto *layout = new QHBoxLayout(host);
            layout->setContentsMargins(0,0,0,0);
            auto *badge = new QLabel(metrics->item(r,1)->text(),host);
            badge->setAlignment(Qt::AlignCenter);
            const QString background = included ? (s.dark ? "#193422" : "#E6F6EB") : (s.dark ? "#343A40" : "#EEF0F2");
            const QString foreground = included ? (s.dark ? "#8BF0A8" : "#145F30") : (s.dark ? "#CFD4DA" : "#52585E");
            badge->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:8px;padding:1px 7px").arg(background,foreground));
            layout->addWidget(badge,0,Qt::AlignCenter);
            metrics->item(r,1)->setForeground(Qt::transparent);
            metrics->setCellWidget(r,1,host);
        } else {
            metrics->removeCellWidget(r,1);
        }
        cell(metrics, r, 2, QString::number(reference, 'g', 8));
        if (group && stats.used) {
            const auto& fit = group->parameters;
            const double predicted = std::fma(fit.a, stats.mean, fit.b);
            const double residual = reference - predicted;
            // MSE = squared mean error + population variance of the predictions.
            const double spread = stats.standardDeviation * std::sqrt(double(stats.used - 1) / stats.used);
            cell(metrics, r, 3, QString::number(predicted, 'g', 8));
            cell(metrics, r, 4, (residual > 0 ? "+" : "") + QString::number(residual, 'g', 8));
            cell(metrics, r, 5, QString::number(std::hypot(residual, fit.a * spread), 'g', 8));
        } else {
            for (int c = 3; c <= 5; ++c) cell(metrics, r, c, QStringLiteral("—"));
        }
        cell(metrics, r, 6, QString::number(stats.used));
        for (int c = 2; c <= 6; ++c) metrics->item(r, c)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        ++r;
    }
}

void WaterCalibrationPage::refreshSteps(bool force)
{
    auto& s = *state_;
    const auto completed = completedSteps(s.view.project);
    s.confirmReview->setEnabled(completed[2] && !completed[3] && !s.view.acquiring && !s.view.locked);
    for (size_t i = 0; i < completed.size(); ++i) {
        auto *node = s.stepNodes[i];
        const auto previous = node->property("completed");
        if (!force && previous.isValid() && previous.toBool() == completed[i]) continue;
        node->setProperty("completed", completed[i]);
        node->style()->unpolish(node);
        node->style()->polish(node);
        node->setIcon(QIcon(stepIndicator(node, completed[i], s.dark)));
        const auto title = QStringLiteral("步骤 %1 · %2").arg(i + 1).arg(StepGuides[i].title);
        const auto status = completed[i] ? QStringLiteral("已完成") : QStringLiteral("未完成");
        node->setAccessibleName(QStringLiteral("%1，%2").arg(title, status));
        const auto instructions = QStringLiteral("%1 · %2\n\n%3").arg(title, status, StepGuides[i].instructions);
        node->setAccessibleDescription(StepGuides[i].instructions);
        node->setToolTip(instructions);
        if (i > 0) {
            const auto lineColor = appThemeColor(completed[i] ? AppThemeColor::HomeDeviceSuccess : AppThemeColor::BorderStrong, s.dark);
            s.stepLinks[i - 1]->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(lineColor.name()));
        }
    }
}

void WaterCalibrationPage::setTheme(bool dark,int percent)
{
    VaporView::Ground::Widgets::scaleNavigation(this, qBound(60, percent, 180));
    setProperty(kAppDarkThemeProperty,dark);setPalette(appThemePalette(dark));
    const qreal scale=qBound(60,percent,180)/100.0;
    const auto pixels=[scale](int value){return qRound(value*scale);};
    setStyleSheet(applyAppThemeTokens(QStringLiteral(
        "QWidget#waterCalibrationPage { background-color: @vv-window; color: @vv-text; }"
        "QToolTip { background-color: @tip-bg; color: @tip-text; border: 1px solid @tip-border; border-radius: 13px; padding: 8px 16px; font-size: 16px; }"
        "QDialog#calibrationJointDraftDialog, QDialog#calibrationJointDraftDialog QWidget#customTitleBarContent { background-color: @vv-surface; color: @vv-text; }"
        "QListWidget#calibrationSourceDrafts { font-size: %2px; background-color: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; padding: 4px; selection-background-color: @vv-primary-subtle-pressed; selection-color: @vv-text-strong; }"
        "QListWidget#calibrationSourceDrafts::item { padding: 4px; }"
        "QTableWidget#calibrationStageMetrics::indicator, QListWidget#calibrationSourceDrafts::indicator { width: %3px; height: %3px; image: url('%11/square-primary%12.svg'); }"
        "QTableWidget#calibrationStageMetrics::indicator:checked, QListWidget#calibrationSourceDrafts::indicator:checked { image: url('%11/square-check-big-primary%12.svg'); }"
        "QWidget#waterCalibrationPage QFrame#calibrationPageCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 12px; }"
        "QWidget#waterCalibrationPage QWidget#calibrationCardHeader { background-color: @vv-surface-raised; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 11px; border-top-right-radius: 11px; min-height: %9px; max-height: %9px; }"
        "QWidget#waterCalibrationPage QWidget#calibrationCardBody { background-color: @vv-surface-raised; border: none; border-bottom-left-radius: 11px; border-bottom-right-radius: 11px; }"
        "QWidget#waterCalibrationPage QLabel { color: @vv-text; background-color: transparent; font-size: %2px; }"
        "QWidget#waterCalibrationPage QLabel[tone] { border-radius: 9px; padding: 2px 7px; }"
        "QWidget#waterCalibrationPage QLabel[tone=neutral] { color: @vv-text; background: @vv-surface-alt; }"
        "QWidget#waterCalibrationPage QLabel[tone=good] { color: @badge-good; background: @badge-good-bg; }"
        "QWidget#waterCalibrationPage QLabel[tone=warning] { color: @badge-warning; background: @badge-warning-bg; }"
        "QWidget#waterCalibrationPage QLabel#header816 { color: @header-blue; font-weight: 700; }"
        "QWidget#waterCalibrationPage QLabel#header1368 { color: @header-orange; font-weight: 700; }"
        "QWidget#waterCalibrationPage QPushButton { background-color: @action-bg; color: @action-text; border: none; border-radius: 6px; padding: 4px %3px; font-size: %4px; font-weight: 500; min-height: %5px; max-height: %5px; }"
        "QWidget#waterCalibrationPage QPushButton#calibrationCreateTask { padding-left: 8px; padding-right: 8px; }"
        "QWidget#waterCalibrationPage QPushButton:hover { background-color: @vv-primary-hover; }"
        "QWidget#waterCalibrationPage QPushButton:pressed { background-color: @vv-primary-pressed; }"
        "QWidget#waterCalibrationPage QPushButton:disabled { background-color: @vv-surface-alt; color: @vv-text-secondary; }"
        "QWidget#waterCalibrationPage QPushButton:focus { border: 1px solid @vv-focus; }"
        "QWidget#calibrationStepPath { background-color: @vv-surface-raised; border: none; }"
        "QWidget#calibrationStepPath QToolButton { background-color: @vv-hd-bad-bg; border: 1px solid @vv-hd-bad; border-radius: 7px; padding: 2px; }"
        "QWidget#calibrationStepPath QToolButton[completed=\"true\"] { background-color: @vv-hd-ok-bg; border-color: @vv-hd-ok; }"
        "QWidget#calibrationStepPath QToolButton:hover, QWidget#calibrationStepPath QToolButton:focus { background-color: @vv-title-hover; border-color: @vv-border-strong; }"
        "QWidget#calibrationStepPath QToolButton:pressed { border-color: @vv-primary; }"
        "QWidget#waterCalibrationPage QTableWidget { background-color: @vv-surface; alternate-background-color: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; gridline-color: @vv-border; selection-background-color: @vv-primary-subtle-pressed; selection-color: @vv-text-strong; }"
        "QWidget#waterCalibrationPage QTableWidget::item { background-color: transparent; color: @vv-text; padding: 2px 6px; }"
        "QWidget#waterCalibrationPage QTableWidget::item:selected { background-color: @vv-primary-subtle-pressed; color: @vv-text-strong; }"
        "QWidget#waterCalibrationPage QHeaderView { background-color: @vv-surface-alt; color: @vv-text; border: none; }"
        "QWidget#waterCalibrationPage QHeaderView::section { background-color: @vv-surface-alt; color: @vv-text; border: none; border-right: 1px solid @vv-border; border-bottom: 1px solid @vv-border; padding: 4px 8px; font-weight: 600; }"
        "QWidget#waterCalibrationPage QTableWidget#calibrationStages::item, QWidget#waterCalibrationPage QTableWidget#calibrationStageMetrics::item { padding: 2px 3px; }"
        "QWidget#waterCalibrationPage QTableWidget#calibrationStages QHeaderView::section, QWidget#waterCalibrationPage QTableWidget#calibrationStageMetrics QHeaderView::section { padding: 4px 3px; }"
        "QWidget#waterCalibrationPage QPushButton#calibrationAddStage, QWidget#waterCalibrationPage QPushButton#calibrationEditStage, QWidget#waterCalibrationPage QPushButton#calibrationRemoveStage, QWidget#waterCalibrationPage QPushButton#calibrationStageUp, QWidget#waterCalibrationPage QPushButton#calibrationStageDown { padding-left: 8px; padding-right: 8px; }"
        "QWidget#waterCalibrationPage QHeaderView::section:last { border-right: none; }"
        "QWidget#waterCalibrationPage QTableCornerButton::section { background-color: @vv-surface-alt; border: none; border-right: 1px solid @vv-border; border-bottom: 1px solid @vv-border; }"
        "QWidget#waterCalibrationPage QProgressBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 6px; color: @vv-text; font-size: %2px; text-align: center; min-height: %10px; max-height: %10px; }"
        "QWidget#waterCalibrationPage QProgressBar::chunk { background-color: @progress-fill; border-radius: 5px; }"
        "QWidget#waterCalibrationPage QPlainTextEdit { background-color: @vv-surface; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; }"
        "QWidget#waterCalibrationPage QCheckBox { color: @vv-text; background-color: transparent; }"
        "QWidget#waterCalibrationPage QStackedWidget { background-color: transparent; }"
        "QWidget#waterCalibrationPage QScrollBar { background: transparent; border: none; margin: 0; }"
        "QWidget#waterCalibrationPage QScrollBar::handle { background-color: @vv-scrollbar-handle; border-radius: 4px; }"
        "QWidget#waterCalibrationPage QScrollBar::handle:hover { background-color: @vv-scrollbar-handle-hover; }"
        "QWidget#waterCalibrationPage QScrollBar::add-line, QWidget#waterCalibrationPage QScrollBar::sub-line { width: 0; height: 0; background: transparent; border: none; }"
        "QWidget#waterCalibrationPage QScrollBar::add-page, QWidget#waterCalibrationPage QScrollBar::sub-page { background: transparent; }"
        "QWidget#waterCalibrationPage QLineEdit, QWidget#waterCalibrationPage QAbstractSpinBox { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 6px; padding: 4px 10px; min-height: %6px; max-height: %6px; color: @vv-text; font-size: %2px; }"
        "QWidget#waterCalibrationPage QLineEdit:hover, QWidget#waterCalibrationPage QAbstractSpinBox:hover { border-color: @vv-border-strong; }"
        "QWidget#waterCalibrationPage QLineEdit:focus, QWidget#waterCalibrationPage QAbstractSpinBox:focus { border-color: @vv-primary; }"
        "QWidget#waterCalibrationPage QLineEdit:disabled, QWidget#waterCalibrationPage QAbstractSpinBox:disabled { background-color: @vv-surface-alt; color: @vv-text-secondary; }"
        "QWidget#waterCalibrationPage QAbstractSpinBox QLineEdit { background-color: transparent; border: none; border-radius: 0px; padding: 0px; min-height: 0px; max-height: 16777215px; }"
        "QWidget#waterCalibrationPage QListWidget#calibrationFileList { background-color: @vv-surface; color: @vv-text; border: 1px solid @vv-border; border-radius: 8px; padding: 3px; outline: none; }"
        "QWidget#waterCalibrationPage QListWidget#calibrationFileList::item { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 0px; margin: 1px 0px; }"
        "QWidget#waterCalibrationPage QListWidget#calibrationFileList::item:selected { background-color: @vv-primary-subtle; border: 1px solid @vv-primary; }"
        "QWidget#waterCalibrationPage QWidget#calibrationFileRow { background: transparent; color: @vv-text; }"
        "QWidget#waterCalibrationPage QLabel#calibrationFileName { color: @vv-text; font-size: %2px; }"
        "QWidget#waterCalibrationPage QLabel#calibrationWavelengthPill, QWidget#waterCalibrationPage QLabel#calibrationDetailWavelengthPill { border-radius: 6px; padding: 2px 5px; font-size: %13px; font-weight: 700; }"
        "QWidget#waterCalibrationPage QLabel#calibrationWavelengthPill[wavelength=\"816\"], QWidget#waterCalibrationPage QLabel#calibrationDetailWavelengthPill[wavelength=\"816\"] { background-color: @fit-bg; color: @wave816-text; border: 1px solid @fit-border; }"
        "QWidget#waterCalibrationPage QLabel#calibrationWavelengthPill[wavelength=\"1368\"], QWidget#waterCalibrationPage QLabel#calibrationDetailWavelengthPill[wavelength=\"1368\"], QWidget#waterCalibrationPage QLabel#calibrationCurrentPill, QWidget#waterCalibrationPage QLabel#calibrationDetailCurrentPill { background-color: @vv-hd-ok-bg; color: @pill-green; border: 1px solid @pill-border; border-radius: 6px; padding: 2px 5px; font-size: %13px; font-weight: 600; }"
        "QWidget#waterCalibrationPage QWidget#calibrationFileDetails { background-color: transparent; }"
        "QWidget#waterCalibrationPage QLabel#calibrationDetailFileName { color: @vv-text-strong; font-size: %1px; font-weight: 700; }"
        "QWidget#waterCalibrationPage QFrame#calibrationFitCard, QWidget#waterCalibrationPage QFrame#manualCalibrationCard { background-color: @fit-bg; color: @vv-text; border: 1px solid @fit-border; border-radius: 8px; }"
        "QFrame#calibrationFitCard QFrame#calibrationFitDivider { background-color: @fit-border; border: none; }"
        "QFrame#calibrationFitCard QLabel#calibrationFitHeading { color: @fit-heading; font-size: %13px; }"
        "QFrame#calibrationFitCard QLabel#calibrationFitChannel { color: @vv-text-secondary; font-size: %2px; font-weight: 600; }"
        "QFrame#calibrationFitCard QLabel#calibrationFormula, QFrame#calibrationFitCard QLabel#calibrationRange, QFrame#calibrationFitCard QLabel#calibrationR2, QFrame#calibrationFitCard QLabel#calibrationRmse, QWidget#waterCalibrationPage QLabel#calibrationCreatedUtc { color: @vv-text-strong; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: %2px; }"
        "QFrame#calibrationFitCard QLabel#calibrationFormula { font-weight: 700; font-size: %1px; }"
        "QWidget#waterCalibrationPage QLabel[metadataCaption=true] { color: @vv-text-secondary; font-size: %2px; }"
        "QWidget#waterCalibrationPage QFrame#calibrationStagePillFrame { background-color: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QLabel[stagePill=true] { background-color: @vv-surface; color: @vv-text-strong; border: 1px solid @vv-border; border-radius: 10px; padding: 2px 8px; font-size: %2px; }"
        "QWidget#waterCalibrationPage QFrame#calibrationActionDivider { background-color: @vv-border; border: none; }"
        "QWidget#calibrationFileLibrary QPushButton, QWidget#calibrationFileDetails QPushButton { padding: 2px 5px; font-size: %13px; min-height: %6px; max-height: %6px; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationBrowseFile, QWidget#calibrationFileLibrary QPushButton#calibrationManualImport, QWidget#calibrationFileLibrary QPushButton#calibrationReplay { padding: 2px 3px; font-size: %14px; }"
        "QWidget#calibrationFileLibrary QPushButton { background-color: transparent; color: @vv-text; border: 1px solid @vv-border; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationGenerate { background-color: @action-bg; color: @action-text; border-color: @vv-primary; }"
        "QWidget#calibrationFileDetails QPushButton { background-color: transparent; color: @vv-text; border: 1px solid @vv-border; }"
        "QWidget#calibrationFileDetails QPushButton#calibrationSelectFile { background-color: @action-bg; color: @action-text; border-color: @vv-primary; }"
        "QWidget#calibrationFileLibrary QPushButton:hover, QWidget#calibrationFileDetails QPushButton:hover { background-color: @vv-primary-subtle; color: @wave816-text; border-color: @vv-primary; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationGenerate:hover, QWidget#calibrationFileDetails QPushButton#calibrationSelectFile:hover { background-color: @vv-primary-hover; color: @action-text; }"
        "QWidget#calibrationFileDetails QPushButton#calibrationDeleteFile { background-color: transparent; color: @delete-text; border: 1px solid @delete-border; }"
        "QWidget#calibrationFileDetails QPushButton#calibrationDeleteFile:hover { background-color: @delete-hover; color: @delete-text; }"
        "QWidget#manualCalibrationPanel QPushButton { background-color: @vv-surface; color: @vv-text; border: 1px solid @vv-border; padding: 2px 7px; font-size: %13px; }"
        "QWidget#manualCalibrationPanel QPushButton:hover { background-color: @vv-primary-subtle; }"
        "QWidget#manualCalibrationPanel QPushButton#manualCalibrationWave816, QWidget#manualCalibrationPanel QPushButton#manualCalibrationWave1368 { border-radius: 14px; padding: 2px 10px; font-size: %2px; }"
        "QWidget#manualCalibrationPanel QPushButton#manualCalibrationWave816:checked { background-color: @fit-bg; border-color: @fit-border; color: @wave816-text; }"
        "QWidget#manualCalibrationPanel QPushButton#manualCalibrationWave1368:checked { background-color: @vv-hd-ok-bg; border-color: @pill-border; color: @pill-green; }"
        "QWidget#manualCalibrationPanel QLabel#manualCalibrationTitle { color: @vv-text-strong; font-size: %1px; font-weight: 700; }"
        "QFrame#manualCalibrationCard QLabel#manualCalibrationFormula { color: @vv-text-strong; font-family: Consolas, monospace; font-size: %2px; font-weight: 700; }"
        "QFrame#manualCalibrationCard QLabel#manualCalibrationCheck { font-size: %13px; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationManualImport:checked, QWidget#calibrationFileLibrary QLineEdit#calibrationFilename[manualMode=true] { background-color: @vv-primary-subtle; border: 1px solid @vv-primary; color: @vv-text-strong; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationGenerate:disabled, QWidget#calibrationFileDetails QPushButton#calibrationSelectFile:disabled { background-color: @vv-surface-alt; border-color: @vv-border; color: @vv-text-secondary; }"
        "QWidget#calibrationFileFooter QLabel { color: @vv-text-secondary; font-size: %13px; }"
        "QWidget#waterCalibrationPage QTableWidget, QWidget#waterCalibrationPage QHeaderView, QWidget#waterCalibrationPage QListWidget, QWidget#waterCalibrationPage QCheckBox { font-size: %2px; }"
        "QWidget#waterCalibrationPage QComboBox { background: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; font-size: %2px; padding: 3px 7px; min-height: %6px; }"
        "QWidget#waterCalibrationPage QComboBox:disabled { background: @vv-surface-alt; color: @vv-text-secondary; }"
        "QFrame#calibrationRunCard, QFrame#calibrationFitStrip { background: @fit-bg; border: 1px solid @fit-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QLabel#calibrationFitLine { font-family: Consolas, monospace; color: @vv-text-strong; font-weight: 600; }"
        "QWidget#waterCalibrationPage QLabel#calibrationSelectedCount, QWidget#waterCalibrationPage QLabel[acquisitionRsd=true], QWidget#waterCalibrationPage QLabel#calibrationFitState { background: @vv-surface; color: @vv-text-strong; border: 1px solid @vv-border; border-radius: 8px; padding: 2px 5px; }"
        "QFrame#calibrationPointDetails, QFrame#calibrationStageStatistics { background: @vv-surface; border: 1px solid @vv-border; border-radius: 6px; }"
        "QFrame#calibrationPointMetadata { background: @vv-surface-alt; border-radius: 4px; }"
        "QFrame#calibrationReviewSeparator { background: @vv-border; }"
        "QFrame#calibrationPointDetails QLabel, QFrame#calibrationStageStatistics QLabel { font-size: %13px; }"
        "QWidget#waterCalibrationPage QLabel[pointCaption=true] { color: @vv-text-secondary; }"
        "QFrame#calibrationStageStatistics QLabel[metric=true] { font-family: Consolas; font-weight: 700; }"
        "QFrame#calibrationPointDetails QLabel#calibrationPointPosition { font-weight: 700; }"
        "QFrame#calibrationPointDetails QLabel#calibrationPointPeak { background: @fit-bg; color: @wave816-text; border-radius: 6px; padding: 2px 6px; font-weight: 700; }"
        "QFrame#calibrationPointDetails QLabel[tone] { border-radius: 7px; padding: 1px 5px; background: @vv-surface-alt; }"
        "QFrame#calibrationPointDetails QLabel[tone=kept] { color: @badge-good; background: @badge-good-bg; }"
        "QFrame#calibrationPointDetails QLabel[tone=warning] { color: @amber-text; background: @amber-bg; }"
        "QFrame#calibrationPointDetails QLabel[tone=invalid] { color: @review-red; background: @review-danger-bg; }"
        "QFrame#calibrationPointDetails QLabel#calibrationPointReason { background: transparent; }"
        "QFrame#calibrationPointDetails QLabel#calibrationPointReason[tone=kept] { color: @vv-text-secondary; }"
        "QWidget#waterCalibrationPage QLabel#calibrationFitWarning, QWidget#waterCalibrationPage QLabel#calibrationPendingPill, QWidget#waterCalibrationPage QLabel#calibrationPendingStatus { background: @amber-bg; color: @amber-text; border-radius: 7px; padding: 1px 5px; font-size: %13px; }"
        "QWidget#calibrationFileLibrary QPushButton#calibrationPendingRow { background: @vv-surface; border: 1px dashed @amber-text; border-radius: 6px; min-height: %8px; max-height: %8px; }"
        "QWidget#waterCalibrationPage QFrame#calibrationFitCard[pending=true] { border: 1px dashed @fit-heading; }"
        "QWidget#waterCalibrationPage QPushButton[calAction=secondary], QWidget#waterCalibrationPage QPushButton[calAction=ghost], QWidget#waterCalibrationPage QPushButton[calAction=danger] { background: @vv-surface; color: @vv-text-strong; border: 1px solid @vv-border; padding: 2px 5px; }"
        "QWidget#waterCalibrationPage QPushButton[calAction=ghost] { background: transparent; border-color: @vv-border; }"
        "QWidget#waterCalibrationPage QPushButton[calAction=danger] { color: @delete-text; border-color: @delete-border; }"
        "QWidget#waterCalibrationPage QPushButton[calAction]:hover { background: @vv-primary-subtle; border-color: @vv-primary; }"
        "QWidget#waterCalibrationPage QPushButton[calAction]:disabled { color: @vv-text-secondary; background: @vv-surface-alt; }"
        "QFrame#calibrationPointDetails QPushButton[calAction] { font-size: %13px; min-height: %10px; max-height: %10px; padding: 1px 4px; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton:checked { background-color: transparent; color: @action-bg; font-weight: 600; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton:!checked:hover { background-color: @vv-primary-subtle; color: @action-bg; }"
        "QWidget#waterCalibrationPage QFrame#calibrationWorkspaceCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QTabWidget#calibrationWorkspaces, QWidget#waterCalibrationPage QTabWidget#calibrationWorkspaces::pane { background-color: transparent; border: none; }"
        "QWidget#waterCalibrationPage QScrollArea#calibrationWorkspaceScroll { background-color: @vv-surface-raised; border: none; }"
        "QWidget#waterCalibrationPage QScrollArea#calibrationWorkspaceScroll QWidget#calibrationWorkspaceViewport, QWidget#waterCalibrationPage QWidget#calibrationWorkspace { background-color: @vv-surface-raised; }"
    ).arg(pixels(16)).arg(pixels(14)).arg(pixels(16)).arg(pixels(15)).arg(pixels(28))
        .arg(pixels(26)).arg(pixels(30)).arg(pixels(76)).arg(pixels(20))
        .arg(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/lucide"), dark ? QStringLiteral("-dark") : QString()).arg(pixels(12)).arg(pixels(11))
        .replace("@badge-good-bg", dark ? "#193422" : "#E6F6EB")
        .replace("@badge-good", dark ? "#8BF0A8" : "#145F30")
        .replace("@badge-warning-bg", dark ? "#513614" : "#FFF0CC")
        .replace("@badge-warning", dark ? "#FFCE83" : "#784500")
        .replace("@header-blue", dark ? "#93C5FD" : "#1D5AA3")
        .replace("@header-orange", dark ? "#FFBC85" : "#964500")
        .replace("@tip-bg", dark ? "#2D2D2D" : "#FDFDFC")
        .replace("@tip-text", dark ? "#FFFFFF" : "#000000")
        .replace("@tip-border", dark ? "#474747" : "#E8E8E8")
        .replace("@progress-fill", dark ? "#70412E" : "#96BEF3")
        .replace("@review-red", dark ? "#FFA6A6" : "#A12427")
        .replace("@review-danger-bg", dark ? "#501F23" : "#FDEBED")
        .replace("@action-bg", dark ? "@vv-primary" : "@vv-primary-hover")
        .replace("@action-text", dark ? "#181818" : "#FFFFFF")
        .replace("@amber-bg", dark ? "#513614" : "#FFF0CC")
        .replace("@amber-text", dark ? "#FFCE83" : "#784500")
        .replace("@fit-bg", dark ? "#281914" : "#EEF5FE")
        .replace("@fit-border", dark ? "#5E3527" : "#C4DCF8")
        .replace("@fit-heading", dark ? "@vv-text-muted" : "@vv-text-secondary")
        .replace("@wave816-text", dark ? "#F09A7D" : "#1D5AA3")
        .replace("@pill-green", dark ? "#4ADE80" : "#15803D")
        .replace("@pill-border", dark ? "#2D7A4D" : "#86EFAC")
        .replace("@delete-text", dark ? "@vv-danger" : "#A83824")
        .replace("@delete-border", dark ? "#6B362B" : "#EAB6AA")
        .replace("@delete-hover", dark ? "#341C17" : "#FCECE8"),dark));
    auto colors=appThemePalette(dark);
    colors.setColor(QPalette::PlaceholderText,appThemeColor(AppThemeColor::TextSecondary,dark));
    for(auto *widget:findChildren<QWidget*>())widget->setPalette(colors);
    for (auto *pill : {state_->pendingWave, state_->pendingPill, state_->pendingStatus}) {
        pill->style()->unpolish(pill);
        pill->style()->polish(pill);
    }
    for (auto *table : {state_->stages, state_->stageMetrics}) {
        table->verticalHeader()->setDefaultSectionSize(pixels(30));
        auto *header = table->horizontalHeader();
        for (auto *surface : {table->viewport(), header->viewport()}) {
            const auto token = surface == table->viewport() ? AppThemeColor::Surface : AppThemeColor::SurfaceAlt;
            const auto background = appThemeColor(token, dark);
            auto palette = colors;
            palette.setColor(QPalette::Base, background);
            palette.setColor(QPalette::Window, background);
            surface->setPalette(palette);
            surface->setAutoFillBackground(true);
            surface->setStyleSheet(QStringLiteral("QWidget#qt_scrollarea_viewport { background-color: %1; }").arg(background.name()));
        }
        header->setAutoFillBackground(true);
    }
    for(auto *combo:findChildren<QComboBox*>())
        if(combo != state_->reviewStage) configureComboBoxPopup(combo,dark);
    auto plotFont = font();
    plotFont.setPixelSize(pixels(13));
    for (QWidget *plot : {static_cast<QWidget *>(state_->fitPlot),static_cast<QWidget *>(state_->review),
                         static_cast<QWidget *>(state_->trend816),static_cast<QWidget *>(state_->trend1368)})
        plot->setFont(plotFont);
    for (auto *action : {state_->fitButton, state_->previousFit, state_->nextFit, state_->applyFit, state_->combineDrafts})
        action->setFixedHeight(pixels(28));
    state_->comparison->setFixedHeight(pixels(28));
    state_->fitWave->setFixedWidth(state_->fitWave->sizeHint().width());
    state_->fitButton->setStyleSheet(QStringLiteral("background:%1;color:%2")
        .arg(dark ? "#D97757" : "#236ABD", dark ? "#201613" : "#FFFFFF"));
    state_->dark = dark;
    refreshReview();
    constexpr std::array minimumColumnWidths{112, 76, 32, 56};
    for (int col = 0; col < 4; ++col)
        state_->fitCardLayout->setColumnMinimumWidth(col, pixels(minimumColumnWidths[col]));
    state_->fileRowHeight = pixels(36);
    for (int i = 0; i < state_->fileList->count(); ++i)
        state_->fileList->item(i)->setSizeHint(QSize(0, state_->fileRowHeight));
    state_->metadataContainer->uiScale = percent;
    state_->metadataContainer->reflow();
    state_->fileHeader->reflow();
    state_->stageMetrics->setFixedHeight(state_->stageMetrics->horizontalHeader()->sizeHint().height()
        + 6 * state_->stageMetrics->verticalHeader()->defaultSectionSize()
        + 2 * state_->stageMetrics->frameWidth());
    state_->name->setMinimumWidth(pixels(48));
    state_->taskWave->setFixedWidth(state_->taskWave->fontMetrics().horizontalAdvance(QStringLiteral("1368 nm 原位")) + pixels(34));
    state_->seconds->setMinimumWidth(state_->seconds->sizeHint().width());
    constexpr std::array stageWidths{36,68,52,58,58,80};
    // Keep room for the live plots at normal scale and for the wider readings at larger scales.
    const int tableShare = qBound(64, 64 + qRound((percent - 100) / 3.0), 74);
    state_->stageRow->setStretch(0, tableShare);
    state_->stageRow->setStretch(1, 100 - tableShare);
    for (int col = 0; col < int(stageWidths.size()); ++col)
        state_->stages->setColumnWidth(col, pixels(stageWidths[col]));
    state_->stages->horizontalHeaderItem(6)->setSizeHint(QSize(pixels(84), 0));
    state_->stages->horizontalHeaderItem(7)->setSizeHint(QSize(pixels(104), 0));
    static_cast<StageHeader *>(state_->stages->horizontalHeader())->setNoteMinimumWidth(pixels(96));
    state_->cellPath->setMinimumWidth(pixels(93));
    for (auto *node : state_->stepNodes) {
        node->setFixedSize(pixels(24), pixels(24));
        node->setIconSize(QSize(pixels(16), pixels(16)));
    }
    for (auto *link : state_->stepLinks) link->setFixedSize(pixels(6), pixels(2));
    refreshSteps(true);
    if (state_->tabs->currentIndex() == 2) refreshFitPreview();
}

}
