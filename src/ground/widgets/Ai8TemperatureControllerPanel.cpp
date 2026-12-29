#include <QCoreApplication>
#include "ground/widgets/Ai8TemperatureControllerPanel.h"
#include "ground/widgets/NavigationTabs.h"
#include "ground/widgets/TemperatureTrendPlotWidget.h"
#include "ground/widgets/TemperatureControllerWidgets.h"
#include "Ai8TemperatureControllerProtocol.h"
#include "shared/theme/AppTheme.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QStringList>
#include <QTimer>
#include <type_traits>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace VaporView::Ground::Widgets
{
namespace
{
void updateDetailIcon(QToolButton *button, bool expanded)
{
    const QString name = expanded ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right");
    button->setIcon(temperatureActionIcon(name));
    button->setProperty("ai8DetailIconName", name);
}

constexpr int kPageColumnCount = 2;
constexpr int kDetailPageColumnCount = 4;
constexpr int kEditorMinimumWidth = 118;
constexpr int kParameterFieldHeight = 66;
constexpr int kParameterFieldLabelHeight = 20;
constexpr int kParameterFieldTopInset = 2;
constexpr int kParameterFieldBottomInset = 2;
constexpr int kParameterFieldLabelEditorGap = 6;
constexpr int kAi8TemperaturePlotBottomTrim = kParameterFieldBottomInset;
constexpr int kAi8TemperatureHistoryLimit = 240;
constexpr int kAi8CommonControlGap = 6;
constexpr int kAi8TemperaturePlotMinimumHeight = 180;
constexpr int kCommonEditorMinimumWidth = (kEditorMinimumWidth * 4) / 3;
constexpr int kAi8ColumnCount = 3;
constexpr int kAi8OverviewCellGap = 2;
constexpr int kAi8OverviewHorizontalPadding = 8;
constexpr int kAi8OverviewVerticalPadding = 1;

class OverviewTemperatureLabel final : public QLabel
{
public:
    using QLabel::QLabel;

    QSize minimumSizeHint() const override
    {
        QSize hint = QLabel::minimumSizeHint();
        // Derive the reservation from the current font, including after a UI scale change.
        hint.setWidth(std::max(hint.width(), fontMetrics().horizontalAdvance(QStringLiteral("-3276.8 °C")) + 1));
        return hint;
    }
};

class Ai8ParameterFieldFrame final : public QFrame
{
public:
    explicit Ai8ParameterFieldFrame(QWidget *editor, QWidget *parent = nullptr)
        : QFrame(parent),
          editor_(editor)
    {
    }

    void setCompactCommonWidthEnabled(bool enabled)
    {
        compact_common_width_ = enabled;
        setProperty("ai8CompactCommonField", enabled);
        setProperty("ai8CompactParameterField", enabled);
        updateCompactCommonWidth();
    }

private:
    void updateCompactCommonWidth()
    {
        if (!compact_common_width_ || !editor_)
        {
            return;
        }
        const QMargins margins = layout() ? layout()->contentsMargins() : QMargins();
        const int minimumFieldWidth =
            kCommonEditorMinimumWidth + margins.left() + margins.right();
        setMinimumWidth(minimumFieldWidth);
        setMaximumWidth(minimumFieldWidth);
        editor_->setMinimumWidth(kCommonEditorMinimumWidth);
        editor_->setMaximumWidth(kCommonEditorMinimumWidth);
        editor_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        if (auto *boxLayout = qobject_cast<QVBoxLayout *>(layout()))
        {
            boxLayout->setAlignment(editor_, Qt::AlignLeft | Qt::AlignVCenter);
        }
    }

    QWidget *editor_ = nullptr;
    bool compact_common_width_ = false;
};

QString runStateHexDigits(quint16 rawValue)
{
    return QString::number(static_cast<uint>(rawValue), 16)
        .rightJustified(4, QLatin1Char('0'))
        .toUpper();
}

QString unknownRunStateText(quint16 rawValue, bool english)
{
    const QString decimalText = QString::number(static_cast<uint>(rawValue));
    const QString hexText = runStateHexDigits(rawValue);
    return english
        ? QStringLiteral("Keep Device Value (Unknown: %1 / 0x%2)").arg(decimalText, hexText)
        : QStringLiteral("保持设备原值（未识别：%1 / 0x%2）").arg(decimalText, hexText);
}

QString hexText(quint32 value, int width)
{
    return QStringLiteral("0x") +
           QString::number(value, 16).rightJustified(width, QLatin1Char('0')).toUpper();
}

QString decimalHexText(quint32 value, int width)
{
    return QStringLiteral("%1 / %2").arg(value).arg(hexText(value, width));
}

bool channelMetadataKnown(const Ai8TemperatureControllerProtocol::LiveData& data, int index)
{
    // Partial FPGA scans mark each fresh channel with a concrete control state.
    return data.detailedChannel == index + 1 || data.controlStatesValid ||
           data.controlStates[static_cast<size_t>(index)] !=
               Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
}

bool channelInputError(const Ai8TemperatureControllerProtocol::LiveData& data, int index)
{
    if (data.detailedChannel == index + 1)
        return (data.alarmRaw & 1) != 0;
    return (data.alarmStatusValid || channelMetadataKnown(data, index)) &&
           (Ai8TemperatureControllerProtocol::decodeChannelAlarmStatus(
                data.alarmStatusRegisters[static_cast<size_t>(index / 2)], index + 1) & 1) != 0;
}

bool instrumentSystemFault(const Ai8TemperatureControllerProtocol::LiveData& data)
{
    return data.mainStatusValid && (data.mainStatusRaw & 0x100) != 0;
}

QString channelStatusText(Ai8TemperatureControllerProtocol::ChannelControlState state, int alarms,
                          bool systemFault, bool english)
{
    using Ai8TemperatureControllerProtocol::ChannelControlState;
    QString stateText;
    if (systemFault) stateText = english ? QStringLiteral("System fault") : QStringLiteral("系统故障");
    else if (alarms & 1)
        stateText = english ? QStringLiteral("Input error") : QStringLiteral("输入错误");
    else if (alarms != 0) stateText = english ? QStringLiteral("Alarm") : QStringLiteral("告警");
    else switch (state)
    {
    case ChannelControlState::ApidOutput: stateText = english ? QStringLiteral("APID control") : QStringLiteral("APID调节"); break;
    case ChannelControlState::AutoTuning: stateText = english ? QStringLiteral("Auto tuning") : QStringLiteral("自整定"); break;
    case ChannelControlState::Stopped: stateText = english ? QStringLiteral("Output stopped") : QStringLiteral("停止输出"); break;
    default: stateText = QStringLiteral("—"); break;
    }
    return stateText;
}

QString instrumentStatusText(const Ai8TemperatureControllerProtocol::LiveData& data, bool english)
{
    if (!data.mainStatusValid)
        return QString();
    QStringList conditions;
    if (instrumentSystemFault(data))
        conditions << (english ? QStringLiteral("instrument system fault") : QStringLiteral("仪表系统故障"));
    if ((data.mainStatusRaw & 0x200) != 0)
        conditions << (english ? QStringLiteral("global alarm; it does not identify a channel input fault")
                               : QStringLiteral("全局报警；不等同于本通道输入错误"));
    if (conditions.isEmpty())
        conditions << (english ? QStringLiteral("no system fault or global alarm")
                               : QStringLiteral("无系统故障或全局报警"));
    return (english ? QStringLiteral("Instrument status %1: %2") : QStringLiteral("主机状态 %1：%2"))
        .arg(hexText(data.mainStatusRaw, 4), conditions.join(QStringLiteral("；")));
}

QString temperatureText(double value)
{
    return QString::number(value, 'f', 1) + QStringLiteral(" °C");
}

QSpinBox *createSpinBox(QWidget *parent,
                        const QString& objectName,
                        int minimum,
                        int maximum,
                        int value)
{
    auto *spin = new QSpinBox(parent);
    spin->setObjectName(objectName);
    spin->setRange(minimum, maximum);
    spin->setValue(value);
    spin->setMinimumWidth(kEditorMinimumWidth);
    return spin;
}

QDoubleSpinBox *createDoubleSpinBox(QWidget *parent,
                                    const QString& objectName,
                                    double minimum,
                                    double maximum,
                                    double value,
                                    int decimals,
                                    const QString& suffix = QString())
{
    auto *spin = new QDoubleSpinBox(parent);
    spin->setObjectName(objectName);
    spin->setRange(minimum, maximum);
    spin->setValue(value);
    spin->setDecimals(decimals);
    spin->setMinimumWidth(kEditorMinimumWidth);
    spin->setSuffix(suffix);
    return spin;
}

QLineEdit *createReadOnlyLineEdit(QWidget *parent,
                                  const QString& objectName,
                                  const QString& value = QStringLiteral("---"))
{
    auto *edit = new QLineEdit(value, parent);
    edit->setObjectName(objectName);
    edit->setReadOnly(true);
    edit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    edit->setMinimumWidth(kEditorMinimumWidth);
    return edit;
}

void addFieldsToPage(QGridLayout *layout,
                     const QList<QWidget *>& fields,
                     int columnCount = kPageColumnCount)
{
    columnCount = std::max(1, columnCount);
    for (qsizetype index = 0; index < fields.size(); ++index)
    {
        const int row = static_cast<int>(index) / columnCount;
        const int column = static_cast<int>(index) % columnCount;
        layout->addWidget(fields.at(index), row, column);
    }
    for (int column = 0; column < columnCount; ++column)
    {
        layout->setColumnStretch(column, 1);
    }
}

void applyCompactCommonEditorWidth(QGridLayout *layout)
{
    if (!layout)
    {
        return;
    }
    for (int index = 0; index < layout->count(); ++index)
    {
        if (auto *item = layout->itemAt(index))
        {
            if (auto *field = dynamic_cast<Ai8ParameterFieldFrame *>(item->widget()))
            {
                field->setCompactCommonWidthEnabled(true);
                layout->setAlignment(field, Qt::AlignLeft | Qt::AlignTop);
            }
        }
    }
}

} // namespace

Ai8TemperatureControllerPanel::Ai8TemperatureControllerPanel(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
}

void Ai8TemperatureControllerPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::StyleChange)
    {
        for (const auto& binding : detail_section_bindings_)
            updateDetailIcon(binding.toggle, binding.toggle->isChecked());
        if (plot_view_button_)
            updateTemperaturePlotViewButton(plot_view_button_, plot_view_button_->toolTip());
    }
}

void Ai8TemperatureControllerPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    refreshPlotLayout();
}

void Ai8TemperatureControllerPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    refreshPlotLayout();
}

