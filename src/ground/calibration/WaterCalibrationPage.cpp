#include "WaterCalibrationPage.h"
#include "shared/WaterCalibrationUnits.h"
#include "CalibrationService.h"
#include "CalibrationReviewPlot.h"
#include "RecordedConcentrations.h"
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
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QFileDialog>
#include <QFile>
#include <QFormLayout>
#include <QDir>
#include <QCoreApplication>
#include <climits>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHeaderView>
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
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <array>
#include <cmath>

namespace VaporView::Ground::Calibration
{
namespace
{
constexpr int SampleRecordIdColumn = 5;

QPushButton *button(const QString& text,const char *id,QHBoxLayout *row,std::function<void()> action)
{
    auto *b=new QPushButton(text);b->setObjectName(QLatin1String(id));row->addWidget(b);
    QObject::connect(b,&QPushButton::clicked,b,[action]{action();});return b;
}
QTableWidget *table(const QStringList& columns,QWidget *parent)
{
    auto *t=new QTableWidget(0,columns.size(),parent);t->setHorizontalHeaderLabels(columns);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setAlternatingRowColors(true);t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    t->horizontalHeader()->setStretchLastSection(true);t->verticalHeader()->setVisible(false);return t;
}
void cell(QTableWidget *t,int r,int c,const QString& text) {t->setItem(r,c,new QTableWidgetItem(text));}
QString duration(quint64 ms) {return QStringLiteral("%1:%2").arg(ms/60000).arg(ms/1000%60,2,10,QChar('0'));}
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
     QStringLiteral("在审核页逐阶段查看所选波长的趋势与样本。有异常点时，选点、填写原因，再点排除选中点。\n"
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
struct HistoryResult {ConcentrationSnapshot legacy;RecordedConcentrations recorded;bool isRecorded=false;};
QString draftLabel(const CalibrationView& view, const QString& path)
{
    const auto created = QDateTime::fromString(view.draftCreatedUtc.value(path), Qt::ISODateWithMs).toLocalTime();
    const auto time = created.isValid() ? created.toString("yyyy-MM-dd HH:mm:ss.zzz") : QStringLiteral("未知");
    return QStringLiteral("创建于 %1 · %2").arg(time, QFileInfo(path).fileName());
}
QString documentSummary(const QJsonObject& document)
{
    const auto project = document["project"].toObject();
    QStringList outputs;
    const int selected = project["wavelength_nm"].toInt();
    for (int wave : {816, 1368}) {
        if (selected && selected != wave) continue;
        const auto unit = project["channel_units"].toObject().value(QString::number(wave)).toString(project["unit"].toString());
        outputs << WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0) + "  " + unit;
    }
    QStringList lines{QStringLiteral("任务名称  %1\n创建时间（UTC）  %2\n输出单位  %3\n浓度阶段  %4")
                          .arg(project["name"].toString(), document["created_utc"].toString(), outputs.join(" / "))
                          .arg(project["stages"].toArray().size())};
    if (project.contains("cell_effective_path_m")) lines << QStringLiteral("气室有效光程  %1 m").arg(project["cell_effective_path_m"].toDouble());
    const auto fits = project["fits"].toObject();
    const auto legacy = project["legacy_fits"].toArray();
    for (int wave : {816, 1368}) {
        auto fit = fits[QString::number(wave)].toObject()["parameters"].toObject();
        if (fit.isEmpty()) {
            for (const auto& entry : legacy) {
                const auto candidate = entry.toObject();
                if (candidate["dataset"].toObject()["wavelength_nm"].toInt() == wave) {
                    fit = candidate;
                    break;
                }
            }
        }
        if (fit.isEmpty()) continue;
        if (project["origin"] == "manual_formula") {
            lines << QStringLiteral("手动定标公式  %1").arg(project["manual_formula"].toString());
            continue;
        }
        const auto b = fit["b"].toDouble();
        lines << QStringLiteral("%1  C = %2 × R %3 %4\n标气 R 范围  %5 至 %6    R²  %7    RMSE  %8").arg(WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0)).arg(fit["a"].toDouble(),0,'g',8).arg(b < 0 ? QStringLiteral("−") : QStringLiteral("+"))
                     .arg(std::abs(b),0,'g',8).arg(fit["r_min"].toDouble(),0,'g',8).arg(fit["r_max"].toDouble(),0,'g',8)
                     .arg(fit["r_squared"].isDouble() ? QString::number(fit["r_squared"].toDouble(),'g',6) : QStringLiteral("—"))
                     .arg(fit["rmse"].toDouble(),0,'g',6);
    }
    const auto jsonText = [](const QJsonObject& values) {
        return values.isEmpty() ? QStringLiteral("未收到") : QString::fromUtf8(QJsonDocument(values).toJson(QJsonDocument::Compact));
    };
    for (const QJsonValue stage : project["stages"].toArray()) {
        for (const QJsonValue snapshot : stage["acquisition_settings"].toArray()) {
            const auto settings = snapshot["settings"].toObject();
            auto desired = settings["desired"].toObject();
            const auto channels = desired.take("channels").toArray();
            QStringList rows{QStringLiteral("阶段 %1 %2 · 采集 %3 · %4 (UTC)")
                .arg(stage["concentration"].toDouble()).arg(project["stage_unit"].toString(project["unit"].toString()), snapshot["run"].toString(), snapshot["utc"].toString()),
                QStringLiteral("公共设置  %1").arg(jsonText(desired))};
            for (int i = 0; i < channels.size(); ++i)
                for (const auto group : {"ADC", "DLIA", "DAC", "WMS"})
                    rows << QStringLiteral("CH%1 %2 设置  %3").arg(i).arg(group, jsonText(channels[i].toObject().value(group).toObject()));
            rows << QStringLiteral("寄存器回读  %1").arg(jsonText(settings["register_readback"].toObject()));
            lines << rows.join('\n');
        }
    }
    return lines.join(QStringLiteral("\n\n"));
}
QString historyRow(int wave, bool valid, double value, const QString& unit)
{
    return QStringLiteral("%1    %2").arg(WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0)).arg(valid ? QString::number(value,'g',8) + ' ' + unit
                                                           : QStringLiteral("无有效浓度"));
}
QString recordedPreviewText(const QString& heading, const QJsonArray& rows)
{
    QStringList lines{heading, {}};
    for (const QJsonValue row : rows)
        lines << historyRow(row["wavelength_nm"].toInt(), row["valid"].toBool(),
                            row["initial_concentration"].toDouble(), row["unit"].toString());
    return lines.join('\n');
}
constexpr std::array<int,2> CompensationWavelengths{816,1368};
}
struct WaterCalibrationPage::State
{
    std::shared_ptr<CalibrationService> service;
    CalibrationView view;
    QTabWidget *tabs;
    std::array<QToolButton*, StepGuides.size()> stepNodes{};
    QPushButton *confirmReview, *exportHistory, *applyFit;
    std::array<QFrame*, StepGuides.size() - 1> stepLinks{};
    bool dark = false;
    QLineEdit *name,*note,*reason,*filename;
    QComboBox *taskWave,*wave,*fitWave,*files,*drafts,*reviewStage;
    QDoubleSpinBox *concentration,*cellPath;
    QSpinBox *seconds,*samplePage;
    QCheckBox *stable;
    QTableWidget *stages,*samples,*statistics;
    QLabel *status,*progressText,*currentFile,*live,*fitSummary;
    QProgressBar *progress, *fitProgress, *draftProgress;
    QLabel *draftFeedback;
    QPushButton *recoverDraft, *combineDrafts;
    QString draftRequest;
    QListWidget *fitStages;
    QTableWidget *comparison, *stageMetrics;
    QLabel *metricsContext;
    QString metricsFitId;
    QMap<int, QVector<StageFit>> curves;
    QMap<QString, QMap<int, StageStatistics>> stageStats;
    QStringList selectableStages;
    QStringList displayedFiles, displayedDrafts;
    QMap<QString, QString> displayedDraftDates;
    int statisticsRevision = -1;
    QPlainTextEdit *details;
    QLabel *acquisitionRsd;
    QCheckBox *useCompensationExample;
    QWidget *compensationExampleFields;
    QDoubleSpinBox *exampleTemperature,*examplePressure;
    std::array<QDoubleSpinBox*,2> exampleConcentrations{};
    QLabel *compensationEnvironment;
    std::array<QLabel*,2> initialConcentrations{}, compensatedConcentrations{};
    CalibrationReviewPlot *review;
    CalibrationFitPlot *fitPlot;
    CalibrationReviewPlot *trend816,*trend1368;
    QSet<QString> selectedIds;
    QString reviewFingerprint,lastMessage;
    int stageIndex=-1;
    QVector<ConcentrationResult> historicalResults;
    QVector<Fit> historicalFits;
    RecordedConcentrations historicalRecorded;
    quint64 historyRequest=0;
    quint64 inspection=0;
};
WaterCalibrationPage::WaterCalibrationPage(QWidget *parent,const QString& root,std::shared_ptr<CalibrationService> service)
    :QWidget(parent),state_(std::make_unique<State>())
{
    auto& s=*state_;s.service=service?std::move(service):std::make_shared<CalibrationService>(root);
    setObjectName("waterCalibrationPage");auto *rootLayout=new QVBoxLayout(this);
    auto *card=new QFrame(this);card->setObjectName("calibrationPageCard");configureTopLevelCard(card);rootLayout->addWidget(card);
    auto *cardLayout=new QVBoxLayout(card);cardLayout->setContentsMargins(1,0,1,1);cardLayout->setSpacing(0);
    auto *header=new QWidget(card);header->setObjectName("calibrationCardHeader");auto *headerLayout=new QHBoxLayout(header);headerLayout->setContentsMargins(10,2,10,2);
    auto *title=new VisualTextLabel(QStringLiteral("水汽定标"));title->setObjectName("sectionTitleLabel");
    configureSelectableCardTitle(title);
    headerLayout->setSpacing(10);
    headerLayout->addWidget(title, 0, Qt::AlignLeft | Qt::AlignVCenter);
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
    s.draftFeedback = new QLabel(card);
    s.draftFeedback->setObjectName("calibrationDraftFeedback");
    s.draftFeedback->setWordWrap(true);
    s.draftFeedback->setTextFormat(Qt::PlainText);
    s.draftFeedback->hide();
    cardLayout->addWidget(s.draftFeedback);
    s.draftProgress = new QProgressBar(card);
    s.draftProgress->setObjectName("calibrationDraftProgress");
    s.draftProgress->setRange(0, 0);
    s.draftProgress->hide();
    cardLayout->addWidget(s.draftProgress);
    const auto startDraft = [this](const QString& text) {
        auto& s = *state_;
        s.draftRequest = calibrationUuid();
        s.draftFeedback->setText(text);
        s.draftFeedback->show();
        s.draftProgress->show();
        s.recoverDraft->setEnabled(false);
        s.combineDrafts->setEnabled(false);
        return s.draftRequest;
    };
    connect(s.service.get(), &CalibrationService::draftProgress, this, [this](const QString& request, const QString& detail) {
        if (!request.isEmpty() && request == state_->draftRequest) state_->draftFeedback->setText(detail);
    }, Qt::QueuedConnection);
    connect(s.service.get(), &CalibrationService::draftFinished, this, [this](const QString& request, const QString& detail, bool error) {
        auto& s = *state_;
        if (request != s.draftRequest) return;
        s.draftRequest.clear();
        s.draftProgress->hide();
        s.draftFeedback->setText(error ? QStringLiteral("操作失败 · %1").arg(detail) : detail);
        s.recoverDraft->setEnabled(true);
        s.combineDrafts->setEnabled(true);
        refresh();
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
    sectionNavigationLayout->setContentsMargins(4, 3, 4, 3);
    sectionNavigationLayout->setSpacing(4);
    cardBodyLayout->addWidget(sectionNavigation, 0, Qt::AlignLeft);
    auto *sections = new QStackedWidget(cardBody);
    auto *sectionButtons = new QButtonGroup(sections);
    const QStringList sectionNames{QStringLiteral("水汽定标"), QStringLiteral("温压补偿")};
    for (int i = 0; i < sectionNames.size(); ++i) {
        auto *selector = new QPushButton(sectionNames[i], sectionNavigation);
        selector->setObjectName(QStringLiteral("calibrationSectionButton%1").arg(i + 1));
        selector->setCheckable(true);
        selector->setCursor(Qt::PointingHandCursor);
        selector->setFocusPolicy(Qt::TabFocus);
        sectionNavigationLayout->addWidget(selector);
        sectionButtons->addButton(selector, i);
    }
    sectionButtons->button(0)->setChecked(true);
    cardBodyLayout->addWidget(sections, 1);
    auto *body = new QWidget(sections);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    sections->addWidget(body);
    s.currentFile=new QLabel;s.currentFile->setObjectName("calibrationCurrentFile");s.currentFile->setWordWrap(true);layout->addWidget(s.currentFile);
    s.live=new QLabel;s.live->setObjectName("calibrationLiveConcentration");s.live->setWordWrap(true);layout->addWidget(s.live);
    auto *navigation=new QFrame(body);navigation->setObjectName("calibrationNavigationBar");navigation->setProperty("calibrationNavigation", true);navigation->setAttribute(Qt::WA_StyledBackground,true);
    auto *navigationLayout=new QHBoxLayout(navigation);navigationLayout->setContentsMargins(4,3,4,3);navigationLayout->setSpacing(4);
    auto *pageButtons=new QButtonGroup(this);pageButtons->setExclusive(true);
    const QStringList pageNames{QStringLiteral("任务与采集"),QStringLiteral("审核"),QStringLiteral("拟合"),QStringLiteral("定标文件管理")};
    for(int i=0;i<pageNames.size();++i){auto *selector=new QPushButton(pageNames[i],navigation);selector->setObjectName(QStringLiteral("calibrationPageSelectorButton%1").arg(i+1));selector->setCheckable(true);selector->setCursor(Qt::PointingHandCursor);selector->setFocusPolicy(Qt::TabFocus);navigationLayout->addWidget(selector);pageButtons->addButton(selector,i);}
    layout->addWidget(navigation,0,Qt::AlignLeft);
    auto *workspaceCard=new QFrame(body);workspaceCard->setObjectName("calibrationWorkspaceCard");workspaceCard->setAttribute(Qt::WA_StyledBackground,true);
    auto *workspaceLayout=new QVBoxLayout(workspaceCard);workspaceLayout->setContentsMargins(6,12,6,12);layout->addWidget(workspaceCard,1);
    s.tabs=new QTabWidget;s.tabs->setObjectName("calibrationWorkspaces");workspaceLayout->addWidget(s.tabs);
    connect(pageButtons,&QButtonGroup::idClicked,s.tabs,&QTabWidget::setCurrentIndex);
    connect(s.tabs,&QTabWidget::currentChanged,this,[pageButtons](int index){if(auto *selector=pageButtons->button(index))selector->setChecked(true);});
    auto *acquisition=new QWidget;auto *a=new QVBoxLayout(acquisition);
    auto *createRow=new QHBoxLayout;createRow->setSpacing(4);s.name=new QLineEdit;s.name->setObjectName("calibrationTaskName");s.name->setPlaceholderText(QStringLiteral("例如：实验室标准定标"));s.name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    auto *unit = new QLabel(QStringLiteral("ppmv·m"), acquisition);
    unit->setObjectName("calibrationUnit");
    createRow->addWidget(new QLabel(QStringLiteral("任务名称")));createRow->addWidget(s.name,3);
    createRow->addWidget(new QLabel(QStringLiteral("单位")));createRow->addWidget(unit);
    s.cellPath=new QDoubleSpinBox(acquisition);
    s.cellPath->setObjectName("calibrationCellPathM");
    s.cellPath->setDecimals(4);s.cellPath->setRange(0.0001,1e9);
    s.cellPath->setValue(WaterCalibrationUnits::defaultCellPathM);s.cellPath->setSuffix(" m");
    s.taskWave = new QComboBox(acquisition);
    s.taskWave->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.cellPath->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    s.taskWave->setObjectName("calibrationTaskWave");
    s.taskWave->addItem(WaterCalibrationUnits::opticalChannel(1), 816);
    s.taskWave->addItem(WaterCalibrationUnits::opticalChannel(0), 1368);
    connect(s.taskWave,&QComboBox::currentIndexChanged,this,[this, columnPath=WaterCalibrationUnits::defaultCellPathM]() mutable {
        auto& state=*state_;
        const bool inSitu=state.taskWave->currentData().toInt()==1368;
        if (inSitu) columnPath = state.cellPath->value();
        state.cellPath->setValue(inSitu ? 0.10 : columnPath);
        state.cellPath->setReadOnly(inSitu);
    });
    createRow->addWidget(new QLabel(QStringLiteral("波长")));createRow->addWidget(s.taskWave,2);
    auto *pathLabel = new QLabel(QStringLiteral("气室光程"));
    pathLabel->setToolTip(QStringLiteral("气室有效光程（m）"));
    createRow->addWidget(pathLabel);createRow->addWidget(s.cellPath,1);
    button(QStringLiteral("创建新任务"),"calibrationCreateTask",createRow,[this]{
        auto& s=*state_;s.service->createProject(s.name->text(),WaterCalibrationUnits::integratedColumn,s.taskWave->currentData().toInt(),s.cellPath->value());});
    a->addLayout(createRow);
    auto *draftRow = new QHBoxLayout;
    a->addLayout(draftRow);
    s.drafts=new QComboBox;s.drafts->setObjectName("calibrationDrafts");s.drafts->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);draftRow->addWidget(s.drafts,1);
    s.recoverDraft = button(QStringLiteral("恢复草稿"), "calibrationRecoverDraft", draftRow, [this, startDraft] {
        const auto path = state_->drafts->currentData().toString();
        const auto request = startDraft(QStringLiteral("正在恢复 %1…").arg(QFileInfo(path).fileName()));
        state_->service->openProject(path, true, request);
    });
    s.stages=table({QStringLiteral("阶段"),QStringLiteral("浓度"),QStringLiteral("状态"),QStringLiteral("目标时长"),QStringLiteral("有效时长"),QStringLiteral("周期数"),QStringLiteral("备注"),QStringLiteral("峰值均值"),QStringLiteral("阶段 RSD")},acquisition);
    s.stages->setObjectName("calibrationStages");s.stages->setSelectionMode(QAbstractItemView::SingleSelection);s.stages->horizontalHeader()->setStretchLastSection(false);
    auto *stageRow = new QHBoxLayout;
    auto *stageEditor = new QVBoxLayout;
    stageRow->addWidget(s.stages, 1);
    stageRow->addLayout(stageEditor);
    a->addLayout(stageRow, 1);
    auto *stageForm=new QHBoxLayout;s.concentration=new QDoubleSpinBox;s.concentration->setObjectName("calibrationStageConcentration");s.concentration->setDecimals(8);s.concentration->setRange(0,1e12);
    s.seconds=new QSpinBox;s.seconds->setObjectName("calibrationStageSeconds");s.seconds->setRange(1,86400);s.seconds->setValue(600);s.seconds->setSuffix(QStringLiteral(" 秒"));
    s.note=new QLineEdit;s.note->setPlaceholderText(QStringLiteral("阶段备注"));s.note->setObjectName("calibrationStageNote");
    stageForm->addWidget(new QLabel(QStringLiteral("标气浓度")));stageForm->addWidget(s.concentration,1);stageForm->addWidget(s.seconds);
    stageEditor->addLayout(stageForm);stageEditor->addWidget(s.note);
    auto *editRow=new QHBoxLayout;
    button(QStringLiteral("添加阶段"),"calibrationAddStage",editRow,[this]{auto& s=*state_;s.service->addStage(s.concentration->value(),quint64(s.seconds->value())*1000,s.note->text());});
    button(QStringLiteral("修改待采阶段"),"calibrationEditStage",editRow,[this]{auto& s=*state_;s.service->editStage(s.stageIndex,s.concentration->value(),quint64(s.seconds->value())*1000,s.note->text());});
    button(QStringLiteral("删除 / 废弃"),"calibrationRemoveStage",editRow,[this]{state_->service->removeStage(state_->stageIndex);});
    button(QStringLiteral("上移"),"calibrationStageUp",editRow,[this]{state_->service->moveStage(state_->stageIndex,-1);});
    button(QStringLiteral("下移"),"calibrationStageDown",editRow,[this]{state_->service->moveStage(state_->stageIndex,1);});stageEditor->addLayout(editRow);
    stageEditor->addStretch();
    auto *runRow=new QHBoxLayout;runRow->setSpacing(4);
    s.stable=new QCheckBox(QStringLiteral("已换标气，气路和信号稳定"));s.stable->setObjectName("calibrationStableConfirmed");runRow->addWidget(s.stable);
    auto *startStage=button(QStringLiteral("开始 / 继续采集"),"calibrationStartStage",runRow,[this]{
        state_->service->startStage(state_->stageIndex);state_->stable->setChecked(false);});
    startStage->setEnabled(false);
    connect(s.stable,&QCheckBox::toggled,startStage,&QPushButton::setEnabled);
    button(QStringLiteral("暂停"),"calibrationPauseStage",runRow,[this]{state_->service->pauseStage();});
    button(QStringLiteral("停止并保留"),"calibrationStopStage",runRow,[this]{state_->service->pauseStage(true);});a->addLayout(runRow);
    s.progress=new QProgressBar;s.progress->setMinimumWidth(42);s.progress->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);s.progress->setRange(0,1000);s.progress->setObjectName("calibrationProgress");runRow->addWidget(s.progress,1);
    s.progressText=new QLabel;s.progressText->setWordWrap(true);
    auto *readings=new QHBoxLayout;readings->addWidget(s.progressText,1);
    s.acquisitionRsd = new QLabel;
    s.acquisitionRsd->setObjectName("calibrationAcquisitionRsd");
    s.acquisitionRsd->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    s.acquisitionRsd->setSizePolicy(QSizePolicy::Minimum,QSizePolicy::Preferred);
    readings->addWidget(s.acquisitionRsd);a->addLayout(readings);
    auto *trends=new QHBoxLayout;s.trend816=new CalibrationReviewPlot;s.trend1368=new CalibrationReviewPlot;
    s.trend816->setStage({},816);s.trend1368->setStage({},1368);
    trends->addWidget(s.trend816);trends->addWidget(s.trend1368);a->addLayout(trends);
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
    auto *reviewRow=new QHBoxLayout;s.wave=new QComboBox;s.wave->setObjectName("calibrationReviewWave");s.wave->addItems({"816 nm 遥测 · DLIA1 / 0x31","1368 nm 原位 · DLIA0 / 0x30"});reviewRow->addWidget(s.wave);reviewRow->addStretch();
    s.reviewStage=new SingleLevelPopupComboBox;s.reviewStage->setObjectName("calibrationReviewStage");reviewRow->insertWidget(0,s.reviewStage,1);
    s.samplePage=new QSpinBox;s.samplePage->setObjectName("calibrationSamplePage");s.samplePage->setMinimum(1);reviewRow->addWidget(new QLabel(QStringLiteral("样本页（每页 500 条）")));reviewRow->addWidget(s.samplePage);r->addLayout(reviewRow);
    s.review=new CalibrationReviewPlot;s.review->setObjectName("calibrationReviewPlot");
    s.samples=table({QStringLiteral("UTC 时间"),"R",QStringLiteral("周期 / tick"),QStringLiteral("质量"),QStringLiteral("审核状态"),QStringLiteral("记录 ID")},review);
    s.samples->setObjectName("calibrationSamples");
    auto *sampleRow = new QHBoxLayout;
    s.samples->horizontalHeader()->setStretchLastSection(false);
    sampleRow->addWidget(s.review, 1);
    sampleRow->addWidget(s.samples, 1);
    r->addLayout(sampleRow, 2);
    auto *excludeRow=new QHBoxLayout;s.reason=new QLineEdit;s.reason->setPlaceholderText(QStringLiteral("人工排除原因（恢复操作也记录审核历史）"));s.reason->setObjectName("calibrationExclusionReason");excludeRow->addWidget(s.reason,1);
    const auto exclude=[this](bool excluded){auto& s=*state_;if(s.stageIndex<0 || s.stageIndex>=s.view.project.stages.size())return;
        s.service->exclude(s.view.project.stages[s.stageIndex].id,s.wave->currentIndex()==0?816:1368,s.selectedIds,excluded,s.reason->text());};
    button(QStringLiteral("排除选中点"),"calibrationExclude",excludeRow,[exclude]{exclude(true);});
    button(QStringLiteral("恢复选中点"),"calibrationRestore",excludeRow,[exclude]{exclude(false);});r->addLayout(excludeRow);
    s.statistics=table({QStringLiteral("波长"),QStringLiteral("原始 / 有效 / 质量无效 / 人工排除 / 参与统计"),QStringLiteral("均值"),QStringLiteral("标准差"),QStringLiteral("最小 / 最大")},review);s.statistics->setObjectName("calibrationStageStatistics");r->addWidget(s.statistics);
    auto *reviewActions = new QHBoxLayout;
    reviewActions->addStretch();
    s.confirmReview=button(QStringLiteral("确认审核完成"),"calibrationConfirmReview",reviewActions,[this]{state_->service->confirmReview();});
    r->addLayout(reviewActions);
    workspace(review,QStringLiteral("审核"));

    auto *fitting = new QWidget;
    auto *fitLayout = new QHBoxLayout(fitting);
    auto *inputs = new QVBoxLayout;
    auto *fitResults = new QSplitter(Qt::Vertical, fitting);
    fitResults->setChildrenCollapsible(false);
    fitLayout->addLayout(inputs, 1);
    fitLayout->addWidget(fitResults, 3);
    s.fitWave = new QComboBox(fitting);
    s.fitWave->setObjectName("calibrationFitWave");
    for (int i=0; i<s.wave->count(); ++i) s.fitWave->addItem(s.wave->itemText(i));
    connect(s.fitWave,&QComboBox::currentIndexChanged,s.wave,&QComboBox::setCurrentIndex);
    connect(s.wave,&QComboBox::currentIndexChanged,s.fitWave,&QComboBox::setCurrentIndex);
    inputs->addWidget(s.fitWave);
    auto *stageLabel = new QLabel(QStringLiteral("参与拟合的阶段（至少两个不同浓度）"));
    stageLabel->setWordWrap(true);
    inputs->addWidget(stageLabel);
    s.fitStages = new QListWidget(fitting);
    s.fitStages->setObjectName("calibrationFitStages");
    inputs->addWidget(s.fitStages, 1);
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
    inputs->addLayout(sources);
    auto *fitRow=new QHBoxLayout;
    button(QStringLiteral("拟合勾选阶段"), "calibrationFit", fitRow, [this] {
        auto& s = *state_;
        QSet<QString> ids;
        for (int i = 0; i < s.fitStages->count(); ++i) {
            const auto *item = s.fitStages->item(i);
            if (item->checkState() == Qt::Checked) ids.insert(item->data(Qt::UserRole).toString());
        }
        if (ids.size() < 2) { s.status->setText(QStringLiteral("请选择至少两个不同浓度的已完成阶段")); return; }
        s.service->fitProject(ids);
    });
    auto *adoptRow = new QHBoxLayout;
    s.applyFit = button(QStringLiteral("采用选中组合"), "calibrationApplyFit", adoptRow, [this] {
        auto& s = *state_;
        const int row = s.comparison->currentRow();
        const auto& curves = s.curves.value(s.wave->currentIndex() == 0 ? 816 : 1368);
        if (row < 0 || row >= curves.size()) return;
        const auto& ids = curves[row].stageIds;
        for (int i = 0; i < s.fitStages->count(); ++i) {
            auto *item = s.fitStages->item(i);
            item->setCheckState(ids.contains(item->data(Qt::UserRole).toString()) ? Qt::Checked : Qt::Unchecked);
        }
        s.service->fitProject(QSet<QString>(ids.begin(), ids.end()));
    });
    inputs->addLayout(fitRow);
    s.fitProgress = new QProgressBar(fitting);
    s.fitProgress->setObjectName("calibrationFitProgress");
    s.fitProgress->setFormat(QStringLiteral("拟合进度 %p%"));
    s.fitProgress->setValue(0);
    connect(s.service.get(), &CalibrationService::fitProgress, this, [this](int done, int total) {
        state_->fitProgress->setRange(0, std::max(1, total));
        state_->fitProgress->setValue(done);
    }, Qt::QueuedConnection);
    inputs->addWidget(s.fitProgress);
    s.fitPlot = new CalibrationFitPlot;
    s.fitPlot->setObjectName("calibrationFitPlot");
    s.fitPlot->setMinimumHeight(220);
    s.comparison = table({QStringLiteral("阶段组合"), QStringLiteral("拟合 R²"), QStringLiteral("拟合 RMSE"),
                          QStringLiteral("全部阶段 RMSE"), QStringLiteral("定标文件采用")}, fitting);
    s.comparison->setObjectName("calibrationFitComparison");
    s.comparison->setSelectionMode(QAbstractItemView::SingleSelection);
    fitResults->addWidget(s.comparison);
    fitResults->addWidget(s.fitPlot);
    auto *details = new QTabWidget(fitting);
    details->setObjectName("calibrationFitDetails");
    auto *metrics = new QWidget(details);
    auto *metricsLayout = new QVBoxLayout(metrics);
    s.metricsContext = new QLabel(metrics);
    s.metricsContext->setObjectName("calibrationMetricsContext");
    s.metricsContext->setWordWrap(true);
    s.metricsContext->setToolTip(QStringLiteral("组合 R² 按参与拟合的阶段均值点计算。单个浓度阶段的参考值恒定，独立 R² 无定义。"));
    metricsLayout->addWidget(s.metricsContext);
    s.stageMetrics = table({QStringLiteral("阶段"), QStringLiteral("参与"), QStringLiteral("参考值"),
                            QStringLiteral("预测值"), QStringLiteral("残差"), QStringLiteral("样本 RMSE"),
                            QStringLiteral("有效周期")}, metrics);
    s.stageMetrics->setObjectName("calibrationStageMetrics");
    s.stageMetrics->horizontalHeader()->setStretchLastSection(false);
    s.stageMetrics->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    s.stageMetrics->horizontalHeaderItem(3)->setToolTip(QStringLiteral("用所选曲线把阶段有效峰值均值换算为浓度"));
    s.stageMetrics->horizontalHeaderItem(4)->setToolTip(QStringLiteral("参考值减去预测值"));
    s.stageMetrics->horizontalHeaderItem(5)->setToolTip(QStringLiteral("每个审核后有效周期的预测浓度相对阶段参考值的均方根误差"));
    metricsLayout->addWidget(s.stageMetrics);
    details->addTab(metrics, QStringLiteral("阶段指标"));
    s.fitSummary = new QLabel;
    s.fitSummary->setWordWrap(true);
    s.fitSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    s.fitSummary->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    s.fitSummary->setMargin(8);
    details->addTab(s.fitSummary, QStringLiteral("拟合摘要"));
    fitResults->addWidget(details);
    fitResults->setSizes({110, 250, 180});
    fitResults->setStretchFactor(1, 2);
    adoptRow->insertStretch(0);
    inputs->addLayout(adoptRow);
    connect(s.comparison, &QTableWidget::currentCellChanged, this, [this]{ refreshFitPreview(); });
    workspace(fitting,QStringLiteral("拟合"));

    auto *files=new QWidget;auto *f=new QVBoxLayout(files);auto *fileRow=new QHBoxLayout;
    s.filename=new QLineEdit;s.filename->setObjectName("calibrationFilename");s.filename->setPlaceholderText(QStringLiteral("自定义中文文件名（不覆盖已有文件）"));fileRow->addWidget(s.filename,1);
    button(QStringLiteral("生成 .vcal"),"calibrationGenerate",fileRow,[this]{state_->service->generateFile(state_->filename->text());});f->addLayout(fileRow);
    s.files=new QComboBox;s.files->setObjectName("calibrationFiles");f->addWidget(s.files);
    auto *manage=new QHBoxLayout;
    button(QStringLiteral("查看文件详情"),"calibrationInspectFile",manage,[this]{state_->service->inspectFile(state_->files->currentData().toString());});
    button(QStringLiteral("选择用于测量 / 校验"),"calibrationSelectFile",manage,[this]{state_->service->selectFile(state_->files->currentData().toString());});
    button(QStringLiteral("导入外部 .vcal"),"calibrationBrowseFile",manage,[this]{const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("导入定标文件"),{},"Calibration (*.vcal)");if(!path.isEmpty())state_->service->copyFile(path,QFileInfo(path).fileName());});
    button(QStringLiteral("创建修订任务"),"calibrationRevise",manage,[this]{state_->service->openProject(state_->files->currentData().toString(),false);});
    button(QStringLiteral("刷新文件"),"calibrationRefreshFiles",manage,[this]{state_->service->refreshFiles();});f->addLayout(manage);
    auto *replayRow=new QHBoxLayout;
    button(QStringLiteral("导入手动公式…"), "calibrationManualImport", replayRow, [this] {
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("导入手动定标公式"));
        auto *body = new QWidget;
        (new QVBoxLayout(&dialog))->addWidget(body);
        auto *form = new QFormLayout(body);
        auto *name = new QLineEdit(QStringLiteral("手动定标"));
        auto *wave = new QComboBox;
        wave->addItem(WaterCalibrationUnits::opticalChannel(1), 816);
        wave->addItem(WaterCalibrationUnits::opticalChannel(0), 1368);
        wave->setPlaceholderText(QStringLiteral("选择公式对应的光路"));
        wave->setCurrentIndex(-1);
        const auto coefficient = [](const char *id, const QString& hint) {
            auto *edit = new QLineEdit;
            edit->setObjectName(QLatin1String(id));
            edit->setPlaceholderText(hint);
            auto *validator = new QDoubleValidator(edit);
            auto locale = QLocale::c();
            locale.setNumberOptions(QLocale::RejectGroupSeparator);
            validator->setLocale(locale);
            edit->setValidator(validator);
            return edit;
        };
        auto *slope = coefficient("manualCalibrationSlope", QStringLiteral("例如 6895"));
        auto *intercept = coefficient("manualCalibrationIntercept", QStringLiteral("例如 -1364"));
        auto *load = new QPushButton(QStringLiteral("从公式文本读取系数…"));
        form->addRow(QStringLiteral("文件名称"), name);
        form->addRow(QStringLiteral("定标光路"), wave);
        form->addRow(QStringLiteral("斜率 a"), slope);
        form->addRow(QStringLiteral("截距 b"), intercept);
        form->addRow(load);
        auto *preview = new QLabel;
        form->addRow(preview);
        auto *actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto *ok = actions->button(QDialogButtonBox::Ok);
        ok->setText(QStringLiteral("生成 .vcal"));
        actions->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        form->addRow(actions);
        QString formula;
        const auto refresh = [&] {
            const bool ready = slope->hasAcceptableInput() && intercept->hasAcceptableInput();
            ok->setEnabled(ready && wave->currentIndex() >= 0 && !name->text().trimmed().isEmpty());
            if (!ready) {
                preview->setText(QStringLiteral("CL = (aR + b) ppmv·m"));
                return;
            }
            QString offset = intercept->text();
            const bool negative = offset.startsWith('-');
            if (negative || offset.startsWith('+')) offset.remove(0, 1);
            formula = QStringLiteral("CL = (%1R %2 %3) ppmv·m").arg(slope->text(), negative ? QStringLiteral("−") : QStringLiteral("+"), offset);
            const double check = std::fma(slope->text().toDouble(), 1.0, intercept->text().toDouble());
            preview->setText(QStringLiteral("%1\nR = 1 时，CL = %2 ppmv·m").arg(formula).arg(check, 0, 'g', 12));
        };
        connect(name, &QLineEdit::textChanged, &dialog, refresh);
        connect(slope, &QLineEdit::textChanged, &dialog, refresh);
        connect(intercept, &QLineEdit::textChanged, &dialog, refresh);
        connect(wave, &QComboBox::currentIndexChanged, &dialog, refresh);
        connect(load, &QPushButton::clicked, &dialog, [&] {
            const auto path = QFileDialog::getOpenFileName(&dialog, QStringLiteral("打开 UTF-8 公式文本"), {}, QStringLiteral("公式文本 (*.txt)"));
            if (path.isEmpty()) return;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) { QMessageBox::warning(&dialog, dialog.windowTitle(), file.errorString()); return; }
            if (file.size() > 4096) { QMessageBox::warning(&dialog, dialog.windowTitle(), QStringLiteral("请选择只包含一行公式的文本文件")); return; }
            QString error;
            // Parsing extracts only the two coefficients; the user selects the output channel.
            const auto parsed = CalibrationProject::fromManualFormula(QStringLiteral("手动定标"), 816, QString::fromUtf8(file.readAll()), &error);
            if (!error.isEmpty()) { QMessageBox::warning(&dialog, dialog.windowTitle(), error); return; }
            const auto fit = parsed.fits.value(816).parameters;
            slope->setText(QLocale::c().toString(fit.a, 'g', QLocale::FloatingPointShortest));
            intercept->setText(QLocale::c().toString(fit.b, 'g', QLocale::FloatingPointShortest));
        });
        connect(actions, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        refresh();
        installCustomTitleBar(&dialog, false);
        dialog.resize(520, dialog.sizeHint().height());
        if (dialog.exec() == QDialog::Accepted)
            state_->service->generateManualFile(name->text(), wave->currentData().toInt(), formula);
    });
    button(QStringLiteral("从原始波形重算当前任务"),"calibrationReplay",replayRow,[this]{
        bool ok=false;
        const auto folder=QFileDialog::getExistingDirectory(this,QStringLiteral("选择包含 .waves 的原始记录目录"),
            QDir(QCoreApplication::applicationDirPath()).filePath("calibrations/evidence"));
        if(folder.isEmpty())return;
        const int end=QInputDialog::getInt(this,QStringLiteral("重算取峰窗口"),QStringLiteral("结束点（不含），0 表示全周期"),0,0,INT_MAX,1,&ok);
        if(!ok)return;
        const int first=end ? QInputDialog::getInt(this,QStringLiteral("重算取峰窗口"),QStringLiteral("起始点（含，从 0 开始）"),0,0,end-1,1,&ok) : 0;
        if(ok)state_->service->replayWaves(folder,first,end);
    });replayRow->addStretch();f->addLayout(replayRow);
    auto *fileActions=new QHBoxLayout;
    button(QStringLiteral("复制 / 另存为"),"calibrationCopyFile",fileActions,[this]{state_->service->copyFile(state_->files->currentData().toString(),state_->filename->text());});
    button(QStringLiteral("归档"),"calibrationArchiveFile",fileActions,[this]{state_->service->removeFile(state_->files->currentData().toString(),true);});
    button(QStringLiteral("删除"),"calibrationDeleteFile",fileActions,[this]{if(QMessageBox::question(this,QStringLiteral("删除定标文件"),QStringLiteral("确认删除当前文件？活动 Session 使用的文件不能删除。"))==QMessageBox::Yes)state_->service->removeFile(state_->files->currentData().toString(),false);});
    button(QStringLiteral("导入旧库参数"),"calibrationLegacyImport",fileActions,[this]{
        const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("选择旧 library.json"),Store::defaultFilename(),QStringLiteral("浓度快照 (*.json)"));if(path.isEmpty())return;
        bool ok=false;const auto a=QInputDialog::getText(this,QStringLiteral("旧版本导入"),QStringLiteral("816 nm 遥测 · 原始 Fit UUID（原库保持不变）"),QLineEdit::Normal,{},&ok);if(!ok)return;
        const auto b=QInputDialog::getText(this,QStringLiteral("旧版本导入"),QStringLiteral("1368 nm 原位 · 原始 Fit UUID"),QLineEdit::Normal,{},&ok);if(ok)state_->service->importLegacy(path,a,b);
    });fileActions->addStretch();f->addLayout(fileActions);
    auto *history=new QHBoxLayout;
    button(QStringLiteral("查看历史浓度快照"),"calibrationHistory",history,[this]{const auto path=QFileDialog::getOpenFileName(this,QStringLiteral("历史浓度快照 / Session 浓度记录"),{},QStringLiteral("浓度记录 (*.json *.jsonl)"));if(!path.isEmpty())loadConcentrationResults(path);});
    s.exportHistory = button(QStringLiteral("导出已查看的历史浓度"),"calibrationExportHistory",history,[this]{const auto path=QFileDialog::getSaveFileName(this,QStringLiteral("导出自包含历史浓度"),{},QStringLiteral("浓度快照 (*.json)"));if(!path.isEmpty())exportConcentrationResults(path);});
    s.exportHistory->setEnabled(false);
    button(QStringLiteral("结束异常恢复的 Session"),"calibrationFinishRecovered",history,[this]{
        if(QMessageBox::question(this,QStringLiteral("结束异常会话"),QStringLiteral("确认此会话已经停止？将解除持久化定标锁，保留历史快照。"))==QMessageBox::Yes)state_->service->finishRecoveredSession();});history->addStretch();f->addLayout(history);
    s.details=new QPlainTextEdit;s.details->setReadOnly(true);s.details->setObjectName("calibrationDetails");
    s.details->setPlaceholderText(QStringLiteral("查看 .vcal 参数摘要或历史浓度记录"));f->addWidget(s.details,1);
    auto *boundary=new QLabel(QStringLiteral("验证用线性模型 C=aR+b；显示初始浓度，未进行温压补偿。文件长期有效，不自动过期。\n文件和草稿固定保存于程序安装目录 calibrations/，写入失败不会改存其他目录。"));boundary->setWordWrap(true);f->addWidget(boundary);workspace(files,QStringLiteral("定标文件管理"));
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
    connect(sections, &QStackedWidget::currentChanged, this, [sectionButtons, sectionNames, title, steps](int index) {
        sectionButtons->button(index)->setChecked(true);
        title->setText(sectionNames[index]);
        steps->setVisible(index == 0);
    });
    refreshCompensation();
    s.tabs->tabBar()->hide();pageButtons->button(s.tabs->currentIndex())->setChecked(true);
    s.status=new QLabel;s.status->setObjectName("calibrationStatus");s.status->setWordWrap(true);s.status->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(s.status);
    connect(s.tabs, &QTabWidget::currentChanged, this, [this] { refresh(); });
    connect(s.service.get(),&CalibrationService::changed,this,[this]{refresh();},Qt::QueuedConnection);
    connect(s.stages,&QTableWidget::itemSelectionChanged,this,[this]{auto& s=*state_;s.stageIndex=s.stages->currentRow();s.reviewFingerprint.clear();
        if(s.stageIndex>=0 && s.stageIndex<s.view.project.stages.size()){const auto& st=s.view.project.stages[s.stageIndex];s.concentration->setValue(st.concentration);s.seconds->setValue(int(st.configuredMs/1000));s.note->setText(st.note);}refresh();});
    connect(s.wave,&QComboBox::currentIndexChanged,this,[this]{state_->reviewFingerprint.clear();state_->selectedIds.clear();refreshReview();});
    connect(s.reviewStage,&QComboBox::currentIndexChanged,this,[this](int i){state_->stageIndex=i;state_->reviewFingerprint.clear();state_->selectedIds.clear();refresh();});
    connect(s.samplePage,&QSpinBox::valueChanged,this,[this]{state_->reviewFingerprint.clear();refreshReview();});
    connect(s.samples,&QTableWidget::itemSelectionChanged,this,[this]{auto& s=*state_;s.selectedIds.clear();
        for(const auto& index:s.samples->selectionModel()->selectedRows())s.selectedIds.insert(s.samples->item(index.row(),SampleRecordIdColumn)->text());
        s.review->setSelection(s.selectedIds);
    });
    s.review->selectionChanged=[this]{auto& s=*state_;s.selectedIds=s.review->selection();QSignalBlocker block(s.samples);s.samples->clearSelection();
        for(int i=0;i<s.samples->rowCount();++i)if(s.selectedIds.contains(s.samples->item(i,SampleRecordIdColumn)->text()))s.samples->selectionModel()->select(s.samples->model()->index(i,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
    };
    setTheme(false);refresh();
}
WaterCalibrationPage::~WaterCalibrationPage()=default;
void WaterCalibrationPage::showEvent(QShowEvent *event) {QWidget::showEvent(event);refresh();}
std::shared_ptr<CalibrationService> WaterCalibrationPage::service() const {return state_->service;}
void WaterCalibrationPage::refresh()
{
    auto& s=*state_;
    if (!s.draftRequest.isEmpty()) return;
    const auto oldTask=s.view.project.id;
    const QString selectedStageId = s.reviewStage->itemData(s.stageIndex).toString();
    const auto oldFile = s.view.selected.filename;
    const auto oldDigest = s.view.selected.sha256;
    s.view=s.service->view();const auto& v=s.view;
    if (oldTask != v.project.id || s.statisticsRevision != v.project.revision) {
        s.stageStats.clear();
        s.curves.clear();
        s.statisticsRevision = v.project.revision;
        s.fitProgress->setValue(0);
    }
    if (oldTask != v.project.id) { s.selectableStages.clear(); s.fitStages->clear(); s.reviewFingerprint.clear(); }
    if(oldTask!=v.project.id){++s.historyRequest;s.exportHistory->setEnabled(false);s.details->clear();s.name->setText(v.project.name);if(v.project.cellPathM>0)s.cellPath->setValue(v.project.cellPathM);s.stageIndex=-1;}
    s.concentration->setSuffix(" " + v.project.stageUnit());
    if(oldTask!=v.project.id && v.project.wavelengthNm){
        s.taskWave->setCurrentIndex(s.taskWave->findData(v.project.wavelengthNm));
        QSignalBlocker block(s.wave);s.wave->setCurrentIndex(v.project.wavelengthNm==816?0:1);
    }
    s.fitWave->setCurrentIndex(s.wave->currentIndex());
    s.fitWave->setEnabled(!v.project.wavelengthNm);
    s.wave->setEnabled(!v.project.wavelengthNm);
    s.trend816->setVisible(v.project.wavelengthNm!=1368);
    s.trend1368->setVisible(v.project.wavelengthNm!=816);
    s.status->setText(v.message);s.status->setProperty("calibrationError",v.error);
    if(v.message!=s.lastMessage && !v.message.isEmpty()) {
        s.lastMessage=v.message;
        VaporView::LogService::withCurrentInstance([&](VaporView::LogService& log){log.publish(v.error?VaporView::LogLevel::Warning:VaporView::LogLevel::Info,
            QStringLiteral("water_calibration"),QStringLiteral("calibration"),v.message,{{QStringLiteral("event"),QStringLiteral("calibration_state")},{QStringLiteral("task_id"),v.project.id}});});
    }
    if (v.selected.valid && (s.details->document()->isEmpty() || oldFile != v.selected.filename || oldDigest != v.selected.sha256))
        s.details->setPlainText(documentSummary(v.selected.summary));
    if(s.inspection!=v.inspection){s.inspection=v.inspection;s.details->setPlainText(documentSummary(v.inspectedDocument));}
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
    s.currentFile->setText(v.selected.valid?QStringLiteral("当前定标：%1 · %2 · %3").arg(v.selectionNames(),(v.selected.project.wavelengthNm ? QStringLiteral("%1 nm · ").arg(v.selected.project.wavelengthNm) : QString())+v.selected.project.name,v.locked?QStringLiteral("Session 已锁定"):QStringLiteral("可切换")):QStringLiteral("尚未选择有效 .vcal；正式录制前必须选择"));
    QStringList live;for(int w:{816,1368}){const auto c=v.live.value(w);live.append(QStringLiteral("%1：%2").arg(WaterCalibrationUnits::opticalChannel(w == 816 ? 1 : 0)).arg(c.valid?QString::number(c.initial,'g',8)+" "+c.unit:!c.status.isEmpty()?c.status:v.selected.valid && !v.selected.project.fits.contains(w)?QStringLiteral("当前文件未定标此波长"):QStringLiteral("等待有效周期和定标参数")));}
    QStringList peaks;for(int w:{816,1368})peaks.append(QStringLiteral("%1 最近 R=%2").arg(WaterCalibrationUnits::opticalChannel(w == 816 ? 1 : 0)).arg(v.recentPeaks.contains(w)?QString::number(v.recentPeaks[w],'g',8):QStringLiteral("无数据")));
    s.live->setText(live.join("    ")+QStringLiteral("    初始浓度 · 未温压补偿\n")+peaks.join("    ")+(v.connected?QStringLiteral("    设备在线"):QStringLiteral("    设备未连接")));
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
    }
    refreshCompensation();
    if (s.files->isVisibleTo(s.tabs)) return; // File management does not render stage records or fit comparisons.
    if (s.displayedDrafts != v.drafts || s.displayedDraftDates != v.draftCreatedUtc) {
        fill(s.drafts, v.drafts, [&](const QString& path) { return draftLabel(v, path); });
        s.displayedDrafts = v.drafts;
        s.displayedDraftDates = v.draftCreatedUtc;
    }
    s.recoverDraft->setEnabled(!v.drafts.isEmpty());
    s.stages->horizontalHeaderItem(5)->setText(v.project.wavelengthNm ? QStringLiteral("周期数") : QStringLiteral("816 / 1368 周期数"));
    s.stages->horizontalHeaderItem(5)->setToolTip(v.project.wavelengthNm ? WaterCalibrationUnits::opticalChannel(v.project.wavelengthNm == 816 ? 1 : 0) : QStringLiteral("816 遥测 / 1368 原位"));
    {QSignalBlocker block(s.stages);const int current=s.stageIndex;s.stages->setRowCount(v.project.stages.size());
        for(int i=0;i<v.project.stages.size();++i){const auto& st=v.project.stages[i];cell(s.stages,i,0,QString::number(i+1));cell(s.stages,i,1,QString::number(st.concentration,'g',10)+" "+v.project.stageUnit());cell(s.stages,i,2,statusText(st.status));cell(s.stages,i,3,duration(st.configuredMs));cell(s.stages,i,4,duration(st.effectiveMs));cell(s.stages,i,5,v.project.wavelengthNm ? QString::number(st.samples.value(v.project.wavelengthNm).size()) : QStringLiteral("%1 / %2").arg(st.samples.value(816).size()).arg(st.samples.value(1368).size()));cell(s.stages,i,6,st.note);
            QStringList means, rsds;
            for (int wave : v.project.wavelengths()) {
                auto& cache = s.stageStats[st.id];
                if (!cache.contains(wave) || cache[wave].raw != st.samples.value(wave).size()) cache[wave] = st.statistics(wave);
                const auto& stats = cache[wave];
                means << (stats.used ? QString::number(stats.mean, 'g', 8) : QStringLiteral("—"));
                rsds << (stats.used >= 2 && stats.mean != 0 ? QString::number(100 * stats.standardDeviation / std::abs(stats.mean), 'f', 2) + '%' : QStringLiteral("—"));
            }
            cell(s.stages,i,7,means.join(" / ")); cell(s.stages,i,8,rsds.join(" / "));
        }
        if(current>=0 && current<s.stages->rowCount())s.stages->selectRow(current);else if(s.stages->rowCount()){s.stageIndex=0;s.stages->selectRow(0);}else s.stageIndex=-1;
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
        s.acquisitionRsd->setText(rsdReadings.join(QStringLiteral("     ")));
        s.progressText->setText(QStringLiteral("%1 %2 · %3；有效 %4 / %5，剩余 %6，墙上耗时 %7\n%8")
            .arg(st.concentration,0,'g',8).arg(v.project.stageUnit(),statusText(st.status),duration(st.effectiveMs),duration(st.configuredMs),duration(st.configuredMs-st.effectiveMs),duration(st.wallMs),counts.join(" / ")));
    }else{
        s.acquisitionRsd->setText(QStringLiteral("30 秒 RSD —"));
        s.trend816->setStage({},816);s.trend1368->setStage({},1368);
        s.progress->setValue(0);s.progressText->setText(QStringLiteral("创建任务并添加浓度阶段；每阶段默认 10 分钟，每个新任务采集一个波长。"));}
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
    if(s.stageIndex<0 || s.stageIndex>=p.stages.size()){s.samples->setRowCount(0);s.statistics->setRowCount(0);}
    else {
    const auto& stage=p.stages[s.stageIndex];const auto& rows=stage.samples[w];
    const auto key=stage.id+":"+QString::number(p.revision)+":"+QString::number(rows.size())+":"+QString::number(w)+":"+QString::number(s.samplePage->value());
    if(key!=s.reviewFingerprint) {
        s.reviewFingerprint=key;const int pages=std::max(1,(int(rows.size())+499)/500);s.samplePage->setMaximum(pages);
        const int offset=(s.samplePage->value()-1)*500,count=std::min(500,int(rows.size())-offset);
        // A visible ResizeToContents header otherwise measures the entire table
        // after every replaced cell. Resize once after the page is populated.
        auto *header=s.samples->horizontalHeader();const auto mode=header->sectionResizeMode(0);
        const bool updates=s.samples->updatesEnabled();s.samples->setUpdatesEnabled(false);
        header->setSectionResizeMode(QHeaderView::Interactive);
        const auto restore=qScopeGuard([&]{header->setSectionResizeMode(mode);s.samples->setUpdatesEnabled(updates);});
        QSignalBlocker block(s.samples);s.samples->setRowCount(std::max(0,count));
        for(int i=0;i<count;++i){const auto& row=rows[offset+i];const auto& f=row.feature;
            cell(s.samples,i,0,QDateTime::fromMSecsSinceEpoch(qint64(f.hostTimeUs/1000),Qt::UTC).toString(Qt::ISODateWithMs));
            cell(s.samples,i,1,std::isfinite(f.peak)?QString::number(f.peak,'g',10):"—");
            cell(s.samples,i,2,QStringLiteral("%1 / %2").arg(f.cycleId).arg(f.fpgaTick));
            cell(s.samples,i,3,f.invalidReason().isEmpty()?QStringLiteral("有效"):f.invalidReason());
            cell(s.samples,i,4,stage.isExcluded(f.id)?QStringLiteral("已人工排除"):QStringLiteral("保留"));
            cell(s.samples,i,SampleRecordIdColumn,f.id);
        }
        s.review->setStage(stage,w);s.selectedIds.clear();
    }
    const auto waves=p.wavelengths();s.statistics->setRowCount(waves.size());for(int i=0;i<waves.size();++i){const int wave=waves[i];const auto st=stage.statistics(wave);
        cell(s.statistics,i,0,WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0));cell(s.statistics,i,1,QStringLiteral("%1 / %2 / %3 / %4 / %5").arg(st.raw).arg(st.valid).arg(st.invalid).arg(st.excluded).arg(st.used));cell(s.statistics,i,2,st.used?QString::number(st.mean,'g',8):"—");cell(s.statistics,i,3,st.used?QString::number(st.standardDeviation,'g',8):"—");cell(s.statistics,i,4,st.used?QStringLiteral("%1 / %2").arg(st.minimum,0,'g',7).arg(st.maximum,0,'g',7):"—");}
    }
    const int statisticsHeight = s.statistics->horizontalHeader()->sizeHint().height()
        + s.statistics->verticalHeader()->length() + 2*s.statistics->frameWidth()
        + (s.statistics->horizontalScrollBar()->maximum() > 0 ? s.statistics->horizontalScrollBar()->sizeHint().height() : 0);
    s.statistics->setFixedHeight(statisticsHeight);
    QStringList available;
    for (const auto& stage : p.stages) if (stage.status == "complete") available << stage.id;
    if (s.selectableStages != available || s.fitStages->count() != available.size()) {
        QSet<QString> unchecked;
        for (int i = 0; i < s.fitStages->count(); ++i) {
            const auto *item = s.fitStages->item(i);
            if (item->checkState() == Qt::Unchecked) unchecked.insert(item->data(Qt::UserRole).toString());
        }
        const bool initial = s.selectableStages.isEmpty();
        s.fitStages->clear();
        for (int i = 0; i < p.stages.size(); ++i) {
            const auto& stage = p.stages[i];
            if (stage.status != "complete") continue;
            auto *item = new QListWidgetItem(QStringLiteral("阶段 %1 · %2 %3").arg(i+1).arg(stage.concentration,0,'g',8).arg(p.stageUnit()), s.fitStages);
            if (!stage.sourceDraft.isEmpty()) item->setText(item->text() + " · " + stage.sourceDraft);
            item->setData(Qt::UserRole, stage.id);
            const bool selected = initial && p.fits.contains(w) ? p.fits[w].stageIds.contains(stage.id) : !unchecked.contains(stage.id);
            item->setCheckState(selected ? Qt::Checked : Qt::Unchecked);
        }
        s.selectableStages = available;
    }
    auto& curves = s.curves[w];
    if (p.fits.contains(w)) {
        const auto& active = p.fits[w];
        auto it = std::find_if(curves.begin(), curves.end(), [&](const StageFit& f){ return f.stageIds == active.stageIds; });
        if (it == curves.end()) curves.append(active); else *it = active;
    }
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
    s.comparison->setRowCount(curves.size());
    for (int i = 0; i < curves.size(); ++i) {
        const auto& curve = curves[i]; const auto& fit = curve.parameters;
        QStringList stages;
        for (int j = 0; j < p.stages.size(); ++j) if (curve.stageIds.contains(p.stages[j].id)) stages << QString::number(j+1);
        double errors = 0;
        for (const auto& point : plot->points) errors += std::pow(std::fma(fit.a, point.x(), fit.b) - point.y(), 2);
        cell(s.comparison,i,0,QStringLiteral("●  %1").arg(stages.join(" + ")));
        s.comparison->item(i,0)->setForeground(CalibrationFitPlot::lineColor(i));
        cell(s.comparison,i,1,QString::number(fit.rSquared,'g',6));
        cell(s.comparison,i,2,QString::number(fit.rmse,'g',6));
        cell(s.comparison,i,3,plot->points.isEmpty() ? QStringLiteral("—") : QString::number(std::sqrt(errors / plot->points.size()),'g',6));
        const bool active = p.fits.value(w).parameters.id == fit.id;
        if (active) activeRow = i;
        cell(s.comparison,i,4,active ? QStringLiteral("当前采用") : QString());
    }
    plot->curves = curves; plot->unit = p.outputUnit(w); plot->wavelength = w;
    if (activeRow >= 0 && (s.comparison->currentRow() < 0 || plot->activeCurve != activeRow))
        s.comparison->selectRow(activeRow);
    else if (!curves.isEmpty() && s.comparison->currentRow() < 0)
        s.comparison->selectRow(0);
    plot->activeCurve = activeRow;
    refreshFitPreview();
}
void WaterCalibrationPage::refreshFitPreview()
{
    auto& s = *state_;
    auto *plot = s.fitPlot;
    const int row = s.comparison->currentRow();
    const bool selected = row >= 0 && row < plot->curves.size();
    plot->selectedCurve = selected ? row : -1;
    plot->update();
    s.applyFit->setEnabled(selected && row != plot->activeCurve && !s.view.locked && !s.view.acquiring);
    s.stageMetrics->setVisible(selected);
    if (!selected) {
        s.stageMetrics->setRowCount(0);
        s.metricsFitId.clear();
        s.metricsContext->setText(QStringLiteral("勾选阶段并拟合后，可在这里查看各阶段的预测值、残差和样本 RMSE。"));
        s.fitSummary->setText(QStringLiteral("尚无当前修订的拟合"));
        return;
    }
    const auto& p = s.view.project;
    const auto& f = plot->curves[row];
    const int wave = plot->wavelength;
    const auto& fit = f.parameters;
    s.fitSummary->setText(QStringLiteral("%1：C=%2×R%3%4；阶段数 %5，浓度水平 %6；组合 R²=%7，拟合 RMSE=%8\n标气范围 R=[%9,%10]，C=[%11,%12] %13\n%14")
        .arg(WaterCalibrationUnits::opticalChannel(wave == 816 ? 1 : 0)).arg(fit.a,0,'g',9)
        .arg(fit.b >= 0 ? "+" : "").arg(fit.b,0,'g',9).arg(fit.sampleCount).arg(fit.concentrationCount)
        .arg(fit.rSquared,0,'g',7).arg(fit.rmse,0,'g',7).arg(fit.rMin,0,'g',7).arg(fit.rMax,0,'g',7)
        .arg(fit.cMin,0,'g',7).arg(fit.cMax,0,'g',7).arg(p.outputUnit(wave), f.warning));
    s.metricsContext->setText(QStringLiteral("组合 %1 · %2    组合 R² %3    参与 %4/%5 个阶段    单位 %6")
        .arg(row + 1).arg(row == plot->activeCurve ? QStringLiteral("当前采用") : QStringLiteral("预览中"))
        .arg(fit.rSquared,0,'g',7).arg(f.stageIds.size()).arg(s.selectableStages.size()).arg(p.outputUnit(wave)));
    if (s.metricsFitId == fit.id) return;
    s.metricsFitId = fit.id;
    auto *metrics = s.stageMetrics;
    metrics->setRowCount(s.selectableStages.size());
    int r = 0;
    for (int i = 0; i < p.stages.size(); ++i) {
        const auto& stage = p.stages[i];
        if (stage.status != "complete") continue;
        const auto stats = s.stageStats.value(stage.id).value(wave);
        const double reference = p.referenceConcentration(wave, stage);
        cell(metrics, r, 0, QString::number(i + 1));
        metrics->item(r, 0)->setToolTip(s.fitStages->item(r)->text());
        cell(metrics, r, 1, f.stageIds.contains(stage.id) ? QStringLiteral("拟合") : QStringLiteral("未参与"));
        cell(metrics, r, 2, QString::number(reference, 'g', 8));
        if (stats.used) {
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
    setProperty(kAppDarkThemeProperty,dark);setPalette(appThemePalette(dark));
    const qreal scale=qBound(60,percent,180)/100.0;
    const auto pixels=[scale](int value){return qRound(value*scale);};
    setStyleSheet(applyAppThemeTokens(QStringLiteral(
        "QWidget#waterCalibrationPage { background-color: @vv-window; color: @vv-text; }"
        "QDialog#calibrationJointDraftDialog, QDialog#calibrationJointDraftDialog QWidget#customTitleBarContent { background-color: @vv-surface; color: @vv-text; }"
        "QListWidget#calibrationSourceDrafts { font-size: %2px; background-color: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; padding: 4px; selection-background-color: @vv-primary-subtle-pressed; selection-color: @vv-text-strong; }"
        "QListWidget#calibrationSourceDrafts::item { padding: 4px; }"
        "QListWidget#calibrationSourceDrafts::indicator { width: %3px; height: %3px; image: url('%11/square-primary%12.svg'); }"
        "QListWidget#calibrationSourceDrafts::indicator:checked { image: url('%11/square-check-big-primary%12.svg'); }"
        "QWidget#waterCalibrationPage QFrame#calibrationPageCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 12px; }"
        "QWidget#waterCalibrationPage QWidget#calibrationCardHeader { background-color: @vv-surface-raised; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 11px; border-top-right-radius: 11px; min-height: %9px; max-height: %9px; }"
        "QWidget#waterCalibrationPage QWidget#calibrationCardBody { background-color: @vv-surface-raised; border: none; border-bottom-left-radius: 11px; border-bottom-right-radius: 11px; }"
        "QWidget#waterCalibrationPage QLabel { color: @vv-text; background-color: transparent; font-size: %2px; }"
        "QWidget#waterCalibrationPage QLabel#sectionTitleLabel { border: none; color: @vv-text; font-size: %1px; font-weight: 700; margin: 0px; padding: 0px; }"
        "QWidget#waterCalibrationPage QPushButton { background-color: @vv-primary; color: @vv-white; border: none; border-radius: 6px; padding: 4px %3px; font-size: %4px; font-weight: 500; min-height: %5px; max-height: %5px; }"
        "QWidget#waterCalibrationPage QPushButton#calibrationCreateTask { padding-left: 8px; padding-right: 8px; }"
        "QWidget#waterCalibrationPage QPushButton:hover { background-color: @vv-primary-hover; }"
        "QWidget#waterCalibrationPage QPushButton:pressed { background-color: @vv-primary-pressed; }"
        "QWidget#waterCalibrationPage QPushButton:disabled { background-color: @vv-border-strong; color: @vv-white; }"
        "QWidget#waterCalibrationPage QPushButton:focus { border: 1px solid @vv-focus; }"
        "QWidget#calibrationStepPath QToolButton { background-color: @vv-hd-bad-bg; border: 1px solid @vv-hd-bad; border-radius: 7px; padding: 2px; }"
        "QWidget#calibrationStepPath QToolButton[completed=\"true\"] { background-color: @vv-hd-ok-bg; border-color: @vv-hd-ok; }"
        "QWidget#calibrationStepPath QToolButton:hover, QWidget#calibrationStepPath QToolButton:focus { background-color: @vv-title-hover; border-color: @vv-border-strong; }"
        "QWidget#calibrationStepPath QToolButton:pressed { border-color: @vv-primary; }"
        "QWidget#waterCalibrationPage QTableWidget { background-color: @vv-surface; alternate-background-color: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; gridline-color: @vv-border; selection-background-color: @vv-primary-subtle-pressed; selection-color: @vv-text-strong; }"
        "QWidget#waterCalibrationPage QTableWidget::item { background-color: transparent; color: @vv-text; padding: 2px 6px; }"
        "QWidget#waterCalibrationPage QTableWidget::item:selected { background-color: @vv-primary-subtle-pressed; color: @vv-text-strong; }"
        "QWidget#waterCalibrationPage QHeaderView { background-color: @vv-surface-alt; color: @vv-text; border: none; }"
        "QWidget#waterCalibrationPage QHeaderView::section { background-color: @vv-surface-alt; color: @vv-text; border: none; border-right: 1px solid @vv-border; border-bottom: 1px solid @vv-border; padding: 4px 8px; font-weight: 600; }"
        "QTableWidget#calibrationStages QHeaderView::section { padding: 4px; }"
        "QWidget#waterCalibrationPage QPushButton#calibrationAddStage, QWidget#waterCalibrationPage QPushButton#calibrationEditStage, QWidget#waterCalibrationPage QPushButton#calibrationRemoveStage, QWidget#waterCalibrationPage QPushButton#calibrationStageUp, QWidget#waterCalibrationPage QPushButton#calibrationStageDown { padding-left: 8px; padding-right: 8px; }"
        "QWidget#waterCalibrationPage QHeaderView::section:last { border-right: none; }"
        "QWidget#waterCalibrationPage QTableCornerButton::section { background-color: @vv-surface-alt; border: none; border-right: 1px solid @vv-border; border-bottom: 1px solid @vv-border; }"
        "QWidget#waterCalibrationPage QProgressBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 6px; color: @vv-text; font-size: %2px; text-align: center; min-height: %10px; max-height: %10px; }"
        "QWidget#waterCalibrationPage QProgressBar::chunk { background-color: @vv-progress-chunk; border-radius: 5px; }"
        "QWidget#waterCalibrationPage QPlainTextEdit { background-color: @vv-surface; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; }"
        "QWidget#waterCalibrationPage QCheckBox { color: @vv-text; background-color: transparent; }"
        "QWidget#waterCalibrationPage QStackedWidget { background-color: transparent; }"
        "QWidget#waterCalibrationPage QScrollBar { background: transparent; border: none; margin: 0; }"
        "QWidget#waterCalibrationPage QScrollBar::handle { background-color: @vv-scrollbar-handle; border-radius: 4px; }"
        "QWidget#waterCalibrationPage QScrollBar::handle:hover { background-color: @vv-scrollbar-handle-hover; }"
        "QWidget#waterCalibrationPage QScrollBar::add-line, QWidget#waterCalibrationPage QScrollBar::sub-line { width: 0; height: 0; background: transparent; border: none; }"
        "QWidget#waterCalibrationPage QScrollBar::add-page, QWidget#waterCalibrationPage QScrollBar::sub-page { background: transparent; }"
        "QWidget#waterCalibrationPage QLineEdit, QWidget#waterCalibrationPage QComboBox, QWidget#waterCalibrationPage QAbstractSpinBox { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 6px; padding: 4px 10px; min-height: %6px; max-height: %6px; color: @vv-text; font-size: %2px; }"
        "QWidget#waterCalibrationPage QLineEdit:hover, QWidget#waterCalibrationPage QComboBox:hover, QWidget#waterCalibrationPage QAbstractSpinBox:hover { border-color: @vv-border-strong; }"
        "QWidget#waterCalibrationPage QLineEdit:focus, QWidget#waterCalibrationPage QComboBox:focus, QWidget#waterCalibrationPage QAbstractSpinBox:focus { border-color: @vv-primary; }"
        "QWidget#waterCalibrationPage QLineEdit:disabled, QWidget#waterCalibrationPage QComboBox:disabled, QWidget#waterCalibrationPage QAbstractSpinBox:disabled { background-color: @vv-surface-alt; color: @vv-text-disabled; }"
        "QWidget#waterCalibrationPage QAbstractSpinBox QLineEdit { background-color: transparent; border: none; border-radius: 0px; padding: 0px; min-height: 0px; max-height: 16777215px; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; font-size: %2px; font-weight: 500; min-height: %8px; max-height: %8px; padding: 0px %7px; text-align: center; outline: none; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton:checked { background-color: @vv-surface; color: @vv-primary; font-weight: 600; }"
        "QWidget#waterCalibrationPage QFrame[calibrationNavigation=\"true\"] QPushButton:!checked:hover { background-color: @vv-primary-subtle; color: @vv-primary; }"
        "QWidget#waterCalibrationPage QFrame#calibrationWorkspaceCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#waterCalibrationPage QTabWidget#calibrationWorkspaces, QWidget#waterCalibrationPage QTabWidget#calibrationWorkspaces::pane { background-color: transparent; border: none; }"
        "QTabWidget#calibrationFitDetails::pane { background: @vv-surface-raised; border: 1px solid @vv-border; }"
        "QTabWidget#calibrationFitDetails QTabBar::tab { background: @vv-surface-alt; color: @vv-text; padding: 4px 10px; }"
        "QTabWidget#calibrationFitDetails QTabBar::tab:selected { background: @vv-surface; color: @vv-primary; }"
        "QWidget#waterCalibrationPage QScrollArea#calibrationWorkspaceScroll { background-color: @vv-surface-raised; border: none; }"
        "QWidget#waterCalibrationPage QScrollArea#calibrationWorkspaceScroll QWidget#calibrationWorkspaceViewport, QWidget#waterCalibrationPage QWidget#calibrationWorkspace { background-color: @vv-surface-raised; }"
    ).arg(pixels(16)).arg(pixels(14)).arg(pixels(16)).arg(pixels(15)).arg(pixels(28))
        .arg(pixels(26)).arg(pixels(10)).arg(pixels(30)).arg(pixels(40)).arg(pixels(20))
        .arg(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/lucide"), dark ? QStringLiteral("-dark") : QString()),dark));
    auto colors=appThemePalette(dark);
    colors.setColor(QPalette::PlaceholderText,appThemeColor(AppThemeColor::TextMuted,dark));
    for(auto *widget:findChildren<QWidget*>())widget->setPalette(colors);
    for (auto *table : {state_->stages, state_->samples, state_->statistics, state_->comparison, state_->stageMetrics}) {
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
    state_->dark = dark;
    state_->stageMetrics->setMinimumHeight(state_->stageMetrics->horizontalHeader()->sizeHint().height()
        + 3 * state_->stageMetrics->verticalHeader()->defaultSectionSize()
        + state_->stageMetrics->horizontalScrollBar()->sizeHint().height() + 2 * state_->stageMetrics->frameWidth());
    state_->name->setMinimumWidth(pixels(48));
    state_->taskWave->setMinimumWidth(pixels(112));
    state_->cellPath->setMinimumWidth(pixels(93));
    for (auto *node : state_->stepNodes) {
        node->setFixedSize(pixels(32), pixels(32));
        node->setIconSize(QSize(pixels(18), pixels(18)));
    }
    for (auto *link : state_->stepLinks) link->setFixedSize(pixels(44), pixels(2));
    refreshSteps(true);
    state_->details->viewport()->setStyleSheet(applyAppThemeTokens(QStringLiteral("background-color: @vv-surface; color: @vv-text;"),dark));
}
void WaterCalibrationPage::loadConcentrationResults(const QString& filename)
{
    const auto request = ++state_->historyRequest;
    auto *watcher = new QFutureWatcher<HistoryResult>(this);
    state_->exportHistory->setEnabled(false);
    state_->historicalRecorded = {};
    state_->historicalResults.clear();
    state_->historicalFits.clear();
    state_->details->setPlainText(QStringLiteral("正在读取历史浓度记录…"));
    connect(watcher, &QFutureWatcher<HistoryResult>::finished, this, [this, watcher, request] {
        const auto loaded = watcher->result();
        watcher->deleteLater();
        if (request != state_->historyRequest) return;
        const bool success = loaded.isRecorded ? loaded.recorded.success : loaded.legacy.success;
        if (!success) {
            const auto error = loaded.isRecorded ? loaded.recorded.error : loaded.legacy.error;
            state_->details->setPlainText(QStringLiteral("读取失败：%1").arg(error));
            state_->status->setText(error);
            return;
        }
        state_->exportHistory->setEnabled(true);
        if (loaded.isRecorded) {
            state_->historicalRecorded = loaded.recorded;
            const auto& snapshot = loaded.recorded.snapshot;
            QStringList labels{loaded.recorded.checkDescription};
            for (const auto key : {"filename", "task_name"}) {
                const auto label = snapshot[key].toString();
                if (!label.isEmpty()) labels << label;
            }
            labels << (loaded.recorded.countKnown ? QStringLiteral("共 %1 条").arg(loaded.recorded.recordCount)
                                                   : QStringLiteral("总数未索引"));
            labels << QStringLiteral("显示前 %1 条").arg(loaded.recorded.rows.size());
            const auto heading = labels.join(QStringLiteral(" · "));
            state_->details->setPlainText(recordedPreviewText(heading, loaded.recorded.rows));
            state_->status->setText(loaded.recorded.checkDescription);
            return;
        }
        const auto& result = loaded.legacy;
        state_->historicalResults = result.results;
        state_->historicalFits = result.calibrations;
        QStringList preview{QStringLiteral("浓度记录  %1 条（显示前 200 条）\n").arg(result.results.size())};
        for (int i = 0; i < std::min(200, int(result.results.size())); ++i) {
            const auto& row = result.results[i];
            preview << historyRow(row.wavelengthNm, row.valid, row.value, row.unit);
        }
        state_->details->setPlainText(preview.join('\n'));
        state_->status->setText(QStringLiteral("已读取独立历史快照；当前定标选择不会覆盖历史结果。 ")+result.warning);});
    watcher->setFuture(QtConcurrent::run([filename] {
        HistoryResult result;
        result.recorded = readRecordedConcentrations(filename, 200);
        result.isRecorded = !result.recorded.legacySnapshot;
        if (!result.isRecorded) {
            Library library;
            QString error;
            Store().load(library, &error);
            result.legacy = readResults(filename, library.fits);
        }
        return result;
    }));
}
void WaterCalibrationPage::exportConcentrationResults(const QString& filename)
{
    if (!state_->exportHistory->isEnabled()) return;
    const auto request = state_->historyRequest;
    const auto results=state_->historicalResults;
    const auto recorded=state_->historicalRecorded;
    const auto calibrations=state_->historicalFits;auto *watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcher<QString>::finished,this,[this,watcher,request]{if(request==state_->historyRequest)state_->status->setText(watcher->result().isEmpty()?QStringLiteral("历史快照已导出"):watcher->result());watcher->deleteLater();});
    watcher->setFuture(QtConcurrent::run([filename,results,calibrations,recorded]{QString e;if(recorded.success)exportRecordedConcentrations(filename,recorded,&e);else exportResults(filename,results,&e,calibrations);return e;}));
}
}
