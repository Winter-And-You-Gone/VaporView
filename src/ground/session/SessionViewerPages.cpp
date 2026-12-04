#include "ground/session/SessionViewerPages.h"
#include "RemoteCalibrationWaveform.h"
#include "shared/diagnostics/UiStallTracer.h"

#include "ground/session/SessionIndex.h"
#include "ground/session/SessionViewerWidgets.h"
#include "ground/widgets/CustomTitleBar.h"
#include "ground/widgets/RangeSelectionAxisWidget.h"
#include "ground/widgets/SegmentedSwitchButton.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/SingleLevelPopupMenu.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QStyleOptionButton>
#include <QTableView>
#include <QTimeZone>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace VaporView::Ground::SessionUi
{
using VaporView::AppThemeColor;
using VaporView::appThemeColor;

namespace
{

constexpr int kMinimumVisibleCsvRows = 5;

class SessionFrameSlider final : public QSlider
{
public:
    explicit SessionFrameSlider(Qt::Orientation orientation, QWidget *parent)
        : QSlider(orientation, parent)
        , time_label_(new QLabel(QStringLiteral("---"), this))
        , index_label_(new QLabel(QStringLiteral("---"), this))
        , title_label_(new QLabel(this))
    {
        setObjectName(QStringLiteral("sessionViewerFrameSlider"));
        time_label_->setObjectName(QStringLiteral("sessionViewerFrameTimeLabel"));
        index_label_->setObjectName(QStringLiteral("sessionViewerFrameIndexLabel"));
        title_label_->setObjectName(QStringLiteral("fieldLabel"));
        title_label_->setAttribute(Qt::WA_TransparentForMouseEvents);
        for (QLabel *label : {time_label_, index_label_})
        {
            label->setAlignment(Qt::AlignCenter);
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
            label->setStyleSheet(QStringLiteral("background: transparent; border: none; padding: 0px; margin: 0px;"));
        }
        connect(this, &QSlider::valueChanged, this, &SessionFrameSlider::updateAnnotations);
        connect(this, &QSlider::sliderMoved, this, &SessionFrameSlider::updateAnnotations);
        updateGeometryStyle();
    }

    void setTitle(const QString& text)
    {
        title_label_->setText(text);
        updateAnnotations();
    }

    void setTimestamp(quint64 timestampUs)
    {
        const QDateTime time = QDateTime::fromMSecsSinceEpoch(timestampUs / 1000ULL, QTimeZone::UTC).toLocalTime();
        time_label_->setText(timestampUs == 0 ? QStringLiteral("---")
            : time.toString(QStringLiteral("HH:mm:ss")) + QStringLiteral(".%1").arg(timestampUs % 1000000ULL, 6, 10, QLatin1Char('0')));
        time_label_->setToolTip(timestampUs == 0 ? QString()
            : time.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) + QStringLiteral(".%1").arg(timestampUs % 1000000ULL, 6, 10, QLatin1Char('0')));
        updateAnnotations();
    }

    void updateGeometryStyle()
    {
        for (QLabel *label : {time_label_, index_label_})
            label->setFont(numericFontFrom(parentWidget()->font()));
        const QFontMetrics metrics = time_label_->fontMetrics();
        const int diameter = std::max(16, metrics.height());
        const int thickness = std::max(2, diameter / 5);
        const QMargins margins = sessionPlotHorizontalMargins(this);
        // Groove margins are included in Qt's mouse range but excluded from
        // handle placement. Position the groove itself so both ranges agree.
        const QString geometry = QStringLiteral(
            "QSlider#sessionViewerFrameSlider { min-height: %1px; max-height: %1px; }"
            "QSlider#sessionViewerFrameSlider::groove:horizontal { border: none; height: %2px; position: absolute; right: %3px; left: %4px; margin: 0px; }"
            "QSlider#sessionViewerFrameSlider::handle:horizontal { border: none; width: %5px; margin: -%6px 0px; }")
            .arg(diameter + 2 * (metrics.height() + 4)).arg(thickness)
            .arg(margins.right() - diameter / 2).arg(margins.left() - diameter / 2)
            .arg(diameter).arg((diameter - thickness) / 2);
        if (styleSheet() != geometry)
            setStyleSheet(geometry);
        updateAnnotations();
        update();
    }

    void updateAnnotations()
    {
        index_label_->setText(maximum() > 0 ? QString::number(sliderPosition()) : QStringLiteral("---"));
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        title_label_->adjustSize();
        title_label_->move(0, handle.center().y() - title_label_->height() / 2);
        for (QLabel *label : {time_label_, index_label_})
        {
            label->setFont(numericFontFrom(parentWidget()->font()));
            const int labelWidth = std::min(width(), label->fontMetrics().horizontalAdvance(label->text()) + 4);
            const int labelHeight = label->fontMetrics().height();
            const int x = std::clamp(qRound(QRectF(handle).center().x() - labelWidth / 2.0), 0, width() - labelWidth);
            const int y = label == time_label_ ? handle.top() - labelHeight - 4 : handle.bottom() + 4;
            label->setGeometry(x, y, labelWidth, labelHeight);
        }
    }

protected:
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::Wheel)
        {
            event->ignore();
            return false;
        }
        const bool handled = QSlider::event(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            updateGeometryStyle();
        else if (event->type() == QEvent::Resize)
            updateAnnotations();
        if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverMove ||
            event->type() == QEvent::HoverLeave)
        {
            // The base slider only updates the old handle rectangle on hover.
            // Our enlarged circle also needs the newly exposed edges painted.
            update();
        }
        return handled;
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        dragOffset_ = 0;
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        if (event->button() == Qt::LeftButton && handle.contains(event->position().toPoint())) {
            dragOffset_ = event->position().x() - handle.center().x();
            forwardDragEvent(event);
        } else QSlider::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (isSliderDown() && dragOffset_ != 0) forwardDragEvent(event);
        else QSlider::mouseMoveEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &option,
                                                     QStyle::SC_SliderGroove, this);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option,
                                                     QStyle::SC_SliderHandle, this);
        QStyleOptionSlider endpoint = option;
        endpoint.sliderPosition = option.minimum;
        const qreal start = QRectF(style()->subControlRect(QStyle::CC_Slider, &endpoint,
                                                          QStyle::SC_SliderHandle, this)).center().x();
        endpoint.sliderPosition = option.maximum;
        const qreal end = QRectF(style()->subControlRect(QStyle::CC_Slider, &endpoint,
                                                        QStyle::SC_SliderHandle, this)).center().x();
        QRectF track(groove);
        track.setLeft(std::min(start, end));
        track.setRight(std::max(start, end));
        const bool dark = VaporView::isDarkThemeEnabled();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(appThemeColor(AppThemeColor::BorderStrong, dark));
        painter.drawRoundedRect(track, track.height() / 2.0, track.height() / 2.0);
        // Keep Qt's positioning and hit area fixed; only the painted circle grows.
        const bool active = isSliderDown() ||
            ((option.state & QStyle::State_MouseOver) &&
             (option.activeSubControls & QStyle::SC_SliderHandle));
        const qreal diameter = std::min(handle.width(), handle.height()) * (active ? 1.0 : 0.7);
        const QPointF center = QRectF(handle).center();
        painter.setBrush(appThemeColor(AppThemeColor::Primary, dark));
        painter.drawEllipse(QRectF(center.x() - diameter / 2.0, center.y() - diameter / 2.0,
                                  diameter, diameter));
    }

private:
    void forwardDragEvent(QMouseEvent *event)
    {
        const QPointF adjusted = event->position() - QPointF(dragOffset_, 0);
        QMouseEvent translated(event->type(), adjusted, event->globalPosition(), event->button(), event->buttons(), event->modifiers());
        if (event->type() == QEvent::MouseButtonPress) QSlider::mousePressEvent(&translated);
        else QSlider::mouseMoveEvent(&translated);
        event->setAccepted(translated.isAccepted());
    }
    qreal dragOffset_ = 0;
    QLabel *time_label_;
    QLabel *index_label_;
    QLabel *title_label_;
};

class SessionCsvTableView final : public QTableView
{
public:
    using QTableView::QTableView;

protected:
    void updateGeometries() override
    {
        const int scrollPosition = verticalScrollBar()->value();
        QTableView::updateGeometries();
        if (!model() || model()->rowCount() < 2)
        {
            return;
        }
        // Keep enough range to place the final highlighted pair at the top,
        // even when the viewport has more rows than the pair itself.
        verticalScrollBar()->setMaximum(
            std::max(verticalScrollBar()->maximum(),
                     verticalHeader()->sectionPosition(model()->rowCount() - 2)));
        verticalScrollBar()->setValue(scrollPosition);
    }
};

QString fixedTextField(const QString& text, int width, Qt::Alignment alignment = Qt::AlignRight)
{
    const int targetWidth = std::max(width, static_cast<int>(text.size()));
    return alignment == Qt::AlignLeft
        ? text.leftJustified(targetWidth, QLatin1Char(' '))
        : text.rightJustified(targetWidth, QLatin1Char(' '));
}

QString fixedIntegerField(qulonglong value, int width)
{
    return fixedTextField(QString::number(value), width);
}

QString fixedDecimalField(double value, int decimals, int width)
{
    return std::isfinite(value)
        ? fixedTextField(QString::number(value, 'f', decimals), width)
        : fixedTextField(QStringLiteral("---"), width);
}

QString fixedSignedDecimalField(double value, int decimals, int width)
{
    if (!std::isfinite(value))
    {
        return fixedTextField(QStringLiteral("---"), width, Qt::AlignLeft);
    }
    QString text = QString::number(value, 'f', decimals);
    if (!text.startsWith(QLatin1Char('-')) && !text.startsWith(QLatin1Char('+')))
    {
        text.prepend(QLatin1Char(' '));
    }
    return text.leftJustified(std::max(width, static_cast<int>(text.size())), QLatin1Char(' '));
}

QString formatTimestampUs(quint64 timestampUs)
{
    if (timestampUs == 0)
    {
        return QObject::tr("N/A");
    }
    const qint64 millis = static_cast<qint64>(timestampUs / 1000ULL);
    const int micros = static_cast<int>(timestampUs % 1000000ULL);
    return QStringLiteral("%1.%2")
        .arg(QDateTime::fromMSecsSinceEpoch(millis, QTimeZone::UTC)
                 .toLocalTime()
                 .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")))
        .arg(micros, 6, 10, QChar('0'));
}

QString formatSignedDeltaMs(qint64 deltaUs)
{
    const double deltaMs = static_cast<double>(deltaUs) / 1000.0;
    return QStringLiteral("%1%2 ms")
        .arg(deltaMs >= 0.0 ? QStringLiteral("+") : QString())
        .arg(QString::number(deltaMs, 'f', 3));
}

QString formatOptionalValue(double value, int decimals, int width, const QString& unit)
{
    const QString number = std::isfinite(value)
        ? QString::number(value, 'f', decimals).rightJustified(width, QLatin1Char(' '))
        : QStringLiteral("---").rightJustified(width, QLatin1Char(' '));
    return QStringLiteral("%1 %2").arg(number, unit);
}

}  // namespace

QString formatSessionMeasuredRateText(
    const QVector<quint64>& timestampsUs,
    int metadataRateHz,
    const QString& metadataMode,
    bool english)
{
    const double measuredRateHz = Session::measuredRateHz(timestampsUs);
    if (measuredRateHz > 0.0)
    {
        return QStringLiteral("%1 Hz").arg(QString::number(
            measuredRateHz,
            'f',
            measuredRateHz >= 10.0 ? 2 : 3));
    }
    const int validCount = static_cast<int>(std::count_if(
        timestampsUs.cbegin(), timestampsUs.cend(),
        [](quint64 timestampUs) { return timestampUs != 0; }));
    if (validCount == 1)
    {
        return english ? QStringLiteral("Single frame") : QStringLiteral("仅 1 条数据");
    }
    if (metadataMode == QStringLiteral("per_frame"))
    {
        return english ? QStringLiteral("Per-frame") : QStringLiteral("逐帧导出");
    }
    return metadataRateHz > 0
        ? QStringLiteral("%1 Hz").arg(metadataRateHz)
        : QStringLiteral("---");
}