void Ai8TemperatureControllerPanel::setupUi()
{
    setObjectName(QStringLiteral("ai8TemperatureControllerPanel"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setSizeConstraint(QLayout::SetMinimumSize);
    rootLayout->setContentsMargins(10, 10, 10, 10);
    rootLayout->setSpacing(8);
    // Keep rows anchored while detail collapse precedes the parent's resize.
    rootLayout->setAlignment(Qt::AlignTop);

    auto *navigationBar = new QFrame(this);
    navigationBar->setObjectName(QStringLiteral("ai8NavigationBar"));
    navigationBar->setFrameShape(QFrame::NoFrame);
    navigationBar->setAttribute(Qt::WA_StyledBackground, true);
    navigationBar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *navigationLayout = new QHBoxLayout(navigationBar);

    page_button_group_ = new QButtonGroup(this);
    page_button_group_->setExclusive(true);
    const QList<QPair<QString, QString>> pageTexts = {
        {QStringLiteral("通道参数"), QStringLiteral("Channel")},
        {QStringLiteral("输入参数组"), QStringLiteral("Input Group")},
        {QStringLiteral("输出参数组"), QStringLiteral("Output Group")},
        {QStringLiteral("全局参数"), QStringLiteral("Global")},
    };
    for (int index = 0; index < pageTexts.size(); ++index)
    {
        auto *button = new VaporView::Ground::Widgets::NavigationButton(navigationBar);
        button->setObjectName(QStringLiteral("ai8PageSelectorButton%1").arg(index + 1));
        button->setProperty("ai8PageSelector", true);
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::TabFocus);
        button->setText(pageTexts.at(index).first);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        page_button_group_->addButton(button, index);
        navigationLayout->addWidget(button);
        button_bindings_.append({button, pageTexts.at(index).first, pageTexts.at(index).second});
    }
    new VaporView::Ground::Widgets::NavigationThumb(navigationBar);
    connect(page_button_group_, &QButtonGroup::idClicked, this, [this](int index) {
        selectPage(index);
    });

    auto *topControlsRow = new QWidget(this);
    topControlsRow->setObjectName(QStringLiteral("ai8TopControlsRow"));
    topControlsRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *topControlsLayout = new QHBoxLayout(topControlsRow);
    topControlsLayout->setContentsMargins(0, 0, 0, 0);
    topControlsLayout->setSpacing(8);
    topControlsLayout->addWidget(navigationBar);
    topControlsLayout->addStretch(1);

    auto *statusRow = new QWidget(topControlsRow);
    statusRow->setObjectName(QStringLiteral("ai8ProtocolStatusRow"));
    statusRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *statusLayout = new QHBoxLayout(statusRow);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    statusLayout->setSpacing(8);

    auto *spRow = new QWidget(statusRow);
    spRow->setObjectName("ai8FpgaSetpointRow");
    auto *spLayout = new QHBoxLayout(spRow);
    spLayout->setContentsMargins(0, 0, 0, 0);
    sp_status_ = new QLabel(spRow);
    sp_status_->setObjectName("ai8FpgaSetpointStatus");
    sp_status_->setWordWrap(true);
    spLayout->addWidget(sp_status_, 1);
    statusLayout->addWidget(spRow);

    auto *readButton = new QPushButton(statusRow);
    read_button_ = readButton;
    readButton->setObjectName(QStringLiteral("ai8ReadParametersButton"));
    readButton->setEnabled(false);
    readButton->setFocusPolicy(Qt::TabFocus);
    readButton->setMinimumWidth(112);
    button_bindings_.append({readButton,
                             QStringLiteral("读取当前页"),
                             QStringLiteral("Read Page")});
    statusLayout->addWidget(readButton);
    auto *calibrate = new QPushButton(statusRow);
    calibration_button_ = calibrate;
    calibrate->setObjectName("ai8CalibrationAssistantButton");
    button_bindings_.append({calibrate, QStringLiteral("单点校准"), QStringLiteral("1-Point Cal")});
    statusLayout->addWidget(calibrate);
    connect(calibrate, &QPushButton::clicked, this, &Ai8TemperatureControllerPanel::openCalibrationAssistant);
    channel_read_debounce_timer_ = new QTimer(this);
    channel_read_debounce_timer_->setSingleShot(true);
    channel_read_debounce_timer_->setTimerType(Qt::PreciseTimer);
    channel_read_debounce_timer_->setInterval(1000);
    connect(channel_read_debounce_timer_, &QTimer::timeout, this, [this] {
        if (page_stack_->currentIndex() != 0 || !backend_connected_ || !page_commands_enabled_ ||
            !pending_writes_.isEmpty()) return;
        fpga_page_read_requested_ = fpga_relay_;
        emit readPageRequested();
    });
    connect(readButton, &QPushButton::clicked, this, [this] {
        channel_read_debounce_timer_->stop();
        fpga_page_read_requested_ = fpga_relay_;
        emit readPageRequested();
    });

    plot_view_button_ = VaporView::Ground::Widgets::createTemperaturePlotViewButton(statusRow);
    plot_view_button_->setObjectName(QStringLiteral("ai8PlotViewToggle"));
    statusLayout->addWidget(plot_view_button_);
    connect(plot_view_button_, &QToolButton::toggled, this, [this] { updatePlotView(); });

    topControlsLayout->addWidget(statusRow);
    rootLayout->addWidget(topControlsRow);

    detail_stack_ = new QStackedWidget(this);
    detail_stack_->setObjectName(QStringLiteral("ai8DetailParametersStack"));
    detail_stack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *mainContentCard = new QFrame(this);
    mainContentCard->setObjectName(QStringLiteral("ai8MainContentCard"));
    mainContentCard->setProperty("ai8MainContentCard", true);
    mainContentCard->setFrameShape(QFrame::NoFrame);
    mainContentCard->setAttribute(Qt::WA_StyledBackground, true);
    mainContentCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *mainContentLayout = new QHBoxLayout(mainContentCard);
    mainContentLayout->setSizeConstraint(QLayout::SetMinimumSize);
    mainContentLayout->setContentsMargins(kAi8CommonControlGap, 12, kAi8CommonControlGap, 12);
    mainContentLayout->setSpacing(kAi8CommonControlGap);

    page_stack_ = new QStackedWidget(mainContentCard);
    page_stack_->setObjectName(QStringLiteral("ai8ParameterStack"));
    page_stack_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    page_stack_->addWidget(createChannelPage());
    page_stack_->addWidget(createInputPage());
    page_stack_->addWidget(createOutputPage());
    page_stack_->addWidget(createGlobalPage());
    const auto selectionChanged = [this] {
        fpga_page_read_requested_ = false;
        refreshPageCommandControls();
    };
    connect(page_stack_, &QStackedWidget::currentChanged, this, [this, selectionChanged] {
        channel_read_debounce_timer_->stop();
        selectionChanged();
    });
    for (const char *name : {"ai8InputGroupSpin", "ai8OutputGroupSpin"}) {
        connect(findChild<QSpinBox *>(QString::fromLatin1(name)),
                qOverload<int>(&QSpinBox::valueChanged), this, selectionChanged);
    }
    mainContentLayout->addWidget(page_stack_, 0, Qt::AlignTop);

    plot_view_stack_ = new QStackedWidget(mainContentCard);
    plot_view_stack_->setObjectName("ai8PlotViewStack");
    plot_view_stack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    temperature_plot_ = new ::TemperatureTrendPlotWidget(plot_view_stack_);
    temperature_plot_->setObjectName(QStringLiteral("ai8TemperatureTrendPlot"));
    temperature_plot_->setProperty("ai8TemperaturePlot", true);
    temperature_plot_->setCompactMode(true);
    temperature_plot_->setTimeAxisEnabled(true);
    plot_view_stack_->setFixedHeight(
        std::max(kAi8TemperaturePlotMinimumHeight,
                 page_stack_->sizeHint().height() - kAi8TemperaturePlotBottomTrim));
    temperature_plot_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    temperature_plot_->setFixedHeight(plot_view_stack_->height());
    plot_view_stack_->addWidget(temperature_plot_);
    mainContentLayout->addWidget(plot_view_stack_, 1, Qt::AlignTop);
    multi_plot_view_ = new QWidget(mainContentCard);
    multi_plot_view_->setObjectName("ai8MultiChannelPlots");
    auto *plots = new QGridLayout(multi_plot_view_);
    plots->setContentsMargins(0, 0, 0, 0);
    plots->setHorizontalSpacing(2);
    plots->setVerticalSpacing(4);
    for (int i = 0; i < kAi8DisplayChannels; ++i) {
        auto *cell = new QWidget(multi_plot_view_);
        auto *cellLayout = new QVBoxLayout(cell);
        cellLayout->setContentsMargins(0, 0, 0, 0);
        cellLayout->setSpacing(0);
        auto *plot = new TemperatureTrendPlotWidget(cell);
        plot->setObjectName(QStringLiteral("ai8ChannelPlot%1").arg(i + 1));
        plot->setCompactMode(true);
        plot->setTimeAxisEnabled(true);
        plot->setChannelIndex(i);
        plot->setProperty("channelBadge", i + 1);
        plot->setProperty("compactTimeTicks", true);
        plot->setMinimumSize(0, 0);
        plot->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        channel_plots_[i] = plot;
        cellLayout->addWidget(plot);
        plots->addWidget(cell, i / kAi8ColumnCount, i % kAi8ColumnCount);
        plots->setColumnStretch(i % kAi8ColumnCount, 1);
        plots->setRowStretch(i / kAi8ColumnCount, 1);
    }
    plot_view_stack_->addWidget(multi_plot_view_);
    rootLayout->addWidget(mainContentCard);
    rootLayout->addWidget(detail_stack_);

    setEnglish(false);
    selectPage(0);
    setupAutoApply();
}

QWidget *Ai8TemperatureControllerPanel::createDetailSection(const QString& objectName,
                                                            const QString& chinese,
                                                            const QString& english,
                                                            const QList<QWidget *>& fields,
                                                            QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("ai8DetailParametersCard"));
    card->setProperty("ai8DetailCard", true);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *layout = new QVBoxLayout(card);
    layout->setSizeConstraint(QLayout::SetMinimumSize);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toggle = new QToolButton(card);
    toggle->setObjectName(objectName + QStringLiteral("Toggle"));
    toggle->setProperty("ai8DetailToggle", true);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::NoArrow);
    toggle->setIconSize(QSize(16, 16));
    updateDetailIcon(toggle, false);
    toggle->setCheckable(true);
    toggle->setChecked(false);
    toggle->setCursor(Qt::PointingHandCursor);
    toggle->setFocusPolicy(Qt::TabFocus);
    toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    toggle->setText(chinese);
    toggle->setAccessibleName(chinese);
    button_bindings_.append({toggle, chinese, english});
    layout->addWidget(toggle);

    auto *content = new QWidget(card);
    content->setObjectName(objectName + QStringLiteral("Content"));
    content->setProperty("ai8DetailContent", true);
    content->setAttribute(Qt::WA_StyledBackground, true);
    content->setVisible(false);
    auto *contentLayout = new QGridLayout(content);
    contentLayout->setContentsMargins(kAi8CommonControlGap, 8, kAi8CommonControlGap, 8);
    contentLayout->setHorizontalSpacing(kAi8CommonControlGap);
    contentLayout->setVerticalSpacing(8);
    addFieldsToPage(contentLayout, fields, kDetailPageColumnCount);
    applyCompactCommonEditorWidth(contentLayout);
    layout->addWidget(content);

    detail_section_bindings_.append({toggle, content});
    connect(toggle, &QToolButton::toggled, this,
            [this](bool checked) { setDetailSectionsExpanded(checked); });
    return card;
}

QWidget *Ai8TemperatureControllerPanel::createChannelPage()
{
    auto *page = new QWidget(page_stack_);
    page->setObjectName(QStringLiteral("ai8ChannelParametersPage"));
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(8);
    auto *commonLayout = new QGridLayout;
    commonLayout->setObjectName(QStringLiteral("ai8ChannelCommonParametersLayout"));
    commonLayout->setContentsMargins(0, 0, 0, 0);
    commonLayout->setHorizontalSpacing(kAi8CommonControlGap);
    commonLayout->setVerticalSpacing(8);

    auto *channelSpin = createSpinBox(page, QStringLiteral("ai8ChannelSpin"), 1, kAi8DisplayChannels, 1);
    channelSpin->setWrapping(true);
    connect(channelSpin, qOverload<int>(&QSpinBox::valueChanged), this,
            [this]() {
                fpga_page_read_requested_ = false;
                if (backend_connected_ && page_stack_->currentIndex() == 0)
                    channel_read_debounce_timer_->start();
                refreshPageCommandControls();
                updateMeasuredValue();
                updateAlarmStatusDisplay();
                if(auto *sv=findChild<QLineEdit*>(QStringLiteral("ai8DisplayedSetpointEdit"));sv && latest_live_data_.detailedChannel)
                    sv->setText(latest_live_data_.detailedChannel==findChild<QSpinBox*>(QStringLiteral("ai8ChannelSpin"))->value()
                        ?QString::number(latest_live_data_.displayedSetpointC,'f',1)+QStringLiteral(" °C"):QStringLiteral("---"));
                updateTemperaturePlot();
                emit outputStatusChanged();
            });
    auto *setpointSpin = createDoubleSpinBox(page,
                                              QStringLiteral("ai8SetpointSpin"),
                                              -999.0,
                                              3200.0,
                                              0.0,
                                              1,
                                              QStringLiteral(" °C"));
    connect(setpointSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this, setpointSpin]() {
                if (fpga_relay_) {
                    const int i = findChild<QSpinBox*>("ai8ChannelSpin")->value() - 1;
                    sp_dirty_[i] = true;
                    sp_confirmed_[i] = false;
                    sp_draft_[i] = setpointSpin->value();
                    sp_status_->clear();
                }
                updateTemperaturePlot();
            });
    auto *pvEdit = new QLineEdit(QStringLiteral("---"), page);
    pvEdit->setObjectName(QStringLiteral("ai8MeasuredTemperatureEdit"));
    pvEdit->setReadOnly(true);
    pvEdit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    pvEdit->setMinimumWidth(kEditorMinimumWidth);
    auto *pSpin = createDoubleSpinBox(page,
                                      QStringLiteral("ai8ProportionalBandSpin"),
                                      0.0,
                                      3200.0,
                                      0.0,
                                      1);
    auto *iSpin = createDoubleSpinBox(page,
                                     QStringLiteral("ai8IntegralTimeSpin"),
                                     0.0,
                                     3200.0,
                                     0.0,
                                     1,
                                     QStringLiteral(" s"));
    auto *dSpin = createDoubleSpinBox(page,
                                     QStringLiteral("ai8DerivativeTimeSpin"),
                                     -327.6,
                                     327.6,
                                     0.0,
                                     2,
                                     QStringLiteral(" s"));
    QComboBox *modeCombo = createFixedChoiceCombo(page);
    modeCombo->setObjectName(QStringLiteral("ai8WorkModeCombo"));
    addComboItem(modeCombo, QStringLiteral("APID 调节"), QStringLiteral("APID Control"), 0);
    addComboItem(modeCombo, QStringLiteral("自整定"), QStringLiteral("Auto Tune"), 1);
    addComboItem(modeCombo, QStringLiteral("位式控制"), QStringLiteral("ON/OFF Control"), 2);
    addComboItem(modeCombo, QStringLiteral("手动输出"), QStringLiteral("Manual Output"), 3);
    addComboItem(modeCombo, QStringLiteral("停止控制"), QStringLiteral("Stop"), 4);
    addComboItem(modeCombo, QStringLiteral("PV 变送"), QStringLiteral("PV Transmit"), 5);
    auto *outputSpin = createDoubleSpinBox(page,
                                           QStringLiteral("ai8ManualOutputSpin"),
                                           0.0,
                                           100.0,
                                           0.0,
                                           1,
                                           QStringLiteral(" %"));
    auto *inputGroupEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ChannelInputGroupEdit"));
    auto *offsetEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ChannelMeasurementOffsetEdit"));
    auto *outputGroupSpin = createSpinBox(page, QStringLiteral("ai8ChannelOutputGroupSpin"), 0, 4, 0);
    auto *programSpin = createSpinBox(page, QStringLiteral("ai8ProgramNumberSpin"), 0, 9999, 0);
    auto *highAlarmSpin = createDoubleSpinBox(page,
                                             QStringLiteral("ai8HighAlarmSpin"),
                                             -999.0,
                                             3200.0,
                                             3200.0,
                                             1,
                                             QStringLiteral(" °C"));
    auto *lowAlarmSpin = createDoubleSpinBox(page,
                                            QStringLiteral("ai8LowAlarmSpin"),
                                            -999.0,
                                            3200.0,
                                            -999.0,
                                            1,
                                            QStringLiteral(" °C"));
    auto *displayedSetpointEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8DisplayedSetpointEdit"));
    auto *alarmStatusEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ChannelAlarmStatusEdit"));

    addFieldsToPage(commonLayout,
                    {createParameterField(QStringLiteral("通道"), QStringLiteral("Channel"), channelSpin, page),
                     createParameterField(QStringLiteral("给定值 SP"), QStringLiteral("Setpoint SP"), setpointSpin, page),
                     createParameterField(QStringLiteral("测量值 PV"), QStringLiteral("Measured PV"), pvEdit, page),
                     createParameterField(QStringLiteral("比例带 P"), QStringLiteral("Proportional Band P"), pSpin, page),
                     createParameterField(QStringLiteral("积分时间 I"), QStringLiteral("Integral Time I"), iSpin, page),
                     createParameterField(QStringLiteral("微分时间 d"), QStringLiteral("Derivative Time d"), dSpin, page),
                     createParameterField(QStringLiteral("工作模式 At"), QStringLiteral("Work Mode At"), modeCombo, page),
                     createParameterField(QStringLiteral("手动输出 OP"), QStringLiteral("Manual Output OP"), outputSpin, page)});
    applyCompactCommonEditorWidth(commonLayout);
    pageLayout->addLayout(commonLayout);
    if (detail_stack_)
    {
        detail_stack_->addWidget(createDetailSection(
            QStringLiteral("ai8ChannelDetailParameters"),
            QStringLiteral("详细参数"),
            QStringLiteral("Detailed Parameters"),
            {createParameterField(QStringLiteral("输入组 In"), QStringLiteral("Input Group In"), inputGroupEdit, page),
                     createParameterField(QStringLiteral("测量平移 Sc"), QStringLiteral("Measurement Offset Sc"), offsetEdit, page),
                     createParameterField(QStringLiteral("输出组 On"), QStringLiteral("Output Group On"), outputGroupSpin, page),
                     createParameterField(QStringLiteral("通道配置 Pn"), QStringLiteral("Channel Config Pn"), programSpin, page),
                     createParameterField(QStringLiteral("上限报警 HA"), QStringLiteral("High Alarm HA"), highAlarmSpin, page),
                     createParameterField(QStringLiteral("下限报警 LA"), QStringLiteral("Low Alarm LA"), lowAlarmSpin, page),
                     createParameterField(QStringLiteral("实际给定 SV"), QStringLiteral("Actual Setpoint SV"), displayedSetpointEdit, page),
                      createParameterField(QStringLiteral("报警状态"), QStringLiteral("Alarm Status"), alarmStatusEdit, page)},
            detail_stack_));
    }
    pageLayout->addStretch(1);
    return page;
}

QWidget *Ai8TemperatureControllerPanel::createInputPage()
{
    auto *page = new QWidget(page_stack_);
    page->setObjectName(QStringLiteral("ai8InputParametersPage"));
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(8);
    auto *commonLayout = new QGridLayout;
    commonLayout->setObjectName(QStringLiteral("ai8InputCommonParametersLayout"));
    commonLayout->setContentsMargins(0, 0, 0, 0);
    commonLayout->setHorizontalSpacing(kAi8CommonControlGap);
    commonLayout->setVerticalSpacing(8);

    auto *groupSpin = createSpinBox(page, QStringLiteral("ai8InputGroupSpin"), 1, 4, 1);
    QComboBox *inputSpecCombo = createFixedChoiceCombo(page);
    inputSpecCombo->setObjectName(QStringLiteral("ai8InputSpecCombo"));
    addComboItem(inputSpecCombo, QStringLiteral("K 热电偶"), QStringLiteral("K Thermocouple"), 0);
    addComboItem(inputSpecCombo, QStringLiteral("S 热电偶"), QStringLiteral("S Thermocouple"), 1);
    addComboItem(inputSpecCombo, QStringLiteral("T 热电偶"), QStringLiteral("T Thermocouple"), 3);
    addComboItem(inputSpecCombo, QStringLiteral("J 热电偶"), QStringLiteral("J Thermocouple"), 5);
    addComboItem(inputSpecCombo, QStringLiteral("Pt100"), QStringLiteral("Pt100"), 21);
    addComboItem(inputSpecCombo, QStringLiteral("Pt100 高分辨率"), QStringLiteral("Pt100 High Resolution"), 22);
    addComboItem(inputSpecCombo, QStringLiteral("Pt1000"), QStringLiteral("Pt1000"), 23);
    addComboItem(inputSpecCombo, QStringLiteral("电阻 0–2000 Ω"), QStringLiteral("Resistance 0–2000 Ω"), 24);
    addComboItem(inputSpecCombo, QStringLiteral("4–20 mA"), QStringLiteral("4–20 mA"), 51);
    auto *scaleLowSpin = createDoubleSpinBox(page, QStringLiteral("ai8ScaleLowSpin"), -999.0, 3200.0, 0.0, 1);
    auto *scaleHighSpin = createDoubleSpinBox(page, QStringLiteral("ai8ScaleHighSpin"), -999.0, 3200.0, 100.0, 1);
    auto *filterSpin = createSpinBox(page, QStringLiteral("ai8FilterSpin"), 0, 999, 0);
    auto *channelInputSpin = createSpinBox(page, QStringLiteral("ai8ChannelInputConfigSpin"), 0, 4, 1);
    auto *offsetSpin = createDoubleSpinBox(page, QStringLiteral("ai8MeasurementOffsetSpin"), -999.0, 3200.0, 0.0, 1);
    auto *correctionEntrySpin = createSpinBox(page, QStringLiteral("ai8CorrectionEntrySpin"), 0, 999, 0);

    addFieldsToPage(commonLayout,
                    {createParameterField(QStringLiteral("输入参数组"), QStringLiteral("Input Group"), groupSpin, page),
                     createParameterField(QStringLiteral("输入规格 InP"), QStringLiteral("Input Type InP"), inputSpecCombo, page),
                     createParameterField(QStringLiteral("定标下限 ScL"), QStringLiteral("Scale Low ScL"), scaleLowSpin, page),
                     createParameterField(QStringLiteral("定标上限 ScH"), QStringLiteral("Scale High ScH"), scaleHighSpin, page),
                     createParameterField(QStringLiteral("数字滤波 FIL"), QStringLiteral("Digital Filter FIL"), filterSpin, page),
                     createParameterField(QStringLiteral("通道输入组 In"), QStringLiteral("Channel Input Group In"), channelInputSpin, page),
                     createParameterField(QStringLiteral("测量平移 Sc"), QStringLiteral("Measurement Offset Sc"), offsetSpin, page),
                     createParameterField(QStringLiteral("校正表入口"), QStringLiteral("Correction Entry"), correctionEntrySpin, page)});
    applyCompactCommonEditorWidth(commonLayout);
    pageLayout->addLayout(commonLayout);
    if (detail_stack_)
    {
        auto *emptyDetailPage = new QWidget(detail_stack_);
        emptyDetailPage->setObjectName(QStringLiteral("ai8InputDetailParametersPage"));
        detail_stack_->addWidget(emptyDetailPage);
    }
    pageLayout->addStretch(1);
    return page;
}

QWidget *Ai8TemperatureControllerPanel::createOutputPage()
{
    auto *page = new QWidget(page_stack_);
    page->setObjectName(QStringLiteral("ai8OutputParametersPage"));
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(8);
    auto *commonLayout = new QGridLayout;
    commonLayout->setObjectName(QStringLiteral("ai8OutputCommonParametersLayout"));
    commonLayout->setContentsMargins(0, 0, 0, 0);
    commonLayout->setHorizontalSpacing(kAi8CommonControlGap);
    commonLayout->setVerticalSpacing(8);

    auto *groupSpin = createSpinBox(page, QStringLiteral("ai8OutputGroupSpin"), 1, 4, 1);
    QComboBox *actionCombo = createFixedChoiceCombo(page);
    actionCombo->setObjectName(QStringLiteral("ai8ControlActionCombo"));
    addComboItem(actionCombo, QStringLiteral("加热（反作用）"), QStringLiteral("Heating (Reverse)"), 0);
    addComboItem(actionCombo, QStringLiteral("制冷（正作用）"), QStringLiteral("Cooling (Direct)"), 1);
    auto *deviationHighSpin = createDoubleSpinBox(page,
                                                  QStringLiteral("ai8DeviationHighAlarmSpin"),
                                                  -999.0,
                                                  3200.0,
                                                  3200.0,
                                                  1);
    auto *deviationLowSpin = createDoubleSpinBox(page,
                                                 QStringLiteral("ai8DeviationLowAlarmSpin"),
                                                 -999.0,
                                                 3200.0,
                                                 -999.0,
                                                 1);
    auto *hysteresisSpin = createDoubleSpinBox(page, QStringLiteral("ai8HysteresisSpin"), -999.0, 3200.0, 0.0, 1);
    auto *outputLowSpin = createSpinBox(page, QStringLiteral("ai8OutputLowSpin"), 0, 100, 0);
    outputLowSpin->setSuffix(QStringLiteral(" %"));
    auto *outputHighSpin = createSpinBox(page, QStringLiteral("ai8OutputHighSpin"), 0, 105, 100);
    outputHighSpin->setSuffix(QStringLiteral(" %"));
    auto *outputHighThresholdSpin = createDoubleSpinBox(page,
                                                        QStringLiteral("ai8OutputHighThresholdSpin"),
                                                        -999.0,
                                                        3200.0,
                                                        3200.0,
                                                        1);
    auto *riseSlopeSpin = createDoubleSpinBox(page, QStringLiteral("ai8RiseSlopeSpin"), 0.0, 3200.0, 0.0, 1);
    auto *fallSlopeSpin = createDoubleSpinBox(page, QStringLiteral("ai8FallSlopeSpin"), 0.0, 3200.0, 0.0, 1);
    auto *setpointLowLimitSpin = createDoubleSpinBox(page,
                                                     QStringLiteral("ai8SetpointLowLimitSpin"),
                                                     -999.0,
                                                     3200.0,
                                                     -999.0,
                                                     1);
    auto *setpointHighLimitSpin = createDoubleSpinBox(page,
                                                      QStringLiteral("ai8SetpointHighLimitSpin"),
                                                      -999.0,
                                                      3200.0,
                                                      3200.0,
                                                      1);
    auto *alarmResetSpin = createSpinBox(page, QStringLiteral("ai8AlarmResetSpin"), 0, 31, 0);

    addFieldsToPage(commonLayout,
                    {createParameterField(QStringLiteral("输出参数组"), QStringLiteral("Output Group"), groupSpin, page),
                     createParameterField(QStringLiteral("控制方向 Act"), QStringLiteral("Control Action Act"), actionCombo, page),
                     createParameterField(QStringLiteral("正偏差报警 dHA"), QStringLiteral("Deviation High dHA"), deviationHighSpin, page),
                     createParameterField(QStringLiteral("负偏差报警 dLA"), QStringLiteral("Deviation Low dLA"), deviationLowSpin, page),
                     createParameterField(QStringLiteral("控制回差 HYS"), QStringLiteral("Hysteresis HYS"), hysteresisSpin, page),
                     createParameterField(QStringLiteral("输出下限 OPL"), QStringLiteral("Output Low OPL"), outputLowSpin, page),
                     createParameterField(QStringLiteral("输出上限 OPH"), QStringLiteral("Output High OPH"), outputHighSpin, page),
                     createParameterField(QStringLiteral("超温输出 OHE"), QStringLiteral("Overheat Output OHE"), outputHighThresholdSpin, page)});
    applyCompactCommonEditorWidth(commonLayout);
    pageLayout->addLayout(commonLayout);
    if (detail_stack_)
    {
        detail_stack_->addWidget(createDetailSection(
            QStringLiteral("ai8OutputDetailParameters"),
            QStringLiteral("详细参数"),
            QStringLiteral("Detailed Parameters"),
            {createParameterField(QStringLiteral("升温斜率 Srh"), QStringLiteral("Rise Slope Srh"), riseSlopeSpin, page),
                      createParameterField(QStringLiteral("降温斜率 SrL"), QStringLiteral("Fall Slope SrL"), fallSlopeSpin, page),
                     createParameterField(QStringLiteral("给定下限 SPL"), QStringLiteral("Setpoint Low SPL"), setpointLowLimitSpin, page),
                     createParameterField(QStringLiteral("给定上限 SPH"), QStringLiteral("Setpoint High SPH"), setpointHighLimitSpin, page),
                     createParameterField(QStringLiteral("报警锁定掩码 AAF"), QStringLiteral("Alarm Latch Mask AAF"), alarmResetSpin, page)},
            detail_stack_));
    }
    pageLayout->addStretch(1);
    return page;
}

QWidget *Ai8TemperatureControllerPanel::createGlobalPage()
{
    auto *page = new QWidget(page_stack_);
    page->setObjectName(QStringLiteral("ai8GlobalParametersPage"));
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(8);
    auto *commonLayout = new QGridLayout;
    commonLayout->setObjectName(QStringLiteral("ai8GlobalCommonParametersLayout"));
    commonLayout->setContentsMargins(0, 0, 0, 0);
    commonLayout->setHorizontalSpacing(kAi8CommonControlGap);
    commonLayout->setVerticalSpacing(8);

    auto *addressSpin = createSpinBox(page, QStringLiteral("ai8DeviceAddressSpin"), 1, 88, 1);
    QComboBox *baudCombo = createFixedChoiceCombo(page);
    baudCombo->setObjectName(QStringLiteral("ai8BaudCombo"));
    for (int baudRate : Ai8TemperatureControllerProtocol::kSupportedBaudRates)
    {
        baudCombo->addItem(QString::number(baudRate), baudRate);
    }
    baudCombo->setCurrentIndex(2);
    auto *controlChannelsSpin = createSpinBox(page, QStringLiteral("ai8ControlChannelCountSpin"), 1, 8, 8);
    auto *controlCycleSpin = createDoubleSpinBox(page,
                                                 QStringLiteral("ai8ControlCycleSpin"),
                                                 0.0,
                                                 50.0,
                                                 0.0,
                                                 1,
                                                 QStringLiteral(" s"));
    QComboBox *runCombo = createFixedChoiceCombo(page);
    run_state_combo_ = runCombo;
    runCombo->setObjectName(QStringLiteral("ai8RunModeCombo"));
    connect(runCombo, QOverload<int>::of(&QComboBox::activated), this,
            [this](int index) {
                if (!run_state_combo_ || index < 0 || index >= run_state_combo_->count())
                {
                    return;
                }
                bool ok = false;
                const uint rawValue = run_state_combo_->itemData(index).toUInt(&ok);
                if (!ok || rawValue > std::numeric_limits<quint16>::max() ||
                    !Ai8TemperatureControllerProtocol::isDocumentedRunState(
                        static_cast<quint16>(rawValue)))
                {
                    run_state_write_requested_ = false;
                    run_state_write_value_ = 0;
                    return;
                }
                run_state_write_requested_ = true;
                run_state_write_value_ = static_cast<quint16>(rawValue);
            });
    addComboItem(runCombo, QStringLiteral("自动运行"), QStringLiteral("Auto Run"), 0);
    addComboItem(runCombo, QStringLiteral("上电后停止"), QStringLiteral("Stop After Power Cycle"), 15);
    addComboItem(runCombo, QStringLiteral("全部停止"), QStringLiteral("Stop All"), 9655);
    QComboBox *lockCombo = createFixedChoiceCombo(page);
    lockCombo->setObjectName(QStringLiteral("ai8ParameterLockCombo"));
    addComboItem(lockCombo, QStringLiteral("允许写入"), QStringLiteral("Writable"), 0);
    addComboItem(lockCombo, QStringLiteral("锁定组参数"), QStringLiteral("Lock Group Parameters"), 32);
    auto *sampleModeSpin = createSpinBox(page, QStringLiteral("ai8SampleModeSpin"), 0, 3, 0);
    auto *decimalPointSpin = createSpinBox(page, QStringLiteral("ai8DecimalPointSpin"), 0, 3, 1);
    auto *localInputEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8LocalInputChannelCountEdit"));
    auto *expansionInputEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ExpansionInputChannelCountEdit"));
    auto *commonAlarmEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8CommonAlarmOutputEdit"));
    auto *independentAlarmChannelsEdit =
        createReadOnlyLineEdit(page, QStringLiteral("ai8IndependentAlarmChannelCountEdit"));
    auto *independentAlarmMaskEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8IndependentAlarmMaskEdit"));
    auto *alarmFunctionAEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8AlarmFunctionAEdit"));
    auto *alarmFunctionBEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8AlarmFunctionBEdit"));
    auto *parityFlagsEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ParityFlagsEdit"));
    auto *alarmPolarityEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8AlarmPolarityEdit"));
    auto *extraHysteresisEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ExtraHysteresisEdit"));
    auto *mainStatusEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8MainStatusEdit"));
    auto *modelFeatureEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8ModelFeatureEdit"));
    auto *serialNumberEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8SerialNumberEdit"));
    auto *outputStartChannelEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8OutputStartChannelEdit"));
    auto *highResolutionFilterEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8HighResolutionFilterEdit"));
    auto *aif1Edit = createReadOnlyLineEdit(page, QStringLiteral("ai8Aif1Edit"));
    auto *aif2Edit = createReadOnlyLineEdit(page, QStringLiteral("ai8Aif2Edit"));
    auto *p1faAif3Edit = createReadOnlyLineEdit(page, QStringLiteral("ai8P1faAif3Edit"));
    auto *difaEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8DifaEdit"));
    auto *spsrEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8SpsrEdit"));
    auto *atFunctionEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8AtFunctionEdit"));
    auto *aiflP1prEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8AiflP1prEdit"));
    auto *p1tiOpsnEdit = createReadOnlyLineEdit(page, QStringLiteral("ai8P1tiOpsnEdit"));

    addFieldsToPage(commonLayout,
                    {createParameterField(QStringLiteral("通讯地址 Addr"), QStringLiteral("Address Addr"), addressSpin, page),
                     createParameterField(QStringLiteral("波特率 bAud"), QStringLiteral("Baud Rate bAud"), baudCombo, page),
                     createParameterField(QStringLiteral("本机输入 Adn"), QStringLiteral("Local Inputs Adn"), localInputEdit, page),
                     createParameterField(QStringLiteral("扩展输入 ACH"), QStringLiteral("Expansion Inputs ACH"), expansionInputEdit, page),
                     createParameterField(QStringLiteral("控制回路数 Ctn"), QStringLiteral("Control Channels Ctn"), controlChannelsSpin, page),
                     createParameterField(QStringLiteral("控制周期 CtI"), QStringLiteral("Control Cycle CtI"), controlCycleSpin, page),
                     createParameterField(QStringLiteral("运行状态 Srun"), QStringLiteral("Run State Srun"), runCombo, page),
                     createParameterField(QStringLiteral("参数锁 Loc"), QStringLiteral("Parameter Lock Loc"), lockCombo, page)});
    applyCompactCommonEditorWidth(commonLayout);
    pageLayout->addLayout(commonLayout);
    if (detail_stack_)
    {
        detail_stack_->addWidget(createDetailSection(
            QStringLiteral("ai8GlobalDetailParameters"),
            QStringLiteral("详细参数"),
            QStringLiteral("Detailed Parameters"),
            {createParameterField(QStringLiteral("公共报警 ALAL"), QStringLiteral("Common Alarm ALAL"), commonAlarmEdit, page),
                     createParameterField(QStringLiteral("独立报警通道 ALCH"), QStringLiteral("Alarm Channels ALCH"), independentAlarmChannelsEdit, page),
                     createParameterField(QStringLiteral("独立报警掩码 ALbt"), QStringLiteral("Alarm Mask ALbt"), independentAlarmMaskEdit, page),
                     createParameterField(QStringLiteral("报警功能 AFA"), QStringLiteral("Alarm Function AFA"), alarmFunctionAEdit, page),
                     createParameterField(QStringLiteral("功能参数 AFB"), QStringLiteral("Function Flags AFB"), alarmFunctionBEdit, page),
                     createParameterField(QStringLiteral("校验位 AFC"), QStringLiteral("Parity Flags AFC"), parityFlagsEdit, page),
                     createParameterField(QStringLiteral("报警极性 Nonc"), QStringLiteral("Alarm Polarity Nonc"), alarmPolarityEdit, page),
                     createParameterField(QStringLiteral("采样模式 EAF"), QStringLiteral("Sample Mode EAF"), sampleModeSpin, page),
                      createParameterField(QStringLiteral("额外回差 EHYS"), QStringLiteral("Extra Hysteresis EHYS"), extraHysteresisEdit, page),
                     createParameterField(QStringLiteral("显示小数点 dPt"), QStringLiteral("Display Decimal dPt"), decimalPointSpin, page),
                     createParameterField(QStringLiteral("主状态"), QStringLiteral("Main Status"), mainStatusEdit, page),
                     createParameterField(QStringLiteral("型号特征"), QStringLiteral("Model Feature"), modelFeatureEdit, page),
                     createParameterField(QStringLiteral("机号"), QStringLiteral("Serial Number"), serialNumberEdit, page),
                     createParameterField(QStringLiteral("输出始通道 OPCH"), QStringLiteral("Output Start OPCH"), outputStartChannelEdit, page),
                     createParameterField(QStringLiteral("高分辨率滤波 FL32"), QStringLiteral("High-Res Filter FL32"), highResolutionFilterEdit, page),
                     createParameterField(QStringLiteral("升温与超调 AIF1"), QStringLiteral("Ramp/Overshoot AIF1"), aif1Edit, page),
                     createParameterField(QStringLiteral("升温与超调 AIF2"), QStringLiteral("Ramp/Overshoot AIF2"), aif2Edit, page),
                     createParameterField(QStringLiteral("P1FA/AIF3"), QStringLiteral("P1FA/AIF3"), p1faAif3Edit, page),
                     createParameterField(QStringLiteral("dIFA"), QStringLiteral("dIFA"), difaEdit, page),
                     createParameterField(QStringLiteral("厂家调试 SPSr"), QStringLiteral("Factory SPSr"), spsrEdit, page),
                     createParameterField(QStringLiteral("自整定风格 AtFn"), QStringLiteral("Auto-Tune Style AtFn"), atFunctionEdit, page),
                     createParameterField(QStringLiteral("AIFL/P1Pr"), QStringLiteral("AIFL/P1Pr"), aiflP1prEdit, page),
                     createParameterField(QStringLiteral("P1TI/OPSn"), QStringLiteral("P1TI/OPSn"), p1tiOpsnEdit, page)},
            detail_stack_));
    }
    pageLayout->addStretch(1);
    return page;
}