namespace
{
class SessionActionSeparator final : public QFrame
{
public:
    using QFrame::QFrame;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), VaporView::appThemeColor(VaporView::AppThemeColor::Border,
                                                        VaporView::isDarkThemeEnabled()));
    }
};

class SessionActionButton final : public QPushButton
{
public:
    using QPushButton::QPushButton;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        QPixmap pixmap = icon().pixmap(iconSize() * devicePixelRatioF());
        pixmap.setDevicePixelRatio(devicePixelRatioF());
        QPainter tint(&pixmap);
        tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
        tint.fillRect(pixmap.rect(), VaporView::appThemeColor(VaporView::AppThemeColor::Primary, VaporView::isDarkThemeEnabled()));
        tint.end();
        option.icon = QIcon(pixmap);
        QPainter painter(this);
        if (isEnabled() && (underMouse() || isDown()))
        {
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(VaporView::appThemeColor(VaporView::AppThemeColor::TitleBarHover,
                                                     VaporView::isDarkThemeEnabled()));
            painter.drawRoundedRect(rect(), 6, 6);
        }
        style()->drawControl(QStyle::CE_PushButtonLabel, &option, &painter, this);
    }
};
}

SessionOverviewWidget::SessionOverviewWidget(QWidget *parent)
    : QWidget(parent)
    , session_controls_(new QWidget(this))
    , session_path_label_(new QLabel(session_controls_))
    , session_path_edit_(new QLineEdit(session_controls_))
    , choose_session_btn_(new SessionActionButton(this))
    , reload_btn_(new SessionActionButton(this))
    , clear_view_btn_(new SessionActionButton(this))
    , status_label_(new QLabel(this))
    , summary_group_(new QGroupBox(this))
    , summary_layout_(new QGridLayout(summary_group_))
{
    setObjectName(QStringLiteral("sessionOverviewWidget"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    session_controls_->setObjectName(QStringLiteral("sessionViewerSessionControls"));
    auto *controlLayout = new QHBoxLayout(session_controls_);
    controlLayout->setContentsMargins(0, 0, 0, 0);
    controlLayout->setSpacing(6);
    session_path_label_->setObjectName(QStringLiteral("sessionViewerPathLabel"));
    controlLayout->addWidget(session_path_label_);
    session_path_edit_->setObjectName(QStringLiteral("sessionViewerSessionPath"));
    session_path_edit_->setReadOnly(false);
    session_path_edit_->setMinimumWidth(60);
    session_path_edit_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    controlLayout->addWidget(session_path_edit_, 1);
    choose_session_btn_->setObjectName(QStringLiteral("sessionViewerOpenButton"));
    reload_btn_->setObjectName(QStringLiteral("sessionViewerReloadButton"));
    clear_view_btn_->setObjectName(QStringLiteral("sessionViewerClearButton"));
    for (auto *button : {choose_session_btn_, reload_btn_, clear_view_btn_})
    {
        button->setFixedSize(36, 36);
        button->setIconSize(QSize(22, 22));
        button->setStyleSheet(QStringLiteral("QPushButton { padding: 4px; background: transparent; border: none; } QPushButton:hover, QPushButton:pressed, QPushButton:disabled { background: transparent; }"));
        controlLayout->addWidget(button);
    }
    choose_session_btn_->setIcon(QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/lucide/folder-open.svg")));
    reload_btn_->setIcon(QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/lucide/refresh-cw.svg")));
    clear_view_btn_->setIcon(QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/lucide/trash-2.svg")));
    auto *separator = new SessionActionSeparator(session_controls_);
    separator->setObjectName(QStringLiteral("titleBarSeparator"));
    separator->setFixedSize(1, 28);
    controlLayout->addWidget(separator, 0, Qt::AlignVCenter);
    layout->addWidget(session_controls_);
    status_label_->setObjectName(QStringLiteral("sessionViewerStatusLabel"));
    status_label_->setWordWrap(true);
    status_label_->setFocusPolicy(Qt::StrongFocus);
    status_label_->setTextFormat(Qt::PlainText);
    status_row_ = new QWidget(this);
    status_row_->setObjectName("sessionViewerStatusRow");
    status_row_->setAttribute(Qt::WA_StyledBackground);
    auto *statusLayout = new QHBoxLayout(status_row_);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    statusLayout->addWidget(status_label_, 1);
    retry_ = new QPushButton(status_row_);
    retry_->setObjectName("remoteWaveRetry");
    retry_->setAutoDefault(false);
    retry_->hide();
    statusLayout->addWidget(retry_);
    connect(retry_, &QPushButton::clicked, this, &SessionOverviewWidget::retryRequested);
    layout->addWidget(status_row_);

    summary_group_->setObjectName(QStringLiteral("sensorGroupBox"));
    remote_summary_title_ = new QLabel(summary_group_);
    remote_summary_title_->setObjectName("sectionTitleLabel");
    remote_summary_title_->hide();
    summary_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    summary_layout_->setContentsMargins(8, 28, 8, 8);
    summary_layout_->setHorizontalSpacing(8);
    summary_layout_->setVerticalSpacing(4);
    auto createSummaryRow = [this](QLabel*& title, QLabel*& value) {
        title = new QLabel(summary_group_);
        title->setObjectName(QStringLiteral("fieldLabel"));
        title->setMinimumWidth(64);
        title->setMaximumWidth(156);
        title->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        value = new QLabel(QStringLiteral("---"), summary_group_);
        value->setObjectName(QStringLiteral("valueLabel"));
        value->setMinimumWidth(120);
        value->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        value->setWordWrap(true);
    };
    createSummaryRow(session_name_title_, session_name_value_);
    createSummaryRow(recording_origin_title_, recording_origin_value_);
    createSummaryRow(start_time_title_, start_time_value_);
    createSummaryRow(end_time_title_, end_time_value_);
    createSummaryRow(duration_title_, duration_value_);
    createSummaryRow(sensor_export_rate_title_, sensor_export_rate_value_);
    createSummaryRow(sensor_rows_title_, sensor_rows_value_);
    createSummaryRow(waveform_export_rate_title_, waveform_export_rate_value_);
    createSummaryRow(waveform_files_title_, waveform_files_value_);
    createSummaryRow(waveform_frames_title_, waveform_frames_value_);
    createSummaryRow(ppk_status_title_, ppk_status_value_);
    createSummaryRow(navigation_source_title_, navigation_source_value_);
    ppk_status_value_->setObjectName(QStringLiteral("sessionPpkSummaryStatus"));
    navigation_source_value_->setObjectName(QStringLiteral("sessionPpkSummarySource"));
    layout->addWidget(summary_group_);

    connect(choose_session_btn_, &QPushButton::clicked, this, &SessionOverviewWidget::chooseSessionRequested);
    connect(reload_btn_, &QPushButton::clicked, this, &SessionOverviewWidget::reloadRequested);
    connect(clear_view_btn_, &QPushButton::clicked, this, &SessionOverviewWidget::clearRequested);
    setEnglish(false);
    relayoutSummaryFields();
}

void SessionOverviewWidget::setEnglish(bool english)
{
    session_path_label_->setText(english ? QStringLiteral("Path:") : QStringLiteral("路径:"));
    choose_session_btn_->setToolTip(english ? QStringLiteral("Open Data") : QStringLiteral("打开数据"));
    reload_btn_->setToolTip(english ? QStringLiteral("Reload") : QStringLiteral("重新加载"));
    clear_view_btn_->setToolTip(english ? QStringLiteral("Clear Page") : QStringLiteral("清空页面"));
    for (auto *button : {choose_session_btn_, reload_btn_, clear_view_btn_})
        button->setAccessibleName(button->toolTip());
    summary_group_->setTitle(english ? QStringLiteral("Data Summary") : QStringLiteral("数据概览"));
    if (remote_mode_) {
        remote_summary_title_->setText(summary_group_->title());
        session_name_title_->setText(english ? "File:" : "文件:");
        recording_origin_title_->setText(english ? "Origin:" : "记录来源:");
        start_time_title_->setText(english ? "Waveform:" : "波形类型:");
        end_time_title_->setText(english ? "Link:" : "链路状态:");
        duration_title_->setText(english ? "Cycle:" : "当前周期:");
        sensor_export_rate_title_->setText(english ? "Cycle size:" : "单周期点数:");
        sensor_rows_title_->setText(english ? "Segment:" : "当前段范围:");
        waveform_export_rate_title_->setText(english ? "Extrema:" : "本段极值:");
        retry_->setText(english ? "Retry" : "重试");
        relayoutSummaryFields();
        return;
    }
    session_name_title_->setText(english ? QStringLiteral("Session:") : QStringLiteral("会话:"));
    recording_origin_title_->setText(english ? QStringLiteral("Origin:") : QStringLiteral("记录来源:"));
    start_time_title_->setText(english ? QStringLiteral("Start:") : QStringLiteral("开始时间:"));
    end_time_title_->setText(english ? QStringLiteral("End:") : QStringLiteral("结束时间:"));
    duration_title_->setText(english ? QStringLiteral("Duration:") : QStringLiteral("记录时间:"));
    sensor_export_rate_title_->setText(english ? QStringLiteral("CSV Rate:") : QStringLiteral("设备CSV文件记录频率:"));
    sensor_rows_title_->setText(english ? QStringLiteral("Sensor Rows:") : QStringLiteral("传感器行数:"));
    waveform_export_rate_title_->setText(english ? QStringLiteral("Selected wave rate:") : QStringLiteral("当前波形频率:"));
    waveform_files_title_->setText(english ? QStringLiteral("Wave Files:") : QStringLiteral("波形文件数:"));
    waveform_frames_title_->setText(english ? QStringLiteral("Session wave frames:") : QStringLiteral("会话波形总数:"));
    ppk_status_title_->setText(english ? QStringLiteral("PPK Status:") : QStringLiteral("PPK 状态:"));
    navigation_source_title_->setText(english ? QStringLiteral("Navigation source:") : QStringLiteral("导航来源:"));
    relayoutSummaryFields();
}

void SessionOverviewWidget::setRemoteMode(bool active, bool english)
{
    remote_mode_ = active;
    remote_summary_title_->setVisible(active);
    summary_layout_->setContentsMargins(8, active ? 6 : 28, 8, 8);
    summary_group_->setStyleSheet(active ? "QGroupBox#sensorGroupBox::title {height:0px; color:transparent;}" : "");
    setStatusToolTip({});
    for (auto *label : {waveform_files_title_, waveform_files_value_, waveform_frames_title_, waveform_frames_value_,
                        ppk_status_title_, ppk_status_value_, navigation_source_title_, navigation_source_value_})
        label->setVisible(!active);
    session_path_edit_->setReadOnly(active);
    session_name_value_->setWordWrap(!active);
    session_name_value_->setSizePolicy(active ? QSizePolicy::Ignored : QSizePolicy::Expanding, QSizePolicy::Preferred);
    status_row_->layout()->setContentsMargins(active ? 8 : 0, active ? 3 : 0, active ? 8 : 0, active ? 3 : 0);
    if (!active) {
        session_name_value_->setToolTip({});
        end_time_value_->setStyleSheet({});
        status_row_->setStyleSheet({});
        retry_->hide();
        setControlsEnabled(controls_enabled_);
    }
    setEnglish(english);
}

static QString sampleNumber(double v)
{
    return std::isfinite(v) ? QString::number(v, 'g', 12) : QStringLiteral("—");
}

void SessionOverviewWidget::showRemoteStatus(const RemoteCalibrationWaveform& wave, bool english)
{
    using State = RemoteCalibrationWaveform::State;
    const auto& p = wave.page();
    const bool loaded = !p.samples.isEmpty();
    const bool adc = wave.filename.endsWith(".adc.dat", Qt::CaseInsensitive);
    QString link, message;
    auto role = AppThemeColor::Success;
    switch (wave.state()) {
    case State::Connected:
        link = english ? "Telemetry connected" : "数传已连接";
        message = link + (loaded ? QString(english ? " · %1 · %2 samples received" : " · %1 · 已读取 %2 个采样点")
            .arg(p.location.component).arg(p.samples.size()) : QString());
        break;
    case State::Reading:
        link = english ? "Reading…" : "读取中…";
        message = english ? "Reading samples from Sky…" : "正在通过数传读取天空端采样点…";
        role = AppThemeColor::Warning;
        break;
    case State::Timeout:
        message = link = english ? "Request timed out" : "读取超时";
        role = AppThemeColor::Danger;
        break;
    case State::Error:
        link = english ? "Read failed" : "读取失败";
        message = link + QStringLiteral(" · ") + wave.errorText(english);
        role = AppThemeColor::Danger;
        break;
    case State::Disconnected:
        message = link = english ? "Telemetry disconnected" : "数传已断开";
        role = AppThemeColor::Danger;
        break;
    }
    const bool dark = isDarkThemeEnabled();
    const QString style = role == AppThemeColor::Danger
        ? QStringLiteral("QWidget#sessionViewerStatusRow {background:%1; border:1px solid %2; border-radius:4px;}")
            .arg(appThemeColorName(AppThemeColor::DangerBackground, dark), appThemeColorName(role, dark)) : QString();
    if (style != status_row_->styleSheet()) status_row_->setStyleSheet(style);
    if (wave.combined && wave.state()==State::Reading) message = wave.progress(english);
    setStatusText(message);
    setStatusToolTip(message);
    const bool canRetry = wave.state() == State::Timeout || wave.state() == State::Error;
    const QString retryStyle = applyAppThemeTokens(QStringLiteral(
        "QPushButton {background-color:@vv-primary; border:1px solid @vv-primary; border-radius:6px; padding:4px 12px; color:%1;}"
        "QPushButton:hover {background-color:@vv-primary-hover;}").arg(dark ? "@vv-surface" : "@vv-text-inverse"), dark);
    if (retry_->styleSheet() != retryStyle) retry_->setStyleSheet(retryStyle);
    retry_->setVisible(canRetry);
    retry_->setEnabled(canRetry);
    reload_btn_->setEnabled(wave.state() != State::Reading && wave.state() != State::Disconnected);
    session_name_value_->setToolTip(wave.filename);
    session_name_value_->setText(session_name_value_->fontMetrics().elidedText(wave.filename, Qt::ElideMiddle,
                                                                              session_name_value_->contentsRect().width()));
    recording_origin_value_->setText(english ? "Sky (telemetry)" : "天空端（数传分页）");
    start_time_value_->setText(wave.combined && wave.hasAdc && wave.hasDlia ? (english ? "ADC + DLIA" : "ADC + DLIA 波形")
                               : adc ? (english ? "Raw ADC samples" : "ADC 原始采样")
                                   : (english ? "DLIA lock-in" : "DLIA 锁相波形"));
    end_time_value_->setText(link);
    const QString linkColor = wave.state() == State::Connected
        ? (dark ? appThemeColorName(AppThemeColor::HomeDeviceSuccess, true) : QStringLiteral("#16803C"))
        : appThemeColorName(role, dark);
    end_time_value_->setStyleSheet("color:" + linkColor);
    const QString empty = QStringLiteral("—");
    duration_value_->setText(loaded ? QString(english ? "%1 (frame %2)" : "%1（第 %2 帧）").arg(p.cycle).arg(p.location.frame + 1) : empty);
    sensor_export_rate_value_->setText(loaded ? QString(english ? "%1 points" : "%1 点").arg(p.points) : empty);
    sensor_rows_value_->setText(loaded ? QString("%1–%2 (%3/%4)").arg(p.location.first).arg(p.end()-1).arg(p.pageNumber()).arg(p.totalPages()) : empty);
    if (wave.combined) {
        sensor_rows_value_->setText(QString(english ? "Window cache %1/%2 frames" : "窗口缓存 %1/%2 帧").arg(wave.cachedFrames()).arg(wave.windowSize()));
        sensor_export_rate_value_->setText(QString("%1/%2 (1/%3)").arg(p.points).arg(p.originalPoints).arg(p.stride));
    }
    waveform_export_rate_value_->setText(loaded ? sampleNumber(p.minimum) + " ~ " + sampleNumber(p.maximum) : empty);
}

void SessionOverviewWidget::setSessionPath(const QString& path)
{
    session_path_edit_->setText(path);
    session_path_edit_->setToolTip(path);
}

QString SessionOverviewWidget::sessionPath() const
{
    return session_path_edit_->text().trimmed();
}

void SessionOverviewWidget::clearSessionPath()
{
    session_path_edit_->clear();
    session_path_edit_->setToolTip(QString());
}

void SessionOverviewWidget::setStatusText(const QString& text)
{
    status_label_->setText(text);
}

QString SessionOverviewWidget::statusText() const
{
    return status_label_->text();
}

void SessionOverviewWidget::setStatusToolTip(const QString& text)
{
    status_label_->setToolTip(text);
}

void SessionOverviewWidget::focusStatus()
{
    status_label_->setFocus(Qt::OtherFocusReason);
}

void SessionOverviewWidget::setControlsEnabled(bool enabled)
{
    controls_enabled_ = enabled;
    session_path_edit_->setEnabled(enabled && session_changes_enabled_);
    choose_session_btn_->setEnabled(enabled && session_changes_enabled_);
    reload_btn_->setEnabled(enabled && session_changes_enabled_);
    clear_view_btn_->setEnabled(enabled && session_changes_enabled_);
}

void SessionOverviewWidget::setSessionChangesEnabled(bool enabled)
{
    session_changes_enabled_ = enabled;
    setControlsEnabled(controls_enabled_);
}

void SessionOverviewWidget::setPpkSummary(const QString& status, const QString& navigationSource)
{
    ppk_status_value_->setText(status);
    navigation_source_value_->setText(navigationSource);
}

void SessionOverviewWidget::setSummary(const SessionOverviewSummary& summary)
{
    session_name_value_->setText(summary.sessionName);
    recording_origin_value_->setText(summary.recordingOrigin);
    start_time_value_->setText(summary.startTime);
    end_time_value_->setText(summary.endTime);
    duration_value_->setText(summary.duration);
    sensor_export_rate_value_->setText(summary.sensorRate);
    sensor_rows_value_->setText(summary.sensorRows);
    waveform_export_rate_value_->setText(summary.waveformRate);
    waveform_files_value_->setText(summary.waveformFiles);
    waveform_frames_value_->setText(summary.waveformFrames);
}

void SessionOverviewWidget::relayoutSummaryFields()
{
    while (summary_layout_->count() > 0)
    {
        delete summary_layout_->takeAt(0);
    }

    QVector<QPair<QLabel*, QLabel*>> fields = {
        {session_name_title_, session_name_value_},
        {recording_origin_title_, recording_origin_value_},
        {ppk_status_title_, ppk_status_value_},
        {navigation_source_title_, navigation_source_value_},
        {start_time_title_, start_time_value_},
        {end_time_title_, end_time_value_},
        {duration_title_, duration_value_},
        {sensor_export_rate_title_, sensor_export_rate_value_},
        {waveform_files_title_, waveform_files_value_},
        {waveform_frames_title_, waveform_frames_value_},
        {waveform_export_rate_title_, waveform_export_rate_value_},
        {sensor_rows_title_, sensor_rows_value_},
    };
    if (remote_mode_) {
        summary_layout_->addWidget(remote_summary_title_, 0, 0, 1, 8);
        fields = {{session_name_title_, session_name_value_}, {recording_origin_title_, recording_origin_value_},
                  {start_time_title_, start_time_value_}, {end_time_title_, end_time_value_},
                  {duration_title_, duration_value_}, {sensor_export_rate_title_, sensor_export_rate_value_},
                  {sensor_rows_title_, sensor_rows_value_}, {waveform_export_rate_title_, waveform_export_rate_value_}};
    }
    const int availableWidth = summary_group_->contentsRect().width();
    const int pairColumns = availableWidth >= 980 ? 4 : availableWidth >= 640 ? 2 : 1;
    for (int column = 0; column < 8; ++column)
    {
        summary_layout_->setColumnStretch(column, 0);
        summary_layout_->setColumnMinimumWidth(column, 0);
    }
    for (int index = 0; index < fields.size(); ++index)
    {
        const int column = (index % pairColumns) * 2;
        const int row = index / pairColumns + (remote_mode_ ? 1 : 0);
        summary_layout_->addWidget(fields.at(index).first, row, column);
        summary_layout_->addWidget(fields.at(index).second, row, column + 1);
        summary_layout_->setColumnStretch(column + 1, 1);
    }
}

void SessionOverviewWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    relayoutSummaryFields();
    if (remote_mode_) {
        summary_layout_->activate();
        session_name_value_->setText(session_name_value_->fontMetrics().elidedText(session_name_value_->toolTip(),
            Qt::ElideMiddle, session_name_value_->contentsRect().width()));
    }
}


class CyclePositionTrack final : public QWidget
{
public:
    using QWidget::QWidget;
    void setRange(int first, int end, int total) {
        left_ = total ? double(first) / total : 0;
        right_ = total ? double(end) / total : 0;
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool dark = isDarkThemeEnabled();
        const QRectF track(0, height() * .5 - 2, width(), 4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(appThemeColor(AppThemeColor::Border, dark));
        painter.drawRoundedRect(track, 2, 2);
        if (right_ > left_) {
            painter.setBrush(appThemeColor(AppThemeColor::Primary, dark));
            painter.drawRoundedRect(QRectF(width() * left_, track.top(), std::max(2., width() * (right_ - left_)), 4), 2, 2);
        }
    }
private:
    double left_ = 0, right_ = 0;
};

SessionWaveformWidget::SessionWaveformWidget(QWidget *parent)
    : QGroupBox(parent)
{
    setObjectName(QStringLiteral("sensorGroupBox"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(6);
    remote_wave_title_ = new QLabel(this);
    remote_wave_title_->setObjectName("sectionTitleLabel");
    remote_wave_title_->hide();
    layout->addWidget(remote_wave_title_);
    auto *frameLayout = new QGridLayout();
    frameLayout->setHorizontalSpacing(8);
    frameLayout->setVerticalSpacing(4);
    frameLayout->setColumnStretch(1, 1);
    frame_slider_ = new SessionFrameSlider(Qt::Horizontal, this);
    frame_slider_->setObjectName(QStringLiteral("sessionViewerFrameSlider"));
    frame_slider_->setEnabled(false);
    frame_slider_->setTracking(false);
    frameLayout->addWidget(frame_slider_, 0, 0, 1, 2);
    auto *frameInfoLayout = new QHBoxLayout();
    frameInfoLayout->setSpacing(8);
    frame_number_prefix_ = new QLabel(this);
    frameInfoLayout->addWidget(frame_number_prefix_, 0, Qt::AlignVCenter);
    frame_spin_ = new QSpinBox(this);
    frame_spin_->setObjectName(QStringLiteral("sessionViewerFrameNumberSpin"));
    frame_spin_->setRange(0, 0);
    frame_spin_->setEnabled(false);
    frameInfoLayout->addWidget(frame_spin_, 0, Qt::AlignVCenter);
    frame_total_label_ = new QLabel(QStringLiteral("---"), this);
    frame_total_label_->setFont(numericFontFrom(frame_total_label_->font()));
    frame_total_label_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    frameInfoLayout->addWidget(frame_total_label_, 0, Qt::AlignVCenter);
    frame_number_suffix_ = new QLabel(this);
    frameInfoLayout->addWidget(frame_number_suffix_, 0, Qt::AlignVCenter);
    frame_info_label_ = new QLabel(this);
    frame_info_label_->setObjectName(QStringLiteral("sessionViewerFrameInfoLabel"));
    frame_info_label_->setFont(numericFontFrom(frame_info_label_->font()));
    frame_info_label_->setWordWrap(true);
    frameInfoLayout->addWidget(frame_info_label_, 1);
    frameLayout->addLayout(frameInfoLayout, 1, 0, 1, 2);
    layout->addLayout(frameLayout);

    remote_nav_ = new QWidget(this);
    auto *nav = new QHBoxLayout(remote_nav_);
    nav->setContentsMargins(0, 0, 0, 0);
    auto addLabel = [&](bool numeric) {
        auto *label = new QLabel(remote_nav_);
        if (numeric) {
            label->setProperty("readout", true);
            label->setFont(numericFontFrom(label->font()));
            label->setAlignment(Qt::AlignCenter);
        }
        nav->addWidget(label);
        return label;
    };
    auto addStep = [&](const char *name, int frames, int pages) {
        auto *button = new QPushButton(remote_nav_);
        button->setObjectName(name);
        button->setAutoDefault(false);
        nav->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, frames, pages] { emit remoteStepRequested(frames, pages); });
        return button;
    };
    cycle_label_ = addLabel(false);
    prev_cycle_ = addStep("remotePreviousCycle", -1, 0);
    cycle_value_ = addLabel(true);
    next_cycle_ = addStep("remoteNextCycle", 1, 0);
    nav->addStretch();
    segment_label_ = addLabel(false);
    prev_segment_ = addStep("remotePreviousSegment", 0, -1);
    segment_value_ = addLabel(true);
    next_segment_ = addStep("remoteNextSegment", 0, 1);
    layout->addWidget(remote_nav_);
    remote_nav_->hide();

    waveform_plot_title_ = new QLabel(this);
    waveform_plot_title_->setObjectName(QStringLiteral("fieldLabel"));
    auto *waveHeader = new QHBoxLayout;
    waveHeader->addWidget(waveform_plot_title_);
    waveHeader->addStretch();
    remote_stats_ = new QLabel(this);
    remote_stats_->setObjectName("remoteWaveStatistics");
    remote_stats_->setFont(numericFontFrom(font()));
    auto addStride = [this](QHBoxLayout* row, int index, const char* name) {
        auto* label = strideLabels_[index] = new QLabel(this);
        auto* box = strides_[index] = new SingleLevelPopupComboBox(this);
        box->setObjectName(name);
        for (int stride : {1,2,5,10,20}) box->addItem(stride == 1 ? "1:1" : QString("1/%1").arg(stride),stride);
        row->addWidget(label);
        row->addWidget(box);
        label->hide();
        box->hide();
        connect(box,&QComboBox::currentIndexChanged,this,[this,index] {
            if (redrawLocal_[index]) redrawLocal_[index]();
            else emit componentStridesChanged(strides_[0]->currentData().toInt(),strides_[1]->currentData().toInt(),strides_[2]->currentData().toInt());
        });
    };
    addStride(waveHeader,1,"calibrationPrimaryDownsample");
    waveHeader->addWidget(remote_stats_);
    remote_stats_->hide();
    adc_title_ = new QLabel(this);
    adc_plot_ = createSessionWavePlotWidget(this);
    adc_plot_->setObjectName("sessionViewerAdcPlot");
    auto* adcHeader = new QHBoxLayout;
    adcHeader->addWidget(adc_title_);
    adcHeader->addStretch();
    addStride(adcHeader,0,"calibrationAdcDownsample");
    layout->addLayout(adcHeader);
    layout->addWidget(adc_plot_);
    segment_row_ = new QWidget(this);
    auto *segments = new QHBoxLayout(segment_row_);
    segments->setContentsMargins(0,0,0,0);
    layout->addWidget(segment_row_);
    segment_row_->hide();
    adc_title_->hide();
    adc_plot_->hide();
    layout->addLayout(waveHeader);
    waveform_plot_ = createSessionWavePlotWidget(this);
    waveform_plot_->setObjectName(QStringLiteral("sessionViewerWaveformPlot"));
    layout->addWidget(waveform_plot_, 1);

    secondary_title_ = new QLabel(this);
    secondary_plot_ = createSessionWavePlotWidget(this);
    secondary_plot_->setObjectName("sessionViewerSecondaryWavePlot");
    auto* secondaryHeader = new QHBoxLayout;
    secondaryHeader->addWidget(secondary_title_);
    secondaryHeader->addStretch();
    addStride(secondaryHeader,2,"calibrationSecondaryDownsample");
    layout->addLayout(secondaryHeader);
    layout->addWidget(secondary_plot_);
    secondary_title_->hide();
    secondary_plot_->hide();
    position_row_ = new QWidget(this);
    auto *position = new QHBoxLayout(position_row_);
    position->setContentsMargins(0, 0, 0, 0);
    position_label_ = new QLabel(position_row_);
    position->addWidget(position_label_);
    position->addWidget(new QLabel("0", position_row_));
    position_track_ = new CyclePositionTrack(position_row_);
    position->addWidget(position_track_, 1);
    position_end_ = new QLabel(position_row_);
    position->addWidget(position_end_);
    layout->addWidget(position_row_);
    position_row_->hide();

    auto *peakHeaderLayout = new QHBoxLayout;
    peakHeaderLayout->setContentsMargins(0, 0, 0, 0);
    peakHeaderLayout->setSpacing(8);
    waveform_peak_plot_title_ = new QLabel(this);
    waveform_peak_plot_title_->setObjectName(QStringLiteral("fieldLabel"));
    peakHeaderLayout->addWidget(waveform_peak_plot_title_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    auto *rangeAxis = new RangeSelectionAxisWidget(this);
    range_axis_ = rangeAxis;
    rangeAxis->setCompactMode(true);
    rangeAxis->setMinimumWidth(240);
    peakHeaderLayout->addWidget(rangeAxis, 1, Qt::AlignVCenter);
    waveform_frame_filter_btn_ = new QPushButton(this);
    peakHeaderLayout->addWidget(waveform_frame_filter_btn_, 0, Qt::AlignVCenter | Qt::AlignRight);
    waveform_peak_filter_btn_ = new QPushButton(this);
    peakHeaderLayout->addWidget(waveform_peak_filter_btn_, 0, Qt::AlignVCenter | Qt::AlignRight);
    waveform_peak_mode_btn_ = new VaporView::Ground::Widgets::SegmentedSwitchButton(this);
    waveform_peak_mode_btn_->setObjectName(QStringLiteral("sessionViewerPlotModeSwitch"));
    waveform_peak_mode_btn_->setFixedSize(128, 36);
    peakHeaderLayout->addWidget(waveform_peak_mode_btn_, 0, Qt::AlignVCenter | Qt::AlignRight);
    layout->addLayout(peakHeaderLayout);
    waveform_peak_plot_ = createSessionPeakPlotWidget(this);
    waveform_peak_plot_->setObjectName(QStringLiteral("sessionViewerPeakPlot"));
    layout->addWidget(waveform_peak_plot_, 1);
    connect(waveform_peak_plot_, &SessionPeakPlotWidget::frameClicked, this, [this](int i){emit frameSliderChanged(i+1);});

    temperature_plot_title_ = new QLabel(this);
    temperature_plot_title_->setObjectName(QStringLiteral("fieldLabel"));
    temperature_plot_ = createSingleSeriesTrendPlotWidget(
        appThemeColor(AppThemeColor::PlotSeriesTemperature, false),
        QStringLiteral("没有温度趋势数据"), QStringLiteral("°C"), this);
    temperature_plot_->setObjectName(QStringLiteral("sessionViewerTemperaturePlot"));
    temperature_plot_title_->setParent(temperature_plot_);
    temperature_plot_title_->setFont(font());
    auto *temperatureHeader = new QVBoxLayout(temperature_plot_);
    temperatureHeader->setContentsMargins(0, 11, 0, 0);
    temperatureHeader->addWidget(temperature_plot_title_, 0, Qt::AlignLeft | Qt::AlignTop);
    temperatureHeader->addStretch();
    layout->addWidget(temperature_plot_);
    humidity_plot_title_ = new QLabel(this);
    humidity_plot_title_->setObjectName(QStringLiteral("fieldLabel"));
    humidity_plot_ = createSingleSeriesTrendPlotWidget(
        appThemeColor(AppThemeColor::PlotSeriesHumidity, false),
        QStringLiteral("没有湿度趋势数据"), QStringLiteral("%RH"), this);
    humidity_plot_->setObjectName(QStringLiteral("sessionViewerHumidityPlot"));
    humidity_plot_title_->setParent(humidity_plot_);
    humidity_plot_title_->setFont(font());
    auto *humidityHeader = new QVBoxLayout(humidity_plot_);
    humidityHeader->setContentsMargins(0, 11, 0, 0);
    humidityHeader->addWidget(humidity_plot_title_, 0, Qt::AlignLeft | Qt::AlignTop);
    humidityHeader->addStretch();
    layout->addWidget(humidity_plot_);
    pressure_plot_title_ = new QLabel(this);
    pressure_plot_title_->setObjectName(QStringLiteral("fieldLabel"));
    pressure_plot_ = createSingleSeriesTrendPlotWidget(
        appThemeColor(AppThemeColor::PlotSeriesPressure, false),
        QStringLiteral("没有气压趋势数据"), QStringLiteral("hPa"), this);
    pressure_plot_->setObjectName(QStringLiteral("sessionViewerPressurePlot"));
    pressure_plot_title_->setParent(pressure_plot_);
    pressure_plot_title_->setFont(font());
    auto *pressureHeader = new QVBoxLayout(pressure_plot_);
    pressureHeader->setContentsMargins(0, 11, 0, 0);
    pressureHeader->addWidget(pressure_plot_title_, 0, Qt::AlignLeft | Qt::AlignTop);
    pressureHeader->addStretch();
    layout->addWidget(pressure_plot_);
    environment_info_label_ = new QLabel(this);
    environment_info_label_->setFont(numericFontFrom(environment_info_label_->font()));
    environment_info_label_->setWordWrap(true);
    environment_info_label_->setObjectName(QStringLiteral("fieldLabel"));
    layout->addWidget(environment_info_label_);
    connect(waveform_plot_, &SessionWavePlotWidget::axisMarginChanged, this, [this](int margin) {
        if (!adc_plot_->isHidden() || !secondary_plot_->isHidden())
            margin = std::max({margin,adc_plot_->isHidden() ? 0 : adc_plot_->axisMargin(),
                               secondary_plot_->isHidden() ? 0 : secondary_plot_->axisMargin()});
        else if (!remote_nav_->isHidden()) return;
        if (property("sessionWaveAxisMargin").toInt() == margin) return;
        setProperty("sessionWaveAxisMargin", margin);
        static_cast<SessionFrameSlider *>(frame_slider_)->updateGeometryStyle();
        for (QWidget *plot : QList<QWidget*>{waveform_peak_plot_, temperature_plot_, humidity_plot_, pressure_plot_})
            plot->update();
    });

    for (auto *plot : {adc_plot_,secondary_plot_})
        connect(plot,&SessionWavePlotWidget::axisMarginChanged,this,[this]{
            emit waveform_plot_->axisMarginChanged(waveform_plot_->axisMargin());
        });
    connect(frame_slider_, &QSlider::sliderMoved, this, &SessionWaveformWidget::frameSliderMoved);
    connect(frame_slider_, &QSlider::valueChanged, this, &SessionWaveformWidget::frameSliderChanged);
    connect(frame_slider_, &QSlider::sliderReleased, this, [this] {
        // Preview updates already set the value with signals blocked, so
        // valueChanged may not be emitted when the slider is released.
        emit frameSliderChanged(frame_slider_->sliderPosition());
    });
    connect(frame_spin_, &QSpinBox::valueChanged, this, &SessionWaveformWidget::frameSpinChanged);
    connect(waveform_frame_filter_btn_, &QPushButton::clicked, this, &SessionWaveformWidget::frameFilterRequested);
    connect(waveform_peak_filter_btn_, &QPushButton::clicked, this, &SessionWaveformWidget::peakFilterRequested);
    connect(waveform_peak_mode_btn_, &VaporView::Ground::Widgets::SegmentedSwitchButton::selectionRequested,
            this, &SessionWaveformWidget::plotModeRequested);
    waveform_peak_plot_->setViewChangedCallback([this, rangeAxis](int totalCount, int startIndex, int visibleCount) {
        rangeAxis->setRange(totalCount, startIndex, visibleCount);
        emit visibleRangeChanged(startIndex, visibleCount);
    });
    rangeAxis->setRangeChangedCallback([this](int startIndex, int visibleCount) {
        waveform_peak_plot_->setViewRange(startIndex, visibleCount);
    });
    setEnglish(false);
    setPlotMode(true);
}

void SessionWaveformWidget::setCalibrationSamples(const QString& primary, const QVector<double>& first,
    const QString& secondary, const QVector<double>& second, const QVector<double>& adc, bool hasAdc,
    bool hasDlia, bool english, const RemoteCalibrationWaveform* remote)
{
    auto show = [this,english,remote](SessionWavePlotWidget* plot, QLabel* label, QString title, const QVector<double>& raw,
                          AppThemeColor color, bool visible, int index) {
        strides_[index]->setVisible(visible);
        strideLabels_[index]->setVisible(visible);
        strideLabels_[index]->setText(english ? "Downsample" : "降采样");
        strides_[index]->setItemText(0,english ? "Full 1:1" : "原始 1:1");
        const auto name = index ? title.section(" · ",-1) : QStringLiteral("ADC");
        const auto page = remote ? remote->components.value(name) : RemoteWavePage{};
        const int original = remote ? page.originalPoints : raw.size();
        auto draw = [=] {
            const int step = remote ? page.stride : strides_[index]->currentData().toInt();
            QVector<double> samples;
            if (remote || step == 1) samples = raw;
            else {
                samples.reserve((raw.size() + step - 1) / step);
                for (qsizetype i = 0; i < raw.size(); i += step) samples.append(raw[i]);
            }
            double lo = NAN, hi = NAN;
            for (const auto v : samples) {
                if (std::isfinite(v)) { lo = std::fmin(lo,v); hi = std::fmax(hi,v); }
            }
            const QString stats = english ? " · %1/%2 points (1/%3) · min=%4  max=%5  vpp=%6"
                                          : " · %1/%2 点 (1/%3) · min=%4  max=%5  vpp=%6";
            label->setText(title + (samples.isEmpty() ? (english ? " · No waveform for this cycle" : " · 本周期无此波形")
                : stats.arg(samples.size()).arg(original).arg(step).arg(sampleNumber(lo), sampleNumber(hi), sampleNumber(hi - lo))));
            plot->setEnglish(english);
            plot->setSeriesColor(color);
            plot->setDoubleSamples(samples, 0, step);
            plot->setVisible(visible);
            label->setVisible(visible);
        };
        draw();
        if (remote) redrawLocal_[index] = {};
        else redrawLocal_[index] = draw;
    };
    setTitle(english ? "Calibration waveforms" : "定标波形");
    show(adc_plot_,adc_title_,english ? "Current Cycle Raw ADC Waveform" : "当前周期 ADC 原始波形",
         adc,AppThemeColor::PlotSeriesWaveBlue,hasAdc,0);
    show(waveform_plot_,waveform_plot_title_,"DLIA · " + primary,first,
         primary == "I2" ? AppThemeColor::PlotSeriesWaveOrange : AppThemeColor::PlotSeriesWaveBlue,hasDlia,1);
    show(secondary_plot_,secondary_title_,"DLIA · " + secondary,second,
         secondary == "Q1" ? AppThemeColor::PlotSeriesWaveQ1 : secondary == "Q2" ? AppThemeColor::PlotSeriesWaveQ2 :
         AppThemeColor::PlotSeriesWaveOrange,hasDlia,2);
    emit waveform_plot_->axisMarginChanged(waveform_plot_->axisMargin());
}

void SessionWaveformWidget::setLinkedRemoteMode(bool active)
{
    remote_nav_->setVisible(false);
    for (QWidget* w : QList<QWidget*>{cycle_label_,prev_cycle_,next_cycle_,cycle_value_}) w->setVisible(!active);
}

void SessionWaveformWidget::resetCalibrationStrides(bool remote)
{
    for (int i=0; i<3; ++i) {
        redrawLocal_[i] = {};
        QSignalBlocker block(strides_[i]);
        strides_[i]->setCurrentIndex(strides_[i]->findData(remote && i==0 ? 10 : 1));
    }
}

void SessionWaveformWidget::endCalibration(bool english)
{
    resetCalibrationStrides(false);
    for (int i=0; i<3; ++i) { strides_[i]->hide(); strideLabels_[i]->hide(); }
    segment_row_->hide();
    for (QWidget* w : QList<QWidget*>{segment_label_,prev_segment_,segment_value_,next_segment_})
        if (w->parentWidget() != remote_nav_) remote_nav_->layout()->addWidget(w);
    if (position_row_->parentWidget() == segment_row_)
        static_cast<QVBoxLayout*>(layout())->insertWidget(static_cast<QVBoxLayout*>(layout())->indexOf(secondary_plot_)+1,position_row_);
    adc_plot_->hide();
    adc_title_->hide();
    secondary_plot_->hide();
    secondary_title_->hide();
    waveform_plot_->show();
    waveform_plot_title_->show();
    waveform_plot_->setSeriesColor(AppThemeColor::PlotSeriesWaveOrange);
    setEnglish(english);
}

void SessionWaveformWidget::setEnglish(bool english)
{
    setTitle(english ? QStringLiteral("Normalized Second Harmonic") : QStringLiteral("归一化二次谐波"));
    static_cast<SessionFrameSlider *>(frame_slider_)->setTitle(english ? QStringLiteral("Frame:") : QStringLiteral("帧:"));
    frame_number_prefix_->setText(english ? QStringLiteral("Frame") : QStringLiteral("第"));
    frame_number_suffix_->setText(QStringLiteral("帧"));
    frame_number_suffix_->setVisible(!english && remote_nav_->isHidden());
    waveform_plot_title_->setText(english ? QStringLiteral("Current Frame Waveform") : QStringLiteral("当前帧波形"));
    waveform_peak_plot_title_->setText(english ? QStringLiteral("Peak Trend") : QStringLiteral("峰值趋势"));
    waveform_plot_->setEnglish(english);
    waveform_peak_plot_->setEnglish(english);
    waveform_peak_mode_btn_->setSegmentTexts(english ? QStringLiteral("Line") : QStringLiteral("折线"),
                                            english ? QStringLiteral("Scatter") : QStringLiteral("散点"));
    waveform_peak_mode_btn_->setStateDescription(english ? QStringLiteral("Trend") : QStringLiteral("趋势显示"),
                                               english ? QStringLiteral(": ") : QStringLiteral("："));
    temperature_plot_title_->setText(english ? QStringLiteral("Temperature  °C") : QStringLiteral("温度  ℃"));
    humidity_plot_title_->setText(english ? QStringLiteral("Humidity  %RH") : QStringLiteral("湿度  %RH"));
    pressure_plot_title_->setText(english ? QStringLiteral("Pressure  hPa") : QStringLiteral("气压  hPa"));
}

void SessionWaveformWidget::setActionTexts(
    const QString& frameFilterText,
    const QString& peakFilterText)
{
    waveform_frame_filter_btn_->setText(frameFilterText);
    waveform_peak_filter_btn_->setText(peakFilterText);
}

void SessionWaveformWidget::setControlsEnabled(bool enabled)
{
    controls_enabled_ = enabled;
    frame_slider_->setEnabled(enabled && has_frames_);
    frame_spin_->setEnabled(enabled && has_frames_);
    waveform_frame_filter_btn_->setEnabled(enabled);
    waveform_peak_filter_btn_->setEnabled(enabled);
    waveform_peak_mode_btn_->setEnabled(enabled);
}

void SessionWaveformWidget::configureFrames(quint64 totalFrames)
{
    const int previousFrame = frame_slider_->sliderPosition();
    has_frames_ = totalFrames > 0;
    const QSignalBlocker sliderBlocker(frame_slider_);
    const QSignalBlocker spinBlocker(frame_spin_);
    frame_slider_->setEnabled(controls_enabled_ && has_frames_);
    frame_spin_->setEnabled(controls_enabled_ && has_frames_);
    if (has_frames_)
    {
        const int maximum = static_cast<int>(std::min<quint64>(totalFrames, static_cast<quint64>(std::numeric_limits<int>::max())));
        frame_slider_->setRange(1, maximum);
        frame_spin_->setRange(1, maximum);
        if (frame_spin_->value() < 1 || frame_spin_->value() > maximum)
        {
            frame_slider_->setValue(1);
            frame_spin_->setValue(1);
        }
    }
    else
    {
        frame_slider_->setRange(0, 0);
        frame_spin_->setRange(0, 0);
        frame_slider_->setValue(0);
        frame_spin_->setValue(0);
    }
    const int digits = std::max(1, static_cast<int>(QString::number(std::max<quint64>(totalFrames, 1ULL)).size()));
    frame_total_label_->setText(QStringLiteral("/ %1").arg(fixedIntegerField(totalFrames, digits)));
    auto *slider = static_cast<SessionFrameSlider *>(frame_slider_);
    if (!has_frames_ || frame_slider_->sliderPosition() != previousFrame)
        slider->setTimestamp(0);
    else
        slider->updateAnnotations();
}

void SessionWaveformWidget::setFrameTimestamp(quint64 timestampUs)
{
    static_cast<SessionFrameSlider *>(frame_slider_)->setTimestamp(timestampUs);
}

void SessionWaveformWidget::setFrameValueSilently(int value)
{
    const QSignalBlocker sliderBlocker(frame_slider_);
    const QSignalBlocker spinBlocker(frame_spin_);
    frame_slider_->setValue(value);
    frame_spin_->setValue(value);
    static_cast<SessionFrameSlider *>(frame_slider_)->updateAnnotations();
}

int SessionWaveformWidget::frameValue() const
{
    return frame_spin_->value();
}

bool SessionWaveformWidget::frameValueInRange(int value) const
{
    return value >= frame_spin_->minimum() && value <= frame_spin_->maximum();
}

void SessionWaveformWidget::setFrameInfoText(const QString& text)
{
    frame_info_label_->setText(text);
}

void SessionWaveformWidget::updateFrameCounter(quint64 frameIndex, quint64 totalFrames)
{
    setFrameValueSilently(static_cast<int>(frameIndex + 1));
    frame_total_label_->setText(QStringLiteral("/ %1").arg(totalFrames));
}

void SessionWaveformWidget::setFramePreviewInfo(
    quint64 frameIndex,
    quint64 totalFrames,
    bool english,
    quint64 timestampUs)
{
    updateFrameCounter(frameIndex, totalFrames);
    static_cast<SessionFrameSlider *>(frame_slider_)->setTimestamp(timestampUs);
    setFrameInfoText(QString(english
        ? "| Previewing. Release the slider to sync CSV and details."
        : "| 正在预览。松开滑块后同步 CSV 和详细信息。"));
}

void SessionWaveformWidget::setFrameDetails(
    quint64 frameIndex,
    quint64 totalFrames,
    quint64 timestampUs,
    const QString& exportMode,
    int exportRateHz,
    double minimum,
    double maximum,
    double peak,
    const QString& sourceFilename,
    const QString& csvMatchText,
    bool english)
{
    const QString exportText = (exportMode == QStringLiteral("per_frame") || exportRateHz <= 0)
        ? (english ? QStringLiteral("per-frame export") : QStringLiteral("逐帧导出"))
        : QString(english ? "%1 Hz export" : "%1 Hz 导出").arg(fixedDecimalField(exportRateHz, 2, 8));
    const QString peakText = std::isfinite(peak)
        ? fixedSignedDecimalField(peak, 6, 14)
        : fixedTextField(english ? QStringLiteral("No valid value") : QStringLiteral("无有效值"), 14, Qt::AlignLeft);
    updateFrameCounter(frameIndex, totalFrames);
    static_cast<SessionFrameSlider *>(frame_slider_)->setTimestamp(timestampUs);
    setFrameInfoText(QString(english
        ? "| %1 | %2 | min=%3 max=%4 peak=%5 | %6"
        : "| %1 | %2 | min=%3 max=%4 峰值=%5 | %6")
        .arg(formatTimestampUs(timestampUs))
        .arg(exportText)
        .arg(fixedSignedDecimalField(minimum, 6, 14))
        .arg(fixedSignedDecimalField(maximum, 6, 14))
        .arg(peakText)
        .arg(QFileInfo(sourceFilename).fileName())
        + (csvMatchText.isEmpty() ? QString() : QStringLiteral(" | ") + csvMatchText));
}

void SessionWaveformWidget::setRemoteMode(bool active, bool english)
{
    for (QWidget *w : QList<QWidget*>{frame_slider_, frame_number_prefix_, frame_spin_, frame_total_label_,
                                      frame_info_label_, waveform_peak_plot_title_, range_axis_, waveform_frame_filter_btn_,
                                      waveform_peak_filter_btn_, waveform_peak_mode_btn_, waveform_peak_plot_,
                                      temperature_plot_, humidity_plot_, pressure_plot_, environment_info_label_})
        w->setVisible(!active);
    frame_number_suffix_->setVisible(!active && !english);
    setStyleSheet(active ? "QGroupBox#sensorGroupBox::title {height:0px; color:transparent;}" : "");
    remote_wave_title_->setVisible(active);
    remote_nav_->setVisible(active);
    for (QWidget* w : QList<QWidget*>{segment_label_,segment_value_,prev_segment_,next_segment_}) w->show();
    position_row_->setVisible(active);
    remote_stats_->setVisible(active);
    waveform_plot_->setMaximumHeight(active ? QWIDGETSIZE_MAX : 120);
    waveform_plot_->setMinimumHeight(active ? 260 : 120);
    waveform_plot_->setSizePolicy(QSizePolicy::Expanding, active ? QSizePolicy::Expanding : QSizePolicy::Fixed);
}

void SessionWaveformWidget::showRemotePage(const RemoteCalibrationWaveform& wave, bool english)
{
    using State = RemoteCalibrationWaveform::State;
    const auto& p = wave.page();
    const bool loaded = !p.samples.isEmpty();
    const bool enabled = loaded && wave.state() != State::Reading && wave.state() != State::Disconnected;
    const auto& component = p.location.component;
    const bool adc = wave.filename.endsWith(".adc.dat", Qt::CaseInsensitive);
    const QString source = adc ? (english ? "Raw ADC waveform" : "ADC 原始波形")
                               : (component.isEmpty() ? QStringLiteral("DLIA") : "DLIA · " + component);
    remote_stats_->setVisible(!wave.combined);
    auto color = AppThemeColor::PlotSeriesWaveBlue;
    if (component == "H2" || component == "I2") color = AppThemeColor::PlotSeriesWaveOrange;
    if (component == "Q1") color = AppThemeColor::PlotSeriesWaveQ1;
    if (component == "Q2") color = AppThemeColor::PlotSeriesWaveQ2;
    if (!wave.combined) {
        waveform_plot_->setSeriesColor(color);
        waveform_plot_->setDoubleSamples(p.samples, p.location.first);
    }
    const QString navStyle = applyAppThemeTokens(QStringLiteral(
        "QPushButton {background-color:@vv-surface; color:@vv-text; border:1px solid @vv-border; border-radius:6px; padding:4px 12px;}"
        "QPushButton:hover {background-color:@vv-title-hover; border-color:@vv-border-strong;}"
        "QPushButton:disabled {background-color:@vv-disabled-fill; color:@vv-text-disabled; border-color:@vv-border;}"
        "QLabel[readout=true] {background-color:@vv-surface-alt; color:@vv-text; border:1px solid @vv-border; border-radius:6px; padding:4px 10px;}"),
        isDarkThemeEnabled());
    for (auto* row : {remote_nav_, segment_row_})
        if (row->styleSheet() != navStyle) row->setStyleSheet(navStyle);

    cycle_label_->setText(english ? "Cycle:" : "周期:");
    prev_cycle_->setText(english ? "Previous cycle" : "上一周期");
    next_cycle_->setText(english ? "Next cycle" : "下一周期");
    segment_label_->setText(english ? "Segment:" : "采样段:");
    prev_segment_->setText(english ? "Previous" : "上一段");
    next_segment_->setText(english ? "Next" : "下一段");
    for (auto *label : {cycle_value_, segment_value_, remote_stats_}) label->setFont(numericFontFrom(font()));
    cycle_value_->setMinimumWidth(cycle_value_->fontMetrics().horizontalAdvance(english ? "Cycle 0000000000" : "周期 0000000000") + 22);
    cycle_value_->setText(loaded ? QString(english ? "Cycle %1" : "周期 %1").arg(p.cycle) : "—");
    const QString format = english ? "%1–%2 (page %3/%4)" : "%1–%2（第 %3/%4 段）";
    const auto last = QString::number(std::max(0, p.points - 1)), pages = QString::number(p.totalPages());
    segment_value_->setMinimumWidth(segment_value_->fontMetrics().horizontalAdvance(format.arg(last, last, pages, pages)) + 22);
    segment_value_->setText(loaded ? format.arg(p.location.first).arg(p.end()-1).arg(p.pageNumber()).arg(p.totalPages()) : "—");
    const int navHeight = std::max(next_cycle_->sizeHint().height(), cycle_value_->fontMetrics().height() + 10);
    for (QWidget *w : QList<QWidget*>{prev_cycle_, next_cycle_, prev_segment_, next_segment_, cycle_value_, segment_value_})
        w->setFixedHeight(navHeight);
    prev_cycle_->setEnabled(enabled && p.location.frame > 0);
    next_cycle_->setEnabled(enabled && p.moreFrames);
    prev_segment_->setEnabled(enabled && p.location.first > 0);
    next_segment_->setEnabled(enabled && p.end() < p.points);
    remote_stats_->setText(loaded ? QString(english ? "min=%1  max=%2  vpp=%3 | showing %4 / %5 points"
        : "min=%1  max=%2  vpp=%3 | 显示 %4 / %5 点").arg(sampleNumber(p.minimum), sampleNumber(p.maximum),
        sampleNumber(p.maximum - p.minimum)).arg(p.samples.size()).arg(p.points) : QString());
    position_label_->setText(english ? "Cycle position" : "整周期位置");
    position_end_->setText(loaded ? last : "—");
    position_track_->setRange(p.location.first, p.end(), p.points);
    if (wave.combined) {
        const auto pair = wave.displayedPair.split(" & ");
        const auto adc = wave.components.value("ADC");
        setCalibrationSamples(pair.first(),wave.components.value(pair.first()).samples,
                              pair.last(),wave.components.value(pair.last()).samples,
                              adc.samples,wave.hasAdc,wave.hasDlia,english,&wave);
        waveform_plot_->setFixedHeight(120);
        for (QWidget* w : QList<QWidget*>{segment_label_,prev_segment_,segment_value_,next_segment_,position_row_})
            if (w->parentWidget() != segment_row_) segment_row_->layout()->addWidget(w);
        const bool showSegments = false;
        segment_row_->setVisible(showSegments);
        cycle_value_->setText(QString(english ? "Cycle %1" : "周期 %1").arg(wave.currentCycle));
        prev_cycle_->setEnabled(enabled && wave.previousCycle >= 0);
        next_cycle_->setEnabled(enabled && wave.nextCycle >= 0);
        for (QWidget* w : QList<QWidget*>{segment_label_,segment_value_,prev_segment_,next_segment_,position_row_})
            w->setVisible(showSegments);
        setTitle(english ? "Calibration waveforms (Sky telemetry)" : "定标原始波形（天空端数传）");
    } else {
        setTitle(source + (english ? " (Sky telemetry)" : "（天空端数传）"));
    }
    remote_wave_title_->setText(title());
}

void SessionWaveformWidget::setWaveformSource(const SessionFpgaWaveformChoice *choice, bool english)
{
    if (choice && choice->source) {
        setTitle(choice->displayLabel(english));
        auto color = AppThemeColor::PlotSeriesWaveOrange; // H2, normalized H2 and I2
        if (choice->source < 0x30 || choice->component == 1 || choice->component == 2)
            color = AppThemeColor::PlotSeriesWaveBlue; // ADC, H1 or I1
        else if (choice->component == 3)
            color = AppThemeColor::PlotSeriesWaveQ1;
        else if (choice->component == 5)
            color = AppThemeColor::PlotSeriesWaveQ2;
        waveform_plot_->setSeriesColor(color);
    } else {
        setTitle(english ? QStringLiteral("Normalized Second Harmonic") : QStringLiteral("归一化二次谐波"));
        waveform_plot_->setSeriesColor(AppThemeColor::PlotSeriesWaveOrange);
    }
}

void SessionWaveformWidget::setWaveformSamples(const QVector<float>& samples, int firstSampleIndex)
{
    waveform_plot_->setSamples(samples, firstSampleIndex);
}

void SessionWaveformWidget::setPeakValues(const QVector<float>& values, const QVector<quint64>& timestampsUs)
{
    waveform_peak_plot_->setPeakValues(values, timestampsUs);
}

void SessionWaveformWidget::setCurrentPeakFrame(int frameIndex)
{
    waveform_peak_plot_->setCurrentFrame(frameIndex);
}

void SessionWaveformWidget::setPlotMode(bool scatter)
{
    if (waveform_peak_mode_btn_->switchChecked() != scatter)
        waveform_peak_mode_btn_->setSwitchChecked(scatter, false);
    waveform_peak_plot_->setPlotMode(scatter ? SessionPeakPlotWidget::PlotMode::Scatter : SessionPeakPlotWidget::PlotMode::Polyline);
    temperature_plot_->setPlotMode(scatter ? SingleSeriesTrendPlotWidget::PlotMode::Scatter : SingleSeriesTrendPlotWidget::PlotMode::Polyline);
    humidity_plot_->setPlotMode(scatter ? SingleSeriesTrendPlotWidget::PlotMode::Scatter : SingleSeriesTrendPlotWidget::PlotMode::Polyline);
    pressure_plot_->setPlotMode(scatter ? SingleSeriesTrendPlotWidget::PlotMode::Scatter : SingleSeriesTrendPlotWidget::PlotMode::Polyline);
}

void SessionWaveformWidget::repaintPlots()
{
    waveform_peak_plot_->repaint();
    temperature_plot_->repaint();
    humidity_plot_->repaint();
    pressure_plot_->repaint();
}

void SessionWaveformWidget::setEnvironmentSeries(
    const QVector<double>& temperature,
    const QVector<double>& humidity,
    const QVector<double>& pressure,
    const QVector<quint64>& timestampsUs)
{
    temperature_values_ = temperature;
    humidity_values_ = humidity;
    pressure_values_ = pressure;
    QString widestValue;
    for (const QVector<double> *series : {&temperature_values_, &humidity_values_, &pressure_values_})
    {
        double minimum = std::numeric_limits<double>::infinity();
        double maximum = -std::numeric_limits<double>::infinity();
        for (double value : *series)
            if (std::isfinite(value))
            {
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
        for (double value : {minimum, maximum})
            if (std::isfinite(value))
            {
                const QString text = QString::number(value, 'f', 3);
                if (text.size() > widestValue.size())
                    widestValue = text;
            }
    }
    setProperty("sessionViewerPlotWidestValue", widestValue);
    static_cast<SessionFrameSlider *>(frame_slider_)->updateGeometryStyle();
    temperature_plot_->setValues(temperature_values_, timestampsUs);
    humidity_plot_->setValues(humidity_values_, timestampsUs);
    pressure_plot_->setValues(pressure_values_, timestampsUs);
    setEnvironmentCurrentIndex(-1, false);
}

void SessionWaveformWidget::setEnvironmentCurrentIndex(int row, bool english)
{
    temperature_plot_->setCurrentIndex(row);
    humidity_plot_->setCurrentIndex(row);
    pressure_plot_->setCurrentIndex(row);
    if (row < 0)
    {
        return;
    }
    environment_info_label_->setText(QString(english
        ? "Red: temperature %1, blue: humidity %2, green: pressure %3 (CSV row %4)."
        : "红色: 温度 %1，蓝色: 湿度 %2，绿色: 气压 %3（CSV 第%4行）。")
        .arg(formatOptionalValue(row < temperature_values_.size() ? temperature_values_.at(row) : std::numeric_limits<double>::quiet_NaN(), 2, 8, QStringLiteral("°C")))
        .arg(formatOptionalValue(row < humidity_values_.size() ? humidity_values_.at(row) : std::numeric_limits<double>::quiet_NaN(), 2, 8, QStringLiteral("%RH")))
        .arg(formatOptionalValue(row < pressure_values_.size() ? pressure_values_.at(row) : std::numeric_limits<double>::quiet_NaN(), 2, 9, QStringLiteral("hPa")))
        .arg(fixedIntegerField(row + 1, 8)));
}

void SessionWaveformWidget::setEnvironmentRange(int startIndex, int count)
{
    temperature_plot_->setViewRange(startIndex, count);
    humidity_plot_->setViewRange(startIndex, count);
    pressure_plot_->setViewRange(startIndex, count);
}

void SessionWaveformWidget::setEnvironmentInfoText(const QString& text)
{
    environment_info_label_->setText(text);
}

void SessionWaveformWidget::clear()
{
    setWaveformSamples({});
    setPeakValues({});
    setCurrentPeakFrame(-1);
    setEnvironmentSeries({}, {}, {});
    configureFrames(0);
}

SessionDeviceDataWidget::SessionDeviceDataWidget(QWidget *parent)
    : QGroupBox(parent)
    , csv_info_label_(new QLabel(this))
    , csv_table_(new SessionCsvTableView(this))
    , csv_model_(createSessionCsvTableModel(this))
{
    setObjectName(QStringLiteral("sensorGroupBox"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 30, 10, 10);
    layout->setSpacing(6);
    csv_info_label_->setWordWrap(true);
    layout->addWidget(csv_info_label_);
    csv_table_->setObjectName(QStringLiteral("sessionViewerCsvTable"));
    csv_table_->viewport()->setObjectName(QStringLiteral("sessionViewerCsvViewport"));
    csv_table_->setModel(csv_model_);
    connect(csv_table_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
        [this](const QModelIndex& index) { if (index.isValid()) emit rowSelected(index.row()); });
    csv_table_->setAlternatingRowColors(false);
    csv_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    csv_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    csv_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    csv_table_->setWordWrap(false);
    csv_table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    auto *csvHeader = csv_table_->horizontalHeader();
    csvHeader->setSectionsMovable(true);
    csvHeader->setSectionResizeMode(QHeaderView::Interactive);
    csvHeader->setResizeContentsPrecision(2);
    csvHeader->setDefaultSectionSize(140);
    csv_table_->verticalHeader()->setVisible(false);
    layout->addWidget(csv_table_, 1);
    setEnglish(false);
    applyTheme();
}

void SessionDeviceDataWidget::setEnglish(bool english)
{
    is_english_ = english;
    setTitle(english ? QStringLiteral("Sensors CSV") : QStringLiteral("传感器 CSV"));
    updateDisplayHeaders();
}

void SessionDeviceDataWidget::setInfoText(const QString& text)
{
    csv_info_label_->setText(text);
}

void SessionDeviceDataWidget::setRows(const QStringList& headers, QVector<QStringList>&& rows, bool calibration)
{
    calibration_ = calibration;
    setTitle(calibration ? (is_english_ ? "Cycle details" : "周期明细") : (is_english_ ? "Sensors CSV" : "传感器 CSV"));
    csv_headers_ = headers;
    QStringList displayHeaders;
    displayHeaders.reserve(headers.size() + 2);
    if (!calibration_) displayHeaders << (is_english_ ? QStringLiteral("No.") : QStringLiteral("序号"));
    if (!calibration_) displayHeaders << (is_english_ ? QStringLiteral("Delta") : QStringLiteral("时间误差"));
    displayHeaders << headers;
    csv_model_->setRows(displayHeaders, std::move(rows), !calibration_);
    csv_model_->setTheme(sessionTableThemeFor(this));
    csv_table_->resizeColumnsToContents();
    for (int column = 0; column < csv_table_->model()->columnCount(); ++column)
        csv_table_->setColumnWidth(column, std::min(csv_table_->columnWidth(column),
                                                    csv_table_->horizontalHeader()->defaultSectionSize()));
}

void SessionDeviceDataWidget::clear()
{
    calibration_ = false;
    setTitle(is_english_ ? "Sensors CSV" : "传感器 CSV");
    csv_headers_.clear();
    csv_model_->clear();
}

void SessionDeviceDataWidget::applyTheme()
{
    const SessionTableTheme theme = sessionTableThemeFor(this);
    QPalette tablePalette = csv_table_->palette();
    tablePalette.setColor(QPalette::Base, theme.background);
    tablePalette.setColor(QPalette::AlternateBase, theme.background);
    tablePalette.setColor(QPalette::Text, theme.text);
    tablePalette.setColor(QPalette::WindowText, theme.text);
    tablePalette.setColor(QPalette::Window, theme.background);
    tablePalette.setColor(QPalette::Highlight, theme.selectedBackground);
    tablePalette.setColor(QPalette::HighlightedText, theme.selectedText);
    csv_table_->setPalette(tablePalette);
    csv_table_->viewport()->setPalette(tablePalette);
    csv_table_->viewport()->setBackgroundRole(QPalette::Base);
    csv_table_->viewport()->setAutoFillBackground(true);
    csv_table_->horizontalHeader()->setPalette(tablePalette);
    csv_table_->setStyleSheet(QStringLiteral(
        "QTableView { background-color: %1; alternate-background-color: %1; border: 1px solid %3; color: %2; gridline-color: %3; selection-background-color: %6; selection-color: %7; }"
        "QWidget#sessionViewerCsvViewport { background-color: %1; }"
        "QTableView::item { color: %2; }"
        "QTableView::item:selected, QTableView::item:selected:active, QTableView::item:selected:!active { background-color: %6; color: %7; }"
        "QHeaderView::section { background-color: %4; color: %5; border: 0px; border-right: 1px solid %3; border-bottom: 1px solid %3; padding: 4px 8px; }"
        "QTableCornerButton::section { background-color: %4; border: 0px; border-right: 1px solid %3; border-bottom: 1px solid %3; }")
        .arg(theme.background.name(), theme.text.name(), theme.grid.name(),
             theme.headerBackground.name(), theme.headerText.name(),
             theme.selectedBackground.name(), theme.selectedText.name()));
    csv_model_->setTheme(theme);
    updateMinimumTableHeight();
    csv_table_->viewport()->update();
}

void SessionDeviceDataWidget::updateMinimumTableHeight()
{
    const int minimumTableHeight = csv_table_->horizontalHeader()->sizeHint().height()
        + csv_table_->verticalHeader()->defaultSectionSize() * kMinimumVisibleCsvRows
        + csv_table_->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, csv_table_)
        + csv_table_->frameWidth() * 2;
    csv_table_->setMinimumHeight(minimumTableHeight);
}

SessionCsvHighlightResult SessionDeviceDataWidget::highlightTimestamp(
    const QVector<quint64>& timestampsUs,
    quint64 timestampUs,
    bool scrollToRow)
{
    SessionCsvHighlightResult result;
    if (timestampsUs.isEmpty() || csv_model_->rowCount() == 0)
    {
        csv_model_->setHighlightedRows({}, -1, {});
        return result;
    }
    const auto it = std::lower_bound(timestampsUs.cbegin(), timestampsUs.cend(), timestampUs);
    QVector<int> rows;
    rows.reserve(2);
    if (it == timestampsUs.cbegin())
    {
        rows.push_back(0);
        if (timestampsUs.size() > 1) rows.push_back(1);
    }
    else if (it == timestampsUs.cend())
    {
        if (timestampsUs.size() > 1) rows.push_back(timestampsUs.size() - 2);
        rows.push_back(timestampsUs.size() - 1);
    }
    else
    {
        const int upperIndex = static_cast<int>(it - timestampsUs.cbegin());
        rows.push_back(upperIndex - 1);
        rows.push_back(upperIndex);
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    qint64 bestDelta = std::numeric_limits<qint64>::max();
    QHash<int, QString> deltaTextByRow;
    QStringList descriptions;
    for (int row : rows)
    {
        const qint64 deltaUs = static_cast<qint64>(timestampsUs.at(row)) - static_cast<qint64>(timestampUs);
        if (std::llabs(deltaUs) < bestDelta)
        {
            bestDelta = std::llabs(deltaUs);
            result.primaryRow = row;
        }
        const QString deltaText = formatSignedDeltaMs(deltaUs);
        deltaTextByRow.insert(row, deltaText);
        descriptions.append(is_english_
            ? QStringLiteral("CSV row %1 (%2)").arg(fixedIntegerField(row + 1, 8), fixedTextField(deltaText, 12))
            : QStringLiteral("CSV 第%1行（%2）").arg(fixedIntegerField(row + 1, 8), fixedTextField(deltaText, 12)));
    }
    csv_model_->setHighlightedRows(rows, result.primaryRow, deltaTextByRow);
    if (scrollToRow && result.primaryRow >= 0)
    {
        csv_table_->scrollTo(
            csv_model_->index(rows.first(), 0),
            QAbstractItemView::PositionAtTop);
    }
    csv_table_->viewport()->update();
    result.description = descriptions.join(QStringLiteral(" | "));
    return result;
}

void SessionDeviceDataWidget::selectRowSilently(int row)
{
    const QSignalBlocker block(this);
    csv_table_->selectRow(row);
    csv_table_->scrollTo(csv_table_->currentIndex());
}

void SessionDeviceDataWidget::updateDisplayHeaders()
{
    QStringList displayHeaders;
    displayHeaders.reserve(csv_headers_.size() + 2);
    if (!calibration_) displayHeaders << (is_english_ ? QStringLiteral("No.") : QStringLiteral("序号"));
    if (!calibration_) displayHeaders << (is_english_ ? QStringLiteral("Delta") : QStringLiteral("时间误差"));
    displayHeaders << csv_headers_;
    csv_model_->setHeaders(displayHeaders);
    csv_table_->resizeColumnsToContents();
    auto *header = csv_table_->horizontalHeader();
    for (int column = 0; column < csv_table_->model()->columnCount(); ++column)
        csv_table_->setColumnWidth(column, std::min(csv_table_->columnWidth(column), header->defaultSectionSize()));
}

bool editSessionPeakSettings(
    QWidget *parent,
    bool english,
    int searchStartIndex,
    int searchEndIndex,
    int framePointCount,
    const SessionPeakFilterSettings& filter,
    SessionPeakSettingsInput& output)
{
    using PeakFilterMode = SessionPeakFilterMode;
    QDialog dialog(parent);
    dialog.setWindowTitle(english ? QStringLiteral("Peak Settings") : QStringLiteral("峰值设置"));
    VaporView::installCustomTitleBar(&dialog, false);
    QWidget *content = dialog.findChild<QWidget *>(QStringLiteral("customTitleBarContent"));
    if (!content) content = &dialog;
    auto *layout = qobject_cast<QVBoxLayout *>(content->layout());
    if (!layout) layout = new QVBoxLayout(content);
    layout->setContentsMargins(22, 18, 22, 18);
    layout->setSpacing(14);
    auto *formWidget = new QWidget(content);
    auto *formLayout = new QGridLayout(formWidget);
    formLayout->setContentsMargins(0, 0, 0, 0);
    formLayout->setHorizontalSpacing(14);
    formLayout->setVerticalSpacing(10);
    const int labelColumnWidth = QFontMetrics(formWidget->font()).horizontalAdvance(
        english ? QStringLiteral("Search Start") : QStringLiteral("区间最小值"));
    const int inputColumnWidth = 240;
    auto addFormRow = [formWidget, formLayout, labelColumnWidth](int row, const QString& text, QWidget *editor) {
        auto *label = new QLabel(text, formWidget);
        label->setMinimumWidth(labelColumnWidth);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        editor->setMinimumHeight(34);
        formLayout->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        formLayout->addWidget(editor, row, 1);
    };
    auto *startSpin = new QSpinBox(formWidget);
    startSpin->setRange(0, 10000000);
    startSpin->setSingleStep(1000);
    startSpin->setValue(searchStartIndex);
    startSpin->setMinimumWidth(inputColumnWidth);
    addFormRow(0, english ? QStringLiteral("Search Start") : QStringLiteral("搜索起点"), startSpin);
    auto *endCombo = new VaporView::SingleLevelPopupComboBox(formWidget);
    endCombo->setEditable(true);
    endCombo->setInsertPolicy(QComboBox::NoInsert);
    const QString fullFrameText = english ? QStringLiteral("Full Frame") : QStringLiteral("整帧");
    for (int fifth = 1; fifth < 5; ++fifth)
    {
        const int endpoint = static_cast<int>(static_cast<qint64>(framePointCount) * fifth / 5);
        const QString text = QString::number(endpoint);
        if (endpoint > 0 && endCombo->findText(text) < 0)
            endCombo->addItem(text);
    }
    endCombo->addItem(fullFrameText);
    endCombo->setCurrentIndex(endCombo->count() - 1);
    if (searchEndIndex > 0)
        endCombo->setEditText(QString::number(searchEndIndex));
    endCombo->setMinimumWidth(inputColumnWidth);
    VaporView::configureComboBoxPopup(endCombo, VaporView::isDarkThemeEnabled());
    addFormRow(1, english ? QStringLiteral("Search End") : QStringLiteral("搜索终点"), endCombo);
    auto *modeCombo = new VaporView::SingleLevelPopupComboBox(formWidget);
    // This compact dialog cannot contain the full popup plus its shadow.
    // Keep the dropdown anchored to its editor and constrain it to the screen.
    modeCombo->popupMenu()->setProperty("popupUseScreenBounds", true);
    modeCombo->addItem(english ? QStringLiteral("Off") : QStringLiteral("关闭"), static_cast<int>(PeakFilterMode::None));
    modeCombo->addItem(english ? QStringLiteral("IQR Outlier Filter") : QStringLiteral("IQR 异常值过滤"), static_cast<int>(PeakFilterMode::IqrOutlier));
    modeCombo->addItem(english ? QStringLiteral("Keep Range") : QStringLiteral("保留区间"), static_cast<int>(PeakFilterMode::KeepRange));
    modeCombo->addItem(english ? QStringLiteral("Exclude Range") : QStringLiteral("排除区间"), static_cast<int>(PeakFilterMode::ExcludeRange));
    modeCombo->setCurrentIndex(std::max(0, modeCombo->findData(static_cast<int>(filter.mode))));
    modeCombo->setMinimumWidth(inputColumnWidth);
    addFormRow(2, english ? QStringLiteral("Method") : QStringLiteral("方式"), modeCombo);
    auto *minEdit = new QLineEdit(QString::number(filter.minValue, 'f', 6), formWidget);
    auto *maxEdit = new QLineEdit(QString::number(filter.maxValue, 'f', 6), formWidget);
    minEdit->setMinimumWidth(inputColumnWidth);
    maxEdit->setMinimumWidth(inputColumnWidth);
    addFormRow(3, english ? QStringLiteral("Range Min") : QStringLiteral("区间最小值"), minEdit);
    addFormRow(4, english ? QStringLiteral("Range Max") : QStringLiteral("区间最大值"), maxEdit);
    formLayout->setColumnMinimumWidth(0, labelColumnWidth);
    formLayout->setColumnMinimumWidth(1, inputColumnWidth);
    formLayout->setColumnStretch(1, 1);
    layout->addWidget(formWidget);
    auto *hintLabel = new QLabel(
        english
            ? QStringLiteral("Peak search uses sample indexes [start, end). Search End = Full Frame uses all remaining samples. IQR removes statistical outliers. Keep Range keeps only values inside [min, max]. Exclude Range removes values inside [min, max]. If no peak remains after filtering, the plot shows no valid values.")
            : QStringLiteral("峰值搜索使用采样点下标 [起点, 终点)。搜索终点为“整帧”时表示一直搜索到本帧末尾。IQR 会过滤统计异常值。保留区间只保留 [最小值, 最大值] 内的峰值。排除区间会过滤 [最小值, 最大值] 内的峰值。过滤后没有峰值时，趋势图显示无有效值。"),
        content);
    hintLabel->setWordWrap(true);
    hintLabel->setMinimumWidth(labelColumnWidth + inputColumnWidth + formLayout->horizontalSpacing());
    layout->addWidget(hintLabel);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, content);
    buttons->button(QDialogButtonBox::Ok)->setText(english ? QStringLiteral("OK") : QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(english ? QStringLiteral("Cancel") : QStringLiteral("取消"));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.setMinimumSize(english ? QSize(520, 430) : QSize(500, 420));
    dialog.resize(dialog.minimumSize());
    if (dialog.exec() != QDialog::Accepted) return false;

    bool minOk = false;
    bool maxOk = false;
    const double minValue = minEdit->text().trimmed().toDouble(&minOk);
    const double maxValue = maxEdit->text().trimmed().toDouble(&maxOk);
    const int start = startSpin->value();
    const QString endText = endCombo->currentText().trimmed();
    bool endOk = endText == fullFrameText;
    const int end = endOk ? 0 : endText.toInt(&endOk);
    const PeakFilterMode mode = static_cast<PeakFilterMode>(modeCombo->currentData().toInt());
    if (!endOk || end < 0 || end > 10000000 || (end > 0 && end <= start))
    {
        QMessageBox::warning(parent, dialog.windowTitle(), english
            ? QStringLiteral("Search End must be greater than Search Start, or set to Full Frame.")
            : QStringLiteral("搜索终点必须大于搜索起点，或者设置为整帧。"));
        return false;
    }
    if ((mode == PeakFilterMode::KeepRange || mode == PeakFilterMode::ExcludeRange) && (!minOk || !maxOk))
    {
        QMessageBox::warning(parent, dialog.windowTitle(), english
            ? QStringLiteral("Please enter valid numeric range values.")
            : QStringLiteral("请输入有效的数值区间。"));
        return false;
    }
    output.searchStartIndex = start;
    output.searchEndIndex = end;
    output.filter.mode = mode;
    output.filter.minValue = minValue;
    output.filter.maxValue = maxValue;
    output.hasMinValue = minOk;
    output.hasMaxValue = maxOk;
    return true;
}

SessionLoadingDialog::SessionLoadingDialog(QWidget *owner)
    : owner_(owner)
{
}

SessionLoadingDialog::~SessionLoadingDialog()
{
    delete dialog_;
}

void SessionLoadingDialog::begin(const QString& text, bool english)
{
    if (!dialog_)
    {
        dialog_ = new QProgressDialog(owner_);
        dialog_->setWindowModality(Qt::NonModal);
        dialog_->setModal(false);
        dialog_->setCancelButton(nullptr);
        dialog_->setMinimumDuration(0);
        dialog_->setAutoClose(false);
        dialog_->setAutoReset(false);
        dialog_->setRange(0, 100);
        dialog_->setMinimumWidth(360);
        dialog_->setAttribute(Qt::WA_StyledBackground, true);
        dialog_->setAutoFillBackground(true);
        VaporView::installCustomTitleBar(dialog_, false);
        if (QWidget *content = dialog_->findChild<QWidget *>(QStringLiteral("customTitleBarContent")))
        {
            auto *layout = qobject_cast<QVBoxLayout *>(content->layout());
            if (!layout) layout = new QVBoxLayout(content);
            label_ = new QLabel(content);
            label_->setAlignment(Qt::AlignCenter);
            label_->setWordWrap(true);
            progress_bar_ = new QProgressBar(content);
            progress_bar_->setRange(0, 100);
            progress_bar_->setFormat(QStringLiteral("%p%"));
            progress_bar_->setTextVisible(true);
            progress_bar_->setMinimumHeight(14);
            layout->addWidget(label_);
            layout->addWidget(progress_bar_);
        }
    }
    dialog_->setWindowTitle(english ? QStringLiteral("Loading Data") : QStringLiteral("正在加载数据"));
    progress_percent_ = 0;
    applyTheme();
    update(text, 0);
    dialog_->show();
    dialog_->raise();
    {
        VV_UI_STALL_SPAN("SessionViewer::ExcludeUserInputEvents");
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }
}

void SessionLoadingDialog::update(const QString& text, int percent)
{
    if (!dialog_) return;
    progress_percent_ = std::clamp(percent, 0, 100);
    dialog_->setLabelText(text);
    dialog_->setValue(progress_percent_);
    if (label_) label_->setText(text);
    if (progress_bar_)
    {
        progress_bar_->setVisible(true);
        progress_bar_->setRange(0, 100);
        progress_bar_->setValue(progress_percent_);
    }
    {
        VV_UI_STALL_SPAN("SessionViewer::ExcludeUserInputEvents");
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }
}

void SessionLoadingDialog::finish(const QString& finalText)
{
    if (!dialog_) return;
    update(finalText, 100);
    dialog_->hide();
}

void SessionLoadingDialog::applyTheme()
{
    if (!dialog_ || !owner_) return;
    const QPalette sourcePalette = owner_->palette();
    QColor windowColor = sourcePalette.color(QPalette::Window);
    if (!windowColor.isValid() || windowColor.alpha() == 0) windowColor = sourcePalette.color(QPalette::Base);
    const bool dark = windowColor.lightness() < 128;
    const QColor panelColor = appThemeColor(dark ? AppThemeColor::Window : AppThemeColor::Surface, dark);
    const QColor fieldColor = appThemeColor(AppThemeColor::FieldBackground, dark);
    const QColor borderColor = appThemeColor(AppThemeColor::FieldBorder, dark);
    const QColor textColor = appThemeColor(AppThemeColor::TextStrong, dark);
    const QColor chunkColor = appThemeColor(AppThemeColor::ProgressChunk, dark);
    QPalette palette = dialog_->palette();
    palette.setColor(QPalette::Window, panelColor);
    palette.setColor(QPalette::Base, panelColor);
    palette.setColor(QPalette::Text, textColor);
    palette.setColor(QPalette::WindowText, textColor);
    dialog_->setPalette(palette);
    if (QWidget *content = dialog_->findChild<QWidget *>(QStringLiteral("customTitleBarContent")))
    {
        content->setAutoFillBackground(true);
        content->setPalette(palette);
        if (auto *layout = qobject_cast<QVBoxLayout *>(content->layout()))
        {
            layout->setContentsMargins(22, 18, 22, 18);
            layout->setSpacing(14);
        }
    }
    dialog_->setStyleSheet(QStringLiteral(
        "QProgressDialog, QWidget#customTitleBarContent { background-color: %1; color: %2; }"
        "QWidget#customTitleBarContent QLabel { background-color: transparent; color: %2; font-size: 14px; }"
        "QWidget#customTitleBarContent QProgressBar { background-color: %3; border: 1px solid %4; border-radius: 4px; min-height: 10px; text-align: center; color: %2; }"
        "QWidget#customTitleBarContent QProgressBar::chunk { background-color: %5; border-radius: 3px; }")
        .arg(panelColor.name(), textColor.name(), fieldColor.name(), borderColor.name(), chunkColor.name()));
}

}  // namespace VaporView::Ground::SessionUi