QWidget *Ai8TemperatureControllerPanel::createParameterField(const QString& chinese,
                                                              const QString& english,
                                                              QWidget *editor,
                                                              QWidget *parent)
{
    auto *field = new Ai8ParameterFieldFrame(editor, parent);
    field->setObjectName(QStringLiteral("ai8ParameterField"));
    field->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    field->setFixedHeight(kParameterFieldHeight);
    auto *layout = new QVBoxLayout(field);
    layout->setContentsMargins(0,
                               kParameterFieldTopInset,
                               0,
                               kParameterFieldBottomInset);
    layout->setSpacing(kParameterFieldLabelEditorGap);

    auto *label = new QLabel(field);
    label->setObjectName(QStringLiteral("fieldLabel"));
    label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    label->setFixedHeight(kParameterFieldLabelHeight);
    label_bindings_.append({label, chinese, english});
    layout->addWidget(label, 0, Qt::AlignLeft | Qt::AlignVCenter);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(editor);
    return field;
}

QComboBox *Ai8TemperatureControllerPanel::createFixedChoiceCombo(QWidget *parent)
{
    QComboBox *combo = createSingleLevelPopupComboBox(parent, true);
    combo->setMinimumWidth(kEditorMinimumWidth);
    combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return combo;
}

void Ai8TemperatureControllerPanel::addComboItem(QComboBox *combo,
                                                  const QString& chinese,
                                                  const QString& english,
                                                  const QVariant& userData)
{
    if (!combo)
    {
        return;
    }
    const int index = combo->count();
    combo->addItem(english_ ? english : chinese, userData);
    combo_item_bindings_.append({combo, index, chinese, english});
}

void Ai8TemperatureControllerPanel::updateRunStateCombo(quint16 rawValue)
{
    run_state_raw_ = rawValue;
    run_state_write_requested_ = false;
    run_state_write_value_ = 0;
    if (!run_state_combo_)
    {
        return;
    }

    if (run_state_unknown_item_index_ >= 0 &&
        run_state_unknown_item_index_ < run_state_combo_->count())
    {
        const int removedIndex = run_state_unknown_item_index_;
        run_state_combo_->removeItem(removedIndex);
        for (int index = combo_item_bindings_.size() - 1; index >= 0; --index)
        {
            ComboItemBinding& binding = combo_item_bindings_[index];
            if (binding.combo != run_state_combo_)
            {
                continue;
            }
            if (binding.index == removedIndex)
            {
                combo_item_bindings_.removeAt(index);
            }
            else if (binding.index > removedIndex)
            {
                --binding.index;
            }
        }
    }
    run_state_unknown_item_index_ = -1;

    if (!Ai8TemperatureControllerProtocol::isDocumentedRunState(rawValue))
    {
        addComboItem(run_state_combo_,
                     unknownRunStateText(rawValue, false),
                     unknownRunStateText(rawValue, true),
                     QVariant::fromValue(static_cast<uint>(rawValue)));
        run_state_unknown_item_index_ = run_state_combo_->count() - 1;
    }

    int selectedIndex = -1;
    for (int index = 0; index < run_state_combo_->count(); ++index)
    {
        bool ok = false;
        const uint value = run_state_combo_->itemData(index).toUInt(&ok);
        if (ok && value == static_cast<uint>(rawValue))
        {
            selectedIndex = index;
            break;
        }
    }
    if (selectedIndex >= 0 && run_state_combo_->currentIndex() != selectedIndex)
    {
        const QSignalBlocker blocker(run_state_combo_);
        run_state_combo_->setCurrentIndex(selectedIndex);
    }
    updateRunStateAccessibility();
}

void Ai8TemperatureControllerPanel::updateRunStateAccessibility()
{
    if (!run_state_combo_)
    {
        return;
    }
    run_state_combo_->setAccessibleName(
        english_ ? QStringLiteral("Run State Srun") : QStringLiteral("运行状态 Srun"));
    run_state_combo_->setAccessibleDescription(
        english_
            ? QStringLiteral("Select a documented Srun value to request a change. The unknown device value is preserved; saving other global parameters does not write Srun.")
            : QStringLiteral("选择说明书支持的 Srun 值才会请求修改。未知设备原值会被保留；保存其他全局参数不会写入 Srun。"));
    if (run_state_unknown_item_index_ >= 0 &&
        run_state_unknown_item_index_ < run_state_combo_->count())
    {
        run_state_combo_->setItemData(
            run_state_unknown_item_index_,
            english_
                ? QStringLiteral("Saving other global parameters preserves this device value and does not write Srun.")
                : QStringLiteral("保存其他全局参数时会保留设备原始值，不会写入 Srun。"),
            Qt::ToolTipRole);
    }
}

void Ai8TemperatureControllerPanel::selectPage(int index)
{
    if (!page_stack_ || !page_button_group_ || page_stack_->count() == 0)
    {
        return;
    }
    const int pageIndex = std::clamp(index, 0, page_stack_->count() - 1);
    page_stack_->setCurrentIndex(pageIndex);
    if (detail_stack_ && detail_stack_->count() > pageIndex)
    {
        detail_stack_->setCurrentIndex(pageIndex);
        setDetailSectionsExpanded(detail_sections_expanded_);
    }
    if (QAbstractButton *button = page_button_group_->button(pageIndex))
    {
        button->setChecked(true);
    }
    refreshPlotLayout();
    // A detail page can shrink the scroll content even if the viewport has
    // not resized. Let its scroll area reclaim the space before painting.
    if (!isVisible()) return;
    for (auto *parent = parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto *scroll = qobject_cast<QAbstractScrollArea *>(parent)) {
            QEvent request(QEvent::LayoutRequest);
            QCoreApplication::sendEvent(scroll, &request);
            break;
        }
    }
}

void Ai8TemperatureControllerPanel::refreshPlotLayout()
{
    if (!page_stack_ || !plot_view_stack_) return;
    plot_refresh_.run(this, [this] {
        if (detail_stack_) VaporView::activateLayoutChain(detail_stack_->currentWidget());
        syncDetailStackHeight();
        VaporView::activateLayoutChain(page_stack_->currentWidget());
        adjustTemperaturePlotHeight();
        VaporView::activateLayoutChain(plot_view_stack_);
    });
}

void Ai8TemperatureControllerPanel::setDetailSectionsExpanded(bool expanded)
{
    detail_sections_expanded_ = expanded;
    for (const DetailSectionBinding& binding : detail_section_bindings_)
    {
        if (!binding.toggle || !binding.content)
        {
            continue;
        }

        const QSignalBlocker blocker(binding.toggle);
        binding.toggle->setChecked(expanded);
        updateDetailIcon(binding.toggle, expanded);
        binding.toggle->setProperty("expanded", expanded);
        binding.toggle->style()->unpolish(binding.toggle);
        binding.toggle->style()->polish(binding.toggle);
        binding.content->setVisible(expanded);
        binding.content->updateGeometry();
        if (auto *parentWidget = binding.content->parentWidget())
        {
            parentWidget->updateGeometry();
        }
    }

    syncDetailStackHeight();
    refreshPlotLayout();
}

void Ai8TemperatureControllerPanel::syncDetailStackHeight()
{
    if (!detail_stack_)
    {
        return;
    }

    QWidget *currentDetailPage = detail_stack_->currentWidget();
    if (!currentDetailPage)
    {
        detail_stack_->setFixedHeight(0);
        return;
    }

    if (QLayout *pageLayout = currentDetailPage->layout())
    {
        pageLayout->invalidate();
        pageLayout->activate();
    }
    currentDetailPage->updateGeometry();

    const int targetHeight = std::max(1, currentDetailPage->sizeHint().height());
    if (detail_stack_->minimumHeight() != targetHeight ||
        detail_stack_->maximumHeight() != targetHeight)
    {
        detail_stack_->setFixedHeight(targetHeight);
    }
    detail_stack_->updateGeometry();
    if (QLayout *ownLayout = layout())
    {
        ownLayout->invalidate();
        ownLayout->activate();
    }
}

void Ai8TemperatureControllerPanel::adjustTemperaturePlotHeight()
{
    if (!temperature_plot_ || !page_stack_ || page_stack_->height() <= 0 ||
        temperature_plot_->height() <= 0)
    {
        return;
    }

    QWidget *currentPage = page_stack_->currentWidget();
    if (!currentPage)
    {
        return;
    }

    int editorBottom = 0;
    const QList<QFrame *> fields =
        currentPage->findChildren<QFrame *>(QStringLiteral("ai8ParameterField"));
    for (QFrame *field : fields)
    {
        if (field->layout()) field->layout()->activate();
        const QList<QWidget *> children =
            field->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget *child : children)
        {
            if (qobject_cast<QLabel *>(child))
            {
                continue;
            }
            const QPoint childTopLeft = child->mapTo(this, QPoint(0, 0));
            editorBottom = std::max(editorBottom, childTopLeft.y() + child->height());
        }
    }

    if (editorBottom <= 0)
    {
        return;
    }

    const int plotTop = plot_view_stack_->mapTo(this, QPoint(0, 0)).y();
    const int targetHeight =
        std::max(kAi8TemperaturePlotMinimumHeight, editorBottom - plotTop);
    if (targetHeight > 0 && plot_view_stack_->height() != targetHeight)
    {
        temperature_plot_->setFixedHeight(targetHeight);
        plot_view_stack_->setFixedHeight(targetHeight);
    }
}

void Ai8TemperatureControllerPanel::setEnglish(bool english)
{
    english_ = english;
    for (const LabelBinding& binding : label_bindings_)
    {
        if (binding.label)
        {
            binding.label->setText(english ? binding.english : binding.chinese);
        }
    }
    for (const ButtonBinding& binding : button_bindings_)
    {
        if (binding.button)
        {
            const QString text = english ? binding.english : binding.chinese;
            binding.button->setText(text);
            if (binding.button->property("ai8DetailToggle").toBool())
            {
                binding.button->setAccessibleName(text);
            }
        }
    }
    for (const ComboItemBinding& binding : combo_item_bindings_)
    {
        if (binding.combo && binding.index >= 0 && binding.index < binding.combo->count())
        {
            binding.combo->setItemText(binding.index, english ? binding.english : binding.chinese);
        }
    }
    updateRunStateAccessibility();
    updatePlotView();

    updateStatusText();
    updateAlarmStatusDisplay();
    refreshPageCommandControls();
    if (temperature_plot_)
    {
        temperature_plot_->setEnglish(english);
    }
    updateGeometry();
    emit outputStatusChanged();
}

void Ai8TemperatureControllerPanel::setBackendConnected(bool connected, const QString& detail)
{
    if (!connected) {
        sc_known_.fill(false);
        channel_read_debounce_timer_->stop();
        fpga_page_read_requested_ = false;
        discardPendingWrites();
    }
    if (!connected && backend_connected_) {
        sp_known_.fill(false);
        sp_confirmed_.fill(false);
        if (fpga_relay_) sp_status_->setText(english_ ? QStringLiteral("Disconnected; pending result unknown") : QStringLiteral("连接已断开；未完成的设温结果未知"));
    }
    if (connected && !backend_connected_ && fpga_relay_) {
        sp_status_->clear();
    }
    backend_connected_ = connected;
    if (!connected) {
        latest_live_data_ = {};
        updateTemperaturePlot();
    }
    backend_detail_ = detail;
    if (!connected)
    {
        operation_status_.clear();
    }
    refreshPageCommandControls();
    if(!connected)if(auto *sv=findChild<QLineEdit*>(QStringLiteral("ai8DisplayedSetpointEdit")))sv->clear();
    updateStatusText();
    emit outputStatusChanged();
}

void Ai8TemperatureControllerPanel::setPageCommandsEnabled(bool enabled, const QString& disabledToolTip,
                                                            bool operationPending)
{
    page_commands_enabled_ = enabled;
    page_operation_pending_ = operationPending;
    if (operationPending) auto_apply_timer_->stop();
    if (!enabled && !operationPending) discardPendingWrites();
    page_commands_disabled_tooltip_ = disabledToolTip;
    if (enabled && !pending_writes_.isEmpty() && !auto_apply_timer_->isActive()) auto_apply_timer_->start();
    refreshPageCommandControls();
}

void Ai8TemperatureControllerPanel::setupAutoApply()
{
    using namespace Ai8TemperatureControllerProtocol;
    auto_apply_timer_ = new QTimer(this);
    auto_apply_timer_->setSingleShot(true);
    auto_apply_timer_->setTimerType(Qt::PreciseTimer);
    auto_apply_timer_->setInterval(1000);
    connect(auto_apply_timer_, &QTimer::timeout, this, &Ai8TemperatureControllerPanel::sendPendingWrite);

    const auto bind = [this](const char *name, WriteField field, auto group, auto member) {
        bindAutoApply(name, field, [group, member](PageData& data, const QVariant& value) {
            using Value = std::decay_t<decltype((data.*group).*member)>;
            (data.*group).*member = value.value<Value>();
        });
    };
    bind("ai8SetpointSpin", WriteField::Setpoint, &PageData::channel, &ChannelParameters::setpointC);
    bind("ai8ProportionalBandSpin", WriteField::ProportionalBand, &PageData::channel, &ChannelParameters::proportionalBand);
    bind("ai8IntegralTimeSpin", WriteField::IntegralTime, &PageData::channel, &ChannelParameters::integralTimeS);
    bind("ai8DerivativeTimeSpin", WriteField::DerivativeTime, &PageData::channel, &ChannelParameters::derivativeTimeS);
    bind("ai8ChannelOutputGroupSpin", WriteField::ChannelOutputGroup, &PageData::channel, &ChannelParameters::channelOutputGroupRaw);
    bind("ai8ProgramNumberSpin", WriteField::ProgramNumber, &PageData::channel, &ChannelParameters::programNumber);
    bind("ai8WorkModeCombo", WriteField::WorkMode, &PageData::channel, &ChannelParameters::workMode);
    bind("ai8ManualOutputSpin", WriteField::ManualOutput, &PageData::channel, &ChannelParameters::manualOutputPercent);
    bind("ai8HighAlarmSpin", WriteField::HighAlarm, &PageData::channel, &ChannelParameters::highAlarmC);
    bind("ai8LowAlarmSpin", WriteField::LowAlarm, &PageData::channel, &ChannelParameters::lowAlarmC);
    bind("ai8InputSpecCombo", WriteField::InputType, &PageData::input, &InputParameters::inputType);
    bind("ai8ScaleLowSpin", WriteField::ScaleLow, &PageData::input, &InputParameters::scaleLow);
    bind("ai8ScaleHighSpin", WriteField::ScaleHigh, &PageData::input, &InputParameters::scaleHigh);
    bind("ai8FilterSpin", WriteField::Filter, &PageData::input, &InputParameters::filter);
    bind("ai8ChannelInputConfigSpin", WriteField::ChannelInputGroup, &PageData::input, &InputParameters::channelInputGroup);
    bind("ai8MeasurementOffsetSpin", WriteField::MeasurementOffset, &PageData::input, &InputParameters::measurementOffset);
    bind("ai8CorrectionEntrySpin", WriteField::CorrectionEntry, &PageData::input, &InputParameters::correctionEntry);
    bind("ai8ControlActionCombo", WriteField::ControlAction, &PageData::output, &OutputParameters::controlAction);
    bind("ai8DeviationHighAlarmSpin", WriteField::DeviationHighAlarm, &PageData::output, &OutputParameters::deviationHighAlarm);
    bind("ai8DeviationLowAlarmSpin", WriteField::DeviationLowAlarm, &PageData::output, &OutputParameters::deviationLowAlarm);
    bind("ai8HysteresisSpin", WriteField::Hysteresis, &PageData::output, &OutputParameters::hysteresis);
    bind("ai8OutputLowSpin", WriteField::OutputLow, &PageData::output, &OutputParameters::outputLowPercent);
    bind("ai8OutputHighSpin", WriteField::OutputHigh, &PageData::output, &OutputParameters::outputHighPercent);
    bind("ai8OutputHighThresholdSpin", WriteField::OutputHighThreshold, &PageData::output, &OutputParameters::outputHighThreshold);
    bind("ai8RiseSlopeSpin", WriteField::RiseSlope, &PageData::output, &OutputParameters::riseSlope);
    bind("ai8FallSlopeSpin", WriteField::FallSlope, &PageData::output, &OutputParameters::fallSlope);
    bind("ai8SetpointLowLimitSpin", WriteField::SetpointLowLimit, &PageData::output, &OutputParameters::setpointLowLimit);
    bind("ai8SetpointHighLimitSpin", WriteField::SetpointHighLimit, &PageData::output, &OutputParameters::setpointHighLimit);
    bind("ai8AlarmResetSpin", WriteField::AlarmReset, &PageData::output, &OutputParameters::alarmResetFlags);
    bind("ai8ControlChannelCountSpin", WriteField::ControlChannelCount, &PageData::global, &GlobalParameters::controlChannelCount);
    bind("ai8ControlCycleSpin", WriteField::ControlCycle, &PageData::global, &GlobalParameters::controlCycleS);
    bind("ai8ParameterLockCombo", WriteField::ParameterLock, &PageData::global, &GlobalParameters::parameterLock);
    bind("ai8SampleModeSpin", WriteField::SampleMode, &PageData::global, &GlobalParameters::sampleMode);
    bind("ai8DecimalPointSpin", WriteField::DecimalPoint, &PageData::global, &GlobalParameters::decimalPoint);
    bindAutoApply("ai8RunModeCombo", WriteField::RunState, [](PageData& data, const QVariant& value) {
        data.global.runStateWriteRequested = true;
        data.global.runStateWriteValue = value.toUInt();
    });
}

void Ai8TemperatureControllerPanel::bindAutoApply(
    const char *name, WriteField field, std::function<void(PageData&, const QVariant&)> assign)
{
    auto *editor = findChild<QWidget *>(QString::fromLatin1(name));
    editor->setProperty("ai8WriteField", QVariant::fromValue(writeFieldBit(field)));
    auto commit = [this, editor, field, assign = std::move(assign)](const QVariant& value) {
        if (!value.isValid() || value == editor->property("ai8CommittedValue")) return;
        if (field == WriteField::RunState && !Ai8TemperatureControllerProtocol::isDocumentedRunState(value.toUInt())) return;
        editor->setProperty("ai8CommittedValue", value);
        if (auto *line = editor->findChild<QLineEdit *>()) line->setModified(false);
        if (!backend_connected_ || (!page_commands_enabled_ && !page_operation_pending_)) return;

        const auto target = currentPageData();
        auto batch = std::find_if(pending_writes_.begin(), pending_writes_.end(), [&target](const PageData& entry) {
            return Ai8TemperatureControllerProtocol::samePageTarget(entry, target);
        });
        if (batch == pending_writes_.end())
        {
            PageData entry;
            entry.page = target.page;
            entry.selection = target.selection;
            pending_writes_.append(entry);
            batch = pending_writes_.end() - 1;
        }
        assign(*batch, value);
        batch->writeFields |= writeFieldBit(field);
        setOperationStatus({}, true);
        if (page_commands_enabled_) auto_apply_timer_->start();
    };
    if (auto *combo = qobject_cast<QComboBox *>(editor))
    {
        combo->setProperty("ai8CommittedValue", combo->currentData());
        connect(combo, &QComboBox::activated, this, [combo, commit](int index) { commit(combo->itemData(index)); });
    }
    else if (auto *spin = qobject_cast<QAbstractSpinBox *>(editor))
    {
        spin->setKeyboardTracking(false);
        spin->setProperty("ai8CommittedValue", spin->property("value"));
        if (auto *integer = qobject_cast<QSpinBox *>(spin))
            connect(integer, &QSpinBox::valueChanged, this, [commit](int value) { commit(value); });
        else if (auto *decimal = qobject_cast<QDoubleSpinBox *>(spin))
            connect(decimal, &QDoubleSpinBox::valueChanged, this, [commit](double value) { commit(value); });
        connect(spin, &QAbstractSpinBox::editingFinished, this, [spin, commit] { commit(spin->property("value")); });
    }
}

void Ai8TemperatureControllerPanel::discardPendingWrites()
{
    auto_apply_timer_->stop();
    pending_writes_.clear();
    updateStatusText();
}

void Ai8TemperatureControllerPanel::sendPendingWrite()
{
    if (backend_connected_ && page_commands_enabled_ && !pending_writes_.isEmpty())
    {
        const PageData changes = pending_writes_.takeFirst();
        emit writePageRequested(changes);
    }
}

void Ai8TemperatureControllerPanel::refreshPageCommandControls()
{
    refreshFpgaSetpoint();
    const bool commandsEnabled = backend_connected_ && page_commands_enabled_;
    if (fpga_relay_ && commandsEnabled && pending_writes_.isEmpty() && !fpga_page_read_requested_ && !fpga_page_read_pending_ &&
        !channel_read_debounce_timer_->isActive()) {
        fpga_page_read_pending_ = true;
        // Defer until connection/capability updates have finished. Busy transitions
        // must not turn every completed operation into another automatic read.
        QTimer::singleShot(0, this, [this] {
            fpga_page_read_pending_ = false;
            if (!fpga_relay_ || !backend_connected_ || !page_commands_enabled_ || !pending_writes_.isEmpty() ||
                fpga_page_read_requested_ || channel_read_debounce_timer_->isActive()) return;
            fpga_page_read_requested_ = true;
            emit readPageRequested();
        });
    }
    const QString backendToolTip = !page_commands_enabled_ && !page_commands_disabled_tooltip_.isEmpty()
        ? page_commands_disabled_tooltip_
        : (backend_connected_
               ? (english_
                      ? QStringLiteral("Read and write use Modbus-RTU; every write is confirmed by read-back.")
                      : QStringLiteral("读写使用 Modbus-RTU；每次写入后都会回读确认。"))
               : (english_
                      ? QStringLiteral("Select the AI-8288 serial port and connect first.")
                      : QStringLiteral("请先选择 AI-8288 串口并执行连接。")));
    if (protocol_status_label_)
    {
        protocol_status_label_->setToolTip(operation_status_.isEmpty() ? backendToolTip : operation_status_);
    }
    if (read_button_)
    {
        calibration_button_->setEnabled(commandsEnabled);
        calibration_button_->setToolTip(backendToolTip);
        emit calibrationStateChanged();
        read_button_->setEnabled(commandsEnabled);
        read_button_->setToolTip(backendToolTip);
    }

}

void Ai8TemperatureControllerPanel::setFpgaSetpointMode(bool relay)
{
    if (fpga_relay_ != relay) {
        channel_read_debounce_timer_->stop();
        discardPendingWrites();
        fpga_page_read_requested_ = false;
        sc_known_.fill(false);
        emit calibrationStateChanged();
        sp_dirty_.fill(false);
        sp_known_.fill(false);
        sp_confirmed_.fill(false);
        sp_status_->clear();
    }
    fpga_relay_ = relay;
    refreshFpgaSetpoint();
}

void Ai8TemperatureControllerPanel::refreshFpgaSetpoint()
{
    if (!findChild<QDoubleSpinBox*>("ai8SetpointSpin")) return;
    findChild<QWidget*>("ai8FpgaSetpointRow")->setVisible(fpga_relay_);
    auto *channel = findChild<QSpinBox*>("ai8ChannelSpin");
    auto *sp = findChild<QDoubleSpinBox*>("ai8SetpointSpin");
    const int i = channel->value() - 1;
    if (device_setpoint_label_)
        device_setpoint_label_->setText((english_ ? QStringLiteral("CH%1 device SP: %2") : QStringLiteral("通道 %1 设备 SP：%2"))
            .arg(i + 1).arg(sp_known_[i] ? QString::number(sp_actual_[i], 'f', 1) + QStringLiteral(" °C") : QStringLiteral("---")));
    if (fpga_relay_) {
        const QSignalBlocker block(sp);
        sp->setMaximum(2147.4);
        if (!sp->hasFocus() && !sp->findChild<QLineEdit*>()->hasFocus()) {
            if (sp_dirty_[i]) sp->setValue(sp_draft_[i]);
            else if (sp_known_[i]) {
                sp->setValue(sp_actual_[i]);
                sp->setProperty("ai8CommittedValue", sp->value());
            } else sp->clear();
        }
        sp->setToolTip(sp_known_[i]
            ? (english_ ? QStringLiteral("Device SP: %1 °C") : QStringLiteral("设备回读 SP：%1 ℃")).arg(sp_actual_[i], 0, 'f', 1)
            : (english_ ? QStringLiteral("Device SP not received") : QStringLiteral("尚未收到此通道的 SP")));
    } else sp->setMaximum(3200.0);
    // Addr/bAud change the active transport and are only displayed on this card.
    auto *address = findChild<QSpinBox *>("ai8DeviceAddressSpin");
    auto *baud = findChild<QComboBox *>("ai8BaudCombo");
    address->setReadOnly(true);
    const QString unavailable = english_ ? QStringLiteral("Full parameter access is unavailable through this FPGA firmware.") : QStringLiteral("当前 FPGA 固件不支持完整参数读写；此参数不可编辑。");
    for (auto *editor : findChildren<QAbstractSpinBox*>()) {
        if (editor == channel || editor == sp) continue;
        editor->setEnabled(!fpga_relay_ || page_commands_enabled_ || page_operation_pending_);
        editor->setToolTip(fpga_relay_ && !page_commands_enabled_ ? unavailable : QString());
    }
    for (auto *editor : findChildren<QComboBox*>()) {
        editor->setEnabled(editor != baud && (!fpga_relay_ || page_commands_enabled_ || page_operation_pending_));
        editor->setToolTip(fpga_relay_ && !page_commands_enabled_ ? unavailable : QString());
    }
    sp->setEnabled(!fpga_relay_ || (backend_connected_ && (page_commands_enabled_ || page_operation_pending_)));
}

void Ai8TemperatureControllerPanel::setProtocolStatusLabel(QLabel *label)
{
    protocol_status_label_ = label;
    if (!protocol_status_label_)
    {
        return;
    }
    protocol_status_label_->setObjectName(QStringLiteral("ai8ProtocolStatus"));
    protocol_status_label_->setProperty("protocolReady", backend_connected_);
    protocol_status_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    protocol_status_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    updateStatusText();
    setEnglish(english_);
}

void Ai8TemperatureControllerPanel::setDeviceSetpointLabel(QLabel *label)
{
    device_setpoint_label_ = label;
    refreshFpgaSetpoint();
}

void Ai8TemperatureControllerPanel::setOperationStatus(const QString& text, bool success)
{
    operation_status_ = text;
    operation_succeeded_ = success;
    updateStatusText();
}

QString Ai8TemperatureControllerPanel::currentOutputStatusText() const
{
    const auto unknownText = english_
        ? QStringLiteral("Output: --")
        : QStringLiteral("输出：--");
    auto *channelSpin = findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    if (!channelSpin || !backend_connected_ ||
        !channelMetadataKnown(latest_live_data_, std::clamp(channelSpin->value(), 1,
            kAi8DisplayChannels) - 1))
    {
        return unknownText;
    }

    const int channel = std::clamp(channelSpin->value(),
                                   1,
                                   kAi8DisplayChannels);
    const auto state = latest_live_data_.detailedChannel==channel
        ? Ai8TemperatureControllerProtocol::decodeChannelControlState(quint16(latest_live_data_.controlRaw)<<8,1)
        : latest_live_data_.controlStates[static_cast<size_t>(channel - 1)];
    const QString stateText = Ai8TemperatureControllerProtocol::channelControlStateName(state, english_);
    return english_
        ? QStringLiteral("CH%1: %2").arg(channel).arg(stateText)
        : QStringLiteral("通道%1：%2").arg(channel).arg(stateText);
}

void Ai8TemperatureControllerPanel::updateStatusText()
{
    if (!protocol_status_label_)
    {
        return;
    }
    protocol_status_label_->setProperty("protocolReady", backend_connected_);
    protocol_status_label_->setProperty("operationFailed", backend_connected_ && !operation_succeeded_);
    QString text;
    if (!operation_status_.isEmpty() && pending_writes_.isEmpty())
    {
        text = operation_status_;
    }
    else if (backend_connected_)
    {
        text = english_ ? QStringLiteral("Modbus backend connected")
                        : QStringLiteral("Modbus 通信后端已连接");
        if (!backend_detail_.isEmpty())
        {
            text += QStringLiteral(" · ") + backend_detail_;
        }
        if (!pending_writes_.isEmpty())
            text += english_ ? QStringLiteral(" · Waiting to write changes…") : QStringLiteral(" · 等待自动写入更改…");
    }
    else
    {
        text = english_ ? QStringLiteral("Communication backend not connected")
                        : QStringLiteral("通信后端未连接");
    }
    protocol_status_label_->setText(text);
    protocol_status_label_->setToolTip(text);
    protocol_status_label_->style()->unpolish(protocol_status_label_);
    protocol_status_label_->style()->polish(protocol_status_label_);
}

Ai8TemperatureControllerProtocol::PageData Ai8TemperatureControllerPanel::currentPageData() const
{
    using namespace Ai8TemperatureControllerProtocol;
    PageData pageData;
    pageData.page = static_cast<Page>(page_stack_ ? page_stack_->currentIndex() : 0);
    auto spin = [this](const char *name) {
        return findChild<QSpinBox *>(QString::fromLatin1(name));
    };
    auto doubleSpin = [this](const char *name) {
        return findChild<QDoubleSpinBox *>(QString::fromLatin1(name));
    };
    auto combo = [this](const char *name) {
        return findChild<QComboBox *>(QString::fromLatin1(name));
    };
    pageData.selection.channel = spin("ai8ChannelSpin")->value();
    pageData.selection.inputGroup = spin("ai8InputGroupSpin")->value();
    pageData.selection.outputGroup = spin("ai8OutputGroupSpin")->value();

    pageData.channel.setpointC = doubleSpin("ai8SetpointSpin")->value();
    pageData.channel.proportionalBand = doubleSpin("ai8ProportionalBandSpin")->value();
    pageData.channel.integralTimeS = doubleSpin("ai8IntegralTimeSpin")->value();
    pageData.channel.derivativeTimeS = doubleSpin("ai8DerivativeTimeSpin")->value();
    pageData.channel.channelOutputGroupRaw = spin("ai8ChannelOutputGroupSpin")->value();
    pageData.channel.programNumber = spin("ai8ProgramNumberSpin")->value();
    pageData.channel.workMode = combo("ai8WorkModeCombo")->currentData().toInt();
    pageData.channel.manualOutputPercent = doubleSpin("ai8ManualOutputSpin")->value();
    pageData.channel.highAlarmC = doubleSpin("ai8HighAlarmSpin")->value();
    pageData.channel.lowAlarmC = doubleSpin("ai8LowAlarmSpin")->value();

    pageData.input.inputType = combo("ai8InputSpecCombo")->currentData().toInt();
    pageData.input.scaleLow = doubleSpin("ai8ScaleLowSpin")->value();
    pageData.input.scaleHigh = doubleSpin("ai8ScaleHighSpin")->value();
    pageData.input.filter = spin("ai8FilterSpin")->value();
    pageData.input.channelInputGroup = spin("ai8ChannelInputConfigSpin")->value();
    pageData.input.measurementOffset = doubleSpin("ai8MeasurementOffsetSpin")->value();
    pageData.input.correctionEntry = spin("ai8CorrectionEntrySpin")->value();

    pageData.output.controlAction = combo("ai8ControlActionCombo")->currentData().toInt();
    pageData.output.deviationHighAlarm = doubleSpin("ai8DeviationHighAlarmSpin")->value();
    pageData.output.deviationLowAlarm = doubleSpin("ai8DeviationLowAlarmSpin")->value();
    pageData.output.hysteresis = doubleSpin("ai8HysteresisSpin")->value();
    pageData.output.outputLowPercent = spin("ai8OutputLowSpin")->value();
    pageData.output.outputHighPercent = spin("ai8OutputHighSpin")->value();
    pageData.output.outputHighThreshold = doubleSpin("ai8OutputHighThresholdSpin")->value();
    pageData.output.riseSlope = doubleSpin("ai8RiseSlopeSpin")->value();
    pageData.output.fallSlope = doubleSpin("ai8FallSlopeSpin")->value();
    pageData.output.setpointLowLimit = doubleSpin("ai8SetpointLowLimitSpin")->value();
    pageData.output.setpointHighLimit = doubleSpin("ai8SetpointHighLimitSpin")->value();
    pageData.output.alarmResetFlags = spin("ai8AlarmResetSpin")->value();

    pageData.global.address = spin("ai8DeviceAddressSpin")->value();
    pageData.global.baudRate = combo("ai8BaudCombo")->currentData().toInt();
    pageData.global.controlChannelCount = spin("ai8ControlChannelCountSpin")->value();
    pageData.global.controlCycleS = doubleSpin("ai8ControlCycleSpin")->value();
    pageData.global.runStateRaw = run_state_raw_;
    pageData.global.runStateIsDocumented =
        Ai8TemperatureControllerProtocol::isDocumentedRunState(pageData.global.runStateRaw);
    pageData.global.runStateWriteRequested = run_state_write_requested_;
    pageData.global.runStateWriteValue = run_state_write_value_;
    pageData.global.parameterLock = combo("ai8ParameterLockCombo")->currentData().toInt();
    pageData.global.sampleMode = spin("ai8SampleModeSpin")->value();
    pageData.global.decimalPoint = spin("ai8DecimalPointSpin")->value();
    return pageData;
}

void Ai8TemperatureControllerPanel::applyMeasurementOffsetReadback(int channel, double offsetC)
{
    if (channel < 1 || channel > kAi8DisplayChannels) return;
    sc_actual_[channel - 1] = offsetC;
    sc_known_[channel - 1] = true;
    emit calibrationStateChanged();
    if (findChild<QSpinBox *>("ai8ChannelSpin")->value() != channel) return;
    findChild<QLineEdit *>("ai8ChannelMeasurementOffsetEdit")->setText(temperatureText(offsetC));
    auto *spin = findChild<QDoubleSpinBox *>("ai8MeasurementOffsetSpin");
    const QSignalBlocker blocker(spin);
    spin->setValue(offsetC);
    spin->setProperty("ai8CommittedValue", spin->value());
}

void Ai8TemperatureControllerPanel::openCalibrationAssistant()
{
    using namespace Ai8TemperatureControllerProtocol;
    const auto selection = currentPageData().selection;
    const int index = selection.channel - 1;
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("ai8CalibrationAssistantDialog");
    dialog->setWindowTitle(calibration_button_->text());
    auto *layout = new QFormLayout(dialog);
    auto *pvLabel = new QLabel(dialog);
    auto *scLabel = new QLabel(dialog);
    layout->addRow(QStringLiteral("CH%1 · PV").arg(selection.channel), pvLabel);
    layout->addRow(QStringLiteral("Sc"), scLabel);
    auto *reference = new QDoubleSpinBox(dialog);
    reference->setObjectName("ai8CalibrationReferenceSpin");
    reference->setRange(-999.0, 3200.0);
    reference->setDecimals(1);
    reference->setSingleStep(0.1);
    reference->setSuffix(QStringLiteral(" °C"));
    layout->addRow(english_ ? QStringLiteral("Reference temperature") : QStringLiteral("第三方参考温度"), reference);
    auto *preview = new QLabel(dialog);
    preview->setObjectName("ai8CalibrationPreviewLabel");
    layout->addRow(preview);
    auto *hint = new QLabel(english_
        ? QStringLiteral("Writing Sc immediately shifts PV. PID will settle at the corrected temperature.")
        : QStringLiteral("写入 Sc 后 PV 会立即平移，PID 将按修正后的温度重新稳定。"), dialog);
    hint->setWordWrap(true);
    layout->addRow(hint);
    auto *buttons = new QHBoxLayout;
    layout->addRow(buttons);
    auto button = [&](const char *name, const QString& title) {
        auto *action = new QPushButton(title, dialog);
        action->setObjectName(name);
        buttons->addWidget(action);
        return action;
    };
    auto *apply = button("ai8CalibrationApplyButton", english_ ? QStringLiteral("Apply offset") : QStringLiteral("写入补偿"));
    auto *reset = button("ai8CalibrationResetButton", english_ ? QStringLiteral("Reset Sc to 0") : QStringLiteral("清零补偿 (Sc = 0)"));
    auto *cancel = button("ai8CalibrationCancelButton", english_ ? QStringLiteral("Cancel") : QStringLiteral("取消"));
    auto validPv = [this, index] {
        return latest_live_data_.valid && !channelInputError(latest_live_data_, index)
            && !instrumentSystemFault(latest_live_data_) && std::isfinite(latest_live_data_.measuredC[index]);
    };
    reference->setValue(validPv() ? latest_live_data_.measuredC[index] : 25.0);
    auto target = [=] {
        const double delta = reference->value() - latest_live_data_.measuredC[index];
        return std::round((sc_actual_[index] + delta) * 10.0) / 10.0;
    };
    auto refresh = [=] {
        const double pv = latest_live_data_.measuredC[index];
        const bool known = sc_known_[index];
        pvLabel->setText(validPv() ? temperatureText(pv) : QStringLiteral("---"));
        scLabel->setText(known ? temperatureText(sc_actual_[index])
            : english_ ? QStringLiteral("Not read") : QStringLiteral("未读取"));
        const bool available = backend_connected_ && page_commands_enabled_;
        const bool inRange = known && validPv() && target() >= -999.0 && target() <= 3200.0;
        apply->setEnabled(available && inRange);
        reset->setEnabled(available && known && std::abs(sc_actual_[index]) >= 0.05);
        if (!known) {
            preview->setText(english_ ? QStringLiteral("Select Read Page on the channel or input page to read Sc.")
                                      : QStringLiteral("请在通道或输入参数组页点击「读取当前页」获取 Sc。"));
        } else if (!validPv()) {
            preview->setText(english_ ? QStringLiteral("Current PV unavailable.") : QStringLiteral("当前 PV 无效。"));
        } else {
            const double delta = reference->value() - pv;
            QString text = QStringLiteral("Δ = %1%2    Sc = %3").arg(delta >= 0 ? "+" : "").arg(temperatureText(delta), temperatureText(target()));
            if (!inRange) text += english_ ? QStringLiteral(" (out of range)") : QStringLiteral("（超出范围）");
            preview->setText(text);
        }
    };
    connect(reference, &QDoubleSpinBox::valueChanged, dialog, refresh);
    connect(this, &Ai8TemperatureControllerPanel::calibrationStateChanged, dialog, refresh);
    auto write = [=](double value) {
        PageData changes{};
        changes.page = Page::InputGroup;
        changes.selection = selection;
        changes.input.measurementOffset = value;
        changes.writeFields = writeFieldBit(WriteField::MeasurementOffset);
        for (auto it = pending_writes_.begin(); it != pending_writes_.end();) {
            if (it->selection.channel == selection.channel && (it->writeFields & changes.writeFields)) {
                it->writeFields &= ~changes.writeFields;
                if (!it->writeFields) {
                    it = pending_writes_.erase(it);
                    continue;
                }
            }
            ++it;
        }
        dialog->accept();
        emit writePageRequested(changes);
    };
    connect(apply, &QPushButton::clicked, dialog, [=] { write(target()); });
    connect(reset, &QPushButton::clicked, dialog, [=] { write(0.0); });
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    refresh();
    dialog->open();
}

void Ai8TemperatureControllerPanel::applyPageData(
    const Ai8TemperatureControllerProtocol::PageData& pageData, bool tuningOnly)
{
    if (pageData.page == Ai8TemperatureControllerProtocol::Page::Channel &&
        (pageData.selection.channel < 1 || pageData.selection.channel > kAi8DisplayChannels)) return;
    using Ai8TemperatureControllerProtocol::Page;
    if (tuningOnly && pageData.page != Page::Channel) return;
    if (!tuningOnly && (pageData.page == Page::Channel || pageData.page == Page::InputGroup)) {
        const int index = pageData.selection.channel - 1;
        if (index < 0 || index >= kAi8DisplayChannels) return;
        sc_actual_[index] = pageData.page == Page::Channel
            ? pageData.channel.measurementOffset : pageData.input.measurementOffset;
        sc_known_[index] = true;
        emit calibrationStateChanged();
    }
    const auto current = currentPageData();
    if ((fpga_relay_ || tuningOnly) && !Ai8TemperatureControllerProtocol::samePageTarget(pageData, current)) return;

    quint64 pendingFields = 0;
    for (const PageData& batch : pending_writes_)
    {
        if (Ai8TemperatureControllerProtocol::samePageTarget(batch, pageData)) pendingFields |= batch.writeFields;
    }
    const auto preserveEdit = [pendingFields](QWidget *editor) {
        if (pendingFields & editor->property("ai8WriteField").toULongLong()) return true;
        auto *line = editor->findChild<QLineEdit *>();
        return line && (editor->hasFocus() || line->hasFocus()) && line->isModified();
    };
    auto setSpin = [this, &preserveEdit](const char *name, int value) {
        if (auto *widget = findChild<QSpinBox *>(QString::fromLatin1(name)))
        {
            if (preserveEdit(widget)) return;
            const QSignalBlocker blocker(widget);
            widget->setValue(value);
            if (widget->property("ai8WriteField").isValid()) widget->setProperty("ai8CommittedValue", widget->value());
        }
    };
    auto setDouble = [this, &preserveEdit](const char *name, double value) {
        if (auto *widget = findChild<QDoubleSpinBox *>(QString::fromLatin1(name)))
        {
            if (preserveEdit(widget)) return;
            const QSignalBlocker blocker(widget);
            widget->setValue(value);
            if (widget->property("ai8WriteField").isValid()) widget->setProperty("ai8CommittedValue", widget->value());
        }
    };
    auto setCombo = [this, &preserveEdit](const char *name, int value) {
        if (auto *widget = findChild<QComboBox *>(QString::fromLatin1(name)))
        {
            const int index = widget->findData(value);
            if (index >= 0)
            {
                if (preserveEdit(widget)) return;
                const QSignalBlocker blocker(widget);
                widget->setCurrentIndex(index);
                widget->setProperty("ai8CommittedValue", widget->currentData());
            }
        }
    };
    auto setText = [this](const char *name, const QString& value) {
        if (auto *widget = findChild<QLineEdit *>(QString::fromLatin1(name)))
        {
            widget->setText(value);
        }
    };

    if (!Ai8TemperatureControllerProtocol::samePageTarget(pageData, current))
    {
        setSpin("ai8ChannelSpin", pageData.selection.channel);
        setSpin("ai8InputGroupSpin", pageData.selection.inputGroup);
        setSpin("ai8OutputGroupSpin", pageData.selection.outputGroup);
    }
    switch (pageData.page)
    {
    case Ai8TemperatureControllerProtocol::Page::Channel:
        setDouble("ai8ProportionalBandSpin", pageData.channel.proportionalBand);
        setDouble("ai8IntegralTimeSpin", pageData.channel.integralTimeS);
        setDouble("ai8DerivativeTimeSpin", pageData.channel.derivativeTimeS);
        setCombo("ai8WorkModeCombo", pageData.channel.workMode);
        if (tuningOnly) return;
        if (fpga_relay_) {
            const int i = pageData.selection.channel - 1;
            auto *sp = findChild<QDoubleSpinBox *>("ai8SetpointSpin");
            sp_actual_[i] = pageData.channel.setpointC;
            sp_known_[i] = true;
            if (!preserveEdit(sp))
            {
                sp_draft_[i] = pageData.channel.setpointC;
                sp_dirty_[i] = false;
                sp_confirmed_[i] = true;
                sp_status_->clear();
            }
            refreshFpgaSetpoint();
        }
        setDouble("ai8SetpointSpin", pageData.channel.setpointC);
        setText("ai8ChannelInputGroupEdit",
                QStringLiteral("%1 / entry %2")
                    .arg(pageData.channel.channelInputGroup)
                    .arg(pageData.channel.correctionEntry));
        setText("ai8ChannelMeasurementOffsetEdit", temperatureText(pageData.channel.measurementOffset));
        setSpin("ai8ChannelOutputGroupSpin", pageData.channel.channelOutputGroupRaw);
        setSpin("ai8ProgramNumberSpin", pageData.channel.programNumber);
        setDouble("ai8ManualOutputSpin", pageData.channel.manualOutputPercent);
        setDouble("ai8HighAlarmSpin", pageData.channel.highAlarmC);
        setDouble("ai8LowAlarmSpin", pageData.channel.lowAlarmC);
        setText("ai8DisplayedSetpointEdit", temperatureText(pageData.channel.displayedSetpointC));
        setText("ai8ChannelAlarmStatusEdit",
                pageData.channel.alarmStatusValid
                    ? decimalHexText(pageData.channel.alarmStatusRaw, 2)
                    : QStringLiteral("---"));
        if (auto *pv = findChild<QLineEdit *>(QStringLiteral("ai8MeasuredTemperatureEdit")))
        {
            pv->setText(temperatureText(pageData.channel.measuredC));
        }
        break;
    case Ai8TemperatureControllerProtocol::Page::InputGroup:
        setCombo("ai8InputSpecCombo", pageData.input.inputType);
        setDouble("ai8ScaleLowSpin", pageData.input.scaleLow);
        setDouble("ai8ScaleHighSpin", pageData.input.scaleHigh);
        setSpin("ai8FilterSpin", pageData.input.filter);
        setSpin("ai8ChannelInputConfigSpin", pageData.input.channelInputGroup);
        setDouble("ai8MeasurementOffsetSpin", pageData.input.measurementOffset);
        setSpin("ai8CorrectionEntrySpin", pageData.input.correctionEntry);
        break;
    case Ai8TemperatureControllerProtocol::Page::OutputGroup:
        setCombo("ai8ControlActionCombo", pageData.output.controlAction);
        setDouble("ai8DeviationHighAlarmSpin", pageData.output.deviationHighAlarm);
        setDouble("ai8DeviationLowAlarmSpin", pageData.output.deviationLowAlarm);
        setDouble("ai8HysteresisSpin", pageData.output.hysteresis);
        setSpin("ai8OutputLowSpin", pageData.output.outputLowPercent);
        setSpin("ai8OutputHighSpin", pageData.output.outputHighPercent);
        setDouble("ai8OutputHighThresholdSpin", pageData.output.outputHighThreshold);
        setDouble("ai8RiseSlopeSpin", pageData.output.riseSlope);
        setDouble("ai8FallSlopeSpin", pageData.output.fallSlope);
        setDouble("ai8SetpointLowLimitSpin", pageData.output.setpointLowLimit);
        setDouble("ai8SetpointHighLimitSpin", pageData.output.setpointHighLimit);
        setSpin("ai8AlarmResetSpin", pageData.output.alarmResetFlags);
        break;
    case Ai8TemperatureControllerProtocol::Page::Global:
        setSpin("ai8DeviceAddressSpin", pageData.global.address);
        setCombo("ai8BaudCombo", pageData.global.baudRate);
        setSpin("ai8ControlChannelCountSpin", pageData.global.controlChannelCount);
        setDouble("ai8ControlCycleSpin", pageData.global.controlCycleS);
        if (!preserveEdit(run_state_combo_))
        {
            updateRunStateCombo(pageData.global.runStateRaw);
            run_state_combo_->setProperty("ai8CommittedValue", run_state_combo_->currentData());
        }
        setCombo("ai8ParameterLockCombo", (pageData.global.parameterLock & 0x0020) != 0 ? 32 : 0);
        setSpin("ai8SampleModeSpin", pageData.global.sampleMode);
        setSpin("ai8DecimalPointSpin", pageData.global.decimalPoint);
        setText("ai8LocalInputChannelCountEdit", QString::number(pageData.global.localInputChannelCount));
        setText("ai8ExpansionInputChannelCountEdit", QString::number(pageData.global.expansionInputChannelCount));
        setText("ai8CommonAlarmOutputEdit", decimalHexText(pageData.global.commonAlarmOutput, 4));
        setText("ai8IndependentAlarmChannelCountEdit",
                decimalHexText(pageData.global.independentAlarmChannelCount, 4));
        setText("ai8IndependentAlarmMaskEdit", decimalHexText(pageData.global.independentAlarmMask, 4));
        setText("ai8AlarmFunctionAEdit", decimalHexText(pageData.global.alarmFunctionA, 4));
        setText("ai8AlarmFunctionBEdit", decimalHexText(pageData.global.alarmFunctionB, 4));
        setText("ai8ParityFlagsEdit", decimalHexText(pageData.global.parityFlags, 4));
        setText("ai8AlarmPolarityEdit", decimalHexText(pageData.global.alarmPolarity, 4));
        setText("ai8ExtraHysteresisEdit", temperatureText(pageData.global.extraHysteresis));
        setText("ai8MainStatusEdit", decimalHexText(pageData.global.mainStatusRaw, 4));
        setText("ai8ModelFeatureEdit", hexText(pageData.global.modelFeature, 4));
        setText("ai8SerialNumberEdit", hexText(pageData.global.serialNumber, 8));
        setText("ai8OutputStartChannelEdit", decimalHexText(pageData.global.outputStartChannel, 4));
        setText("ai8HighResolutionFilterEdit", decimalHexText(pageData.global.highResolutionFilter, 4));
        setText("ai8Aif1Edit", decimalHexText(pageData.global.aif1, 4));
        setText("ai8Aif2Edit", decimalHexText(pageData.global.aif2, 4));
        setText("ai8P1faAif3Edit", decimalHexText(pageData.global.p1faAif3, 4));
        setText("ai8DifaEdit", decimalHexText(pageData.global.difa, 4));
        setText("ai8SpsrEdit", decimalHexText(pageData.global.spsr, 4));
        setText("ai8AtFunctionEdit", decimalHexText(pageData.global.atFunction, 4));
        setText("ai8AiflP1prEdit", decimalHexText(pageData.global.aiflP1pr, 4));
        setText("ai8P1tiOpsnEdit", decimalHexText(pageData.global.p1tiOpsn, 4));
        break;
    }
    if (pageData.page == Ai8TemperatureControllerProtocol::Page::Channel)
    {
        const int channelIndex = pageData.selection.channel - 1;
        if (std::isfinite(pageData.channel.measuredC))
        {
            const double sampleTimeSeconds =
                static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
            auto& history = measured_temperature_history_[static_cast<size_t>(channelIndex)];
            auto& timeHistory =
                measured_temperature_time_history_[static_cast<size_t>(channelIndex)];
            history.append(pageData.channel.measuredC);
            timeHistory.append(sampleTimeSeconds);
            while (history.size() > kAi8TemperatureHistoryLimit)
            {
                history.removeFirst();
                timeHistory.removeFirst();
            }
        }
    }
    updateAlarmStatusDisplay();
    updateTemperaturePlot();
}

void Ai8TemperatureControllerPanel::clearTemperatureHistory()
{
    for (auto& history : measured_temperature_history_) history.clear();
    for (auto& history : measured_temperature_time_history_) history.clear();
    updateTemperaturePlot();
}

void Ai8TemperatureControllerPanel::applyLiveData(
    const Ai8TemperatureControllerProtocol::LiveData& liveData, double sampleTimeSeconds)
{
    if (fpga_relay_) {
        const auto recordSp = [&](int index, double spValue) {
            if (index < 0 || index >= kAi8DisplayChannels || !std::isfinite(spValue)) return;
            if (sp_confirmed_[index]) {
                // Scan telemetry can still carry the SP preceding the page readback.
                if (std::abs(spValue - sp_actual_[index]) >= 0.05) return;
                sp_confirmed_[index] = false;
            }
            sp_actual_[index] = spValue;
            sp_known_[index] = true;
        };
        if (liveData.setpointsValid) {
            for (int i = 0; i < kAi8DisplayChannels; ++i) recordSp(i, liveData.setpointsC[static_cast<size_t>(i)]);
        }
        if (liveData.detailedChannel >= 1 && liveData.detailedChannel <= kAi8DisplayChannels) {
            recordSp(liveData.detailedChannel - 1, liveData.setpointC);
        }
    }
    const bool hadDetails=latest_live_data_.detailedChannel!=0;
    const auto previousTicks=latest_live_data_.sampleTicks;
    const bool previousTicksValid=latest_live_data_.sampleTicksValid;
    latest_live_data_ = liveData;
    emit calibrationStateChanged();
    if (liveData.valid)
    {
        if (sampleTimeSeconds < 0) sampleTimeSeconds = QDateTime::currentMSecsSinceEpoch() / 1000.0;
        for (int index = 0; index < kAi8DisplayChannels; ++index)
        {
            if(liveData.sampleTicksValid && previousTicksValid &&
                liveData.sampleTicks[index]==previousTicks[index])continue;
            const double measured = liveData.measuredC[static_cast<size_t>(index)];
            if (!std::isfinite(measured) || channelInputError(liveData, index) || instrumentSystemFault(liveData))
            {
                continue;
            }
            auto& history = measured_temperature_history_[static_cast<size_t>(index)];
            auto& timeHistory =
                measured_temperature_time_history_[static_cast<size_t>(index)];
            history.append(measured);
            timeHistory.append(sampleTimeSeconds);
            while (history.size() > kAi8TemperatureHistoryLimit)
            {
                history.removeFirst();
                timeHistory.removeFirst();
            }
        }
    }
    refreshFpgaSetpoint();
    updateMeasuredValue();
    if(hadDetails && !liveData.detailedChannel) {
        if(auto *sv=findChild<QLineEdit*>(QStringLiteral("ai8DisplayedSetpointEdit")))sv->clear();
    }
    if (auto *channel = findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin")); channel &&
        !liveData.alarmStatusValid && !channelMetadataKnown(liveData, channel->value() - 1))
        if (auto *alarm = findChild<QLineEdit *>(QStringLiteral("ai8ChannelAlarmStatusEdit")))
            alarm->setText(QStringLiteral("---"));
    if(auto *ch=findChild<QSpinBox*>(QStringLiteral("ai8ChannelSpin"));ch && liveData.detailedChannel==ch->value()) {
        if(auto *sp=findChild<QDoubleSpinBox*>(QStringLiteral("ai8SetpointSpin"));sp && !fpga_relay_ && !sp->hasFocus() && !sp->findChild<QLineEdit*>()->hasFocus()) {const QSignalBlocker block(sp);sp->setValue(liveData.setpointC);}
        if(auto *sv=findChild<QLineEdit*>(QStringLiteral("ai8DisplayedSetpointEdit")))sv->setText(QString::number(liveData.displayedSetpointC,'f',1)+QStringLiteral(" °C"));
        if(auto *op=findChild<QDoubleSpinBox*>(QStringLiteral("ai8ManualOutputSpin"));op && !op->hasFocus() && !op->findChild<QLineEdit*>()->hasFocus()) {const QSignalBlocker block(op);op->setValue(Ai8TemperatureControllerProtocol::decodeManualOutput(liveData.outputRaw));}
    }
    updateAlarmStatusDisplay();
    updateTemperaturePlot();
    emit outputStatusChanged();
}

void Ai8TemperatureControllerPanel::updateMeasuredValue()
{
    auto *edit = findChild<QLineEdit *>(QStringLiteral("ai8MeasuredTemperatureEdit"));
    auto *channelSpin = findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    if (!edit || !channelSpin)
    {
        return;
    }
    const int index = std::clamp(channelSpin->value(), 1,
                                 kAi8DisplayChannels) - 1;
    edit->setText(latest_live_data_.valid && !channelInputError(latest_live_data_, index) &&
            !instrumentSystemFault(latest_live_data_) &&
            std::isfinite(latest_live_data_.measuredC[static_cast<size_t>(index)])
        ? QString::number(latest_live_data_.measuredC[static_cast<size_t>(index)], 'f', 1) +
              QStringLiteral(" °C")
        : QStringLiteral("---"));
}

void Ai8TemperatureControllerPanel::updateAlarmStatusDisplay()
{
    auto *edit = findChild<QLineEdit *>(QStringLiteral("ai8ChannelAlarmStatusEdit"));
    auto *channelSpin = findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    if (!edit || !channelSpin)
    {
        return;
    }
    edit->setToolTip(instrumentStatusText(latest_live_data_, english_));
    if(latest_live_data_.detailedChannel==channelSpin->value()) {
        edit->setText(decimalHexText(latest_live_data_.alarmRaw,2));return;
    }
    if (!latest_live_data_.alarmStatusValid &&
        !channelMetadataKnown(latest_live_data_, std::clamp(channelSpin->value(), 1,
            kAi8DisplayChannels) - 1))
    {
        if(latest_live_data_.detailedChannel || latest_live_data_.mainStatusValid)
            edit->setText(QStringLiteral("---"));
        return;
    }
    const int channel = std::clamp(channelSpin->value(),
                                   1,
                                   kAi8DisplayChannels);
    const int registerIndex = (channel - 1) / 2;
    const quint8 status = Ai8TemperatureControllerProtocol::decodeChannelAlarmStatus(
        latest_live_data_.alarmStatusRegisters[static_cast<size_t>(registerIndex)],
        channel);
    edit->setText(decimalHexText(status, 2));
}

void Ai8TemperatureControllerPanel::updatePlotView()
{
    if (!multi_plot_view_) return;
    const bool multiple = plot_view_button_->isChecked();
    const QString hint = multiple
        ? (english_ ? QStringLiteral("Show selected channel") : QStringLiteral("切换为当前通道单视图"))
        : (english_ ? QStringLiteral("Show all 6 channels (2 × 3)") : QStringLiteral("切换为六通道多视图（两行三列）"));
    VaporView::Ground::Widgets::updateTemperaturePlotViewButton(plot_view_button_, hint);
    plot_view_stack_->setCurrentIndex(multiple ? 1 : 0);
    for (int i = 0; i < kAi8DisplayChannels; ++i) {
        channel_plots_[i]->setEnglish(english_);
    }
    updateTemperaturePlot();
    updateGeometry();
}

void Ai8TemperatureControllerPanel::updateTemperaturePlot()
{
    if (!temperature_plot_)
    {
        return;
    }
    auto *channelSpin = findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    auto *setpointSpin = findChild<QDoubleSpinBox *>(QStringLiteral("ai8SetpointSpin"));
    if (!channelSpin)
    {
        return;
    }
    const int channelIndex = std::clamp(
        channelSpin->value(), 1, kAi8DisplayChannels) - 1;
    using namespace Ai8TemperatureControllerProtocol;
    for (int i = 0; i < kAi8DisplayChannels; ++i) {
        if (!channel_plots_[i]) continue;
        const auto& live = latest_live_data_;
        const bool detailed = live.detailedChannel == i + 1;
        const auto state = detailed ? decodeChannelControlState(quint16(live.controlRaw) << 8, 1) : live.controlStates[i];
        const int alarm = detailed ? live.alarmRaw : decodeChannelAlarmStatus(live.alarmStatusRegisters[i / 2], i + 1);
        const QString badge = QStringLiteral("CH%1 · %2").arg(i + 1).arg(
            channelStatusText(state, alarm & 0x1f, instrumentSystemFault(live), english_));
        channel_plots_[i]->setCornerBadgeText(badge);
        if (i == channelIndex) temperature_plot_->setCornerBadgeText(badge);
        const double target = latest_live_data_.setpointsValid ? latest_live_data_.setpointsC[i]
            : latest_live_data_.detailedChannel == i + 1 ? latest_live_data_.setpointC
            : sp_known_[i] ? sp_actual_[i] : std::numeric_limits<double>::quiet_NaN();
        channel_plots_[i]->setTargetTemperature(target);
        channel_plots_[i]->setSamples(measured_temperature_history_[i]);
        channel_plots_[i]->setSampleTimes(measured_temperature_time_history_[i]);
    }
    temperature_plot_->setChannelIndex(channelIndex);
    temperature_plot_->setTargetTemperature(
        setpointSpin ? setpointSpin->value() : std::numeric_limits<double>::quiet_NaN());
    temperature_plot_->setSamples(measured_temperature_history_[static_cast<size_t>(channelIndex)]);
    temperature_plot_->setSampleTimes(
        measured_temperature_time_history_[static_cast<size_t>(channelIndex)]);
}

Ai8TemperatureOverviewPanel::Ai8TemperatureOverviewPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ai8TemperatureOverviewPanel"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *layout = new QGridLayout(this);
    layout->setContentsMargins(kAi8OverviewHorizontalPadding,
                               kAi8OverviewVerticalPadding,
                               kAi8OverviewHorizontalPadding,
                               kAi8OverviewVerticalPadding);
    layout->setHorizontalSpacing(kAi8OverviewCellGap);
    layout->setVerticalSpacing(kAi8OverviewCellGap);

    for (int index = 0; index < kAi8DisplayChannels; ++index)
    {
        auto *cell = new QFrame(this);
        cell->setObjectName(QStringLiteral("ai8TemperatureOverviewCell"));
        cell->setProperty("channelIndex", index);
        cell->setFrameShape(QFrame::NoFrame);
        cell->setAttribute(Qt::WA_StyledBackground, true);
        cell->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        auto *cellLayout = new QGridLayout(cell);
        cellLayout->setContentsMargins(4, 1, 4, 1);
        cellLayout->setHorizontalSpacing(2);
        cellLayout->setVerticalSpacing(2);
        cellLayout->setColumnStretch(3, 1);

        auto *channelLabel = new QLabel(cell);
        channelLabel->setObjectName(QStringLiteral("ai8TemperatureOverviewChannelLabel"));
        channelLabel->setProperty("channelIndex", index);
        channelLabel->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        channelLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::MinimumExpanding);
        cellLayout->addWidget(channelLabel, 0, 0, 3, 1);

        auto *divider = new QFrame(cell);
        divider->setObjectName(QStringLiteral("ai8TemperatureOverviewDivider"));
        divider->setFixedWidth(1);
        cellLayout->addWidget(divider, 0, 1, 3, 1);

        auto *targetCaption = new QLabel(cell);
        auto *currentCaption = new QLabel(cell);
        for (QLabel *caption : {targetCaption, currentCaption})
            caption->setObjectName(QStringLiteral("ai8TemperatureOverviewCaptionLabel"));
        cellLayout->addWidget(targetCaption, 0, 2);
        cellLayout->addWidget(currentCaption, 1, 2);

        auto *targetLabel = new OverviewTemperatureLabel(cell);
        targetLabel->setObjectName(QStringLiteral("ai8TemperatureOverviewTargetLabel"));
        targetLabel->setProperty("channelIndex", index);
        targetLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        cellLayout->addWidget(targetLabel, 0, 3);

        auto *valueLabel = new OverviewTemperatureLabel(cell);
        valueLabel->setObjectName(QStringLiteral("ai8TemperatureOverviewValueLabel"));
        valueLabel->setProperty("channelIndex", index);
        valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        cellLayout->addWidget(valueLabel, 1, 3);

        auto *statusLabel = new QLabel(cell);
        statusLabel->setObjectName(QStringLiteral("ai8TemperatureOverviewStatusLabel"));
        statusLabel->setProperty("channelIndex", index);
        statusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        cellLayout->addWidget(statusLabel, 2, 2, 1, 2);
        status_labels_[static_cast<size_t>(index)] = statusLabel;

        channel_labels_[static_cast<size_t>(index)] = channelLabel;
        value_labels_[static_cast<size_t>(index)] = valueLabel;
        target_labels_[static_cast<size_t>(index)] = targetLabel;
        target_captions_[static_cast<size_t>(index)] = targetCaption;
        current_captions_[static_cast<size_t>(index)] = currentCaption;
        layout->addWidget(cell, index / kAi8ColumnCount, index % kAi8ColumnCount);
    }
    for (int column = 0; column < kAi8ColumnCount; ++column)
    {
        layout->setColumnStretch(column, 1);
    }
    layout->setRowStretch(0, 1);
    layout->setRowStretch(1, 1);

    refreshLabels();
}

void Ai8TemperatureOverviewPanel::setEnglish(bool english)
{
    english_ = english;
    refreshLabels();
}

void Ai8TemperatureOverviewPanel::applyLiveData(
    const Ai8TemperatureControllerProtocol::LiveData& liveData)
{
    latest_live_data_ = liveData;
    using namespace Ai8TemperatureControllerProtocol;
    for (int index = 0; index < kAi8DisplayChannels; ++index)
    {
        const bool known = channelMetadataKnown(liveData, index);
        if (!known && !liveData.alarmStatusValid &&
            (!liveData.valid || !std::isfinite(liveData.measuredC[index])))
        {
            control_states_[index] = ChannelControlState::Unknown;
            alarm_states_[index] = -1;
            continue;
        }
        if (known) control_states_[index] = liveData.controlStates[index];
        if (liveData.alarmStatusValid || known)
            alarm_states_[index] = decodeChannelAlarmStatus(liveData.alarmStatusRegisters[index / 2], index + 1);
        if (liveData.detailedChannel == index + 1)
        {
            control_states_[index] = decodeChannelControlState(quint16(liveData.controlRaw) << 8, 1);
            alarm_states_[index] = liveData.alarmRaw;
        }
    }
    refreshLabels();
}

void Ai8TemperatureOverviewPanel::refreshLabels()
{
    const bool systemFault = instrumentSystemFault(latest_live_data_);
    const QString instrumentStatus = instrumentStatusText(latest_live_data_, english_);
    setToolTip(instrumentStatus);
    for (int index = 0; index < kAi8DisplayChannels; ++index)
    {
        QLabel *channelLabel = channel_labels_[static_cast<size_t>(index)];
        QLabel *valueLabel = value_labels_[static_cast<size_t>(index)];
        if (!channelLabel || !valueLabel)
        {
            continue;
        }

        const QString channelText = english_ ? QStringLiteral("CH\n%1").arg(index + 1)
                                             : QStringLiteral("通\n道\n%1").arg(index + 1);
        QLabel *targetLabel = target_labels_[static_cast<size_t>(index)];
        target_captions_[static_cast<size_t>(index)]->setText(english_ ? QStringLiteral("Target") : QStringLiteral("目标"));
        current_captions_[static_cast<size_t>(index)]->setText(english_ ? QStringLiteral("Current") : QStringLiteral("当前"));
        const double target = latest_live_data_.setpointsValid
            ? latest_live_data_.setpointsC[static_cast<size_t>(index)]
            : latest_live_data_.detailedChannel == index + 1 ? latest_live_data_.setpointC
            : std::numeric_limits<double>::quiet_NaN();
        targetLabel->setText(std::isfinite(target)
            ? temperatureText(target) : QStringLiteral("---"));
        targetLabel->setAccessibleName(english_
            ? QStringLiteral("Channel %1 target temperature %2").arg(index + 1).arg(targetLabel->text())
            : QStringLiteral("通道 %1 目标温度 %2").arg(index + 1).arg(targetLabel->text()));
        const double measured = latest_live_data_.measuredC[static_cast<size_t>(index)];
        const bool available = latest_live_data_.valid && std::isfinite(measured) &&
            !channelInputError(latest_live_data_, index) && !systemFault;
        using Ai8TemperatureControllerProtocol::ChannelControlState;
        const bool known = alarm_states_[index] >= 0 || control_states_[index] != ChannelControlState::Unknown;
        // The channel status byte defines alarms in bits 0..4; bits 5..7 are reserved.
        const int alarms = alarm_states_[index] < 0 ? 0 : alarm_states_[index] & 0x1f;
        const QString stateText = channelStatusText(control_states_[index], alarms, systemFault && known, english_);
        status_labels_[index]->setText(stateText);
        QString statusTooltip = QString(english_ ? "Channel %1 status: %2; alarm: %3" : "通道%1状态：%2；告警：%3")
            .arg(index + 1).arg(stateText, alarm_states_[index] < 0 ? QStringLiteral("—")
                : QStringLiteral("0x%1").arg(alarm_states_[index], 2, 16, QLatin1Char('0')));
        if (!instrumentStatus.isEmpty()) statusTooltip += QStringLiteral("\n") + instrumentStatus;
        status_labels_[index]->setToolTip(statusTooltip);
        const QString statusStyle = QStringLiteral("color: %1;")
            .arg(appThemeColor(alarms != 0 || (systemFault && known) ? AppThemeColor::ToolbarRed
                : AppThemeColor::Text, VaporView::isDarkThemeEnabled()).name());
        if (status_labels_[index]->styleSheet() != statusStyle) status_labels_[index]->setStyleSheet(statusStyle);
        const QString valueText = available
            ? temperatureText(measured)
            : QStringLiteral("---");
        QWidget *cell = valueLabel->parentWidget();
        const QString temperatureState = !available ? QStringLiteral("unavailable")
            : measured > 60.0 ? QStringLiteral("hot")
            : measured > 40.0 ? QStringLiteral("warm") : QStringLiteral("normal");
        if (cell->property("available") != QVariant(available))
        {
            cell->setProperty("available", available);
            cell->style()->unpolish(cell);
            cell->style()->polish(cell);
            cell->update();
        }
        if (valueLabel->property("temperatureState").toString() != temperatureState)
        {
            valueLabel->setProperty("temperatureState", temperatureState);
            valueLabel->style()->unpolish(valueLabel);
            valueLabel->style()->polish(valueLabel);
            valueLabel->update();
        }
        channelLabel->setText(channelText);
        valueLabel->setText(valueText);
        valueLabel->setProperty("displayText", valueText);
        valueLabel->setAccessibleName(
            english_ ? QStringLiteral("Channel %1 current temperature %2").arg(index + 1).arg(valueText)
                     : QStringLiteral("通道 %1 当前温度 %2").arg(index + 1).arg(valueText));
    }
}

} // namespace VaporView::Ground::Widgets
