#include "H300ConfigPanel.h"
#include "ground/widgets/NavigationTabs.h"
#include "HomeRadioLinkCard.h"
#include "SkyHostHistory.h"
#include "ground/wave/WaterProfileAccumulator.h"
#include "shared/WaterCalibrationUnits.h"
#include "ground/widgets/DeviceActionButton.h"
#include "ground/calibration/CalibrationService.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/ComboBoxStyle.h"
#include <QStyleFactory>
#include "ground/devices/DeviceRatePolicy.h"
#include "ground/widgets/SerialPortComboSupport.h"
#include "BaudRateComboSupport.h"
#include "ground/widgets/DeviceEnabledCheckBox.h"
#include "FpgaExtensions.h"
#include "ground/calibration/WaterCalibrationPage.h"
#include "ground/widgets/StorageManagerDialog.h"

#include <QDateTime>
#include <QEvent>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QLayout>
#include <QLinearGradient>
#include <QProgressBar>
#include <QPointer>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <utility>

namespace
{

constexpr int kMainContentBottomFadeHeight = 36;

class DeviceCardsLayoutController final : public QObject
{
public:
    DeviceCardsLayoutController(QScrollArea *scroll, QGridLayout *layout, QWidget *serial, QWidget *motion,
                                QWidget *summaryBody, std::function<void()> reflowSummary)
        : QObject(scroll), scroll_(scroll), layout_(layout), serial_(serial), motion_(motion),
          reflow_summary_(std::move(reflowSummary))
    {
        scroll_->viewport()->installEventFilter(this);
        summaryBody->installEventFilter(this);
        connect(scroll_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] { refresh(); });
        serial_->installEventFilter(this);
        motion_->installEventFilter(this);
    }

    void refresh()
    {
        if (running_ || !scroll_->isVisible()) return;
        sync();
        schedule();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Show || (event->type() == QEvent::Resize &&
            static_cast<QResizeEvent *>(event)->size().width() != static_cast<QResizeEvent *>(event)->oldSize().width()))
            refresh();
        else if (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange ||
            event->type() == QEvent::StyleChange)
            schedule();
        return QObject::eventFilter(watched, event);
    }

private:
    void schedule()
    {
        if (pending_) return;
        pending_ = true;
        QTimer::singleShot(0, this, [this] {
            pending_ = false;
            if (scroll_->isVisible()) sync();
        });
    }

    void sync()
    {
        if (running_) return;
        QScopedValueRollback guard(running_, true);
        reflow_summary_();
        arrangeCards();
        scroll_->widget()->layout()->activate();
    }

    void arrangeCards()
    {
        // Source-mode transitions temporarily fix the serial card's height.
        // Release that lock once the transition has settled so scaled or
        // expanded contents can determine the height of the shared row.
        if (serial_->maximumHeight() != QWIDGETSIZE_MAX)
            serial_->setMaximumHeight(QWIDGETSIZE_MAX);
        if (serial_->minimumHeight() != 0)
            serial_->setMinimumHeight(0);
        const auto margins = scroll_->widget()->layout()->contentsMargins();
        const int available = scroll_->viewport()->width() - margins.left() - margins.right();
        const int serialWidth = std::max(serial_->minimumSizeHint().width(), serial_->sizeHint().width());
        const int motionWidth = motion_->minimumSizeHint().width();
        const bool sideBySide = available >= serialWidth + layout_->horizontalSpacing() + motionWidth;
        if (sideBySide == side_by_side_ && initialized_) return;
        initialized_ = true;
        side_by_side_ = sideBySide;
        layout_->removeWidget(serial_);
        layout_->removeWidget(motion_);
        serial_->setSizePolicy(QSizePolicy::Expanding, sideBySide ? QSizePolicy::Preferred : QSizePolicy::Fixed);
        motion_->setSizePolicy(QSizePolicy::Expanding, sideBySide ? QSizePolicy::Preferred : QSizePolicy::Fixed);
        layout_->addWidget(serial_, 0, 0);
        layout_->addWidget(motion_, sideBySide ? 0 : 1, sideBySide ? 1 : 0);
        layout_->setColumnStretch(0, sideBySide ? 1 : 0);
        layout_->setColumnStretch(1, sideBySide ? 1 : 0);
        layout_->invalidate();
    }
    QScrollArea *scroll_;
    QGridLayout *layout_;
    QWidget *serial_;
    QWidget *motion_;
    std::function<void()> reflow_summary_;
    bool running_ = false;
    bool pending_ = false;
    bool initialized_ = false;
    bool side_by_side_ = false;
};

class AppSidebarButton final : public QPushButton
{
public:
    using QPushButton::QPushButton;

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (!property(kSidebarCompactProperty).toBool())
        {
            QPushButton::paintEvent(event);
            return;
        }

        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        option.icon = QIcon();
        QPainter painter(this);
        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);

        const QFontMetrics metrics(font());
        const int gap = std::max(2, height() / 20);
        const int contentHeight = iconSize().height() + gap + metrics.height();
        const int top = (height() - contentHeight) / 2;
        const QRect iconRect((width() - iconSize().width()) / 2, top,
                             iconSize().width(), iconSize().height());
        icon().paint(&painter, iconRect, Qt::AlignCenter,
                     isEnabled() ? QIcon::Normal : QIcon::Disabled,
                     isChecked() ? QIcon::On : QIcon::Off);
        const QRect textRect(2, iconRect.bottom() + 1 + gap, width() - 4, metrics.height());
        if (isChecked()) option.palette.setColor(QPalette::ButtonText, Qt::white);
        style()->drawItemText(&painter, textRect, Qt::AlignCenter, option.palette,
                               isEnabled(), text(), QPalette::ButtonText);
    }
};

class HomeDeviceStatusCapsule final : public QLabel
{
public:
    using QLabel::QLabel;

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (property("state").toString() != QStringLiteral("warning"))
        {
            QLabel::paintEvent(event);
            return;
        }

        QFrame::paintEvent(event);
        // Use the normal capsule's padding for the icon so warnings keep the grid width.
        constexpr int iconSize = 10;
        constexpr int edge = 3;
        constexpr int gap = 2;
        const QColor color = VaporView::appThemeColor(AppThemeColor::Warning,
                                                       qApp->property(kAppDarkThemeProperty).toBool());
        QPainter painter(this);
        painter.setPen(color);
        const int iconLeft = width() - edge - iconSize;
        painter.drawText(QRect(edge, 0, iconLeft - edge - gap, height()),
                         Qt::AlignCenter | Qt::TextSingleLine, text());
        createLucideIcon(QStringLiteral("triangle-alert"), color).paint(
            &painter, QRect(iconLeft, (height() - iconSize) / 2, iconSize, iconSize));
    }
};

// A long transaction error must not set the minimum width of both temperature cards.
class Ai8StatusLabel final : public QLabel
{
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return QSize(0, QLabel::minimumSizeHint().height()); }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (fontMetrics().horizontalAdvance(text()) <= contentsRect().width()) {
            QLabel::paintEvent(event);
            return;
        }
        QFrame::paintEvent(event);
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(contentsRect(), alignment(), fontMetrics().elidedText(text(), Qt::ElideRight, contentsRect().width()));
    }
};

class InternalEnvironmentValueLabel final : public QLabel
{
public:
    InternalEnvironmentValueLabel(const QString &reservedText, QWidget *parent)
        : QLabel(parent), reserved_text_(reservedText)
    {
        setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }

    QSize sizeHint() const override
    {
        QSize hint = QLabel::sizeHint();
        // Keep a stable value area, recalculated for the active font and UI scale.
        hint.setWidth(std::max(hint.width(), fontMetrics().horizontalAdvance(reserved_text_) + 1));
        return hint;
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

private:
    QString reserved_text_;
};


QString epsilonSideTitleText(const QString& source)
{
    if (source.contains(QLatin1Char(' ')))
    {
        return source.split(QLatin1Char(' '), Qt::SkipEmptyParts).join(QLatin1Char('\n'));
    }

    QStringList characters;
    characters.reserve(source.size());
    for (const QChar ch : source)
    {
        if (!ch.isSpace())
        {
            characters << QString(ch);
        }
    }
    return characters.join(QLatin1Char('\n'));
}

void updateEpsilonSideTitleWidth(QLabel *label)
{
    if (!label)
    {
        return;
    }

    int titleWidth = kEpsilonSideTitleWidth;
    const QFontMetrics metrics(label->font());
    for (const QString& line : label->text().split(QLatin1Char('\n')))
    {
        titleWidth = std::max(titleWidth, metrics.horizontalAdvance(line) + 8);
    }
    label->setFixedWidth(titleWidth);
}

QFrame *createTelemetrySummarySourcePill(QWidget *parent)
{
    auto *pill = new QFrame(parent);
    pill->setObjectName(QStringLiteral("telemetrySummarySourcePill"));
    pill->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    pill->setMinimumHeight(kMainPageButtonHeight);
    pill->setToolTip(QString());

    auto *layout = new QHBoxLayout(pill);
    layout->setContentsMargins(6, 1, 6, 1);
    layout->setSpacing(4);

    auto *nameLabel = new QLabel(pill);
    nameLabel->setObjectName(QStringLiteral("telemetrySummarySourcePillNameLabel"));
    nameLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    nameLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    nameLabel->setTextFormat(Qt::PlainText);
    layout->addWidget(nameLabel, 0, Qt::AlignVCenter);

    auto *valueLabel = new QLabel(pill);
    valueLabel->setObjectName(QStringLiteral("telemetrySummarySourcePillValueLabel"));
    valueLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    valueLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    valueLabel->setTextFormat(Qt::PlainText);
    layout->addWidget(valueLabel, 0, Qt::AlignVCenter);

    return pill;
}

int topLevelCardShadowSafeRightInset(int fontScalePercent)
{
    const qreal shadowScale = std::max<qreal>(0.5, fontScalePercent / 100.0);
    return static_cast<int>(std::ceil(
               VaporView::kTopLevelCardShadowBlurRadius * shadowScale * 0.6)) +
           1;
}

void installStableVerticalScrollBarVisibility(QScrollArea *scrollArea)
{
    if (!scrollArea || !scrollArea->verticalScrollBar())
    {
        return;
    }

    auto *scrollBar = scrollArea->verticalScrollBar();
    auto *opacityEffect = new QGraphicsOpacityEffect(scrollBar);
    scrollBar->setGraphicsEffect(opacityEffect);

    const auto syncVisibility = [scrollBar, opacityEffect]() {
        opacityEffect->setOpacity(
            scrollBar->maximum() > scrollBar->minimum() ? 1.0 : 0.0);
    };
    QObject::connect(scrollBar, &QScrollBar::rangeChanged,
                     scrollBar, [syncVisibility](int, int) { syncVisibility(); });
    syncVisibility();
}

class ScrollAreaBottomFadeOverlay final : public QWidget
{
public:
    explicit ScrollAreaBottomFadeOverlay(QScrollArea *scrollArea)
        : QWidget(scrollArea->viewport())
        , vertical_scroll_bar_(scrollArea->verticalScrollBar())
    {
        setObjectName(QStringLiteral("mainContentBottomFade"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAutoFillBackground(false);
        setFocusPolicy(Qt::NoFocus);

        parentWidget()->installEventFilter(this);
        connect(vertical_scroll_bar_, &QScrollBar::rangeChanged,
                this, [this]() { syncVisibility(); });
        connect(vertical_scroll_bar_, &QScrollBar::valueChanged,
                this, [this]() { syncVisibility(); });

        syncGeometry();
        syncVisibility();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parentWidget() && event->type() == QEvent::Resize)
        {
            syncGeometry();
            syncVisibility();
        }
        return QWidget::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);

        const bool dark = VaporView::isDarkThemeEnabled();
        QColor transparentSurface = appThemeColor(AppThemeColor::Surface, dark);
        QColor softShadow = appThemeColor(AppThemeColor::SurfaceSunken, dark);
        QColor middleFog = transparentSurface;
        QColor denseFog = transparentSurface;
        QColor bottomFog = transparentSurface;
        transparentSurface.setAlpha(0);
        softShadow.setAlpha(dark ? 40 : 24);
        middleFog.setAlpha(dark ? 112 : 96);
        denseFog.setAlpha(dark ? 218 : 204);
        bottomFog.setAlpha(248);

        QLinearGradient fogGradient(0.0, 0.0, 0.0, static_cast<qreal>(height()));
        fogGradient.setColorAt(0.0, transparentSurface);
        fogGradient.setColorAt(0.18, softShadow);
        fogGradient.setColorAt(0.48, middleFog);
        fogGradient.setColorAt(0.78, denseFog);
        fogGradient.setColorAt(1.0, bottomFog);

        QPainter painter(this);
        painter.fillRect(rect(), fogGradient);
    }

private:
    void syncGeometry()
    {
        QWidget *viewport = parentWidget();
        const int fadeHeight = std::min(kMainContentBottomFadeHeight, viewport->height());
        setGeometry(0,
                    std::max(0, viewport->height() - fadeHeight),
                    viewport->width(),
                    fadeHeight);
        raise();
    }

    void syncVisibility()
    {
        const bool contentContinuesBelow =
            vertical_scroll_bar_->maximum() > vertical_scroll_bar_->minimum() &&
            vertical_scroll_bar_->value() < vertical_scroll_bar_->maximum();
        setVisible(contentContinuesBelow);
        if (contentContinuesBelow)
        {
            raise();
        }
    }

    QScrollBar *vertical_scroll_bar_;
};

void installScrollAreaBottomFade(QScrollArea *scrollArea)
{
    if (!scrollArea || !scrollArea->viewport())
    {
        return;
    }
    new ScrollAreaBottomFadeOverlay(scrollArea);
}

class ScrollAreaRightInsetSynchronizer final : public QObject
{
public:
    ScrollAreaRightInsetSynchronizer(QScrollArea *scrollArea,
                                     QLayout *contentLayout,
                                     std::function<int()> scrollBarRightInset)
        : QObject(scrollArea)
        , scroll_area_(scrollArea)
        , content_widget_(scrollArea ? scrollArea->widget() : nullptr)
        , content_layout_(contentLayout)
        , vertical_scroll_bar_(scrollArea ? scrollArea->verticalScrollBar() : nullptr)
        , scroll_bar_right_inset_(std::move(scrollBarRightInset))
    {
        if (scroll_area_)
        {
            scroll_area_->installEventFilter(this);
        }
        if (content_widget_)
        {
            content_widget_->installEventFilter(this);
        }
        if (vertical_scroll_bar_)
        {
            connect(vertical_scroll_bar_, &QScrollBar::rangeChanged,
                    this, [this](int, int) { sync(); scheduleSync(); });
        }
        // Establish the hidden-scrollbar rail before the page can be shown.
        // Waiting for the queued pass leaves stretchable cards one rail wider
        // for the first frame, which is visible as a right-edge flash.
        sync();
        scheduleSync();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if ((watched == scroll_area_ || watched == content_widget_) &&
            (event->type() == QEvent::Resize ||
             event->type() == QEvent::LayoutRequest ||
             event->type() == QEvent::Show ||
             event->type() == QEvent::FontChange ||
             event->type() == QEvent::StyleChange))
        {
            if (event->type() == QEvent::Show) sync();
            scheduleSync();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void scheduleSync()
    {
        if (sync_pending_)
        {
            return;
        }

        sync_pending_ = true;
        QTimer::singleShot(0, this, [this]() {
            sync_pending_ = false;
            sync();
        });
    }

    void sync()
    {
        if (syncing_ || !content_layout_ || !vertical_scroll_bar_ || !scroll_bar_right_inset_)
        {
            return;
        }

        QScopedValueRollback guard(syncing_, true);
        const bool reservesVerticalScrollBar =
            scroll_area_ &&
            scroll_area_->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOn;
        const bool needsVerticalScrollBar =
            reservesVerticalScrollBar ||
            vertical_scroll_bar_->maximum() > vertical_scroll_bar_->minimum();
        const int targetRightInset = std::max(0, scroll_bar_right_inset_()) +
            (needsVerticalScrollBar ? 0 : kMainContentVerticalScrollBarWidth);
        QMargins margins = content_layout_->contentsMargins();
        if (margins.right() != targetRightInset)
        {
            margins.setRight(targetRightInset);
            content_layout_->setContentsMargins(margins);
            if (scroll_area_->isVisible()) content_layout_->activate();
        }
    }

    QPointer<QScrollArea> scroll_area_;
    QPointer<QWidget> content_widget_;
    QPointer<QLayout> content_layout_;
    QPointer<QScrollBar> vertical_scroll_bar_;
    std::function<int()> scroll_bar_right_inset_;
    bool syncing_ = false;
    bool sync_pending_ = false;
};

void installScrollAreaRightInsetSynchronizer(QScrollArea *scrollArea,
                                             QLayout *contentLayout,
                                             std::function<int()> scrollBarRightInset)
{
    if (!scrollArea || !contentLayout || !scrollBarRightInset)
    {
        return;
    }

    new ScrollAreaRightInsetSynchronizer(scrollArea,
                                         contentLayout,
                                         std::move(scrollBarRightInset));
}

void clearTitleApplicationMenuSelection(QWidget *root)
{
    if (!root)
    {
        return;
    }

    const QList<QWidget *> rows = root->findChildren<QWidget *>(QString(), Qt::FindChildrenRecursively);
    for (QWidget *row : rows)
    {
        if (!row || !row->property("titleApplicationMenuItem").toBool())
        {
            continue;
        }
        setWidgetBooleanProperty(row, "selected", false);
        setWidgetBooleanProperty(row, "keyboardFocus", false);
    }
}

class TitleApplicationMenuRow final : public QToolButton
{
public:
    explicit TitleApplicationMenuRow(QWidget *parent = nullptr)
        : QToolButton(parent)
    {
        setProperty("titleApplicationMenuItem", true);
        setAttribute(Qt::WA_StyledBackground, true);
        setAutoRaise(false);
        setCheckable(false);
        setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
        setMouseTracking(true);
        setProperty("keyboardFocus", false);
    }

    void setKeyboardFocus(bool active)
    {
        setWidgetBooleanProperty(this, "keyboardFocus", active);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        QStyleOption option;
        option.initFrom(this);
        QPainter painter(this);
        style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);
    }

    void focusInEvent(QFocusEvent *event) override
    {
        QToolButton::focusInEvent(event);
        setKeyboardFocus(true);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        QToolButton::focusOutEvent(event);
        setKeyboardFocus(false);
    }
};

class TitleApplicationMenuKeyFilter final : public QObject
{
public:
    explicit TitleApplicationMenuKeyFilter(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    void setHandler(std::function<bool(QKeyEvent *)> handler)
    {
        handler_ = std::move(handler);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        Q_UNUSED(watched);
        if (event->type() == QEvent::KeyPress && handler_)
        {
            return handler_(static_cast<QKeyEvent *>(event));
        }
        return false;
    }

private:
    std::function<bool(QKeyEvent *)> handler_;
};

QList<TitleApplicationMenuRow *> titleApplicationMenuRows(QWidget *root)
{
    QList<TitleApplicationMenuRow *> rows;
    if (!root)
    {
        return rows;
    }

    for (QToolButton *candidate : root->findChildren<QToolButton *>(QString(),
                                                                     Qt::FindChildrenRecursively))
    {
        if (auto *row = dynamic_cast<TitleApplicationMenuRow *>(candidate))
        {
            rows.push_back(row);
        }
    }
    return rows;
}

TitleApplicationMenuRow *firstEnabledTitleApplicationMenuRow(QWidget *root)
{
    const QList<TitleApplicationMenuRow *> rows = titleApplicationMenuRows(root);
    for (TitleApplicationMenuRow *row : rows)
    {
        if (row && row->isVisible() && row->isEnabled())
        {
            return row;
        }
    }
    return nullptr;
}

QVector<TitleApplicationMenuRow *> enabledVisibleTitleApplicationMenuRows(QWidget *root)
{
    QVector<TitleApplicationMenuRow *> rows;
    const QList<TitleApplicationMenuRow *> candidates = titleApplicationMenuRows(root);
    rows.reserve(candidates.size());
    for (TitleApplicationMenuRow *row : candidates)
    {
        if (row && row->isVisible() && row->isEnabled())
        {
            rows.push_back(row);
        }
    }
    return rows;
}

}  // namespace

void MainWindow::openStorageManager()
{
    if (state_->storage_manager_) {
        state_->storage_manager_->show();
        state_->storage_manager_->raise();
        state_->storage_manager_->activateWindow();
        return;
    }
    const auto root = QDir(configuredRecordingDirectory()).absolutePath();
    const auto service = state_->calibration_service_;
    const auto base = QDir(service->storageDirectory());
    VaporView::StorageCatalog::Catalog catalog{root,
        {{"sessions", root}, {"calibration_evidence", base.filePath("evidence")},
         {"calibration_drafts", base.filePath("drafts")}, {"calibration_archive", base.filePath("archive")}},
        [recorder = state_->recording_service_.get(), service](const QString& category, const QString& name) {
            const auto session = QFileInfo(recorder->activeSessionDirectory()).fileName();
            if (category == "sessions" && name.compare(session, Qt::CaseInsensitive) == 0)
                return QStringLiteral("正在录制中，禁止删除");
            return service->storageLockReason(category, name);
        }};
    auto* dialog = new VaporView::StorageManagerDialog(catalog, state_->remote_sky_controller_.get(), state_->is_english_, this);
    state_->storage_manager_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->localDeletionFinished = [service] { service->refreshFiles(); };
    dialog->openInDataViewer = [this](const QString& path) {
        onOpenSessionViewerClicked();
        return state_->session_viewer_window_->openSessionPath(path);
    };
    dialog->openRemoteCalibrationWave = [this](const QString& name, const QJsonObject& entry) {
        if (!ensureSessionViewerWindow()->openRemoteCalibrationWaveform(state_->remote_sky_controller_.get(), name, entry))
            return false;
        onOpenSessionViewerClicked();
        return true;
    };
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::setupMenuBar()
{
    state_->data_menu_ = menuBar()->addMenu("");

    state_->recording_directory_action_ = new QAction(this);
    connect(state_->recording_directory_action_, &QAction::triggered, this, &MainWindow::onChooseRecordingDirectoryClicked);
    state_->data_menu_->addAction(state_->recording_directory_action_);

    state_->recording_rate_menu_ = state_->data_menu_->addMenu("");
    rebuildRecordingRateMenu();

    state_->gateway_action_ = new QAction(this);
    state_->gateway_action_->setObjectName(QStringLiteral("gatewaySettingsAction"));
    connect(state_->gateway_action_, &QAction::triggered, this, &MainWindow::showGatewaySettings);
    state_->data_menu_->addAction(state_->gateway_action_);

    state_->devices_menu_ = menuBar()->addMenu("");

    state_->epsilon_packet_rates_action_ = new QAction(this);
    connect(state_->epsilon_packet_rates_action_, &QAction::triggered, this, &MainWindow::onConfigureEpsilonPacketRatesClicked);
    state_->devices_menu_->addAction(state_->epsilon_packet_rates_action_);

    state_->epsilon_rtcm_port_action_ = new QAction(this);
    connect(state_->epsilon_rtcm_port_action_, &QAction::triggered, this, &MainWindow::onConfigureEpsilonRtcmPortClicked);
    state_->devices_menu_->addAction(state_->epsilon_rtcm_port_action_);

    state_->epsilon_reconfigure_action_ = new QAction(this);
    connect(state_->epsilon_reconfigure_action_, &QAction::triggered, this, &MainWindow::onReconfigureEpsilonClicked);
    state_->devices_menu_->addAction(state_->epsilon_reconfigure_action_);

    state_->session_viewer_action_ = new QAction(this);
    connect(state_->session_viewer_action_, &QAction::triggered, this, &MainWindow::onOpenSessionViewerClicked);

    state_->view_menu_ = menuBar()->addMenu("");
    state_->view_menu_->addAction(state_->session_viewer_action_);

#ifdef VAPORVIEW_HAS_OSGEARTH
    auto *map = state_->map3d_controller_.get();
    map->setLiveTelemetryProvider([this] { return map3DLiveTelemetrySnapshot(); });
    map->setWaterProfileProviders([this]() -> quint64 {
        return state_->water_profile_ ? state_->water_profile_->revision() : 0;
    }, [this](int inSituResM, int columnResM) {
        VaporView::Map3D::Map3DWaterProfileSnapshot result;
        if (!state_->session_replay_) {
            const auto water = state_->calibration_service_->liveSnapshot();
            result.calibrationSelected = water.calibrationSelected && water.calibrationValid;
            result.unit = water.unit;
            result.inSituUnit = water.inSituUnit;
            result.calibrationName = water.calibrationName;
        }
        const auto *profile = state_->water_profile_.get();
        if (!profile) return result;
        Q_UNUSED(columnResM);
        {
            constexpr int ch = 0;
            auto& dest = result.channels[ch];
            dest.revision = profile->revision();
            dest.resolutionM = inSituResM;
            dest.totalSamples = profile->rawSampleCount(ch);
            if (const auto latest = profile->latest(ch)) {
                dest.hasLatest = true;
                dest.latestHeightM = latest->heightM;
                dest.latestConcentration = latest->concentration;
                dest.latestTimeMs = latest->timeMs;
            }
            if (dest.resolutionM == WaterProfileAccumulator::unbinnedResolution) {
                for (const auto& point : profile->rawPoints(ch))
                    dest.rawPoints.push_back({point.heightM, point.concentration, point.timeMs, point.sampleCount});
            } else {
                for (const auto& layer : profile->layers(ch, dest.resolutionM))
                    dest.layers.push_back({layer.binIndex, layer.minHeightM, layer.maxHeightM, layer.centerHeightM,
                                           layer.meanConcentration, layer.stdDev, layer.sampleCount});
            }
        }
        return result;
    });
    state_->map3d_action_ = new QAction(this);
    connect(state_->map3d_action_, &QAction::triggered, this, &MainWindow::onOpenMap3DWindowClicked);

    state_->map3d_diagnostics_action_ = new QAction(this);
    connect(state_->map3d_diagnostics_action_, &QAction::triggered, this, &MainWindow::onOpenMap3DDiagnosticsClicked);

    state_->view_menu_->addAction(state_->map3d_action_);
#endif

    state_->developer_menu_ = menuBar()->addMenu("");
    state_->developer_options_action_ = new QAction(this);
    state_->developer_options_action_->setObjectName(QStringLiteral("developerOptionsAction"));
    state_->developer_options_action_->setCheckable(true);
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    state_->developer_options_action_->setEnabled(!state_->virtual_fpga_port_);
    state_->developer_options_action_->setChecked(!state_->virtual_fpga_port_ &&
        settings.value(QStringLiteral("developer_options_enabled"), false).toBool());
    connect(state_->developer_options_action_, &QAction::toggled,
            this, &MainWindow::onDeveloperOptionsToggled);
    state_->developer_menu_->addAction(state_->developer_options_action_);
    state_->developer_menu_->addSeparator();
#ifdef VAPORVIEW_HAS_OSGEARTH
    state_->developer_menu_->addAction(state_->map3d_diagnostics_action_);
    state_->developer_menu_->addSeparator();
#endif
    state_->ui_test_mode_action_ = new QAction(this);
    state_->ui_test_mode_action_->setObjectName(QStringLiteral("uiTestModeAction"));
    state_->ui_test_mode_action_->setCheckable(true);
    connect(state_->ui_test_mode_action_, &QAction::toggled,
            this, &MainWindow::onUiTestModeTriggered);
    state_->developer_menu_->addAction(state_->ui_test_mode_action_);

    auto *simulation = new QAction(this);
    simulation->setObjectName(QStringLiteral("remoteSimulationAction"));
    simulation->setCheckable(true);
    state_->developer_menu_->addAction(simulation);
    connect(simulation, &QAction::toggled, this, [this, simulation](bool enabled) {
        setRemoteSimulationEnabled(simulation, enabled);
    });

    auto *uiTestScenarioMenu = state_->developer_menu_->addMenu(QString());
    uiTestScenarioMenu->setObjectName(QStringLiteral("uiTestScenarioMenu"));
    state_->ui_test_scenario_group_ = new QActionGroup(this);
    state_->ui_test_scenario_group_->setExclusive(true);
    auto createScenarioAction = [this, uiTestScenarioMenu](int scenario) {
        auto *action = new QAction(this);
        action->setCheckable(true);
        action->setData(scenario);
        state_->ui_test_scenario_group_->addAction(action);
        uiTestScenarioMenu->addAction(action);
        return action;
    };
    state_->ui_test_normal_action_ = createScenarioAction(0);
    state_->ui_test_partial_failure_action_ = createScenarioAction(1);
    state_->ui_test_stalled_action_ = createScenarioAction(2);
    state_->ui_test_normal_action_->setChecked(true);
    connect(state_->ui_test_scenario_group_, &QActionGroup::triggered,
            this, &MainWindow::onUiTestScenarioTriggered);
    uiTestScenarioMenu->setEnabled(false);

    state_->exit_action_ = new QAction(this);
    state_->exit_action_->setShortcut(QKeySequence::Quit);
    connect(state_->exit_action_, &QAction::triggered, this, &MainWindow::exitApplication);
    state_->data_menu_->addAction(state_->exit_action_);

    state_->font_menu_ = menuBar()->addMenu("");
    state_->font_scale_group_ = new QActionGroup(this);
    state_->font_scale_group_->setExclusive(true);

    state_->font_tiny_action_ = new QAction(this);
    state_->font_tiny_action_->setData(60);
    state_->font_scale_group_->addAction(state_->font_tiny_action_);
    state_->font_menu_->addAction(state_->font_tiny_action_);

    state_->font_extra_small_action_ = new QAction(this);
    state_->font_extra_small_action_->setData(80);
    state_->font_scale_group_->addAction(state_->font_extra_small_action_);
    state_->font_menu_->addAction(state_->font_extra_small_action_);

    state_->font_small_action_ = new QAction(this);
    state_->font_small_action_->setData(90);
    state_->font_scale_group_->addAction(state_->font_small_action_);
    state_->font_menu_->addAction(state_->font_small_action_);

    state_->font_normal_action_ = new QAction(this);
    state_->font_normal_action_->setData(100);
    state_->font_scale_group_->addAction(state_->font_normal_action_);
    state_->font_menu_->addAction(state_->font_normal_action_);

    state_->font_large_action_ = new QAction(this);
    state_->font_large_action_->setData(115);
    state_->font_scale_group_->addAction(state_->font_large_action_);
    state_->font_menu_->addAction(state_->font_large_action_);

    state_->font_extra_large_action_ = new QAction(this);
    state_->font_extra_large_action_->setData(130);
    state_->font_scale_group_->addAction(state_->font_extra_large_action_);
    state_->font_menu_->addAction(state_->font_extra_large_action_);

    connect(state_->font_scale_group_, &QActionGroup::triggered, this, &MainWindow::onFontScaleTriggered);

    updateFontScaleMenuCheckIcons();

    state_->language_menu_ = menuBar()->addMenu("");

    state_->lang_action_ = new QAction(this);
    state_->lang_action_->setIcon(createLanguageIcon());
    connect(state_->lang_action_, &QAction::triggered, this, &MainWindow::onSwitchLanguage);
    state_->language_menu_->addAction(state_->lang_action_);

    state_->help_menu_ = menuBar()->addMenu("");

    state_->check_updates_action_ = new QAction(this);
    state_->check_updates_action_->setObjectName(QStringLiteral("checkUpdatesAction"));
    connect(state_->check_updates_action_, &QAction::triggered, this, &MainWindow::onCheckUpdatesClicked);
    state_->help_menu_->addAction(state_->check_updates_action_);

    state_->about_action_ = new QAction(this);
    connect(state_->about_action_, &QAction::triggered, this, &MainWindow::showAboutDialog);
    state_->help_menu_->addAction(state_->about_action_);
}

void MainWindow::setupToolBar()
{
    state_->telemetry_link_btn_ = new QAction(this);
    state_->telemetry_link_btn_->setObjectName(QStringLiteral("telemetryLinkAction"));
    connect(state_->telemetry_link_btn_, &QAction::triggered, this, &MainWindow::onTelemetryLinkClicked);
    updateTelemetryLinkAction();

    state_->refresh_ports_btn_ = new QAction(this);
    state_->refresh_ports_btn_->setIcon(createRefreshIcon());
    connect(state_->refresh_ports_btn_, &QAction::triggered, this, &MainWindow::onRefreshPortsClicked);

    state_->connect_btn_ = new QAction(this);
    state_->connect_btn_->setIcon(createConnectIcon());
    connect(state_->connect_btn_, &QAction::triggered, this, &MainWindow::onConnectClicked);

    state_->cancel_connect_btn_ = new QAction(this);
    state_->cancel_connect_btn_->setIcon(createCancelIcon());
    state_->cancel_connect_btn_->setEnabled(false);
    connect(state_->cancel_connect_btn_, &QAction::triggered, this, &MainWindow::onCancelConnectClicked);

    state_->disconnect_btn_ = new QAction(this);
    state_->disconnect_btn_->setIcon(createDisconnectIcon());
    state_->disconnect_btn_->setEnabled(false);
    connect(state_->disconnect_btn_, &QAction::triggered, this, &MainWindow::onDisconnectClicked);

    state_->scheduled_recording_action_ = new QAction(this);
    state_->scheduled_recording_action_->setIcon(createTimerIcon());
    connect(state_->scheduled_recording_action_, &QAction::triggered, this, &MainWindow::onScheduledRecordingClicked);

    state_->start_recording_btn_ = new QAction(this);
    state_->start_recording_btn_->setIcon(createPlayIcon());
    state_->start_recording_btn_->setEnabled(false);
    connect(state_->start_recording_btn_, &QAction::triggered, this, &MainWindow::onStartRecordingClicked);

    state_->pause_recording_btn_ = new QAction(this);
    state_->pause_recording_btn_->setIcon(createPauseIcon());
    state_->pause_recording_btn_->setEnabled(false);
    connect(state_->pause_recording_btn_, &QAction::triggered, this, &MainWindow::onPauseRecordingClicked);

    state_->stop_recording_btn_ = new QAction(this);
    state_->stop_recording_btn_->setIcon(createStopIcon());
    state_->stop_recording_btn_->setEnabled(false);
    connect(state_->stop_recording_btn_, &QAction::triggered, this, &MainWindow::onStopRecordingClicked);

    state_->rtk_config_action_ = new QAction(this);
    updateRtkConfigIcon();
    connect(state_->rtk_config_action_, &QAction::triggered, this, &MainWindow::onRtkConfigClicked);
    if (state_->devices_menu_)
    {
        state_->devices_menu_->addAction(state_->rtk_config_action_);
    }

    state_->clear_log_action_ = new QAction(this);
    state_->clear_log_action_->setIcon(createClearLogIcon());
    connect(state_->clear_log_action_, &QAction::triggered, this, &MainWindow::onClearLogClicked);

    state_->log_filter_menu_ = new SingleLevelPopupMenu(this);
    state_->log_filter_menu_->setObjectName(QStringLiteral("logFilterMenu"));
    state_->log_filter_menu_->setPanelPadding(12);
    state_->log_filter_menu_->setCornerRadius(10);
    state_->log_filter_menu_->refreshTheme();

    auto createLogFilterAction = [this](const QString& objectName, const std::function<void()>& handler) {
        auto *row = new SingleLevelPopupMenuRow(state_->log_filter_menu_);
        row->setObjectName(objectName);
        row->setTextAlignment(SingleLevelPopupTextAlignment::Left);
        row->setHorizontalPadding(scalePixels(18), scalePixels(14));
        row->setRowSpacing(scalePixels(6));
        row->setCheckSlotWidth(scalePixels(18));
        row->setCheckIconSize(QSize(scalePixels(16), scalePixels(16)));
        row->setRowHeight(scalePixels(36));
        row->setMinimumRowWidth(scalePixels(120));
        row->setCloseOnClick(true);
        auto *action = state_->log_filter_menu_->addRow(row);
        action->setObjectName(objectName);
        action->setCheckable(false);
        connect(action, &QAction::triggered, this, [handler]() {
            handler();
        });
        return action;
    };

    state_->log_filter_ack_action_ = createLogFilterAction(QStringLiteral("logFilterAttentionMenuAction"), [this]() {
        setLogViewMode(VaporView::Ground::Main::LogUiViewMode::Attention);
    });
    state_->log_filter_config_action_ = createLogFilterAction(QStringLiteral("logFilterAllMenuAction"), [this]() {
        setLogViewMode(VaporView::Ground::Main::LogUiViewMode::All);
    });
    state_->log_filter_connection_action_ = createLogFilterAction(QStringLiteral("logFilterDebugMenuAction"), [this]() {
        setLogViewMode(VaporView::Ground::Main::LogUiViewMode::Debug);
    });
    state_->log_filter_recording_action_ = createLogFilterAction(QStringLiteral("logFilterAutoFollowMenuAction"), [this]() {
        state_->log_auto_follow_enabled_ = !state_->log_auto_follow_enabled_;
        QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
        VaporView::setPersistentSetting(settings,
                                        QStringLiteral("log_auto_follow"),
                                        state_->log_auto_follow_enabled_);
        updateLogFilterAction();
        if (state_->log_auto_follow_enabled_)
        {
            scrollLogViewToBottom();
        }
    });
    state_->log_filter_source_category_action_ =
        createLogFilterAction(QStringLiteral("logFilterSourceCategoryMenuAction"), [this]() {
            state_->log_hide_source_category_enabled_ = !state_->log_hide_source_category_enabled_;
            QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
            VaporView::setPersistentSetting(settings,
                                            QStringLiteral("log_hide_source_category"),
                                            state_->log_hide_source_category_enabled_);
            if (state_->log_model_)
            {
                state_->log_model_->setHideSourceCategory(state_->log_hide_source_category_enabled_);
            }
            updateLogFilterAction();
        });

    state_->session_viewer_action_->setIcon(createWaveformViewerIcon());
#ifdef VAPORVIEW_HAS_OSGEARTH
    if (state_->map3d_action_)
    {
        state_->map3d_action_->setIcon(createLucideIcon(QStringLiteral("earth"), toolbarColor(AppThemeColor::ToolbarBlue)));
    }
    if (state_->map3d_diagnostics_action_)
    {
        state_->map3d_diagnostics_action_->setIcon(createLucideIcon(QStringLiteral("activity"), toolbarColor(AppThemeColor::ToolbarBlue)));
    }
#endif

    state_->theme_toggle_action_ = new QAction(this);
    connect(state_->theme_toggle_action_, &QAction::triggered, this, &MainWindow::onToggleTheme);

    setupCustomTitleBar();
    updateThemeAction();
}

void MainWindow::setupCustomTitleBar()
{
    state_->custom_title_bar_ = new QWidget(this);
    state_->custom_title_bar_->setObjectName(QStringLiteral("customTitleBar"));
    state_->custom_title_bar_->installEventFilter(this);

    auto *titleLayout = new QHBoxLayout(state_->custom_title_bar_);
    titleLayout->setContentsMargins(kAppSidebarVisualPadding * 2, 0, 8, 0);
    titleLayout->setSpacing(6);

    state_->custom_logo_label_ = new QLabel(state_->custom_title_bar_);
    state_->custom_logo_label_->setObjectName(QStringLiteral("customTitleLogo"));
    state_->custom_logo_label_->setFixedSize(24, 24);
    state_->custom_logo_label_->setAlignment(Qt::AlignCenter);
    state_->custom_logo_label_->setCursor(Qt::PointingHandCursor);
    state_->custom_logo_label_->setFocusPolicy(Qt::StrongFocus);
    state_->custom_logo_label_->setAttribute(Qt::WA_Hover, true);
    state_->custom_logo_label_->setProperty(kCustomLogoStateProperty, QStringLiteral("logo"));
    state_->custom_logo_label_->setProperty("titleBarHover", false);
    state_->custom_logo_label_->installEventFilter(this);
    titleLayout->addWidget(state_->custom_logo_label_, 0, Qt::AlignVCenter);

    state_->title_menu_btn_ = createTitleBarIconButton(QStringLiteral("titleBarMenuButton"), state_->custom_title_bar_);
    state_->title_menu_btn_->setFocusPolicy(Qt::StrongFocus);
    connect(state_->title_menu_btn_, &QToolButton::clicked, this, &MainWindow::showTitleApplicationMenu);
    titleLayout->addWidget(state_->title_menu_btn_, 0, Qt::AlignVCenter);

    state_->custom_title_label_ = new QLabel(QStringLiteral("VaporView"), state_->custom_title_bar_);
    state_->custom_title_label_->setObjectName(QStringLiteral("customTitleLabel"));
    state_->custom_title_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    state_->custom_title_label_->setAlignment(Qt::AlignCenter);
    state_->custom_title_label_->installEventFilter(this);
    titleLayout->addWidget(state_->custom_title_label_, 0);

    state_->ui_test_mode_badge_ = new QLabel(state_->custom_title_bar_);
    state_->ui_test_mode_badge_->setObjectName(QStringLiteral("uiTestModeBadge"));
    state_->ui_test_mode_badge_->setAlignment(Qt::AlignCenter);
    state_->ui_test_mode_badge_->setFocusPolicy(Qt::NoFocus);
    state_->ui_test_mode_badge_->hide();
    titleLayout->addWidget(state_->ui_test_mode_badge_, 0, Qt::AlignVCenter);

    state_->source_mode_switch_ = createSourceModeOverviewSwitchButton(state_->custom_title_bar_);
    state_->source_mode_switch_->setFixedSize(128, kMainPageButtonHeight);
    state_->source_mode_switch_->setEnglish(state_->is_english_);
    connect(state_->source_mode_switch_,
            &VaporView::Ground::Widgets::SegmentedSwitchButton::selectionRequested,
            this,
            [this](bool remoteSelected) {
                requestSourceModeSelection(remoteSelected);
            });

    titleLayout->addWidget(state_->source_mode_switch_, 0, Qt::AlignVCenter);
    state_->sensor_transport_switch_ = new VaporView::Ground::Widgets::SegmentedSwitchButton(state_->custom_title_bar_);
    state_->sensor_transport_switch_->setObjectName(QStringLiteral("titleSensorTransportSwitch"));
    state_->sensor_transport_switch_->setFixedSize(128, kMainPageButtonHeight);
    state_->sensor_transport_switch_->setAutoToggle(false);
    connect(state_->sensor_transport_switch_,
            &VaporView::Ground::Widgets::SegmentedSwitchButton::selectionRequested,
            this, [this](bool fpgaSelected) {
                auto *combo = state_->device_config_.sensor_transport_path_combo;
                if (!combo || state_->virtual_fpga_port_) return;
                const int index = combo->findData(VaporView::sensorTransportPathToString(fpgaSelected
                    ? VaporView::SensorTransportPath::FpgaRelay : VaporView::SensorTransportPath::DirectDevices));
                if (index < 0 || index == combo->currentIndex()) return;
                if (!combo->isEnabled())
                {
                    QString message;
                    if (isRemoteSkyMode() && !state_->remote_config_session_.reading &&
                        !state_->remote_config_session_.applying && !state_->remote_config_session_.saving)
                    {
                        message = state_->is_english_
                            ? QStringLiteral("Connect to Sky and read its device configuration before switching Direct/FPGA mode.")
                            : QStringLiteral("请先连接天空端并读取设备配置，再切换直连/FPGA模式。");
                    }
                    else if (!isRemoteSkyMode() && state_->is_connected_)
                    {
                        message = state_->is_english_
                            ? QStringLiteral("A device is connected. Disconnect before switching Direct/FPGA mode.")
                            : QStringLiteral("当前设备已连接。请先断开连接，再切换直连/FPGA模式。");
                    }
                    else
                    {
                        message = state_->is_english_
                            ? QStringLiteral("An operation is in progress. Wait for it to finish before switching Direct/FPGA mode.")
                            : QStringLiteral("当前操作进行中。请等待操作完成，再切换直连/FPGA模式。");
                    }
                    QMessageBox::information(this,
                        state_->is_english_ ? QStringLiteral("Switch Sensor Transport") : QStringLiteral("切换连接方式"),
                        message);
                    return;
                }
                combo->setCurrentIndex(index);
            });
    titleLayout->addWidget(state_->sensor_transport_switch_, 0, Qt::AlignVCenter);
    state_->developer_switch_separator_ = addTitleBarSeparator(titleLayout);
    updateDeveloperSwitchVisibility();
    titleLayout->addWidget(createTitleBarActionButton(state_->telemetry_link_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->refresh_ports_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->connect_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->cancel_connect_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->disconnect_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    addTitleBarSeparator(titleLayout);
    titleLayout->addWidget(createTitleBarActionButton(state_->scheduled_recording_action_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->start_recording_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->pause_recording_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    titleLayout->addWidget(createTitleBarActionButton(state_->stop_recording_btn_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
    addTitleBarSeparator(titleLayout);
    titleLayout->addWidget(createTitleBarActionButton(state_->session_viewer_action_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
#ifdef VAPORVIEW_HAS_OSGEARTH
    titleLayout->addWidget(createTitleBarActionButton(state_->map3d_action_, state_->custom_title_bar_), 0, Qt::AlignVCenter);
#endif
    addTitleBarSeparator(titleLayout);
    state_->title_language_btn_ = createTitleBarIconButton(QStringLiteral("titleBarButton"), state_->custom_title_bar_);
    state_->title_language_btn_->setAccessibleName(QStringLiteral("titleLanguageButton"));
    connect(state_->title_language_btn_, &QToolButton::clicked, this, &MainWindow::onSwitchLanguage);
    titleLayout->addWidget(state_->title_language_btn_, 0, Qt::AlignVCenter);
    auto *themeToggleButton =
        createTitleBarActionButton(state_->theme_toggle_action_, state_->custom_title_bar_);
    themeToggleButton->setAccessibleName(QStringLiteral("titleThemeButton"));
    titleLayout->addWidget(themeToggleButton, 0, Qt::AlignVCenter);
    titleLayout->addStretch(1);
    state_->log_side_panel_toggle_btn_ = createTitleBarIconButton(QStringLiteral("titleBarButton"), state_->custom_title_bar_);
    state_->log_side_panel_toggle_btn_->setAccessibleName(QStringLiteral("logSidePanelToggleButton"));
    connect(state_->log_side_panel_toggle_btn_, &QToolButton::clicked, this, &MainWindow::toggleLogSidePanel);
    titleLayout->addWidget(state_->log_side_panel_toggle_btn_, 0, Qt::AlignVCenter);
    addTitleBarSeparator(titleLayout);

    state_->window_minimize_btn_ = createTitleBarIconButton(QStringLiteral("windowMinimizeButton"), state_->custom_title_bar_);
    connect(state_->window_minimize_btn_, &QToolButton::clicked, this, &QWidget::showMinimized);
    titleLayout->addWidget(state_->window_minimize_btn_, 0, Qt::AlignVCenter);

    state_->window_maximize_btn_ = createTitleBarIconButton(QStringLiteral("windowMaximizeButton"), state_->custom_title_bar_);
    connect(state_->window_maximize_btn_, &QToolButton::clicked, this, &MainWindow::toggleWindowMaximized);
    titleLayout->addWidget(state_->window_maximize_btn_, 0, Qt::AlignVCenter);

    state_->window_close_btn_ = createTitleBarIconButton(QStringLiteral("windowCloseButton"), state_->custom_title_bar_);
    connect(state_->window_close_btn_, &QToolButton::clicked, this, &QWidget::close);
    titleLayout->addWidget(state_->window_close_btn_, 0, Qt::AlignVCenter);

    menuBar()->hide();
    setMenuWidget(state_->custom_title_bar_);
    updateCustomTitleBarTexts();
    updateCustomTitleBarStyle();
}

QToolButton *MainWindow::createTitleBarActionButton(QAction *action, QWidget *parent)
{
    auto *button = new QToolButton(parent);
    button->setObjectName(QStringLiteral("titleBarButton"));
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setAutoRaise(false);
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty(kTitleBarHoverProperty, false);
    configureHoverParticipant(button, kTitleBarHoverParticipantProperty, this);
    if (!action)
    {
        button->setEnabled(false);
        return button;
    }

    auto syncFromAction = [button, action]() {
        button->setIcon(action->icon());
        button->setEnabled(action->isEnabled());
        button->setVisible(action->isVisible());
        button->setCheckable(action->isCheckable());
        button->setChecked(action->isChecked());
        button->setToolTip(action->toolTip());
        button->setAccessibleName(action->text());
        button->setWhatsThis(action->whatsThis());
        button->setProperty(kTooltipShortcutProperty, shortcutTextFromAction(action));
    };
    syncFromAction();
    connect(action, &QAction::changed, button, syncFromAction);
    connect(button, &QToolButton::clicked, action, [action]() {
        if (action && action->isEnabled())
        {
            action->trigger();
        }
    });
    return button;
}

QToolButton *MainWindow::createTitleBarIconButton(const QString& objectName, QWidget *parent)
{
    auto *button = new QToolButton(parent);
    button->setObjectName(objectName);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setAutoRaise(false);
    button->setFocusPolicy(Qt::NoFocus);
    button->setProperty(kTitleBarHoverProperty, false);
    configureHoverParticipant(button, kTitleBarHoverParticipantProperty, this);
    return button;
}

QFrame *MainWindow::addTitleBarSeparator(QHBoxLayout *layout)
{
    auto *separator = new QFrame(state_->custom_title_bar_);
    separator->setObjectName(QStringLiteral("titleBarSeparator"));
    separator->setFixedWidth(1);
    separator->setFixedHeight(scalePixels(28));
    separator->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    layout->addWidget(separator, 0, Qt::AlignVCenter);
    return separator;
}

void MainWindow::updateDeveloperSwitchVisibility()
{
    const bool visible = state_->developer_options_action_->isChecked();
    state_->source_mode_switch_->setVisible(visible);
    state_->sensor_transport_switch_->setVisible(visible);
    state_->developer_switch_separator_->setVisible(visible);
}

void MainWindow::onDeveloperOptionsToggled(bool enabled)
{
    if (!enabled && !isRemoteSkyMode())
    {
        requestSourceModeSelection(true);
    }

    const bool remoteDirectInUse = isRemoteSkyMode() && !isUiTestMode() &&
        state_->remote_sky_controller_->isOpen() && !isFpgaRelayPath();
    if (!enabled && (!isRemoteSkyMode() || remoteDirectInUse))
    {
        const QSignalBlocker blocker(state_->developer_options_action_);
        state_->developer_options_action_->setChecked(true);
        if (remoteDirectInUse)
        {
            QMessageBox::information(this, state_->developer_options_action_->text(),
                state_->is_english_
                    ? QStringLiteral("Switch the remote sensor path to FPGA or disconnect the telemetry link before turning off Developer Options.")
                    : QStringLiteral("请先将远程传感器路径切换为 FPGA，或断开数传链路，再关闭开发者选项。"));
        }
        return;
    }

    if (enabled && !state_->remote_config_session_.loaded)
    {
        // Revealing the selectors keeps the current Remote FPGA preview.
        state_->remote_config_session_.desired.sensor_transport_path = VaporView::SensorTransportPath::FpgaRelay;
    }
    QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
    settings.setValue(QStringLiteral("developer_options_enabled"), enabled);
    updateDeveloperSwitchVisibility();
    updateDeviceConfigTexts();
    updateSourceModeUi();
    updateFpgaPageBackend();
    syncRtkConfigPageState();
}

void MainWindow::discardTitleApplicationMenuPanel()
{
    if (!state_->title_application_panel_ && !state_->title_application_sub_panel_ && !state_->title_application_nested_panel_)
    {
        return;
    }

    QFrame *panel = state_->title_application_panel_;
    QFrame *subPanel = state_->title_application_sub_panel_;
    QFrame *nestedPanel = state_->title_application_nested_panel_;
    state_->title_application_panel_ = nullptr;
    state_->title_application_sub_panel_ = nullptr;
    state_->title_application_nested_panel_ = nullptr;
    if (panel)
    {
        panel->hide();
        panel->deleteLater();
    }
    if (subPanel)
    {
        subPanel->hide();
        subPanel->deleteLater();
    }
    if (nestedPanel)
    {
        nestedPanel->hide();
        nestedPanel->deleteLater();
    }
}

void MainWindow::createTitleApplicationMenuPanel()
{
    if (state_->title_application_panel_ || !state_->central_widget_)
    {
        return;
    }

    auto *panel = createFloatingTitleMenuPanel(this);
    panel->setObjectName(QStringLiteral("titleApplicationPanel"));
    panel->setAttribute(Qt::WA_ShowWithoutActivating, false);
    panel->hide();
    state_->title_application_panel_ = panel;
    panel->raise();

    auto *subPanel = createFloatingTitleMenuPanel(this);
    subPanel->setObjectName(QStringLiteral("titleApplicationSubPanel"));
    subPanel->setAttribute(Qt::WA_ShowWithoutActivating, false);
    subPanel->hide();
    state_->title_application_sub_panel_ = subPanel;
    subPanel->raise();

    auto *nestedPanel = createFloatingTitleMenuPanel(this);
    nestedPanel->setObjectName(QStringLiteral("titleApplicationNestedPanel"));
    nestedPanel->setAttribute(Qt::WA_ShowWithoutActivating, false);
    nestedPanel->hide();
    state_->title_application_nested_panel_ = nestedPanel;
    nestedPanel->raise();

    auto closePanel = [this]() {
        if (state_->title_application_panel_)
        {
            state_->title_application_panel_->hide();
            clearTitleApplicationMenuSelection(state_->title_application_panel_);
        }
        if (state_->title_application_sub_panel_)
        {
            state_->title_application_sub_panel_->hide();
            clearTitleApplicationMenuSelection(state_->title_application_sub_panel_);
        }
        if (state_->title_application_nested_panel_)
        {
            state_->title_application_nested_panel_->hide();
            clearTitleApplicationMenuSelection(state_->title_application_nested_panel_);
        }
        if (state_->title_menu_btn_ && state_->title_menu_btn_->isVisible())
        {
            activateWindow();
            QTimer::singleShot(0, this, [this]() {
                if (state_->title_menu_btn_ && state_->title_menu_btn_->isVisible())
                {
                    state_->title_menu_btn_->setFocus(Qt::OtherFocusReason);
                }
            });
        }
    };

    const bool uiBusy = state_->connection_attempt_in_progress_ || state_->port_detection_in_progress_ || state_->epsilon_reconfigure_in_progress_;

    struct TitleMenuCommand
    {
        QString commandId;
        QAction *action = nullptr;
        QString text;
        QString shortcut;
        bool enabled = true;
        bool checkable = false;
        bool checked = false;
        bool separatorBefore = false;
        std::function<void()> handler;
        QVector<TitleMenuCommand> submenu;
    };
    struct TitleMenuSection
    {
        QString title;
        QVector<TitleMenuCommand> commands;
    };

    QFont menuFont = qApp->font();
    menuFont.setPixelSize(std::max(1, scalePixels(16)));
    menuFont.setWeight(QFont::Normal);
    panel->setFont(menuFont);
    subPanel->setFont(menuFont);
    nestedPanel->setFont(menuFont);
    const QFontMetrics menuMetrics(menuFont);
    const int rowVerticalPadding = scalePixels(4);
    const int rowHeight = std::max(scalePixels(32), menuMetrics.height() + rowVerticalPadding * 2);
    const int menuVerticalPadding = scalePixels(5);
    const int menuInset = scalePixels(5);
    panel->setStyleSheet(titleApplicationPanelStyleSheet(state_->dark_theme_enabled_));
    const int rowLeftPadding = scalePixels(9);
    const int rowRightPadding = scalePixels(9);
    const int rowSpacing = scalePixels(6);
    const int checkColumnWidth = scalePixels(18);
    const int checkIconSize = scalePixels(16);
    const int arrowFontSize = scalePixels(16);
    const int arrowColumnWidth = std::max(scalePixels(18), arrowFontSize);
    const int shortcutGap = scalePixels(24);
    const int mainMenuMinWidth = scalePixels(192);
    const int subMenuMinWidth = scalePixels(192);
    subPanel->setStyleSheet(titleApplicationPanelStyleSheet(state_->dark_theme_enabled_));
    nestedPanel->setStyleSheet(titleApplicationPanelStyleSheet(state_->dark_theme_enabled_));
    auto commandRowsHeight = [menuVerticalPadding, rowHeight](const QVector<TitleMenuCommand>& commands) {
        return menuVerticalPadding * 2 + rowHeight * static_cast<int>(commands.size());
    };
    auto createAction = [this](const QString& commandId,
                               const QString& text,
                               const QString& shortcut,
                               bool enabled,
                               bool checkable,
                               bool checked,
                               const std::function<void()>& handler) {
        auto *action = new QAction(text, state_->title_application_panel_);
        action->setObjectName(commandId);
        action->setProperty("titleMenuCommandId", commandId);
        if (shortcut.contains(QLatin1Char('+')))
        {
            action->setShortcut(QKeySequence(shortcut));
        }
        action->setEnabled(enabled);
        action->setCheckable(checkable);
        action->setChecked(checked);
        if (handler)
        {
            connect(action, &QAction::triggered, this, [handler]() { handler(); });
        }
        return action;
    };
    auto command = [&createAction](const QString& commandId,
                                   const QString& text,
                                   const QString& shortcut,
                                   bool enabled,
                                   bool checkable,
                                   bool checked,
                                   bool separatorBefore,
                                   const std::function<void()>& handler = {},
                                   const QVector<TitleMenuCommand>& submenu = {}) {
        TitleMenuCommand item;
        item.commandId = commandId;
        item.action = createAction(commandId, text, shortcut, enabled, checkable, checked, handler);
        item.text = text;
        item.shortcut = shortcut;
        item.enabled = enabled;
        item.checkable = checkable;
        item.checked = checked;
        item.separatorBefore = separatorBefore;
        item.handler = handler;
        item.submenu = submenu;
        return item;
    };

    QVector<TitleMenuSection> sections;
    TitleMenuSection fileSection{
        state_->is_english_ ? QStringLiteral("File") : QStringLiteral("文件"),
        {
            command(QStringLiteral("titleMenuRecordingFolderAction"),
                    state_->is_english_ ? QStringLiteral("Recording Folder") : QStringLiteral("记录目录"),
                    QStringLiteral("Ctrl+R"),
                    true,
                    false,
                    false,
                    false,
                    [this]() { onChooseRecordingDirectoryClicked(); }),
            command(QStringLiteral("titleMenuDataViewerAction"),
                    state_->is_english_ ? QStringLiteral("Data Viewer") : QStringLiteral("数据查看器"),
                    QString(),
                    true,
                    false,
                    false,
                    false,
                    [this]() { onOpenSessionViewerClicked(); }),
            command(QStringLiteral("titleMenuStorageManagerAction"),
                    state_->is_english_ ? QStringLiteral("Storage Manager") : QStringLiteral("存储管理"),
                    {}, true, false, false, false, [this] { openStorageManager(); }),
            command(QStringLiteral("titleMenuExitAction"),
                    state_->is_english_ ? QStringLiteral("Exit") : QStringLiteral("退出"),
                    QStringLiteral("Ctrl+Q"),
                    true,
                    false,
                    false,
                    true,
                    [this]() { close(); })
        }
    };

    const QVector<TitleMenuCommand> languageCommands{
        command(QStringLiteral("titleMenuLanguageChineseAction"),
                state_->is_english_ ? QStringLiteral("Chinese") : QStringLiteral("中文"),
                QString(),
                true,
                true,
                !state_->is_english_,
                false,
                [this]() {
                    if (state_->is_english_)
                    {
                        onSwitchLanguage();
                    }
                }),
        command(QStringLiteral("titleMenuLanguageEnglishAction"),
                state_->is_english_ ? QStringLiteral("English") : QStringLiteral("英文"),
                QString(),
                true,
                true,
                state_->is_english_,
                false,
                [this]() {
                    if (!state_->is_english_)
                    {
                        onSwitchLanguage();
                    }
                })
    };

    const auto viewSizeChecked = [this](int minPercent, int maxPercent) {
        return state_->font_scale_percent_ >= minPercent &&
               state_->font_scale_percent_ <= maxPercent;
    };
    const auto adjustViewSize = [this](int deltaPercent) {
        setFontScale(std::clamp(state_->font_scale_percent_ + deltaPercent, 60, 180));
    };
    const auto logModeText = [this](VaporView::Ground::Main::LogUiViewMode mode) {
        using VaporView::Ground::Main::LogUiViewMode;
        switch(mode)
        {
        case LogUiViewMode::Attention: return state_->is_english_ ? QStringLiteral("Attention") : QStringLiteral("关注");
        case LogUiViewMode::All: return state_->is_english_ ? QStringLiteral("All") : QStringLiteral("全部");
        case LogUiViewMode::Debug: return state_->is_english_ ? QStringLiteral("Debug") : QStringLiteral("调试");
        }
        return QString();
    };
    QVector<TitleMenuCommand> defaultLogModeCommands;
    for(auto mode : {VaporView::Ground::Main::LogUiViewMode::Attention,
                    VaporView::Ground::Main::LogUiViewMode::All,
                    VaporView::Ground::Main::LogUiViewMode::Debug})
    {
        defaultLogModeCommands.push_back(command(
            QStringLiteral("titleMenuDefaultLog%1Action").arg(VaporView::Ground::Main::uiLogViewModeToSetting(mode)),
            logModeText(mode), QString(), true, true,
            mode == state_->default_log_view_mode_, false,
            [this, mode]() { setDefaultLogViewMode(mode); }));
    }
    TitleMenuSection viewSection{
        state_->is_english_ ? QStringLiteral("View") : QStringLiteral("视图"),
        {
            command(QStringLiteral("titleMenuViewSizeIncreaseAction"),
                    state_->is_english_ ? QStringLiteral("Zoom In") : QStringLiteral("放大"),
                    QString(),
                    state_->font_scale_percent_ < 180,
                    false,
                    false,
                    true,
                    [adjustViewSize]() { adjustViewSize(10); }),
            command(QStringLiteral("titleMenuViewSizeStandardAction"),
                    state_->is_english_ ? QStringLiteral("Standard") : QStringLiteral("标准"),
                    QString(),
                    true,
                    true,
                    viewSizeChecked(96, 107),
                    false,
                    [this]() { setFontScale(100); }),
            command(QStringLiteral("titleMenuViewSizeDecreaseAction"),
                    state_->is_english_ ? QStringLiteral("Zoom Out") : QStringLiteral("缩小"),
                    QString(),
                    state_->font_scale_percent_ > 60,
                    false,
                    false,
                    false,
                    [adjustViewSize]() { adjustViewSize(-10); }),
            command(QStringLiteral("titleMenuViewLogPanelAction"),
                    state_->is_english_ ? QStringLiteral("Log Panel") : QStringLiteral("日志面板"),
                    QString(),
                    true,
                    true,
                    !state_->log_side_panel_collapsed_,
                    true,
                    [this]() { toggleLogSidePanel(); }),
            command(QStringLiteral("titleMenuDefaultLogLevelAction"),
                    state_->is_english_ ? QStringLiteral("Default log display level") : QStringLiteral("默认显示日志级别"),
                    logModeText(state_->default_log_view_mode_),
                    true,
                    false,
                    false,
                    false,
                    {},
                    defaultLogModeCommands),
            command(QStringLiteral("titleMenuLanguageAction"),
                    state_->is_english_ ? QStringLiteral("Language") : QStringLiteral("语言"),
                    state_->is_english_ ? QStringLiteral("English") : QStringLiteral("中文"),
                    true,
                    false,
                    false,
                    false,
                    {},
                    languageCommands)
#ifdef VAPORVIEW_HAS_OSGEARTH
            ,
            command(QStringLiteral("titleMenuMap3DAction"),
                    state_->is_english_ ? QStringLiteral("3D Map") : QStringLiteral("三维地图"),
                    QString(),
                    true,
                    false,
                    false,
                    true,
                    [this]() { onOpenMap3DWindowClicked(); })
#endif
        }
    };

    TitleMenuSection developerSection{state_->is_english_ ? QStringLiteral("Developer") : QStringLiteral("开发者"), {}};
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuDeveloperOptionsAction"),
                state_->developer_options_action_->text(),
                QString(),
                state_->developer_options_action_->isEnabled(),
                true,
                state_->developer_options_action_->isChecked(),
                true,
                [this]() { state_->developer_options_action_->trigger(); }));
    QVector<TitleMenuCommand> uiTestScenarioCommands{
        command(QStringLiteral("titleMenuUiTestScenarioNormalAction"),
                state_->is_english_ ? QStringLiteral("Normal operation") : QStringLiteral("正常运行"),
                QString(),
                state_->ui_test_mode_enabled_,
                true,
                state_->ui_test_model_->scenario() == VaporView::Ground::Devices::UiTestScenario::Normal,
                false,
                [this]() { setUiTestScenario(VaporView::Ground::Devices::UiTestScenario::Normal); }),
        command(QStringLiteral("titleMenuUiTestScenarioPartialFailureAction"),
                state_->is_english_ ? QStringLiteral("Partial device failure") : QStringLiteral("部分设备异常"),
                QString(),
                state_->ui_test_mode_enabled_,
                true,
                state_->ui_test_model_->scenario() == VaporView::Ground::Devices::UiTestScenario::PartialFailure,
                false,
                [this]() { setUiTestScenario(VaporView::Ground::Devices::UiTestScenario::PartialFailure); }),
        command(QStringLiteral("titleMenuUiTestScenarioDataStalledAction"),
                state_->is_english_ ? QStringLiteral("Data stalled") : QStringLiteral("数据停更"),
                QString(),
                state_->ui_test_mode_enabled_,
                true,
                state_->ui_test_model_->scenario() == VaporView::Ground::Devices::UiTestScenario::DataStalled,
                false,
                [this]() { setUiTestScenario(VaporView::Ground::Devices::UiTestScenario::DataStalled); })
    };
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuUiTestModeAction"),
                state_->is_english_ ? QStringLiteral("UI Test Mode") : QStringLiteral("界面测试模式"),
                QString(),
                true,
                true,
                state_->ui_test_mode_enabled_,
                false,
                [this]() { setUiTestModeEnabled(!state_->ui_test_mode_enabled_); }));
    if (auto *simulation = findChild<QAction *>("remoteSimulationAction")) {
        developerSection.commands.push_back(
            command(QStringLiteral("titleMenuRemoteSimulationAction"), simulation->text(), QString(),
                    simulation->isEnabled(), true, simulation->isChecked(), false,
                    [simulation]() { simulation->trigger(); }));
    }
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuUiTestScenarioAction"),
                state_->is_english_ ? QStringLiteral("UI Test Scenario") : QStringLiteral("界面测试场景"),
                QString(),
                state_->ui_test_mode_enabled_,
                false,
                false,
                true,
                {},
                uiTestScenarioCommands));
#ifdef VAPORVIEW_HAS_OSGEARTH
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuMapDataDiagnosticsAction"),
                state_->is_english_ ? QStringLiteral("Map Data Diagnostics") : QStringLiteral("地图数据诊断"),
                QString(),
                true,
                false,
                false,
                false,
                [this]() { onOpenMap3DDiagnosticsClicked(); }));
#endif
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuTcpWaveRecordRawAction"),
                state_->is_english_ ? QStringLiteral("TCP wave: record every raw frame") : QStringLiteral("TCP波形：记录完整原始帧"),
                QString(),
                true,
                true,
                state_->waveform_recording_rate_hz_ == 0,
                false,
                [this]() { setWaveformRecordingRateHz(0); }));
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuEpsilonRecordRawAction"),
                state_->is_english_ ? QStringLiteral("EPSILON: record verified raw frames") : QStringLiteral("EPSILON：记录已校验原始帧"),
                QString(),
                true,
                true,
                state_->imu_recording_rate_hz_ == 0,
                false,
                [this]() { setImuRecordingRateHz(0); }));
    QVector<TitleMenuCommand> csvRateCommands;
    for (int rate : QVector<int>{1, 2, 5, 10, 20, 50, 100, 200})
    {
        csvRateCommands.push_back(command(QStringLiteral("titleMenuCsvRate%1HzAction").arg(rate),
                                          QStringLiteral("%1 Hz").arg(rate),
                                          QString(),
                                          true,
                                          true,
                                          rate == std::clamp(state_->recording_export_rate_hz_, 1, 200),
                                          false,
                                          [this, rate]() { setRecordingExportRateHz(rate); }));
    }
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuDeviceCsvRecordingRateAction"),
                state_->is_english_ ? QStringLiteral("Device CSV recording rate") : QStringLiteral("设备CSV记录频率"),
                QStringLiteral("%1 Hz").arg(std::clamp(state_->recording_export_rate_hz_, 1, 200)),
                true,
                false,
                false,
                true,
                {},
                csvRateCommands));
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuEpsilonPacketRatesAction"),
                state_->is_english_ ? QStringLiteral("EPSILON Packet Rates") : QStringLiteral("设置EPSILON包频率"),
                QString(),
                !uiBusy,
                false,
                false,
                true,
                [this]() { onConfigureEpsilonPacketRatesClicked(); }));
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuConfigureEpsilonRtcmPortAction"),
                state_->is_english_ ? QStringLiteral("Configure EPSILON RTCM Port") : QStringLiteral("配置EPSILON RTCM串口"),
                QString(),
                !uiBusy,
                false,
                false,
                false,
                [this]() { onConfigureEpsilonRtcmPortClicked(); }));
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuReconfigureEpsilonOutputAction"),
                state_->is_english_ ? QStringLiteral("Reconfigure EPSILON Output") : QStringLiteral("重新配置EPSILON输出"),
                QString(),
                !uiBusy,
                false,
                false,
                false,
                [this]() { onReconfigureEpsilonClicked(); }));
    developerSection.commands.push_back(
        command(QStringLiteral("titleMenuRtkConfigAction"),
                state_->is_english_ ? QStringLiteral("RTK Config") : QStringLiteral("RTK配置"),
                QString(),
                true,
                false,
                false,
                true,
                [this]() { onRtkConfigClicked(); }));

    TitleMenuSection helpSection{
        state_->is_english_ ? QStringLiteral("Help") : QStringLiteral("帮助"),
        {
            command(QStringLiteral("titleMenuCheckUpdatesAction"),
                    state_->is_english_ ? QStringLiteral("Check for Updates") : QStringLiteral("检查更新"),
                    QString(),
                    true,
                    false,
                    false,
                    false,
                    [this]() { onCheckUpdatesClicked(); }),
            command(QStringLiteral("titleMenuAboutAction"),
                    state_->is_english_ ? QStringLiteral("About") : QStringLiteral("关于"),
                    QString(),
                    true,
                    false,
                    false,
                    false,
                    [this]() { showAboutDialog(); })
        }
    };

    sections.push_back(fileSection);
    sections.push_back(viewSection);
    sections.push_back(developerSection);
    sections.push_back(helpSection);
    const QStringList sectionCommandIds{
        QStringLiteral("titleMenuFileSectionAction"),
        QStringLiteral("titleMenuViewSectionAction"),
        QStringLiteral("titleMenuDeveloperSectionAction"),
        QStringLiteral("titleMenuHelpSectionAction")
    };

    const QStringList sectionIcons{QStringLiteral("folder-open"), QStringLiteral("layers-3"),
                                   QStringLiteral("wrench"), QStringLiteral("help-circle")};
    int mainMenuWidth = mainMenuMinWidth;
    QVector<int> subMenuWidths;
    subMenuWidths.reserve(sections.size());
    QVector<bool> subMenuNeedsCheckColumn;
    subMenuNeedsCheckColumn.reserve(sections.size());
    for (const TitleMenuSection& section : sections)
    {
        mainMenuWidth = std::max(mainMenuWidth,
                                 2 * menuInset + checkIconSize + rowSpacing + rowLeftPadding +
                                      menuMetrics.horizontalAdvance(section.title) +
                                      rowSpacing +
                                      arrowColumnWidth +
                                      rowRightPadding);

        bool needsCheckColumn = false;
        for (const TitleMenuCommand& menuCommand : section.commands)
        {
            needsCheckColumn = needsCheckColumn || menuCommand.checkable;
        }
        subMenuNeedsCheckColumn.push_back(needsCheckColumn);

        int sectionWidth = subMenuMinWidth;
        for (const TitleMenuCommand& menuCommand : section.commands)
        {
            int commandWidth = 2 * menuInset + rowLeftPadding + menuMetrics.horizontalAdvance(menuCommand.text) + rowRightPadding;
            if (needsCheckColumn && menuCommand.submenu.isEmpty())
            {
                commandWidth += checkColumnWidth + rowSpacing;
            }
            if (!menuCommand.shortcut.isEmpty())
            {
                commandWidth += shortcutGap + menuMetrics.horizontalAdvance(menuCommand.shortcut);
            }
            if (!menuCommand.submenu.isEmpty())
            {
                commandWidth += rowSpacing + arrowColumnWidth;
            }
            sectionWidth = std::max(sectionWidth, commandWidth);
        }
        subMenuWidths.push_back(sectionWidth);
    }

    auto *mainMenu = new QFrame(panel);
    mainMenu->setObjectName(QStringLiteral("titleApplicationMainMenu"));
    mainMenu->setAttribute(Qt::WA_StyledBackground, true);
    mainMenu->setFixedSize(mainMenuWidth, menuVerticalPadding * 2 + rowHeight * sections.size());
    mainMenu->move(0, 0);

    auto *mainLayout = new QVBoxLayout(mainMenu);
    mainLayout->setContentsMargins(menuInset, menuVerticalPadding, menuInset, menuVerticalPadding);
    mainLayout->setSpacing(0);

    auto *subMenu = new QFrame(subPanel);
    subMenu->setObjectName(QStringLiteral("titleApplicationSubMenu"));
    subMenu->setAttribute(Qt::WA_StyledBackground, true);
    subMenu->setFixedWidth(subMenuWidths.value(0, subMenuMinWidth));
    subMenu->move(0, 0);
    subMenu->hide();

    auto *nestedMenu = new QFrame(nestedPanel);
    nestedMenu->setObjectName(QStringLiteral("titleApplicationNestedMenu"));
    nestedMenu->setAttribute(Qt::WA_StyledBackground, true);
    nestedMenu->hide();

    auto *subLayout = new QVBoxLayout(subMenu);
    subLayout->setContentsMargins(0, 0, 0, 0);
    subLayout->setSpacing(0);
    auto *stack = new QStackedWidget(subMenu);
    stack->setObjectName(QStringLiteral("titleApplicationSubStack"));
    stack->setAttribute(Qt::WA_StyledBackground, false);
    subLayout->addWidget(stack);

    auto *nestedLayout = new QVBoxLayout(nestedMenu);
    nestedLayout->setContentsMargins(menuInset, menuVerticalPadding, menuInset, menuVerticalPadding);
    nestedLayout->setSpacing(0);

    std::function<TitleApplicationMenuRow *(QWidget *,
                                            const TitleMenuCommand&,
                                            bool,
                                            bool)> createRow =
        [closePanel,
         rowHeight,
         rowLeftPadding,
         rowRightPadding,
         rowSpacing,
          checkColumnWidth,
          checkIconSize,
          arrowFontSize,
          arrowColumnWidth](QWidget *parent,
                            const TitleMenuCommand& command,
                            bool reserveCheckColumn,
                            bool hasSubmenu) {
        auto *row = new TitleApplicationMenuRow(parent);
        row->setObjectName(command.commandId);
        row->setProperty("titleMenuCommandId", command.commandId);
        row->setProperty("hasSubmenu", hasSubmenu);
        row->setDefaultAction(command.action);
        row->setEnabled(command.enabled);
        row->setCheckable(command.checkable);
        row->setChecked(command.checked);
        row->setAccessibleName(command.text);
        row->setAccessibleDescription(hasSubmenu
                                          ? (qApp->property(kEnglishProperty).toBool()
                                                 ? QStringLiteral("Opens a submenu")
                                                 : QStringLiteral("打开子菜单"))
                                          : command.text);
        row->setFixedHeight(rowHeight);
        row->setCursor(command.enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);

        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(rowLeftPadding, 0, rowRightPadding, 0);
        rowLayout->setSpacing(rowSpacing);

        QLabel *checkLabel = nullptr;
        if (!hasSubmenu && (reserveCheckColumn || command.checkable))
        {
            checkLabel = new QLabel(row);
            checkLabel->setObjectName(QStringLiteral("titleApplicationMenuCheck"));
            checkLabel->setEnabled(command.enabled);
            checkLabel->setFixedWidth(checkColumnWidth);
            checkLabel->setAlignment(Qt::AlignCenter);
            checkLabel->setMargin(0);
            checkLabel->setIndent(0);
            checkLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        }

        auto *textLabel = new QLabel(command.text, row);
        textLabel->setObjectName(QStringLiteral("titleApplicationMenuText"));
        textLabel->setEnabled(command.enabled);
        textLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        textLabel->setMargin(0);
        textLabel->setIndent(0);
        textLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        textLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        rowLayout->addWidget(textLabel, 1);

        QLabel *shortcutLabel = nullptr;
        if (!command.shortcut.isEmpty())
        {
            shortcutLabel = new QLabel(command.shortcut, row);
            shortcutLabel->setObjectName(QStringLiteral("titleApplicationMenuShortcut"));
            shortcutLabel->setEnabled(command.enabled);
            shortcutLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            shortcutLabel->setMargin(0);
            shortcutLabel->setIndent(0);
            shortcutLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            rowLayout->addWidget(shortcutLabel);
        }

        if (checkLabel)
            rowLayout->addWidget(checkLabel);

        QLabel *arrowLabel = nullptr;
        if (hasSubmenu)
        {
            arrowLabel = new QLabel(row);
            arrowLabel->setObjectName(QStringLiteral("titleApplicationMenuArrow"));
            arrowLabel->setEnabled(command.enabled);
            arrowLabel->setFixedSize(arrowColumnWidth, rowHeight);
            arrowLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            arrowLabel->setMargin(0);
            arrowLabel->setIndent(0);
            const bool dark = qApp->property(kAppDarkThemeProperty).toBool();
            const QColor arrowColor = command.enabled ? VaporView::ComboBoxStyle::indicator(dark)
                                                    : appThemeColor(AppThemeColor::MenuDisabledText, dark);
            const QSize arrowIconSize(arrowFontSize, arrowFontSize);
            arrowLabel->setPixmap(createLucideIcon(QStringLiteral("chevron-right"), arrowColor).pixmap(arrowIconSize));
            arrowLabel->setProperty("usesLucideChevron", true);
            arrowLabel->setProperty("iconSize", arrowFontSize);
            arrowLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            rowLayout->addWidget(arrowLabel);
        }

        auto syncFromAction = [row, checkLabel, textLabel, shortcutLabel, arrowLabel, checkIconSize]() {
            QAction *action = row->defaultAction();
            if (!action)
            {
                return;
            }
            row->setEnabled(action->isEnabled());
            row->setCheckable(action->isCheckable());
            row->setChecked(action->isChecked());
            row->setCursor(action->isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
            row->setAccessibleName(action->text());
            textLabel->setText(action->text());
            textLabel->setEnabled(action->isEnabled());
            if (shortcutLabel)
            {
                shortcutLabel->setEnabled(action->isEnabled());
            }
            if (arrowLabel)
            {
                arrowLabel->setEnabled(action->isEnabled());
            }
            if (checkLabel)
            {
                checkLabel->setEnabled(action->isEnabled());
                if (action->isChecked())
                {
                    checkLabel->setPixmap(createLucideIcon(QStringLiteral("check"), VaporView::ComboBoxStyle::indicator(qApp->property(kAppDarkThemeProperty).toBool())).pixmap(checkIconSize, checkIconSize));
                }
                else
                {
                    checkLabel->clear();
                }
            }
            row->update();
        };
        if (command.action)
        {
            QObject::connect(command.action, &QAction::changed, row, syncFromAction);
        }
        syncFromAction();

        if (command.action && command.handler && !hasSubmenu)
        {
            QObject::connect(row, &QToolButton::clicked, row, [closePanel]() {
                closePanel();
            });
        }
        return row;
    };

    auto sectionRows = std::make_shared<QVector<TitleApplicationMenuRow *>>();
    auto activeNestedSource = std::make_shared<TitleApplicationMenuRow *>(nullptr);

    auto hideNestedMenu = [subPanel, subMenu, nestedPanel, nestedMenu, activeNestedSource]() {
        if (*activeNestedSource) setWidgetBooleanProperty(*activeNestedSource, "selected", false);
        *activeNestedSource = nullptr;
        nestedMenu->hide();
        nestedPanel->hide();
        setFloatingMenuContentFixedSize(subPanel, subMenu->size());
    };

    auto clearLayout = [](QLayout *layout) {
        while (QLayoutItem *item = layout->takeAt(0))
        {
            if (QWidget *widget = item->widget())
            {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
    };

    auto showNestedMenu = [=](const QVector<TitleMenuCommand>& commands, TitleApplicationMenuRow *sourceRow) {
        if (commands.isEmpty() || !sourceRow)
        {
            hideNestedMenu();
            return;
        }

        if (*activeNestedSource == sourceRow)
        {
            nestedMenu->show();
            nestedMenu->raise();
            nestedPanel->show();
            nestedPanel->raise();
            return;
        }
        if (*activeNestedSource) setWidgetBooleanProperty(*activeNestedSource, "selected", false);
        *activeNestedSource = sourceRow;
        setWidgetBooleanProperty(sourceRow, "selected", true);

        clearLayout(nestedLayout);
        bool needsCheckColumn = false;
        int nestedWidth = subMenuMinWidth;
        for (const TitleMenuCommand& menuCommand : commands)
        {
            needsCheckColumn = needsCheckColumn || menuCommand.checkable;
        }
        for (const TitleMenuCommand& menuCommand : commands)
        {
            int commandWidth = 2 * menuInset + rowLeftPadding + menuMetrics.horizontalAdvance(menuCommand.text) + rowRightPadding;
            if (needsCheckColumn && menuCommand.submenu.isEmpty())
            {
                commandWidth += checkColumnWidth + rowSpacing;
            }
            if (!menuCommand.shortcut.isEmpty())
            {
                commandWidth += shortcutGap + menuMetrics.horizontalAdvance(menuCommand.shortcut);
            }
            nestedWidth = std::max(nestedWidth, commandWidth);
        }

        for (const TitleMenuCommand& menuCommand : commands)
        {
            nestedLayout->addWidget(createRow(nestedMenu,
                                              menuCommand,
                                              needsCheckColumn,
                                              false));
        }

        const int nestedHeight = commandRowsHeight(commands);
        const int submenuOverlap = std::max(6, rowSpacing + 2);
        const int sourceY = sourceRow->mapTo(subMenu, QPoint(0, 0)).y();
        const int sourceAlignedNestedY = sourceY - menuVerticalPadding;
        const int nestedY = std::clamp(sourceAlignedNestedY,
                                       0,
                                       std::max(0, std::max(subMenu->height(), nestedHeight) - nestedHeight));
        nestedMenu->setFixedSize(nestedWidth, nestedHeight);
        setFloatingMenuContentFixedSize(nestedPanel, nestedMenu->size());
        nestedMenu->move(floatingMenuContentRect(nestedPanel).topLeft());

        const QRect screenRect = screen() ? screen()->availableGeometry() : QRect(QPoint(0, 0), size());
        const int popupMargin = scalePixels(4);
        const QPoint desiredContentTopLeft =
            subMenu->mapToGlobal(QPoint(subMenu->width() - submenuOverlap, nestedY));
        const QPoint nestedPanelContentOffset = floatingMenuContentRect(nestedPanel).topLeft();
        QPoint nestedPanelPos = desiredContentTopLeft - nestedPanelContentOffset;
        if (nestedPanelPos.x() + nestedPanel->width() > screenRect.right() - popupMargin)
        {
            const QPoint leftDesiredContentTopLeft =
                subMenu->mapToGlobal(QPoint(-nestedWidth + submenuOverlap, nestedY));
            nestedPanelPos = leftDesiredContentTopLeft - nestedPanelContentOffset;
        }
        nestedPanelPos.setX(std::clamp(nestedPanelPos.x(),
                                       screenRect.left() + popupMargin,
                                       std::max(screenRect.left() + popupMargin,
                                                screenRect.right() - nestedPanel->width() - popupMargin)));
        nestedPanelPos.setY(std::clamp(nestedPanelPos.y(),
                                       screenRect.top() + popupMargin,
                                       std::max(screenRect.top() + popupMargin,
                                                screenRect.bottom() - nestedPanel->height() - popupMargin)));
        nestedPanel->move(nestedPanelPos);
        nestedMenu->show();
        nestedMenu->raise();
        nestedPanel->show();
        nestedPanel->raise();
        nestedPanel->activateWindow();
        nestedPanel->setFocus(Qt::OtherFocusReason);
    };

    for (int sectionIndex = 0; sectionIndex < sections.size(); ++sectionIndex)
    {
        QWidget *page = new QWidget(stack);
        page->setObjectName(QStringLiteral("titleApplicationSubPage"));
        page->setAttribute(Qt::WA_StyledBackground, false);
        page->setFixedSize(subMenuWidths.value(sectionIndex, subMenuMinWidth),
                           commandRowsHeight(sections[sectionIndex].commands));
        auto *pageLayout = new QVBoxLayout(page);
        pageLayout->setContentsMargins(0, 0, 0, 0);
        pageLayout->setSpacing(0);
        auto *pageContent = new QWidget(page);
        pageContent->setObjectName(QStringLiteral("titleApplicationSubPageContent"));
        pageContent->setAttribute(Qt::WA_StyledBackground, false);
        auto *contentLayout = new QVBoxLayout(pageContent);
        contentLayout->setContentsMargins(menuInset, menuVerticalPadding, menuInset, menuVerticalPadding);
        contentLayout->setSpacing(0);
        pageLayout->addWidget(pageContent);

        for (const TitleMenuCommand& menuCommand : sections[sectionIndex].commands)
        {
            TitleApplicationMenuRow *commandRow = createRow(pageContent,
                                                            menuCommand,
                                                            subMenuNeedsCheckColumn.value(sectionIndex, false),
                                                            !menuCommand.submenu.isEmpty());
            contentLayout->addWidget(commandRow);
            if (!menuCommand.submenu.isEmpty())
            {
                installMenuItemEventFilter(commandRow, [showNestedMenu, menuCommand, commandRow]() {
                    showNestedMenu(menuCommand.submenu, commandRow);
                });
            }
            else
            {
                installMenuItemEventFilter(commandRow, hideNestedMenu);
            }
        }
        stack->addWidget(page);

        TitleMenuCommand sectionCommand = command(sectionCommandIds.value(sectionIndex,
                                                                          QStringLiteral("titleMenuSection%1Action").arg(sectionIndex + 1)),
                                                  sections[sectionIndex].title,
                                                  QString(),
                                                  true,
                                                  false,
                                                  false,
                                                  false);
        auto *sectionRow = createRow(mainMenu,
                                     sectionCommand,
                                     false,
                                     true);
        auto *icon = new QLabel(sectionRow);
        icon->setObjectName(QStringLiteral("titleApplicationMenuIcon"));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        icon->setPixmap(createLucideIcon(sectionIcons.at(sectionIndex), VaporView::ComboBoxStyle::text(state_->dark_theme_enabled_))
                            .pixmap(checkIconSize, checkIconSize));
        static_cast<QHBoxLayout *>(sectionRow->layout())->insertWidget(0, icon);
        sectionRow->setProperty("selected", false);
        sectionRows->push_back(sectionRow);
        mainLayout->addWidget(sectionRow);
        installMenuItemEventFilter(sectionRow, [this, stack, subMenu, mainMenu, panel, subPanel, nestedPanel, mainMenuWidth, menuVerticalPadding, rowSpacing, subMenuWidths, sectionRows, sectionRow, sectionIndex, nestedMenu, activeNestedSource]() {
            if (*activeNestedSource) setWidgetBooleanProperty(*activeNestedSource, "selected", false);
            *activeNestedSource = nullptr;
            nestedMenu->hide();
            nestedPanel->hide();
            stack->setCurrentIndex(sectionIndex);
            if (QWidget *currentPage = stack->currentWidget())
            {
                const int subMenuWidth = subMenuWidths.value(sectionIndex, currentPage->width());
                const int subMenuBorderWidth = std::max(1, subMenu->frameWidth());
                const int subMenuTop = std::max(0, sectionRow->y() - menuVerticalPadding - subMenuBorderWidth);
                subMenu->setFixedSize(subMenuWidth, currentPage->height());
                setFloatingMenuContentFixedSize(subPanel, subMenu->size());
                const int popupMargin = scalePixels(4);
                const QRect screenRect = screen() ? screen()->availableGeometry() : QRect(QPoint(0, 0), size());
                const int submenuOverlap = std::max(6, rowSpacing + 2);
                const QPoint subPanelContentOffset = floatingMenuContentRect(subPanel).topLeft();
                const QPoint desiredContentTopLeft =
                    mainMenu->mapToGlobal(QPoint(mainMenuWidth - submenuOverlap, subMenuTop));
                QPoint subPanelPos = desiredContentTopLeft - subPanelContentOffset;
                if (subPanelPos.x() + subPanel->width() > screenRect.right() - popupMargin)
                {
                    const QPoint leftDesiredContentTopLeft =
                        mainMenu->mapToGlobal(QPoint(-subMenuWidth + submenuOverlap, subMenuTop));
                    subPanelPos = leftDesiredContentTopLeft - subPanelContentOffset;
                }
                subPanelPos.setX(std::clamp(subPanelPos.x(),
                                            screenRect.left() + popupMargin,
                                            std::max(screenRect.left() + popupMargin,
                                                     screenRect.right() - subPanel->width() - popupMargin)));
                subPanelPos.setY(std::clamp(subPanelPos.y(),
                                            screenRect.top() + popupMargin,
                                            std::max(screenRect.top() + popupMargin,
                                                     screenRect.bottom() - subPanel->height() - popupMargin)));
                subPanel->move(subPanelPos);
                subMenu->move(floatingMenuContentRect(subPanel).topLeft());
                subMenu->raise();
                subMenu->show();
                subPanel->show();
                subPanel->raise();
                subPanel->activateWindow();
                subPanel->setFocus(Qt::OtherFocusReason);
            }
            for (TitleApplicationMenuRow *row : *sectionRows)
            {
                if (row)
                {
                    row->setProperty("selected", row == sectionRow);
                    row->style()->unpolish(row);
                    row->style()->polish(row);
                    row->update();
                }
            }
        });
    }
    mainLayout->addStretch(1);

    auto focusFirstRow = [](QWidget *root) {
        if (TitleApplicationMenuRow *row = firstEnabledTitleApplicationMenuRow(root))
        {
            row->setFocus(Qt::OtherFocusReason);
            row->setKeyboardFocus(true);
            return true;
        }
        return false;
    };
    auto focusedMenuRow = []() -> TitleApplicationMenuRow * {
        return dynamic_cast<TitleApplicationMenuRow *>(QApplication::focusWidget());
    };
    auto currentMenuRoot = [mainMenu, subPanel, subMenu, nestedPanel, nestedMenu]() -> QWidget * {
        QWidget *focus = QApplication::focusWidget();
        if (nestedPanel->isVisible() && focus && nestedPanel->isAncestorOf(focus))
        {
            return nestedMenu;
        }
        if (subPanel->isVisible() && focus && subPanel->isAncestorOf(focus))
        {
            return subMenu;
        }
        return mainMenu;
    };
    auto focusRowByOffset = [focusedMenuRow](QWidget *root, int offset) {
        const QVector<TitleApplicationMenuRow *> rows = enabledVisibleTitleApplicationMenuRows(root);
        if (rows.isEmpty())
        {
            return false;
        }
        TitleApplicationMenuRow *current = focusedMenuRow();
        int index = rows.indexOf(current);
        if (index < 0)
        {
            index = offset >= 0 ? 0 : rows.size() - 1;
        }
        else
        {
            index = (index + offset + rows.size()) % rows.size();
        }
        rows[index]->setFocus(Qt::OtherFocusReason);
        rows[index]->setKeyboardFocus(true);
        return true;
    };
    auto focusRowAtEdge = [](QWidget *root, bool first) {
        const QVector<TitleApplicationMenuRow *> rows = enabledVisibleTitleApplicationMenuRows(root);
        if (rows.isEmpty())
        {
            return false;
        }
        TitleApplicationMenuRow *row = first ? rows.first() : rows.last();
        row->setFocus(Qt::OtherFocusReason);
        row->setKeyboardFocus(true);
        return true;
    };
    auto openFocusedSubmenu = [subMenu, nestedMenu, sectionRows, focusFirstRow, focusedMenuRow]() {
        TitleApplicationMenuRow *row = focusedMenuRow();
        if (!row || !row->property("hasSubmenu").toBool())
        {
            return false;
        }
        QEvent enterEvent(QEvent::Enter);
        QApplication::sendEvent(row, &enterEvent);
        if (sectionRows->contains(row))
        {
            QTimer::singleShot(0, subMenu, [subMenu, focusFirstRow]() {
                focusFirstRow(subMenu);
            });
        }
        else
        {
            QTimer::singleShot(0, nestedMenu, [nestedMenu, focusFirstRow]() {
                focusFirstRow(nestedMenu);
            });
        }
        return true;
    };
    auto closeCurrentKeyboardLevel =
        [closePanel,
          hideNestedMenu,
          mainMenu,
          panel,
          subPanel,
         subMenu,
         nestedPanel,
         nestedMenu,
         stack,
         sectionRows,
         activeNestedSource,
         currentMenuRoot]() {
            QWidget *root = currentMenuRoot();
            if (root == nestedMenu && nestedPanel->isVisible())
            {
                TitleApplicationMenuRow *source = *activeNestedSource;
                hideNestedMenu();
                subPanel->activateWindow();
                if (source)
                {
                    QTimer::singleShot(0, subPanel, [source]() {
                        source->setFocus(Qt::OtherFocusReason);
                        source->setKeyboardFocus(true);
                    });
                }
                return true;
            }
            if (root == subMenu && subPanel->isVisible())
            {
                *activeNestedSource = nullptr;
                nestedMenu->hide();
                nestedPanel->hide();
                subMenu->hide();
                subPanel->hide();
                TitleApplicationMenuRow *sectionRow = sectionRows->value(stack->currentIndex(), nullptr);
                panel->activateWindow();
                if (sectionRow)
                {
                    QTimer::singleShot(0, panel, [sectionRow]() {
                        sectionRow->setFocus(Qt::OtherFocusReason);
                        sectionRow->setKeyboardFocus(true);
                    });
                }
                return true;
            }
            if (root == mainMenu)
            {
                closePanel();
                return true;
            }
            return false;
        };
    auto *keyFilter = new TitleApplicationMenuKeyFilter(panel);
    keyFilter->setHandler([=](QKeyEvent *event) {
        const bool anyMenuVisible = panel->isVisible() ||
                                    subPanel->isVisible() ||
                                    nestedPanel->isVisible();
        if (!anyMenuVisible)
        {
            return false;
        }
        QWidget *root = currentMenuRoot();
        switch (event->key())
        {
        case Qt::Key_Down:
            return focusRowByOffset(root, 1);
        case Qt::Key_Up:
            return focusRowByOffset(root, -1);
        case Qt::Key_Home:
            return focusRowAtEdge(root, true);
        case Qt::Key_End:
            return focusRowAtEdge(root, false);
        case Qt::Key_Right:
            return openFocusedSubmenu();
        case Qt::Key_Left:
        case Qt::Key_Escape:
            return closeCurrentKeyboardLevel();
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            if (openFocusedSubmenu())
            {
                return true;
            }
            if (TitleApplicationMenuRow *row = focusedMenuRow())
            {
                row->click();
                return true;
            }
            return focusFirstRow(root);
        default:
            return false;
        }
    });
    qApp->installEventFilter(keyFilter);
    connect(panel, &QObject::destroyed, qApp, [keyFilter]() {
        qApp->removeEventFilter(keyFilter);
    });

    stack->setCurrentIndex(0);
    const QRect panelContentRect = floatingMenuContentRect(panel);
    mainMenu->move(panelContentRect.topLeft());
    setFloatingMenuContentFixedSize(panel, mainMenu->size());
    setFloatingMenuContentFixedSize(subPanel, QSize(subMenu->width(), 0));
    setFloatingMenuContentFixedSize(nestedPanel, QSize(nestedMenu->width(), 0));
}

void MainWindow::showTitleApplicationMenu()
{
    if (!state_->title_menu_btn_)
    {
        return;
    }

    createTitleApplicationMenuPanel();
    if (!state_->title_application_panel_)
    {
        return;
    }

    if (state_->title_application_panel_->isVisible())
    {
        state_->title_application_panel_->hide();
        clearTitleApplicationMenuSelection(state_->title_application_panel_);
        if (state_->title_application_sub_panel_)
        {
            state_->title_application_sub_panel_->hide();
            clearTitleApplicationMenuSelection(state_->title_application_sub_panel_);
        }
        if (state_->title_application_nested_panel_)
        {
            state_->title_application_nested_panel_->hide();
            clearTitleApplicationMenuSelection(state_->title_application_nested_panel_);
        }
        state_->title_menu_btn_->setFocus(Qt::OtherFocusReason);
        return;
    }

    const QPoint anchor = state_->title_menu_btn_->mapToGlobal(QPoint(0, state_->title_menu_btn_->height() + scalePixels(4)));
    const int popupMargin = scalePixels(4);
    const QRect screenRect = screen() ? screen()->availableGeometry() : QRect(mapToGlobal(QPoint(0, 0)), size());
    const int x = std::clamp(anchor.x() - floatingMenuContentRect(state_->title_application_panel_).left(),
                             screenRect.left() + popupMargin,
                             std::max(screenRect.left() + popupMargin,
                                      screenRect.right() - state_->title_application_panel_->width() - popupMargin));
    const int y = std::max(anchor.y() - floatingMenuContentRect(state_->title_application_panel_).top(),
                           screenRect.top() + popupMargin);
    state_->title_application_panel_->move(x, y);
    if (state_->title_application_sub_panel_)
    {
        state_->title_application_sub_panel_->hide();
        clearTitleApplicationMenuSelection(state_->title_application_sub_panel_);
    }
    if (state_->title_application_nested_panel_)
    {
        state_->title_application_nested_panel_->hide();
        clearTitleApplicationMenuSelection(state_->title_application_nested_panel_);
    }
    clearTitleApplicationMenuSelection(state_->title_application_panel_);
    state_->title_application_panel_->show();
    state_->title_application_panel_->raise();
    state_->title_application_panel_->activateWindow();
    state_->title_application_panel_->setFocus(Qt::OtherFocusReason);
    QPointer<QFrame> panel = state_->title_application_panel_;
    QTimer::singleShot(0, state_->title_application_panel_, [panel]() {
        if (panel)
        {
            clearTitleApplicationMenuSelection(panel);
            panel->setFocus(Qt::OtherFocusReason);
        }
    });
}

void MainWindow::setupCentralWidget()
{
    state_->central_widget_ = new QWidget(this);
    state_->central_widget_->setObjectName("appCentralWidget");
    state_->central_widget_->setAttribute(Qt::WA_StyledBackground, true);
    state_->central_widget_->setAutoFillBackground(true);
    setCentralWidget(state_->central_widget_);

    auto *main_h_layout = new QHBoxLayout(state_->central_widget_);
    main_h_layout->setSpacing(0);
    main_h_layout->setContentsMargins(kAppSidebarVisualPadding,
                                      kAppSidebarVisualPadding,
                                      kAppSidebarVisualPadding,
                                      kAppSidebarVisualPadding);

    state_->main_page_stack_ = new QStackedWidget(state_->central_widget_);
    state_->main_page_stack_->setObjectName(QStringLiteral("mainPageStack"));
    state_->main_page_stack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(state_->main_page_stack_, &QStackedWidget::currentChanged, this, [this]() {
        updateCustomTitleBarTexts();
        if (state_->home_page_ && state_->home_page_->isVisible() &&
            state_->main_page_stack_->currentWidget() == state_->home_page_) {
            updateResponsiveHomeLayout();
            updateConfigCardHeightForSourceMode();
            VaporView::activateLayoutChain(state_->config_group_);
            QEvent layoutRequest(QEvent::LayoutRequest);
            QCoreApplication::sendEvent(state_->main_cards_scroll_area_, &layoutRequest);
            // Remeasure wrapping after the overview has claimed its final width.
            updateResponsiveHomeLayout();
            QCoreApplication::sendEvent(state_->main_cards_scroll_area_, &layoutRequest);
            queueResponsiveHomeLayoutRefresh();
        }
        if (state_->main_page_stack_ &&
            state_->device_config_.page &&
            state_->main_page_stack_->currentWidget() == state_->device_config_.page)
        {
            syncDeviceConfigPageForCurrentTarget();
            requestRemoteSkyConfigIfAvailable(false);
        }
    });

    auto *left_widget = new QWidget(this);
    left_widget->setObjectName("mainCardsPane");
    left_widget->setAttribute(Qt::WA_StyledBackground, true);
    left_widget->setAutoFillBackground(true);
    state_->main_layout_ = new QVBoxLayout(left_widget);
    state_->main_layout_->setSpacing(0);
    // Keep 8px of physical room below the main cards so their bottom shadows
    // remain visible instead of being clipped by the scroll viewport edge.
    state_->main_layout_->setContentsMargins(kMainContentLeftCardInset,
                                             kTopLevelCardOuterVerticalInset,
                                             kMainContentRightCardInset,
                                             kMainContentBottomShadowSafeInset);

    setupConfigPanel();
    setupDataPanels();

    state_->main_cards_scroll_area_ = new QScrollArea(this);
    state_->main_cards_scroll_area_->setObjectName("mainCardsScrollArea");
    state_->main_cards_scroll_area_->setAttribute(Qt::WA_StyledBackground, true);
    state_->main_cards_scroll_area_->setAutoFillBackground(true);
    state_->main_cards_scroll_area_->viewport()->setObjectName("mainCardsViewport");
    state_->main_cards_scroll_area_->viewport()->setAttribute(Qt::WA_StyledBackground, true);
    state_->main_cards_scroll_area_->viewport()->setAutoFillBackground(true);
    state_->main_cards_scroll_area_->setWidgetResizable(true);
    state_->main_cards_scroll_area_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // Keep the home page viewport width stable: the top-level card shadow gutter
    // must not depend on the vertical scrollbar range toggling around zero.
    state_->main_cards_scroll_area_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    state_->main_cards_scroll_area_->setFrameShape(QFrame::NoFrame);
    state_->main_cards_scroll_area_->setMinimumWidth(0);
    state_->main_cards_scroll_area_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    state_->main_cards_scroll_area_->setWidget(left_widget);
    installScrollAreaBottomFade(state_->main_cards_scroll_area_);

    setupLogPanel();

    state_->app_sidebar_ = createAppSidebarFrame(state_->central_widget_);
    state_->app_sidebar_->setObjectName(QStringLiteral("appSidebar"));
    configureTopLevelCard(state_->app_sidebar_);
    state_->app_sidebar_->setAttribute(Qt::WA_StyledBackground, true);
    state_->app_sidebar_->setAutoFillBackground(true);
    state_->app_sidebar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    state_->app_sidebar_->setMinimumWidth(0);
    state_->app_sidebar_->setMaximumWidth(QWIDGETSIZE_MAX);
    auto *sidebarLayout = new QVBoxLayout(state_->app_sidebar_);
    sidebarLayout->setContentsMargins(kAppSidebarVisualPadding,
                                      kAppSidebarTopBottomPadding,
                                      kAppSidebarVisualPadding,
                                      kAppSidebarTopBottomPadding);
    sidebarLayout->setSpacing(6);
    state_->app_nav_button_group_ = new QButtonGroup(this);
    state_->app_nav_button_group_->setExclusive(true);
    auto createNavButton = [this, sidebarLayout](const QString& text, const QString& iconName) {
        auto *button = new AppSidebarButton(text, state_->app_sidebar_);
        button->setObjectName(QStringLiteral("appSidebarButton"));
        button->setProperty("_vv_sidebar_caption", true);
        button->setProperty(kSidebarIconNameProperty, iconName);
        button->setProperty(kSidebarCompactProperty, false);
        button->setProperty(kSidebarHoverProperty, false);
        configureHoverParticipant(button, kSidebarHoverParticipantProperty, this);
        button->setCheckable(true);
        button->setFocusPolicy(Qt::TabFocus);
        button->installEventFilter(this);
        button->setMinimumWidth(0);
        button->setMaximumWidth(QWIDGETSIZE_MAX);
        button->setFixedHeight(kAppSidebarButtonHeight);
        button->setIconSize(QSize(kAppSidebarFullIconSize, kAppSidebarFullIconSize));
        button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        button->setToolTip(text);
        button->setAccessibleName(text);
        button->setAccessibleDescription(text);
        sidebarLayout->addWidget(button, 0, Qt::AlignHCenter);
        return button;
    };
    state_->home_nav_btn_ = createNavButton(QStringLiteral("首页"), QStringLiteral("house"));
    state_->waveform_nav_btn_ = createNavButton(QStringLiteral("波形"), QStringLiteral("chart-line"));
    state_->device_config_nav_btn_ = createNavButton(QStringLiteral("设备配置"), QStringLiteral("sliders-vertical"));
    state_->temperature_nav_btn_ = createNavButton(QStringLiteral("温控"), QStringLiteral("thermometer"));
    state_->rtk_config_nav_btn_ = createNavButton(QStringLiteral("组合导航"), QStringLiteral("satellite"));
    state_->fpga_nav_btn_ = createNavButton(QStringLiteral("FPGA"), QStringLiteral("cpu"));
    state_->water_calibration_nav_btn_ = createNavButton(QStringLiteral("定标"), QStringLiteral("chart-scatter"));
    state_->app_nav_button_group_->addButton(state_->home_nav_btn_, 0);
    state_->app_nav_button_group_->addButton(state_->device_config_nav_btn_, 1);
    state_->app_nav_button_group_->addButton(state_->temperature_nav_btn_, 2);
    state_->app_nav_button_group_->addButton(state_->rtk_config_nav_btn_, 3);
    state_->app_nav_button_group_->addButton(state_->fpga_nav_btn_, 4);
    state_->app_nav_button_group_->addButton(state_->water_calibration_nav_btn_, 5);
    sidebarLayout->addStretch(1);
    state_->home_nav_btn_->setChecked(true);
    updateSidebarNavIcons();

    state_->app_layout_splitter_ = new QSplitter(Qt::Horizontal, state_->central_widget_);
    state_->app_layout_splitter_->setObjectName(QStringLiteral("appLayoutSplitter"));
    state_->app_layout_splitter_->setAttribute(Qt::WA_StyledBackground, true);
    state_->app_layout_splitter_->setAutoFillBackground(true);
    state_->app_layout_splitter_->setChildrenCollapsible(true);
    // A zero-width QSplitter handle still keeps Qt's overlapping drag target,
    // while avoiding a second visual gutter beside the 12px card inset.
    state_->app_layout_splitter_->setHandleWidth(kSidePanelSplitterVisualWidth);
    state_->app_layout_splitter_->addWidget(state_->app_sidebar_);

    state_->main_content_splitter_ = new QSplitter(Qt::Horizontal, state_->central_widget_);
    state_->main_content_splitter_->setObjectName("mainContentSplitter");
    state_->main_content_splitter_->setAttribute(Qt::WA_StyledBackground, true);
    state_->main_content_splitter_->setAutoFillBackground(true);
    state_->main_content_splitter_->setChildrenCollapsible(true);
    state_->main_content_splitter_->setHandleWidth(kSidePanelSplitterVisualWidth);
    state_->main_content_splitter_->addWidget(state_->main_page_stack_);
    state_->main_content_splitter_->addWidget(state_->log_side_panel_);
    state_->main_content_splitter_->setCollapsible(0, true);
    state_->main_content_splitter_->setCollapsible(1, true);
    if (QSplitterHandle *handle = state_->main_content_splitter_->handle(1))
    {
        handle->installEventFilter(this);
    }
    state_->main_content_splitter_->setStretchFactor(0, 8);
    state_->main_content_splitter_->setStretchFactor(1, 1);
    state_->main_content_splitter_->setSizes({1600, minimumLogSidePanelWidth()});
    connect(state_->main_content_splitter_, &QSplitter::splitterMoved, this, [this]() {
        if (!state_->main_content_splitter_ || state_->log_side_panel_collapsed_)
        {
            return;
        }
        const QList<int> sizes = state_->main_content_splitter_->sizes();
        const int minimumLogWidth = minimumLogSidePanelWidth();
        if (sizes.size() >= 2 && sizes.at(1) >= minimumLogWidth)
        {
            state_->last_log_side_panel_width_ = sizes.at(1);
            state_->log_side_panel_width_initialized_ = true;
        }
        updateResponsiveHomeLayout();
        queueResponsiveHomeLayoutRefresh();
    });

    state_->app_layout_splitter_->addWidget(state_->main_content_splitter_);
    if (QSplitterHandle *handle = state_->app_layout_splitter_->handle(1))
    {
        handle->installEventFilter(this);
    }
    state_->app_layout_splitter_->setCollapsible(0, true);
    state_->app_layout_splitter_->setCollapsible(1, false);
    state_->app_layout_splitter_->setStretchFactor(0, 0);
    state_->app_layout_splitter_->setStretchFactor(1, 1);
    {
        QSettings settings("VaporView", "MainWindow");
        const int restoredAppSidebarWidth = std::max(0, settings.value(
            QStringLiteral("app_sidebar_width"),
            appSidebarIconOnlyWidth()).toInt());
        const int initialAppSidebarWidth = snappedAppSidebarWidth(restoredAppSidebarWidth);
        if (initialAppSidebarWidth > 0)
        {
            state_->last_app_sidebar_visible_width_ = initialAppSidebarWidth;
        }
        state_->app_sidebar_mode_ = appSidebarModeForWidth(initialAppSidebarWidth);
        updateAppSidebarButtonTexts();
        setAppSidebarWidth(initialAppSidebarWidth);
    }
    connect(state_->app_layout_splitter_, &QSplitter::splitterMoved, this, [this]() {
        if (state_->app_sidebar_adjusting_ || !state_->app_layout_splitter_)
        {
            return;
        }
        const QList<int> sizes = state_->app_layout_splitter_->sizes();
        if (sizes.size() < 2)
        {
            return;
        }
        updateAppSidebarForWidth(sizes.at(0), false);
    });

    state_->home_page_ = state_->main_cards_scroll_area_;
    state_->main_page_stack_->addWidget(state_->home_page_);
    state_->motion_page_ = new VaporView::Ground::Motion::MotionControlPage(state_->main_page_stack_);
    if (state_->virtual_fpga_port_) state_->motion_page_->setEnabled(false);
    auto *homeEmMotorCard = state_->home_motion_card_->findChild<QFrame *>(QStringLiteral("homeEmMotorCard"));
    state_->home_motion_panel_ = new VaporView::Ground::Motion::HomeMotionPanel(
        state_->motion_page_,
        state_->home_motion_card_->findChild<QComboBox *>(QStringLiteral("homeMotionChannelCombo")),
        state_->home_motion_card_->findChild<QComboBox *>(QStringLiteral("homeMotionPort")),
        state_->home_motion_card_->findChild<QLabel *>(QStringLiteral("homeMotionConnectionState")),
        homeEmMotorCard);
    homeEmMotorCard->findChild<QWidget *>(QStringLiteral("homeEmMotorBody"))->layout()->addWidget(state_->home_motion_panel_);
    connect(state_->home_motion_panel_, &VaporView::Ground::Motion::HomeMotionPanel::openConfigurationRequested,
            this, [this] { state_->device_config_nav_btn_->click(); state_->device_config_.attenuator_tab->click(); });
    connect(state_->home_motion_panel_, &VaporView::Ground::Motion::HomeMotionPanel::layoutHeightChanged,
            this, &MainWindow::queueResponsiveHomeLayoutRefresh);
    connect(state_->motion_page_->session(), &VaporView::Ground::Motion::EmFwc3Session::stateChanged,
            this, &MainWindow::updateHomeDeviceStatusCapsules);
    connect(state_->motion_page_, &VaporView::Ground::Motion::MotionControlPage::portChanged,
            this, [this] { updateHomeDeviceStatusCapsules(); });
    for (const auto& entry : {std::pair{"emFwc3Connect", false}, std::pair{"emFwc3Disconnect", true}})
        connect(state_->motion_page_->findChild<QPushButton *>(QString::fromLatin1(entry.first)),
                &QPushButton::clicked, this, [this, disconnecting = entry.second] {
                    startHomeMotionDeviceActionSpinner(disconnecting);
                });
    updateHomeDeviceStatusCapsules();
    connect(state_->motion_page_->session(), &VaporView::Ground::Motion::EmFwc3Session::operationFinished,
            this, [this](const QString& operation, int code, const QString& detail) {
        publishGroundLog(code == 0 ? VaporView::LogLevel::Info : VaporView::LogLevel::Warning,
            QStringLiteral("device.motion"), QStringLiteral("emfwc3_operation"),
            QStringLiteral("EM-FWC3 操作结果：%1，返回码 %2。%3").arg(operation).arg(code).arg(detail),
            {{QStringLiteral("operation"), operation}, {QStringLiteral("error_code"), code}});
    });
    setupDeviceConfigPage();

    state_->temperature_page_ = new QWidget(this);
    state_->temperature_page_->setObjectName(QStringLiteral("temperaturePage"));
    auto *temperaturePageLayout = new QVBoxLayout(state_->temperature_page_);
    temperaturePageLayout->setContentsMargins(0, 0, 0, 0);
    temperaturePageLayout->setSpacing(kTopLevelCardGap);
    auto *temperatureScrollArea = new QScrollArea(state_->temperature_page_);
    temperatureScrollArea->setObjectName(QStringLiteral("mainCardsScrollArea"));
    temperatureScrollArea->setWidgetResizable(true);
    temperatureScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    temperatureScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    temperatureScrollArea->setFrameShape(QFrame::NoFrame);
    auto *temperatureContent = new QWidget(temperatureScrollArea);
    auto *temperatureContentLayout = new QVBoxLayout(temperatureContent);
    temperatureContentLayout->setSizeConstraint(QLayout::SetMinimumSize);
    temperatureContentLayout->setContentsMargins(kMainContentLeftCardInset,
                                                 kTopLevelCardOuterVerticalInset,
                                                 kMainContentRightCardInset,
                                                 kMainContentBottomShadowSafeInset);
    temperatureContentLayout->setSpacing(kTopLevelCardGap);
    temperatureContentLayout->addWidget(state_->temperature_controller_group_, 1);
    temperatureContentLayout->addWidget(state_->ai8_temperature_controller_group_, 0);
    temperatureScrollArea->setWidget(temperatureContent);
    installScrollAreaBottomFade(temperatureScrollArea);
    installScrollAreaRightInsetSynchronizer(
        temperatureScrollArea,
        temperatureContentLayout,
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    temperaturePageLayout->addWidget(temperatureScrollArea, 1);
    connect(state_->main_page_stack_, &QStackedWidget::currentChanged, temperatureScrollArea,
            [this, temperatureScrollArea] {
        if (!temperatureScrollArea->isVisible()) return;
        state_->temperature_controller_panel_->refreshTopControlsLayout();
        VaporView::activateLayoutChain(state_->ai8_temperature_controller_group_);
        // Reclaim excess content height after the visible controls have wrapped.
        QEvent request(QEvent::LayoutRequest);
        QCoreApplication::sendEvent(temperatureScrollArea, &request);
    });
    state_->main_page_stack_->addWidget(state_->temperature_page_);

    state_->rtk_config_dialog_ = new RtkConfigDialog(state_->main_page_stack_, true);
    state_->rtk_config_dialog_->setRecordingSessionProvider([this] {
        if (isRemoteSkyMode() || isUiTestMode() || !state_->recording_service_) return QString();
        const auto status = state_->recording_service_->status();
        return status.sessionOpen ? status.sessionDirectory : QString();
    });
    state_->rtk_config_dialog_->setAttribute(Qt::WA_QuitOnClose, false);
    auto *rtkScrollArea =
        state_->rtk_config_dialog_->findChild<QScrollArea *>(QStringLiteral("rtkConfigScrollArea"));
    if (rtkScrollArea)
    {
        rtkScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        installStableVerticalScrollBarVisibility(rtkScrollArea);
    }
    installScrollAreaBottomFade(rtkScrollArea);
    auto *rtkContent =
        state_->rtk_config_dialog_->findChild<QWidget *>(QStringLiteral("rtkConfigContent"));
    installScrollAreaRightInsetSynchronizer(
        rtkScrollArea,
        rtkContent ? rtkContent->layout() : nullptr,
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    connect(state_->rtk_config_dialog_, &RtkConfigDialog::rtkRunningChanged, this, [this](bool running) {
        state_->rtk_service_running_ = running;
        if(!running) {state_->fpga_rtcm_queue_.clear();state_->fpga_rtcm_buffer_.clear();}
        updateRtkConfigIcon();
        updateSidebarNavIcons();
    });
    syncRtkConfigPageState();
    state_->combination_navigation_page_ = new CombinationNavigationPage(
        state_->rtk_config_dialog_, state_->main_page_stack_);
    state_->combination_navigation_page_->satellitePanel()->setProvider(&state_->satellite_signals_, [this] {
        using Source = VaporView::Ground::Navigation::SatelliteSignalFeed::Source;
        if (state_->session_replay_ || state_->fpga_replaying_) return Source::Replay;
        if (isRemoteSkyMode()) return Source::Remote;
        if (isFpgaRelayPath()) return state_->fpga_ready_ ? Source::Fpga : Source::Offline;
        return snapshotCollectors().epsilon ? Source::Direct : Source::Offline;
    }, [this]() -> QString {
        const auto& nav = state_->current_epsilon_;
        if (!nav.valid || (isRemoteSkyMode() ? !remoteDeviceDataValid(VaporView::SkyDeviceId::Epsilon, 2000)
                                             : std::chrono::steady_clock::now() - nav.timestamp > std::chrono::seconds(2)))
            return {};
        if (!nav.gnss_satellites && !(nav.satellite_packet_rate_hz > 0)) return {};
        const auto dop = [](double value) { return value > 0 && std::isfinite(value) ? QString::number(value, 'f', 2) : QStringLiteral("—"); };
        return QString(state_->is_english_ ? "GNSS satellites %1    HDOP %2    VDOP %3" : "GNSS 卫星数 %1    HDOP %2    VDOP %3")
            .arg(nav.gnss_satellites).arg(dop(nav.hdop), dop(nav.vdop));
    });
    auto *satelliteScroll = state_->combination_navigation_page_->findChild<QScrollArea *>(
        QStringLiteral("satelliteSignalScrollArea"));
    installStableVerticalScrollBarVisibility(satelliteScroll);
    installScrollAreaRightInsetSynchronizer(
        satelliteScroll, state_->combination_navigation_page_->satellitePanel()->layout(),
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    auto *combinationStatusScrollArea =
        state_->combination_navigation_page_->findChild<QScrollArea *>(
            QStringLiteral("navigationStatusScrollArea"));
    auto *combinationStatusContent =
        state_->combination_navigation_page_->findChild<QWidget *>(
            QStringLiteral("navigationStatusContent"));
    installStableVerticalScrollBarVisibility(combinationStatusScrollArea);
    installScrollAreaRightInsetSynchronizer(
        combinationStatusScrollArea,
        combinationStatusContent ? combinationStatusContent->layout() : nullptr,
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    auto *combinationEpsilonScrollArea =
        state_->combination_navigation_page_->findChild<QScrollArea *>(
            QStringLiteral("epsilonConfigScrollArea"));
    auto *combinationEpsilonContent =
        state_->combination_navigation_page_->findChild<QWidget *>(
            QStringLiteral("epsilonConfigContent"));
    installStableVerticalScrollBarVisibility(combinationEpsilonScrollArea);
    installScrollAreaRightInsetSynchronizer(
        combinationEpsilonScrollArea,
        combinationEpsilonContent ? combinationEpsilonContent->layout() : nullptr,
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    state_->epsilon_config_panel_ = state_->combination_navigation_page_->epsilonConfigPanel();
    if (state_->epsilon_config_panel_)
    {
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::recommendedProfileRequested,
                this, [this]() {
            setDeviceConfigEpsilonPacketRates(defaultEpsilonPacketRates());
        });
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::saveRequested,
                this, [this]() { saveDeviceConfigEpsilonPacketRates(true); });
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::rtcmPortRequested,
                this, &MainWindow::onConfigureEpsilonRtcmPortClicked);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::reconfigureRequested,
                this, &MainWindow::onReconfigureEpsilonClicked);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::settingsReadRequested,
                this, &MainWindow::onEpsilonSettingsReadRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::settingsApplyRequested,
                this, &MainWindow::onEpsilonSettingsApplyRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::deviceRestartRequested,
                this, &MainWindow::onEpsilonDeviceRestartRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::maintenanceRequested,
                this, &MainWindow::onEpsilonMaintenanceRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::dgnssReadRequested,
                this, &MainWindow::onEpsilonDgnssReadRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::dgnssApplyRequested,
                this, &MainWindow::onEpsilonDgnssApplyRequested);
        connect(state_->epsilon_config_panel_, &EpsilonConfigPanel::maintenanceCancelRequested,
                this, &MainWindow::onEpsilonMaintenanceCancelRequested);
        state_->epsilon_config_panel_->setEnglish(state_->is_english_);
        syncDeviceConfigEpsilonPanelFromSettings();
        updateDeviceConfigState();
    }
    state_->combination_navigation_page_->setStatusProvider([this]() {
        if (state_->session_replay_) return state_->replay_navigation_;
        CombinationNavigationPage::StatusSnapshot snapshot;
        const bool remoteStatusAvailable = !isRemoteSkyMode() || isUiTestMode() ||
            (state_->remote_sky_controller_ &&
             state_->remote_sky_controller_->isOpen() &&
             state_->remote_sky_controller_->statusFresh(QDateTime::currentMSecsSinceEpoch()));
        const bool epsilonLinkOnline = remoteStatusAvailable &&
            homeDeviceConnected(VaporView::SkyDeviceId::Epsilon);
        const VaporView::EpsilonData& epsilon = state_->current_epsilon_;
        bool epsilonDataFresh = false;
        if (epsilonLinkOnline && epsilon.valid)
        {
            if (isUiTestMode())
            {
                epsilonDataFresh = true;
                snapshot.epsilonDataAgeMs = 0;
            }
            else if (isRemoteSkyMode())
            {
                epsilonDataFresh = remoteDeviceDataValid(VaporView::SkyDeviceId::Epsilon, 2000);
            }
            else
            {
                const CollectorSnapshot collectors = snapshotCollectors();
                if ((collectors.epsilon || state_->fpga_ready_) &&
                    epsilon.timestamp != std::chrono::steady_clock::time_point{})
                {
                    const int rate = collectors.epsilon ? std::max(1, collectors.epsilon->getSampleRate()) : 1;
                    const int timeoutMs = state_->fpga_ready_ ? 2000 : std::max(
                        250, static_cast<int>(std::ceil(3000.0 / rate)));
                    const auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - epsilon.timestamp).count();
                    epsilonDataFresh = ageMs >= 0 && ageMs <= timeoutMs;
                    if (ageMs >= 0 && ageMs <= std::numeric_limits<int>::max())
                    {
                        snapshot.epsilonDataAgeMs = static_cast<int>(ageMs);
                    }
                }
            }
        }
        snapshot.epsilonConfigurationPaused = epsilonLinkOnline && !epsilonDataFresh && isFpgaRelayPath() &&
            (isRemoteSkyMode() ? state_->fpga_session_.remoteStatus.value("epsilon_config_paused").toBool()
                               : state_->fpga_epsilon_config_paused_);
        snapshot.epsilonOnline = epsilonLinkOnline && epsilonDataFresh;
        snapshot.epsilonDataFresh = epsilonDataFresh;
        snapshot.differentialAgeS = epsilon.diff_age_s;

        const auto remoteHasFlag = [this](quint32 flag) {
            return (state_->current_remote_epsilon_validity_flags_ & flag) != 0;
        };
        const bool useRemoteFieldValidity =
            epsilonDataFresh && isRemoteSkyMode() && !isUiTestMode();
        const bool useUiTestFields = epsilonDataFresh && isUiTestMode();

        if (useRemoteFieldValidity)
        {
            snapshot.navigationDataAvailable = remoteHasFlag(VaporView::BasicHasGnssQuality);
            snapshot.gnssQualityAvailable = snapshot.navigationDataAvailable;
            snapshot.positionAvailable = remoteHasFlag(VaporView::BasicHasPosition);
            snapshot.speedAvailable = remoteHasFlag(VaporView::BasicHasNedVelocity) &&
                std::isfinite(epsilon.vel_n_mps) && std::isfinite(epsilon.vel_e_mps);
            snapshot.attitudeAvailable = remoteHasFlag(VaporView::BasicHasAttitude);
        }
        else if (useUiTestFields)
        {
            snapshot.navigationDataAvailable = true;
            snapshot.gnssQualityAvailable = true;
            snapshot.positionAvailable = epsilon.gnss_fix_code >= 2;
            snapshot.speedAvailable = snapshot.positionAvailable &&
                std::isfinite(epsilon.vel_n_mps) &&
                std::isfinite(epsilon.vel_e_mps);
            snapshot.attitudeAvailable = epsilon.ahrs_attitude_valid ||
                epsilon.euler_orien_valid || epsilon.quat_orien_valid ||
                epsilon.system_state_attitude_valid;
        }
        else if (state_->fpga_ready_)
        {
            const auto now = std::chrono::steady_clock::now();
            const auto fresh = [now](const std::chrono::steady_clock::time_point& time) {
                return time != std::chrono::steady_clock::time_point{} && now >= time && now-time <= std::chrono::seconds(2);
            };
            snapshot.navigationDataAvailable = epsilonDataFresh && state_->fpga_epsilon_status_fresh_;
            snapshot.gnssQualityAvailable = snapshot.navigationDataAvailable;
            snapshot.positionAvailable = epsilonDataFresh && state_->fpga_position_valid_ && fresh(state_->fpga_position_time_);
            snapshot.speedAvailable = epsilonDataFresh && state_->fpga_velocity_valid_ && fresh(state_->fpga_velocity_time_);
            snapshot.attitudeAvailable = epsilonDataFresh && (epsilon.ahrs_attitude_valid || epsilon.euler_orien_valid || epsilon.quat_orien_valid || epsilon.system_state_attitude_valid);
        }
        else
        {
            // Local EpsilonData has only an aggregate frame timestamp for GNSS,
            // position and velocity. A fresh unrelated packet must not revive them.
            snapshot.navigationDataAvailable = false;
            snapshot.gnssQualityAvailable = false;
            snapshot.positionAvailable = false;
            snapshot.speedAvailable = false;
            snapshot.attitudeAvailable = epsilonDataFresh &&
                (epsilon.ahrs_attitude_valid || epsilon.euler_orien_valid ||
                 epsilon.quat_orien_valid || epsilon.system_state_attitude_valid);
        }

        snapshot.gnssFixText = QString::fromStdString(epsilon.gnss_fix_text);
        snapshot.gnssFixCode = epsilon.gnss_fix_code;
        snapshot.filterStatusAvailable = epsilonDataFresh &&
            (snapshot.navigationDataAvailable || snapshot.positionAvailable ||
             epsilon.filter_status_bits != 0 || epsilon.update_status_bits != 0);
        snapshot.filterStatusBits = epsilon.filter_status_bits;
        snapshot.updateStatusBits = epsilon.update_status_bits;
        snapshot.satelliteCount = epsilon.gnss_satellites;
        snapshot.horizontalAccuracyM = epsilon.hacc_m;
        snapshot.longitudeDeg = epsilon.longitude_deg;
        snapshot.latitudeDeg = epsilon.latitude_deg;
        snapshot.heightM = epsilon.height_m;
        if (snapshot.speedAvailable)
        {
            snapshot.speedMps = std::hypot(epsilon.vel_n_mps, epsilon.vel_e_mps);
        }
        snapshot.attitudeAvailable = snapshot.attitudeAvailable &&
            std::isfinite(epsilon.roll_deg) &&
            std::isfinite(epsilon.pitch_deg) &&
            std::isfinite(epsilon.yaw_deg);
        snapshot.rollDeg = epsilon.roll_deg;
        snapshot.pitchDeg = epsilon.pitch_deg;
        snapshot.headingDeg = epsilon.yaw_deg;
        snapshot.rtkServiceRunning =
            state_->rtk_config_dialog_ && state_->rtk_config_dialog_->isRunning();
        if (state_->remote_sky_controller_)
            snapshot.rtcm = state_->remote_sky_controller_->rtcmStatus(
                isRemoteSkyMode(), snapshot.rtkServiceRunning);
        if (isUiTestMode())
        {
            snapshot.rtcm = state_->ui_test_model_->rtcmStatus(
                QDateTime::currentMSecsSinceEpoch() - state_->ui_test_started_ms_, isRemoteSkyMode());
            snapshot.differentialAvailable = true;
            snapshot.ntripStatusText = state_->ui_test_model_->scenario() == VaporView::Ground::Devices::UiTestScenario::DataStalled
                ? (state_->is_english_ ? QStringLiteral("Simulated interruption") : QStringLiteral("模拟中断"))
                : (state_->is_english_ ? QStringLiteral("Simulated connection") : QStringLiteral("模拟已连接"));
        }
        if (!isUiTestMode())
        {
            VaporView::Session::NavigationStatusRecord record;
            record.timestampUs = VaporView::Ground::Session::GroundRecordingService::currentTimestampUs();
            record.sourceMode = isRemoteSkyMode() ? QStringLiteral("remote") : QStringLiteral("local");
            record.rtcm = snapshot.rtcm;
            if (isRemoteSkyMode())
            {
                record.skyReportTimeUs = state_->remote_status_.rtcm_report_time_us;
                record.skyBootId = state_->remote_status_.rtcm_boot_id;
                record.rtcmStreamId = state_->remote_status_.rtcm_link_stream_id;
            }
            record.rtkServiceKnown = true;
            record.rtkServiceRunning = snapshot.rtkServiceRunning;
            record.navigationAvailable = snapshot.navigationDataAvailable;
            record.positionAvailable = snapshot.positionAvailable;
            record.filterStatusAvailable = snapshot.filterStatusAvailable;
            record.epsilonTimeUs = snapshot.epsilonDataFresh ? epsilon.device_timestamp_us : 0;
            record.gnssFixCode = snapshot.gnssFixCode;
            record.satellites = snapshot.satelliteCount;
            record.filterStatusBits = snapshot.filterStatusBits;
            record.updateStatusBits = snapshot.updateStatusBits;
            record.horizontalAccuracyM = snapshot.horizontalAccuracyM;
            record.verticalAccuracyM = epsilon.vacc_m;
            record.latitudeDeg = snapshot.latitudeDeg;
            record.longitudeDeg = snapshot.longitudeDeg;
            record.heightM = snapshot.heightM;
            state_->recording_service_->recordNavigationStatus(record);
            const QVariantMap fields = state_->navigation_status_changes_.observe(record);
            // Keep the empty startup baseline in CSV without adding an idle UI log.
            if (!fields.isEmpty() && (record.navigationAvailable || record.rtcm.available ||
                record.rtkServiceRunning || !fields.value(QStringLiteral("baseline_reset")).toBool()))
            {
                const bool degraded = fields.value(QStringLiteral("rtk_fix_transition")) == QStringLiteral("degraded");
                const bool paused = snapshot.epsilonConfigurationPaused && !record.navigationAvailable;
                publishGroundLog((degraded && !paused) || snapshot.rtcm.health == VaporView::RtcmHealth::Interrupted
                    ? VaporView::LogLevel::Warning : VaporView::LogLevel::Info,
                    QStringLiteral("navigation.corrections"), QStringLiteral("navigation_correction_status_changed"),
                    paused ? QStringLiteral("EPSILON 配置中，导航输出暂停；RTCM %1。")
                                 .arg(VaporView::Session::rtcmHealthCode(snapshot.rtcm.health))
                           : QStringLiteral("导航与差分状态变化：RTCM %1，GNSS 解 %2。")
                                 .arg(VaporView::Session::rtcmHealthCode(snapshot.rtcm.health))
                                 .arg(record.navigationAvailable ? record.gnssFixCode : -1), fields);
            }
        }
        // Keep the navigation panel source consistent with the home panel.
        const auto& position = state_->fpga_display_position_;
        const bool remote = isRemoteSkyMode();
        if (!isUiTestMode() && isFpgaRelayPath() && position &&
            (remote || state_->fpga_ready_)) {
            const auto age = std::chrono::steady_clock::now() - position->received;
            const bool fresh = epsilonDataFresh && epsilon.gnss_fix_code >= 2 &&
                               age >= std::chrono::seconds(0) && age <= std::chrono::seconds(2);
            if (!remote || fresh) {
                snapshot.positionAvailable = fresh;
                snapshot.latitudeDeg = position->latitude;
                snapshot.longitudeDeg = position->longitude;
                snapshot.heightM = position->height;
                using Source = decltype(snapshot)::PositionSource;
                snapshot.positionSource = position->rawGnss ? Source::RawGnss : Source::Ins;
            }
        }
        return snapshot;
    });
    state_->main_page_stack_->addWidget(state_->combination_navigation_page_);
    setupFpgaControlPage();
    state_->water_calibration_page_ = new VaporView::Ground::Calibration::WaterCalibrationPage(state_->main_page_stack_, {}, state_->calibration_service_);
    connect(state_->water_calibration_page_, &VaporView::Ground::Calibration::WaterCalibrationPage::storageManagerRequested,
            this, &MainWindow::openStorageManager);
    state_->main_page_stack_->addWidget(state_->water_calibration_page_);
    const int waveformIndex = state_->main_page_stack_->addWidget(state_->tcp_wave_panel_->createWaveformPage(state_->main_page_stack_));
    state_->app_nav_button_group_->addButton(state_->waveform_nav_btn_, waveformIndex);

    connect(state_->app_nav_button_group_, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == 3)
        {
            syncRtkConfigPageState();
            if (state_->combination_navigation_page_)
            {
                state_->combination_navigation_page_->showStatusPage();
            }
        }
        if (state_->main_page_stack_)
        {
            state_->main_page_stack_->setCurrentIndex(std::clamp(id, 0, state_->main_page_stack_->count() - 1));
        }
        updateSidebarNavIcons();
        updateCustomTitleBarTexts();
    });
    main_h_layout->addWidget(state_->app_layout_splitter_, 1);
    updateAppSidebarForWidth(currentAppSidebarWidth(), true);
    updateCustomTitleBarTexts();
}

void MainWindow::setupDeviceConfigPage()
{
    state_->device_config_.page = new QWidget(this);
    state_->device_config_.page->setObjectName(QStringLiteral("deviceConfigPage"));
    auto *pageLayout = new QVBoxLayout(state_->device_config_.page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(kTopLevelCardGap);

    auto *scrollArea = new QScrollArea(state_->device_config_.page);
    scrollArea->setObjectName(QStringLiteral("mainCardsScrollArea"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->viewport()->installEventFilter(this);

    auto *content = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(kMainContentLeftCardInset,
                                      kTopLevelCardOuterVerticalInset,
                                      kMainContentRightCardInset,
                                      kMainContentBottomShadowSafeInset);
    contentLayout->setSpacing(kTopLevelCardGap);
    auto createCard = [](QWidget *parent) {
        auto *card = new QGroupBox(parent);
        card->setObjectName(QStringLiteral("sensorGroupBox"));
        configureTopLevelCard(card);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(1, 0, 1, 1);
        layout->setSpacing(0);
        return card;
    };

    auto *serialCard = createCard(content);
    state_->device_config_.serial_card = serialCard;
    serialCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *serialLayout = qobject_cast<QVBoxLayout *>(serialCard->layout());
    auto *serialTitleBar = new QWidget(serialCard);
    serialTitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    serialTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *serialTitleLayout = new QHBoxLayout(serialTitleBar);
    serialTitleLayout->setContentsMargins(8, 2, 8, 2);
    serialTitleLayout->setSpacing(5);
    QWidget *serialTitleCluster = nullptr;
    state_->device_config_.serial_title_lbl = createSectionTitleCluster(serialTitleBar,
                                                                QStringLiteral("usb"),
                                                                kMainPageButtonHeight,
                                                                &serialTitleCluster);
    serialTitleLayout->addWidget(serialTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);

    state_->device_config_.auto_detect_ports_btn = new QPushButton(serialTitleBar);
    state_->device_config_.auto_detect_ports_btn->setObjectName(QStringLiteral("deviceConfigAutoDetectPortsButton"));
    state_->device_config_.auto_detect_ports_btn->setFixedHeight(kMainPageButtonHeight);
    state_->device_config_.auto_detect_ports_btn->setFocusPolicy(Qt::TabFocus);
    state_->device_config_.auto_detect_ports_btn->setMinimumWidth(kDeviceConfigAutoDetectButtonMinWidth);
    connect(state_->device_config_.auto_detect_ports_btn, &QPushButton::clicked, this, &MainWindow::onAutoDetectPortsClicked);
    serialTitleLayout->addWidget(state_->device_config_.auto_detect_ports_btn, 0, Qt::AlignVCenter | Qt::AlignLeft);

    serialLayout->addWidget(serialTitleBar);

    constexpr int kDeviceConfigPortComboWidth = 108;
    constexpr int kDeviceConfigBaudComboWidth = 96;
    constexpr int kDeviceConfigRateComboWidth = 68;

    auto createCombo = [this](QWidget *parent, int width, bool editable = false) {
        auto *combo = new VaporView::SingleLevelPopupComboBox(parent);
        combo->setEditable(editable);
        combo->setFixedHeight(kMainPageInputHeight);
        combo->setFixedWidth(width);
        combo->setMaxVisibleItems(15);
        configureComboPopup(combo);
        return combo;
    };

    state_->device_config_.sensor_transport_path_lbl = new QLabel(serialTitleBar);
    state_->device_config_.sensor_transport_path_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.sensor_transport_path_combo = createCombo(serialTitleBar, 128);
    state_->device_config_.sensor_transport_path_combo->setObjectName(
        QStringLiteral("deviceSensorTransportPathCombo"));
    state_->device_config_.sensor_transport_path_combo->addItem(
        QStringLiteral("传感器直连"),
        VaporView::sensorTransportPathToString(VaporView::SensorTransportPath::DirectDevices));
    state_->device_config_.sensor_transport_path_combo->addItem(
        QStringLiteral("FPGA 中转"),
        VaporView::sensorTransportPathToString(VaporView::SensorTransportPath::FpgaRelay));
    serialTitleLayout->addWidget(state_->device_config_.sensor_transport_path_lbl,
                                 0,
                                 Qt::AlignVCenter | Qt::AlignLeft);
    serialTitleLayout->addWidget(state_->device_config_.sensor_transport_path_combo,
                                 0,
                                 Qt::AlignVCenter | Qt::AlignLeft);
    auto &config = state_->device_config_;
    config.restore_defaults_btn = new QPushButton(serialTitleBar);
    config.restore_defaults_btn->setObjectName(QStringLiteral("deviceConfigRestoreDefaultsButton"));
    config.restore_defaults_btn->setFixedHeight(kMainPageButtonHeight);
    config.restore_defaults_btn->setFocusPolicy(Qt::TabFocus);
    connect(config.restore_defaults_btn, &QPushButton::clicked, this, &MainWindow::onRestoreDeviceConfigDefaultsClicked);
    config.restore_defaults_hint_lbl = new QLabel(serialTitleBar);
    config.restore_defaults_hint_lbl->setObjectName(QStringLiteral("deviceConfigRestoreDefaultsHintLabel"));
    config.restore_defaults_hint_lbl->setProperty("deviceConfigHint", true);
    serialTitleLayout->addWidget(config.restore_defaults_btn);
    serialTitleLayout->addWidget(config.restore_defaults_hint_lbl);
    serialTitleLayout->addStretch(1);
    connect(state_->device_config_.sensor_transport_path_combo,
            qOverload<int>(&QComboBox::currentIndexChanged),
            this,
            &MainWindow::onSensorTransportPathChanged);

    auto *skyTelemetryRow = new QWidget(serialCard);
    state_->device_config_.sky_telemetry_row_widget = skyTelemetryRow;
    auto *skyTelemetryLayout = new QHBoxLayout(skyTelemetryRow);
    skyTelemetryLayout->setContentsMargins(0, 0, 0, 0);
    skyTelemetryLayout->setSpacing(6);

    state_->device_config_.sky_telemetry_transport_lbl = new QLabel(skyTelemetryRow);
    state_->device_config_.sky_telemetry_transport_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.sky_telemetry_transport_combo = new VaporView::SingleLevelPopupComboBox(skyTelemetryRow);
    state_->device_config_.sky_telemetry_transport_combo->setObjectName(QStringLiteral("deviceSkyTelemetryTransportCombo"));
    state_->device_config_.sky_telemetry_transport_combo->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.sky_telemetry_transport_combo->setFixedWidth(110);

    state_->device_config_.sky_telemetry_tcp_host_lbl = new QLabel(skyTelemetryRow);
    state_->device_config_.sky_telemetry_tcp_host_lbl->setObjectName(QStringLiteral("fieldLabel"));
    auto *hostCombo = new VaporView::SingleLevelPopupComboBox(skyTelemetryRow);
    state_->device_config_.sky_telemetry_tcp_host_combo = hostCombo;
    hostCombo->setObjectName(QStringLiteral("deviceSkyTelemetryTcpHostCombo"));
    hostCombo->setEditable(true);
    hostCombo->setInsertPolicy(QComboBox::NoInsert);
    hostCombo->setCompleter(nullptr);
    hostCombo->lineEdit()->setObjectName(QStringLiteral("deviceSkyTelemetryTcpHostEdit"));
    hostCombo->setFixedHeight(kMainPageInputHeight);
    hostCombo->setMinimumWidth(132);
    hostCombo->setMaximumWidth(160);
    auto historySettings = VaporView::applicationConfigSettings();
    hostCombo->addItems(VaporView::skyHostOptions(historySettings.value(VaporView::kSkyHostHistoryKey).toList()));

    state_->device_config_.sky_telemetry_tcp_port_lbl = new QLabel(skyTelemetryRow);
    state_->device_config_.sky_telemetry_tcp_port_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.sky_telemetry_tcp_port_spin = new QSpinBox(skyTelemetryRow);
    state_->device_config_.sky_telemetry_tcp_port_spin->setObjectName(QStringLiteral("deviceSkyTelemetryTcpPortSpin"));
    state_->device_config_.sky_telemetry_tcp_port_spin->setRange(1, 65535);
    state_->device_config_.sky_telemetry_tcp_port_spin->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.sky_telemetry_tcp_port_spin->setFixedWidth(100);

    state_->device_config_.sky_telemetry_port_lbl = new QLabel(skyTelemetryRow);
    state_->device_config_.sky_telemetry_port_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.sky_telemetry_port_combo = new VaporView::SingleLevelPopupComboBox(skyTelemetryRow);
    state_->device_config_.sky_telemetry_port_combo->setObjectName(QStringLiteral("deviceSkyTelemetryPortCombo"));
    installLocalSerialPortComboBehavior(state_->device_config_.sky_telemetry_port_combo);
    state_->device_config_.sky_telemetry_port_combo->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.sky_telemetry_port_combo->setFixedWidth(108);

    state_->device_config_.sky_telemetry_baud_lbl = new QLabel(skyTelemetryRow);
    state_->device_config_.sky_telemetry_baud_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.sky_telemetry_baud_combo =
        createCombo(skyTelemetryRow, kDeviceConfigBaudComboWidth);
    state_->device_config_.sky_telemetry_baud_combo->setObjectName(
        QStringLiteral("deviceSkyTelemetryBaudCombo"));
    state_->device_config_.sky_telemetry_transport_combo->addItem(
        skyTelemetryTransportDisplayText(false, QStringLiteral("tcp")), QStringLiteral("tcp"));
    state_->device_config_.sky_telemetry_transport_combo->addItem(
        skyTelemetryTransportDisplayText(false, QStringLiteral("serial")), QStringLiteral("serial"));
    state_->device_config_.sky_telemetry_tcp_host_combo->setEditText(QStringLiteral("192.168.1.2"));
    state_->device_config_.sky_telemetry_tcp_port_spin->setValue(39100);
    refreshLocalSerialPortComboOptions(state_->device_config_.sky_telemetry_port_combo,
                                       getAvailablePorts());
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.sky_telemetry_baud_combo,
        VaporView::skyLinkBaudCapabilities(),
        QStringLiteral("921600"));

    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_transport_lbl, 0, Qt::AlignVCenter | Qt::AlignLeft);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_transport_combo, 0, Qt::AlignVCenter);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_tcp_host_lbl, 0, Qt::AlignVCenter | Qt::AlignLeft);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_tcp_host_combo, 0, Qt::AlignVCenter);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_tcp_port_lbl, 0, Qt::AlignVCenter | Qt::AlignLeft);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_tcp_port_spin, 0, Qt::AlignVCenter);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_port_lbl, 0, Qt::AlignVCenter | Qt::AlignLeft);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_port_combo, 0, Qt::AlignVCenter);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_baud_lbl, 0, Qt::AlignVCenter | Qt::AlignLeft);
    skyTelemetryLayout->addWidget(state_->device_config_.sky_telemetry_baud_combo, 0, Qt::AlignVCenter);
    skyTelemetryLayout->addStretch(1);

    auto *formRowWidget = new QWidget(serialCard);
    auto *formRowLayout = new QVBoxLayout(formRowWidget);
    formRowLayout->setContentsMargins(0, 0, 0, 0);
    formRowLayout->setSpacing(6);

    auto *formWidget = new QWidget(formRowWidget);
    formWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Minimum);
    auto *formLayout = new QGridLayout(formWidget);
    formLayout->setContentsMargins(3, 4, 3, 8);
    formLayout->setHorizontalSpacing(3);
    formLayout->setVerticalSpacing(5);

    auto createColumnHeader = [formLayout, formWidget](
            QLabel *&label,
            int column,
            int columnSpan,
            int fixedWidth = 0) {
        label = new QLabel(formWidget);
        label->setObjectName(QStringLiteral("fieldLabel"));
        label->setProperty("deviceConfigColumnHeader", true);
        label->setFixedHeight(20);
        label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        label->setAlignment(Qt::AlignCenter);
        if (fixedWidth > 0)
        {
            label->setFixedWidth(fixedWidth);
        }
        formLayout->addWidget(label, 0, column, 1, columnSpan, Qt::AlignCenter);
    };
    createColumnHeader(state_->device_config_.device_header_lbl, 0, 1);
    createColumnHeader(state_->device_config_.port_header_lbl, 1, 1, kDeviceConfigPortComboWidth);
    createColumnHeader(state_->device_config_.baud_header_lbl, 2, 1, kDeviceConfigBaudComboWidth);
    createColumnHeader(state_->device_config_.rate_header_lbl, 3, 2);
    createColumnHeader(state_->device_config_.enabled_header_lbl, 5, 1);
    createColumnHeader(state_->device_config_.action_header_lbl, 6, 1);

    auto addPortRow = [this, formLayout, formWidget, &createCombo](
            QLabel *&label,
            QComboBox *&portCombo,
            QComboBox *&baudCombo,
            QLabel *&rateLabel,
            QComboBox *&rateCombo,
            int row) {
        const int gridRow = row + 1;
        label = new QLabel(formWidget);
        label->setObjectName(QStringLiteral("fieldLabel"));
        label->setMinimumHeight(kMainPageInputHeight);
        label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
        label->setAlignment(Qt::AlignCenter);
        formLayout->addWidget(label, gridRow, 0);

        portCombo = createCombo(formWidget, kDeviceConfigPortComboWidth);
        installLocalSerialPortComboBehavior(portCombo);
        portCombo->setMinimumContentsLength(6);
        portCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        formLayout->addWidget(portCombo, gridRow, 1, Qt::AlignVCenter);

        baudCombo = createSingleLevelPopupComboBox(formWidget);
        baudCombo->setFixedSize(kDeviceConfigBaudComboWidth, kMainPageInputHeight);
        baudCombo->setMaxVisibleItems(15);
        configureComboPopup(baudCombo);
        formLayout->addWidget(baudCombo, gridRow, 2, Qt::AlignVCenter);

        rateLabel = new QLabel(formWidget);
        rateLabel->setObjectName(QStringLiteral("fieldLabel"));
        rateLabel->setFixedHeight(kMainPageInputHeight);
        formLayout->addWidget(rateLabel, gridRow, 3, Qt::AlignVCenter | Qt::AlignRight);

        rateCombo = createCombo(formWidget, kDeviceConfigRateComboWidth, true);
        rateCombo->setMinimumContentsLength(4);
        rateCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        formLayout->addWidget(rateCombo, gridRow, 4, Qt::AlignVCenter);
        if (row == 0)
        {
            rateLabel->setVisible(false);
            rateCombo->setVisible(false);
            rateCombo->setEnabled(false);
        }
    };
    auto createTcpWaveHintLabel = [formWidget](const QString& objectName, int fixedWidth = 0) {
        auto *label = new QLabel(formWidget);
        label->setObjectName(QStringLiteral("fieldLabel"));
        label->setProperty("deviceTcpWaveHint", objectName);
        label->setFixedHeight(kMainPageInputHeight);
        label->setAlignment(Qt::AlignCenter);
        label->setTextFormat(Qt::PlainText);
        label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        if (fixedWidth > 0)
        {
            label->setMinimumWidth(fixedWidth);
        }
        return label;
    };

    addPortRow(state_->device_config_.epsilon_lbl, state_->device_config_.epsilon_port_combo, state_->device_config_.epsilon_baud_combo,
               state_->device_config_.epsilon_rate_lbl, state_->device_config_.epsilon_rate_combo, 0);
    addPortRow(state_->device_config_.ptb_lbl, state_->device_config_.ptb_port_combo, state_->device_config_.ptb_baud_combo,
               state_->device_config_.ptb_rate_lbl, state_->device_config_.ptb_rate_combo, 1);
    addPortRow(state_->device_config_.hc2a_lbl, state_->device_config_.hc2a_port_combo, state_->device_config_.hc2a_baud_combo,
               state_->device_config_.hc2a_rate_lbl, state_->device_config_.hc2a_rate_combo, 2);
    addPortRow(state_->device_config_.lidar_lbl, state_->device_config_.lidar_port_combo, state_->device_config_.lidar_baud_combo,
               state_->device_config_.lidar_rate_lbl, state_->device_config_.lidar_rate_combo, 3);
    addPortRow(state_->device_config_.temperature_lbl, state_->device_config_.temperature_port_combo, state_->device_config_.temperature_baud_combo,
               state_->device_config_.temperature_rate_lbl, state_->device_config_.temperature_rate_combo, 4);
    addPortRow(state_->device_config_.tec_remote_lbl, state_->device_config_.tec_remote_port_combo, state_->device_config_.tec_remote_baud_combo,
               state_->device_config_.tec_remote_rate_lbl, state_->device_config_.tec_remote_rate_combo, 5);
    addPortRow(state_->device_config_.ai8_temperature_lbl,
               state_->device_config_.ai8_temperature_port_combo,
               state_->device_config_.ai8_temperature_baud_combo,
               state_->device_config_.ai8_temperature_rate_lbl,
               state_->device_config_.ai8_temperature_rate_combo,
               6);
    const QStringList availablePorts = getAvailablePorts();
    for (QComboBox *portCombo : {state_->device_config_.epsilon_port_combo,
                                 state_->device_config_.ptb_port_combo,
                                 state_->device_config_.hc2a_port_combo,
                                 state_->device_config_.lidar_port_combo,
                                 state_->device_config_.temperature_port_combo,

                                 state_->device_config_.tec_remote_port_combo})
    {
        refreshLocalSerialPortComboOptions(portCombo, availablePorts);
    }
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.epsilon_baud_combo,
        VaporView::epsilonConnectionBaudCapabilities(),
        QStringLiteral("921600"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.ptb_baud_combo,
        VaporView::ptb210BaudCapabilities(),
        QStringLiteral("9600"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.hc2a_baud_combo,
        VaporView::hc2aBaudCapabilities(),
        QStringLiteral("19200"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.lidar_baud_combo,
        VaporView::lidarBaudCapabilities(),
        QStringLiteral("460800"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.temperature_baud_combo,
        VaporView::rd105BaudCapabilities(),
        QStringLiteral("38400"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.tec_remote_baud_combo,
        VaporView::rd105BaudCapabilities(),
        QStringLiteral("38400"));
    const auto populateRate = [this](QComboBox *combo, int maximum, int defaultRate) {
        for (int hz : VaporView::Ground::DeviceRates::frequencyPresets(maximum, defaultRate))
            combo->addItem(QString::number(hz));
        combo->setCurrentText(QString::number(defaultRate));
        combo->addItem(state_->is_english_ ? QStringLiteral("No Set") : QStringLiteral("不设定"));
    };
    populateRate(state_->device_config_.ptb_rate_combo,
                 kPtbMaxSampleRateHz,
                 kDefaultPtbSampleRateHz);
    populateRate(state_->device_config_.hc2a_rate_combo, 1000, kDefaultHc2aSampleRateHz);
    populateRate(state_->device_config_.lidar_rate_combo, 1000, kDefaultLidarSampleRateHz);
    populateRate(state_->device_config_.temperature_rate_combo,
                 kMaxTemperatureSampleRateHz,
                 kDefaultTemperatureSampleRateHz);
    populateRate(state_->device_config_.tec_remote_rate_combo,
                 kMaxTemperatureSampleRateHz,
                 kDefaultTemperatureSampleRateHz);
    constexpr int kTcpWaveDeviceRow = 7;
    const int tcpWaveGridRow = kTcpWaveDeviceRow + 1;
    state_->device_config_.tcp_wave_lbl = new QLabel(formWidget);
    state_->device_config_.tcp_wave_lbl->setObjectName(QStringLiteral("fieldLabel"));
    state_->device_config_.tcp_wave_lbl->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.tcp_wave_lbl->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    state_->device_config_.tcp_wave_lbl->setAlignment(Qt::AlignCenter);
    formLayout->addWidget(state_->device_config_.tcp_wave_lbl, tcpWaveGridRow, 0);

    state_->device_config_.tcp_wave_host_edit = new QLineEdit(formWidget);
    state_->device_config_.tcp_wave_host_edit->setObjectName(
        QStringLiteral("deviceTcpWaveHostEdit"));
    state_->device_config_.tcp_wave_host_edit->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.tcp_wave_host_edit->setFixedWidth(kDeviceConfigPortComboWidth);
    state_->device_config_.tcp_wave_host_edit->setText(QStringLiteral("127.0.0.1"));
    formLayout->addWidget(state_->device_config_.tcp_wave_host_edit,
                          tcpWaveGridRow,
                          1,
                          Qt::AlignVCenter);
    state_->device_config_.tcp_wave_port_spin = new QSpinBox(formWidget);
    state_->device_config_.tcp_wave_port_spin->setObjectName(
        QStringLiteral("deviceTcpWavePortSpin"));
    state_->device_config_.tcp_wave_port_spin->setRange(1, 65535);
    state_->device_config_.tcp_wave_port_spin->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.tcp_wave_port_spin->setFixedWidth(kDeviceConfigBaudComboWidth);
    state_->device_config_.tcp_wave_port_spin->setAlignment(Qt::AlignCenter);
    state_->device_config_.tcp_wave_port_spin->setValue(8888);
    formLayout->addWidget(state_->device_config_.tcp_wave_port_spin,
                          tcpWaveGridRow,
                          2,
                          Qt::AlignVCenter);
    state_->device_config_.tcp_wave_transport_hint_lbl =
        createTcpWaveHintLabel(QStringLiteral("deviceTcpWaveTransportHint"),
                               kDeviceConfigRateComboWidth + 36);
    formLayout->addWidget(state_->device_config_.tcp_wave_transport_hint_lbl,
                          tcpWaveGridRow,
                          3,
                          1,
                          2,
                          Qt::AlignVCenter | Qt::AlignLeft);
    connect(state_->device_config_.tcp_wave_host_edit,
            &QLineEdit::editingFinished,
            this,
            [this]() { applyDeviceConfigTcpWaveEndpoint(); });
    connect(state_->device_config_.tcp_wave_port_spin,
            QOverload<int>::of(&QSpinBox::valueChanged),
            this,
            [this](int) { applyDeviceConfigTcpWaveEndpoint(); });
    state_->device_config_.ai8_temperature_port_combo->setObjectName(QStringLiteral("deviceAi8TemperaturePortCombo"));
    refreshLocalSerialPortComboOptions(state_->device_config_.ai8_temperature_port_combo, getAvailablePorts());
    state_->device_config_.ai8_temperature_baud_combo->setObjectName(
        QStringLiteral("deviceAi8TemperatureBaudCombo"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.ai8_temperature_baud_combo,
        VaporView::ai8TemperatureControllerBaudCapabilities(),
        QString::number(VaporView::Ai8TemperatureControllerProtocol::kDefaultBaudRate));
    state_->device_config_.ai8_temperature_rate_combo->setObjectName(
        QStringLiteral("deviceAi8TemperatureRateCombo"));
    for (int rate : VaporView::Ground::DeviceRates::frequencyPresets(20, 5))
    {
        state_->device_config_.ai8_temperature_rate_combo->addItem(QString::number(rate), rate);
    }
    state_->device_config_.ai8_temperature_rate_combo->setCurrentText(QStringLiteral("5"));
    state_->device_config_.ai8_temperature_rate_combo->setValidator(
        new QIntValidator(1, 20, state_->device_config_.ai8_temperature_rate_combo));
    connect(state_->device_config_.ai8_temperature_rate_combo,
            &QComboBox::currentTextChanged,
            this,
            [this](const QString& text) {
                if (state_->local_connection_controller_)
                {
                    state_->local_connection_controller_->setAi8TemperatureSampleRate(
                        effectiveRateOrDefault(text, 5, 20));
                }
            });
    state_->device_config_.ptb_baud_combo->setObjectName(QStringLiteral("devicePressureBaudCombo"));
    state_->device_config_.hc2a_baud_combo->setObjectName(QStringLiteral("deviceHumidityBaudCombo"));
    if (state_->device_config_.epsilon_baud_combo)
    {
        state_->device_config_.epsilon_baud_combo->setObjectName(QStringLiteral("deviceEpsilonBaudCombo"));
    }
    if (state_->device_config_.epsilon_rate_combo)
    {
        state_->device_config_.epsilon_rate_combo->setObjectName(QStringLiteral("deviceEpsilonRateCombo"));
    }
    state_->device_config_.epsilon_packet_rates_btn = new QPushButton(formWidget);
    state_->device_config_.epsilon_packet_rates_btn->setObjectName(
        QStringLiteral("deviceEpsilonPacketRatesButton"));
    state_->device_config_.epsilon_packet_rates_btn->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.epsilon_packet_rates_btn->setFocusPolicy(Qt::TabFocus);
    state_->device_config_.epsilon_packet_rates_btn->setCursor(Qt::PointingHandCursor);
    connect(state_->device_config_.epsilon_packet_rates_btn,
            &QPushButton::clicked,
            this,
            [this]() {
        if (!state_->combination_navigation_page_ || !state_->main_page_stack_)
        {
            return;
        }
        syncDeviceConfigEpsilonPanelFromSettings();
        state_->combination_navigation_page_->setCurrentSection(
            CombinationNavigationPage::Section::Epsilon);
        state_->main_page_stack_->setCurrentWidget(state_->combination_navigation_page_);
        if (state_->rtk_config_nav_btn_)
        {
            state_->rtk_config_nav_btn_->setChecked(true);
        }
        updateSidebarNavIcons();
        updateCustomTitleBarTexts();
    });
    formLayout->addWidget(state_->device_config_.epsilon_packet_rates_btn,
                          1,
                          3,
                          1,
                          2,
                          Qt::AlignVCenter | Qt::AlignLeft);
    if (state_->device_config_.epsilon_port_combo)
    {
        state_->device_config_.epsilon_port_combo->setObjectName(QStringLiteral("deviceEpsilonPortCombo"));
    }
    if (state_->device_config_.ptb_port_combo)
    {
        state_->device_config_.ptb_port_combo->setObjectName(QStringLiteral("devicePressurePortCombo"));
    }
    if (state_->device_config_.hc2a_port_combo)
    {
        state_->device_config_.hc2a_port_combo->setObjectName(QStringLiteral("deviceHumidityPortCombo"));
    }
    if (state_->device_config_.ptb_rate_combo)
    {
        state_->device_config_.ptb_rate_combo->setObjectName(QStringLiteral("devicePressureRateCombo"));
    }
    if (state_->device_config_.hc2a_rate_combo)
    {
        state_->device_config_.hc2a_rate_combo->setObjectName(QStringLiteral("deviceHumidityRateCombo"));
    }
    if (state_->device_config_.lidar_port_combo)
    {
        state_->device_config_.lidar_port_combo->setObjectName(QStringLiteral("deviceLidarPortCombo"));
    }
    if (state_->device_config_.lidar_baud_combo)
    {
        state_->device_config_.lidar_baud_combo->setObjectName(QStringLiteral("deviceLidarBaudCombo"));
    }
    if (state_->device_config_.lidar_rate_combo)
    {
        state_->device_config_.lidar_rate_combo->setObjectName(QStringLiteral("deviceLidarRateCombo"));
    }
    if (state_->device_config_.temperature_rate_combo)
    {
        state_->device_config_.temperature_rate_combo->setObjectName(QStringLiteral("deviceTemperatureRateCombo"));
    }
    if (state_->device_config_.temperature_port_combo)
    {
        state_->device_config_.temperature_port_combo->setObjectName(QStringLiteral("deviceTemperaturePortCombo"));
    }
    if (state_->device_config_.temperature_baud_combo)
    {
        state_->device_config_.temperature_baud_combo->setObjectName(QStringLiteral("deviceTemperatureBaudCombo"));
    }
    if (state_->device_config_.tec_remote_rate_combo)
    {
        state_->device_config_.tec_remote_rate_combo->setObjectName(QStringLiteral("deviceTecRemoteRateCombo"));
    }
    if (state_->device_config_.tec_remote_port_combo)
    {
        state_->device_config_.tec_remote_port_combo->setObjectName(QStringLiteral("deviceTecRemotePortCombo"));
    }
    if (state_->device_config_.tec_remote_baud_combo)
    {
        state_->device_config_.tec_remote_baud_combo->setObjectName(QStringLiteral("deviceTecRemoteBaudCombo"));
    }

    auto addDeviceEnabledCheck = [this, formLayout, formWidget](
            QCheckBox *&checkBox,
            int row,
            const QString& objectName,
            VaporView::SkyDeviceId device) {
        checkBox = new DeviceEnabledCheckBox(formWidget);
        checkBox->setObjectName(objectName);
        checkBox->setFocusPolicy(Qt::TabFocus);
        checkBox->setText(QString());
        checkBox->setChecked(true);
        formLayout->addWidget(checkBox, row + 1, 5, Qt::AlignVCenter | Qt::AlignHCenter);
        connect(checkBox, &QCheckBox::toggled, this, [this, device](bool selected) {
            if (isFpgaRelayPath()) {
                setHomeFpgaDeviceSelected(device, selected);
                return;
            }
            if (isRemoteSkyMode())
            {
                markRemoteSkyConfigDirty();
                return;
            }
            saveRememberedInputState();
            updateHomeDeviceStatusCapsules();
            updateTemperatureTitleButtonsState();
            updateDeviceConfigRemoteActionButton(device);
        });
    };
    addDeviceEnabledCheck(state_->device_config_.epsilon_enabled_check, 0,
                          QStringLiteral("deviceRemoteEpsilonEnabledCheck"), VaporView::SkyDeviceId::Epsilon);
    addDeviceEnabledCheck(state_->device_config_.ptb_enabled_check, 1,
                          QStringLiteral("deviceRemotePressureEnabledCheck"), VaporView::SkyDeviceId::Ptb);
    addDeviceEnabledCheck(state_->device_config_.hc2a_enabled_check, 2,
                          QStringLiteral("deviceRemoteHumidityEnabledCheck"), VaporView::SkyDeviceId::Hc2a);
    addDeviceEnabledCheck(state_->device_config_.lidar_enabled_check, 3,
                          QStringLiteral("deviceRemoteLidarEnabledCheck"), VaporView::SkyDeviceId::Lidar);
    addDeviceEnabledCheck(state_->device_config_.temperature_enabled_check, 4,
                          QStringLiteral("deviceRemoteTemperatureEnabledCheck"), VaporView::SkyDeviceId::TemperatureController);
    addDeviceEnabledCheck(state_->device_config_.tec_remote_enabled_check, 5,
                          QStringLiteral("deviceRemoteTecRemoteEnabledCheck"), VaporView::SkyDeviceId::Tec103Remote);
    addDeviceEnabledCheck(state_->device_config_.ai8_temperature_enabled_check, 6,
                          QStringLiteral("deviceRemoteAi8TemperatureEnabledCheck"), VaporView::SkyDeviceId::Ai8TemperatureController);
    addDeviceEnabledCheck(state_->device_config_.tcp_wave_enabled_check, kTcpWaveDeviceRow,
                          QStringLiteral("deviceTcpWaveEnabledCheck"), VaporView::SkyDeviceId::WaveTcp);
    state_->device_config_.fpga_wave_enabled_check = new DeviceEnabledCheckBox(formWidget);
    state_->device_config_.fpga_wave_enabled_check->setObjectName(QStringLiteral("deviceFpgaAcquisitionEnabledCheck"));
    state_->device_config_.fpga_wave_enabled_check->setFocusPolicy(Qt::TabFocus);
    formLayout->addWidget(state_->device_config_.fpga_wave_enabled_check, tcpWaveGridRow, 5,
                          Qt::AlignVCenter | Qt::AlignHCenter);
    state_->device_config_.fpga_wave_enabled_check->setAccessibleName(QStringLiteral("ADC / DLIA"));
    connect(state_->device_config_.fpga_wave_enabled_check, &QCheckBox::toggled, this, [this](bool selected) {
        if (isFpgaRelayPath()) setHomeFpgaDeviceSelected(VaporView::SkyDeviceId::WaveTcp, selected);
    });

    auto addDeviceRemoteButton = [this, formLayout, formWidget](
            int row,
            QWidget *&buttonsWidget,
            QToolButton *&actionButton,
            VaporView::SkyDeviceId device) {
        buttonsWidget = new QWidget(formWidget);
        buttonsWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        auto *layout = new QHBoxLayout(buttonsWidget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        actionButton = new DeviceActionButton(buttonsWidget);
        actionButton->setFocusPolicy(Qt::TabFocus);
        applyDeviceConfigRemoteButtonPresentation(actionButton,
                                                  VaporView::CommandId::ConnectDevice,
                                                  device,
                                                  state_->is_english_,
                                                  true);
        connect(actionButton, &QToolButton::clicked, this, [this, device]() {
            triggerHomeDeviceAction(isFpgaRelayPath() && device == VaporView::SkyDeviceId::Tec103InSitu
                ? VaporView::SkyDeviceId::TemperatureController : device);
        });
        layout->addWidget(actionButton);
        formLayout->addWidget(buttonsWidget, row + 1, 6, Qt::AlignVCenter | Qt::AlignHCenter);
    };
    addDeviceRemoteButton(0, state_->device_config_.epsilon_remote_buttons_widget,
                           state_->device_config_.epsilon_remote_action_btn,
                           VaporView::SkyDeviceId::Epsilon);
    addDeviceRemoteButton(1, state_->device_config_.ptb_remote_buttons_widget,
                           state_->device_config_.ptb_remote_action_btn,
                           VaporView::SkyDeviceId::Ptb);
    addDeviceRemoteButton(2, state_->device_config_.hc2a_remote_buttons_widget,
                           state_->device_config_.hc2a_remote_action_btn,
                           VaporView::SkyDeviceId::Hc2a);
    addDeviceRemoteButton(3, state_->device_config_.lidar_remote_buttons_widget,
                           state_->device_config_.lidar_remote_action_btn,
                           VaporView::SkyDeviceId::Lidar);
    addDeviceRemoteButton(4, state_->device_config_.temperature_remote_buttons_widget,
                           state_->device_config_.temperature_remote_action_btn,
                           VaporView::SkyDeviceId::Tec103InSitu);
    addDeviceRemoteButton(5, state_->device_config_.tec_remote_remote_buttons_widget,
                           state_->device_config_.tec_remote_remote_action_btn,
                           VaporView::SkyDeviceId::Tec103Remote);
    addDeviceRemoteButton(6, state_->device_config_.ai8_temperature_remote_buttons_widget,
                           state_->device_config_.ai8_temperature_remote_action_btn,
                           VaporView::SkyDeviceId::Ai8TemperatureController);
    addDeviceRemoteButton(kTcpWaveDeviceRow, state_->device_config_.tcp_wave_remote_buttons_widget,
                           state_->device_config_.tcp_wave_remote_action_btn,
                           VaporView::SkyDeviceId::WaveTcp);

    for(quint16 source:{0x43,0x44}) {
        const QString name=source==0x43?QStringLiteral("BMP390"):QStringLiteral("SHT45");
        const auto id=source==0x43?VaporView::SkyDeviceId::Bmp390:VaporView::SkyDeviceId::Sht45;
        QLabel *device=nullptr,*rateLabel=nullptr;QComboBox *port=nullptr,*baud=nullptr,*rate=nullptr;
        const int row=source==0x43?8:9;
        addPortRow(device,port,baud,rateLabel,rate,row);
        device->setText(name);device->setObjectName("deviceInternalName"+name);device->setProperty("internalDeviceName",true);
        port->setObjectName("deviceInternalPort"+name);
        baud->setObjectName("deviceInternalBaud"+name);
        rate->setObjectName("deviceInternalRate"+name);
        for (int hz : VaporView::Ground::DeviceRates::frequencyPresets(20, 1))
            rate->addItem(QString::number(hz));
        rate->setCurrentText(QStringLiteral("1"));
        rate->setValidator(new QIntValidator(1,20,rate));
        refreshLocalSerialPortComboOptions(port,availablePorts);
        VaporView::configureSerialBaudRateCombo(baud,VaporView::hostSerialLinkBaudCapabilities(),"115200");
        QCheckBox *enabled=nullptr;addDeviceEnabledCheck(enabled,row,"deviceInternalEnabled"+name,id);
        {const QSignalBlocker blocker(enabled);enabled->setChecked(false);}
        QWidget *buttons=nullptr;QToolButton *action=nullptr;addDeviceRemoteButton(row,buttons,action,id);
        action->setProperty("fpgaSensorSource",source);
        state_->device_config_.internal_sensor_rows[source]={device,port,baud,rateLabel,rate,enabled,action};
        for(auto *combo:{port,baud,rate})connect(combo,&QComboBox::currentTextChanged,this,[this](const QString&) {
            if(isRemoteSkyMode())markRemoteSkyConfigDirty();else saveRememberedInputState();
            syncFpgaDeviceConfigUi();
        });
    }
    for (const auto &[id, label] : std::initializer_list<std::pair<VaporView::SkyDeviceId, QLabel *>>{
             {VaporView::SkyDeviceId::Epsilon, config.epsilon_lbl}, {VaporView::SkyDeviceId::Ptb, config.ptb_lbl},
             {VaporView::SkyDeviceId::Hc2a, config.hc2a_lbl}, {VaporView::SkyDeviceId::Lidar, config.lidar_lbl},
             {VaporView::SkyDeviceId::Tec103InSitu, config.temperature_lbl},
             {VaporView::SkyDeviceId::Tec103Remote, config.tec_remote_lbl},
             {VaporView::SkyDeviceId::Ai8TemperatureController, config.ai8_temperature_lbl},
             {VaporView::SkyDeviceId::WaveTcp, config.tcp_wave_lbl},
             {VaporView::SkyDeviceId::Bmp390, qobject_cast<QLabel *>(config.internal_sensor_rows[0x43][0])},
             {VaporView::SkyDeviceId::Sht45, qobject_cast<QLabel *>(config.internal_sensor_rows[0x44][0])}}) {
        auto *capsule = new QFrame(formWidget);
        capsule->setObjectName(QStringLiteral("deviceConfigDeviceCapsule"));
        capsule->setProperty("deviceConfigCapsule", true);
        delete formLayout->replaceWidget(label, capsule);
        auto *layout = new QHBoxLayout(capsule);
        layout->setContentsMargins(8, 2, 8, 2);
        layout->addWidget(label, 0, Qt::AlignCenter);
        config.device_capsules.insert(id, capsule);
    }
    state_->internal_serial_controller_=std::make_unique<VaporView::InternalEnvironmentSerialController>();
    connect(state_->internal_serial_controller_.get(),&VaporView::InternalEnvironmentSerialController::readingUpdated,this,
        [this](const VaporView::FpgaSensor::Reading& reading) {
            if(!isRemoteSkyMode()&&!isFpgaRelayPath()&&!isUiTestMode())updateInternalEnvironment(reading);
        });
    connect(state_->internal_serial_controller_.get(),&VaporView::InternalEnvironmentSerialController::stateChanged,this,
        [this](VaporView::SkyDeviceId,VaporView::DeviceState) {syncFpgaDeviceConfigUi();updateConnectionStatus(anyLocalDeviceConnected());});
    connect(state_->internal_serial_controller_.get(),&VaporView::InternalEnvironmentSerialController::logRecordGenerated,this,
        [this](const VaporView::LogRecord& record){publishGroundLog(record.level,record.category,record.fields.value("event").toString(),record.message,record.fields);});

    formRowLayout->addWidget(formWidget, 0, Qt::AlignTop | Qt::AlignLeft);
    serialLayout->addWidget(formRowWidget, 0, Qt::AlignTop);
    serialLayout->addStretch();

    state_->device_config_.data_telemetry_summary_card = new QFrame(content);
    state_->device_config_.data_telemetry_summary_card->setObjectName(QStringLiteral("epsilonSectionCard"));
    configureTopLevelCard(state_->device_config_.data_telemetry_summary_card);
    state_->device_config_.data_telemetry_summary_card->setMinimumWidth(0);
    state_->device_config_.data_telemetry_summary_card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *summaryLayout = new QVBoxLayout(state_->device_config_.data_telemetry_summary_card);
    summaryLayout->setContentsMargins(1, 0, 1, 1);
    summaryLayout->setSpacing(0);
    auto *summaryTitleBar = new QWidget(state_->device_config_.data_telemetry_summary_card);
    summaryTitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    summaryTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *summaryTitleLayout = new QHBoxLayout(summaryTitleBar);
    summaryTitleLayout->setContentsMargins(8, 2, 8, 2);
    summaryTitleLayout->setSpacing(8);
    QWidget *summaryTitleCluster = nullptr;
    state_->device_config_.data_telemetry_summary_title_lbl = createSectionTitleCluster(summaryTitleBar,
                                                                               QStringLiteral("radio"),
                                                                               kMainPageButtonHeight,
                                                                               &summaryTitleCluster);
    summaryTitleLayout->addWidget(summaryTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    summaryTitleLayout->addWidget(skyTelemetryRow, 0, Qt::AlignVCenter | Qt::AlignLeft);
    summaryTitleLayout->addStretch(1);
    summaryLayout->addWidget(summaryTitleBar);

    auto *summaryBodyWidget = new QWidget(state_->device_config_.data_telemetry_summary_card);
    summaryBodyWidget->setObjectName(QStringLiteral("homeTelemetrySummaryContainer"));
    auto *summaryBodyLayout = new QVBoxLayout(summaryBodyWidget);
    summaryBodyLayout->setContentsMargins(4, 6, 4, 6);
    summaryBodyLayout->setSpacing(4);
    auto *telemetryColumn = new QWidget(summaryBodyWidget);
    telemetryColumn->setObjectName(QStringLiteral("deviceTelemetryLeftColumn"));
    auto *telemetryColumnLayout = new QVBoxLayout(telemetryColumn);
    telemetryColumnLayout->setContentsMargins(0, 0, 0, 0);
    telemetryColumnLayout->setSpacing(2);
    auto *topRow = new QWidget(telemetryColumn);
    topRow->setObjectName(QStringLiteral("deviceTelemetryTopRow"));
    topRow->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *topRowLayout = new QHBoxLayout(topRow);
    topRowLayout->setContentsMargins(0, 0, 0, 0);
    topRowLayout->setSpacing(4);
    auto createDeviceTelemetrySection = [](QBoxLayout *parentLayout, QVBoxLayout *&sectionContentLayout) {
        auto *section = new QFrame(parentLayout->parentWidget());
        section->setObjectName(QStringLiteral("homeTelemetrySectionCard"));
        section->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        section->setToolTip(QString());
        sectionContentLayout = new QVBoxLayout(section);
        sectionContentLayout->setContentsMargins(0, 0, 0, 0);
        sectionContentLayout->setSpacing(0);
        parentLayout->addWidget(section, 0, Qt::AlignLeft | Qt::AlignTop);
    };
    createDeviceTelemetrySection(topRowLayout, state_->device_config_.data_telemetry_rate_summary_layout);
    createDeviceTelemetrySection(topRowLayout, state_->device_config_.data_telemetry_link_summary_layout);
    topRowLayout->addStretch(1);
    telemetryColumnLayout->addWidget(topRow, 0, Qt::AlignLeft | Qt::AlignTop);
    createDeviceTelemetrySection(telemetryColumnLayout, state_->device_config_.data_telemetry_device_summary_layout);
    summaryBodyLayout->addWidget(telemetryColumn);
    summaryLayout->addWidget(summaryBodyWidget);

    auto *remoteConfigCard = createCard(content);
    remoteConfigCard->setObjectName(QStringLiteral("deviceRemoteSkyConfigCard"));
    remoteConfigCard->setProperty("remoteSkyConfigCard", true);
    remoteConfigCard->setVisible(false);
    state_->device_config_.remote_sky_config_card = remoteConfigCard;
    auto *remoteConfigLayout = qobject_cast<QVBoxLayout *>(remoteConfigCard->layout());
    auto *remoteTitleBar = new QWidget(remoteConfigCard);
    remoteTitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    remoteTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *remoteTitleLayout = new QHBoxLayout(remoteTitleBar);
    remoteTitleLayout->setContentsMargins(8, 2, 8, 2);
    remoteTitleLayout->setSpacing(8);
    QWidget *remoteTitleCluster = nullptr;
    state_->device_config_.remote_sky_config_title_lbl = createSectionTitleCluster(remoteTitleBar,
                                                                                    QStringLiteral("server-cog"),
                                                                                    kMainPageButtonHeight,
                                                                                    &remoteTitleCluster);
    remoteTitleLayout->addWidget(remoteTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    remoteTitleLayout->addStretch(1);
    remoteConfigLayout->addWidget(remoteTitleBar);

    auto *remoteBody = new QWidget(remoteConfigCard);
    auto *remoteGrid = new QGridLayout(remoteBody);
    remoteGrid->setContentsMargins(8, 8, 8, 8);
    remoteGrid->setHorizontalSpacing(8);
    remoteGrid->setVerticalSpacing(8);
    remoteGrid->setColumnStretch(0, 1);
    remoteGrid->setColumnStretch(1, 1);
    remoteGrid->setRowStretch(0, 1);
    remoteGrid->setRowStretch(1, 1);

    auto createSubcard = [remoteBody](QLabel *&titleLabel,
                                      const QString& objectName,
                                      const QString& sectionKey,
                                      const QString& title,
                                      QGridLayout *&contentGrid) {
        auto *panel = new QFrame(remoteBody);
        panel->setObjectName(objectName);
        panel->setProperty("epsilonSubcard", true);
        panel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

        auto *panelLayout = new QHBoxLayout(panel);
        panelLayout->setContentsMargins(2, 2, 2, 2);
        panelLayout->setSpacing(2);

        titleLabel = new QLabel(panel);
        titleLabel->setObjectName(QStringLiteral("epsilonSectionLabel"));
        titleLabel->setProperty("deviceConfigSubsection", sectionKey);
        titleLabel->setText(epsilonSideTitleText(title));
        titleLabel->setAlignment(Qt::AlignCenter);
        titleLabel->setWordWrap(false);
        titleLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        updateEpsilonSideTitleWidth(titleLabel);
        panelLayout->addWidget(titleLabel, 0);

        auto *content = new QWidget(panel);
        content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        contentGrid = new QGridLayout(content);
        contentGrid->setContentsMargins(6, 6, 6, 6);
        contentGrid->setHorizontalSpacing(16);
        contentGrid->setVerticalSpacing(4);
        panelLayout->addWidget(content, 1);
        return panel;
    };

    QGridLayout *servicesGrid = nullptr;
    auto *servicesPanel = createSubcard(state_->device_config_.remote_sky_services_title_lbl,
                                        QStringLiteral("deviceRemoteSkyServicesSubcard"),
                                        QStringLiteral("services"),
                                        QStringLiteral("天空端服务"),
                                        servicesGrid);
    remoteGrid->addWidget(servicesPanel, 0, 0);
    servicesGrid->setColumnMinimumWidth(0, 62);
    servicesGrid->setColumnMinimumWidth(1, 92);
    servicesGrid->setColumnMinimumWidth(2, 62);
    servicesGrid->setColumnMinimumWidth(3, 92);

    QGridLayout *syncGrid = nullptr;
    auto *syncPanel = createSubcard(state_->device_config_.remote_sky_sync_title_lbl,
                                    QStringLiteral("deviceRemoteSkySyncSubcard"),
                                    QStringLiteral("sync"),
                                    QStringLiteral("配置同步"),
                                    syncGrid);
    remoteGrid->addWidget(syncPanel, 1, 0);

    QGridLayout *advancedGrid = nullptr;
    auto *advancedPanel = createSubcard(state_->device_config_.remote_sky_advanced_title_lbl,
                                        QStringLiteral("deviceRemoteSkyAdvancedSubcard"),
                                        QStringLiteral("advanced"),
                                        QStringLiteral("JSON配置文件"),
                                        advancedGrid);
    remoteGrid->addWidget(advancedPanel, 0, 1, 2, 1);
    // Let the JSON display fill the advanced subcard without an outer inset.
    auto *advancedPanelLayout = qobject_cast<QHBoxLayout *>(advancedPanel->layout());
    advancedPanelLayout->setContentsMargins(0, 0, 0, 0);
    advancedGrid->setContentsMargins(0, 0, 0, 0);

    auto createFieldLabel = [remoteBody](const QString& objectName = QString()) {
        auto *label = new QLabel(remoteBody);
        label->setObjectName(objectName.isEmpty() ? QStringLiteral("fieldLabel") : objectName);
        label->setFixedHeight(kMainPageInputHeight);
        label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        return label;
    };
    auto createRateSpin = [remoteBody]() {
        auto *spin = new QDoubleSpinBox(remoteBody);
        spin->setRange(0.1, 200.0);
        spin->setDecimals(1);
        spin->setFixedHeight(kMainPageInputHeight);
        spin->setFixedWidth(92);
        spin->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        return spin;
    };
    auto addPair = [](QGridLayout *grid,
                      QLabel *label,
                      QWidget *field,
                      int row,
                      int labelColumn,
                      int fieldColumn) {
        grid->addWidget(label, row, labelColumn, Qt::AlignVCenter | Qt::AlignLeft);
        grid->addWidget(field, row, fieldColumn, Qt::AlignVCenter | Qt::AlignLeft);
    };

    state_->device_config_.remote_sky_wave_downsample_lbl = createFieldLabel();
    state_->device_config_.remote_sky_wave_downsample_spin = new QSpinBox(remoteBody);
    state_->device_config_.remote_sky_wave_downsample_spin->setObjectName(QStringLiteral("deviceRemoteSkyWaveDownsampleSpin"));
    state_->device_config_.remote_sky_wave_downsample_spin->setRange(1, 1000);
    state_->device_config_.remote_sky_wave_downsample_spin->setFixedHeight(kMainPageInputHeight);
    state_->device_config_.remote_sky_wave_downsample_spin->setFixedWidth(92);
    addPair(servicesGrid,
            state_->device_config_.remote_sky_wave_downsample_lbl,
            state_->device_config_.remote_sky_wave_downsample_spin,
            0,
            0,
            1);

    state_->device_config_.remote_sky_telemetry_basic_lbl = createFieldLabel();
    state_->device_config_.remote_sky_telemetry_feature_lbl = createFieldLabel();
    state_->device_config_.remote_sky_telemetry_waveform_lbl = createFieldLabel();
    state_->device_config_.remote_sky_telemetry_heartbeat_lbl = createFieldLabel();
    state_->device_config_.remote_sky_telemetry_status_lbl = createFieldLabel();
    state_->device_config_.remote_sky_telemetry_basic_spin = createRateSpin();
    state_->device_config_.remote_sky_telemetry_basic_spin->setObjectName(QStringLiteral("deviceRemoteSkyTelemetryBasicSpin"));
    state_->device_config_.remote_sky_telemetry_feature_spin = createRateSpin();
    state_->device_config_.remote_sky_telemetry_feature_spin->setValue(VaporView::TelemetryRateConfig{}.feature_rate_hz);
    state_->device_config_.remote_sky_telemetry_feature_spin->setObjectName(QStringLiteral("deviceRemoteSkyTelemetryFeatureSpin"));
    state_->device_config_.remote_sky_telemetry_waveform_spin = createRateSpin();
    state_->device_config_.remote_sky_telemetry_waveform_spin->setObjectName(QStringLiteral("deviceRemoteSkyTelemetryWaveformSpin"));
    state_->device_config_.remote_sky_telemetry_heartbeat_spin = createRateSpin();
    state_->device_config_.remote_sky_telemetry_heartbeat_spin->setObjectName(QStringLiteral("deviceRemoteSkyTelemetryHeartbeatSpin"));
    state_->device_config_.remote_sky_telemetry_status_spin = createRateSpin();
    state_->device_config_.remote_sky_telemetry_status_spin->setObjectName(QStringLiteral("deviceRemoteSkyTelemetryStatusSpin"));
    addPair(servicesGrid,
            state_->device_config_.remote_sky_telemetry_basic_lbl,
            state_->device_config_.remote_sky_telemetry_basic_spin,
            0,
            2,
            3);
    addPair(servicesGrid,
            state_->device_config_.remote_sky_telemetry_feature_lbl,
            state_->device_config_.remote_sky_telemetry_feature_spin,
            1,
            0,
            1);
    addPair(servicesGrid,
            state_->device_config_.remote_sky_telemetry_waveform_lbl,
            state_->device_config_.remote_sky_telemetry_waveform_spin,
            1,
            2,
            3);
    addPair(servicesGrid,
            state_->device_config_.remote_sky_telemetry_heartbeat_lbl,
            state_->device_config_.remote_sky_telemetry_heartbeat_spin,
            2,
            0,
            1);
    addPair(servicesGrid,
            state_->device_config_.remote_sky_telemetry_status_lbl,
            state_->device_config_.remote_sky_telemetry_status_spin,
            2,
            2,
            3);

    state_->device_config_.remote_sky_config_status_lbl = createFieldLabel(QStringLiteral("deviceRemoteSkyConfigStatus"));
    auto addPreviewFields = [&](auto& fields, const QString& name, int row) {
        fields.ratioLabel = createFieldLabel();
        fields.rateLabel = createFieldLabel();
        fields.ratio = new QSpinBox(remoteBody);
        fields.ratio->setObjectName(name + QStringLiteral("Ratio"));
        fields.ratio->setRange(0, 1000);
        fields.ratio->setFixedSize(92, kMainPageInputHeight);
        fields.rate = createRateSpin();
        fields.rate->setObjectName(name + QStringLiteral("Rate"));
        fields.rate->setRange(0.0, 20.0);
        fields.rate->setSingleStep(0.1);
        addPair(servicesGrid, fields.ratioLabel, fields.ratio, row, 0, 1);
        addPair(servicesGrid, fields.rateLabel, fields.rate, row, 2, 3);
    };
    addPreviewFields(state_->device_config_.adcPreview, QStringLiteral("deviceRemoteSkyAdcPreview"), 3);
    addPreviewFields(state_->device_config_.dliaPreview, QStringLiteral("deviceRemoteSkyDliaPreview"), 4);
    state_->device_config_.remote_sky_config_status_lbl->setWordWrap(true);
    state_->device_config_.remote_sky_config_status_lbl->setMinimumHeight(kMainPageInputHeight);
    state_->device_config_.remote_sky_config_status_lbl->setSizePolicy(QSizePolicy::Expanding,
                                                                        QSizePolicy::Minimum);
    syncGrid->setColumnStretch(0, 1);
    syncGrid->addWidget(state_->device_config_.remote_sky_config_status_lbl, 0, 0);

    auto *remoteActionRow = new QWidget(remoteBody);
    auto *remoteActionLayout = new QHBoxLayout(remoteActionRow);
    remoteActionLayout->setContentsMargins(0, 0, 0, 0);
    remoteActionLayout->setSpacing(8);
    state_->device_config_.remote_sky_read_btn = new QPushButton(remoteActionRow);
    state_->device_config_.remote_sky_read_btn->setObjectName(QStringLiteral("deviceRemoteSkyReadButton"));
    state_->device_config_.remote_sky_apply_btn = new QPushButton(remoteActionRow);
    state_->device_config_.remote_sky_apply_btn->setObjectName(QStringLiteral("deviceRemoteSkyApplyButton"));
    state_->device_config_.remote_sky_save_btn = new QPushButton(remoteActionRow);
    state_->device_config_.remote_sky_save_btn->setObjectName(QStringLiteral("deviceRemoteSkySaveButton"));
    for (QPushButton *button : {state_->device_config_.remote_sky_read_btn,
                                state_->device_config_.remote_sky_apply_btn,
                                state_->device_config_.remote_sky_save_btn})
    {
        button->setFixedHeight(kMainPageButtonHeight);
        button->setFocusPolicy(Qt::TabFocus);
        remoteActionLayout->addWidget(button);
    }
    remoteActionLayout->addStretch(1);
    syncGrid->addWidget(remoteActionRow, 1, 0);
    connect(state_->device_config_.remote_sky_read_btn, &QPushButton::clicked, this, &MainWindow::onRemoteSkyConfigReadClicked);
    connect(state_->device_config_.remote_sky_apply_btn, &QPushButton::clicked, this, &MainWindow::onRemoteSkyConfigApplyClicked);
    connect(state_->device_config_.remote_sky_save_btn, &QPushButton::clicked, this, &MainWindow::onRemoteSkyConfigSaveClicked);

    advancedGrid->setColumnStretch(0, 1);

    state_->device_config_.remote_sky_raw_json_edit =
        new VaporView::Ground::Widgets::JsonConfigEditor(remoteBody);
    state_->device_config_.remote_sky_raw_json_edit->setObjectName(QStringLiteral("deviceRemoteSkyRawJsonEdit"));
    state_->device_config_.remote_sky_raw_json_edit->setLineWrapMode(QPlainTextEdit::NoWrap);
    state_->device_config_.remote_sky_raw_json_edit->setMinimumHeight(220);
    state_->device_config_.remote_sky_raw_json_edit->setVisible(true);
    advancedGrid->addWidget(state_->device_config_.remote_sky_raw_json_edit, 0, 0);
    advancedGrid->setRowStretch(0, 1);
    advancedGrid->activate();
    // Keep the stylesheet's 1px top and bottom borders in the reserved height.
    advancedPanel->setMinimumHeight(advancedPanel->layout()->sizeHint().height() + 2);
    refreshRemoteSkyConfigRawFromVisual();
    remoteConfigLayout->addWidget(remoteBody);

    const auto markRemoteDirty = [this]() { markRemoteSkyConfigDirty(); };
    for (QSpinBox *spin : {state_->device_config_.remote_sky_wave_downsample_spin,
                           state_->device_config_.adcPreview.ratio, state_->device_config_.dliaPreview.ratio})
    {
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, markRemoteDirty);
    }
    for (QDoubleSpinBox *spin : {state_->device_config_.adcPreview.rate, state_->device_config_.dliaPreview.rate,
                                 state_->device_config_.remote_sky_telemetry_basic_spin,
                                 state_->device_config_.remote_sky_telemetry_feature_spin,
                                 state_->device_config_.remote_sky_telemetry_waveform_spin,
                                 state_->device_config_.remote_sky_telemetry_heartbeat_spin,
                                 state_->device_config_.remote_sky_telemetry_status_spin})
    {
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, markRemoteDirty);
    }
    for (QComboBox *combo : {state_->device_config_.ai8_temperature_port_combo,
                             state_->device_config_.ai8_temperature_baud_combo,
                             state_->device_config_.ai8_temperature_rate_combo})
    {
        connect(combo, &QComboBox::currentTextChanged, this, [this]() {
            if (isRemoteSkyMode())
            {
                markRemoteSkyConfigDirty();
            }
        });
    }
    connect(state_->device_config_.remote_sky_raw_json_edit, &QPlainTextEdit::textChanged, this, [this]() {
        if (state_->remote_sky_config_raw_mode_)
        {
            markRemoteSkyConfigDirty(false);
        }
    });

    auto *summaryColumns = new QWidget(content);
    summaryColumns->setObjectName(QStringLiteral("deviceTelemetryResponsiveColumns"));
    auto *summaryColumnsLayout = new QBoxLayout(QBoxLayout::LeftToRight, summaryColumns);
    summaryColumnsLayout->setContentsMargins(0, 0, 0, 0);
    summaryColumnsLayout->setSpacing(kTopLevelCardGap);
    state_->device_config_.h300Panel = new H300ConfigPanel(summaryColumns);
    summaryColumnsLayout->addWidget(state_->device_config_.data_telemetry_summary_card, 1);
    summaryColumnsLayout->addWidget(state_->device_config_.h300Panel);
    contentLayout->addWidget(summaryColumns);

    auto *motionCard = new QFrame(content);
    state_->device_config_.motion_card = motionCard;
    motionCard->setObjectName(QStringLiteral("deviceMotionCard"));
    configureTopLevelCard(motionCard);
    auto *motionLayout = new QVBoxLayout(motionCard);
    motionLayout->setContentsMargins(1, 0, 1, 1);
    motionLayout->setSpacing(0);
    auto *motionTitleBar = new QWidget(motionCard);
    motionTitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    motionTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *motionTitleLayout = new QHBoxLayout(motionTitleBar);
    motionTitleLayout->setContentsMargins(8, 2, 8, 2);
    QWidget *motionTitleCluster = nullptr;
    state_->device_config_.motion_title_lbl = createSectionTitleCluster(
        motionTitleBar, QStringLiteral("cog"), kMainPageButtonHeight, &motionTitleCluster);
    motionTitleLayout->addWidget(motionTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    motionTitleLayout->addStretch();
    motionLayout->addWidget(motionTitleBar);
    auto *stack = new QStackedWidget(motionCard);
    auto *track = new QFrame(motionTitleBar);
    track->setObjectName(QStringLiteral("deviceMotorTabs"));
    auto *segments = new QHBoxLayout(track);
    segments->setSizeConstraint(QLayout::SetFixedSize);
    motionTitleLayout->addWidget(track);
    auto *tabs = new QButtonGroup(track);
    auto addTab = [&](const QString &name, int index) {
        auto *tab = new VaporView::Ground::Widgets::NavigationButton(track);
        tab->setObjectName(name);
        tab->setFocusPolicy(Qt::TabFocus);
        tab->setCheckable(true);
        tabs->addButton(tab, index);
        segments->addWidget(tab);
        return tab;
    };
    state_->device_config_.attenuator_tab = addTab(QStringLiteral("deviceAttenuatorTab"), 0);
    state_->device_config_.stepper_tab = addTab(QStringLiteral("deviceStepperTab"), 1);
    new VaporView::Ground::Widgets::NavigationThumb(track);
    state_->device_config_.attenuator_tab->setChecked(true);
    connect(tabs, &QButtonGroup::idClicked, stack, &QStackedWidget::setCurrentIndex);
    stack->setContentsMargins(5, 5, 5, 5);
    stack->addWidget(state_->motion_page_);
    auto *stepperPage = new QWidget(stack);
    stack->addWidget(stepperPage);
    // Only the visible motor contributes to the width of the two-card layout.
    stepperPage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    connect(stack, &QStackedWidget::currentChanged, stack, [stack](int current) {
        for (int i = 0; i < stack->count(); ++i) {
            auto *page = stack->widget(i);
            auto policy = page->sizePolicy();
            policy.setHorizontalPolicy(i == current ? QSizePolicy::Expanding : QSizePolicy::Ignored);
            page->setSizePolicy(policy);
        }
    });
    auto *motionSubcards = new QVBoxLayout(stepperPage);
    state_->device_config_.motion_subcards_layout = motionSubcards;
    motionSubcards->setContentsMargins(0, 0, 0, 0);
    motionSubcards->setSpacing(8);
    motionLayout->addWidget(stack);
    motionLayout->addStretch();

    auto *deviceCardsLayout = new QGridLayout;
    deviceCardsLayout->setContentsMargins(0, 0, 0, 0);
    deviceCardsLayout->setVerticalSpacing(contentLayout->spacing());
    deviceCardsLayout->setHorizontalSpacing(6);
    deviceCardsLayout->addWidget(serialCard, 0, 0);
    deviceCardsLayout->addWidget(motionCard, 1, 0);
    contentLayout->addLayout(deviceCardsLayout);
    contentLayout->addWidget(remoteConfigCard, 0);
    contentLayout->addStretch(1);

    scrollArea->setWidget(content);
    installScrollAreaBottomFade(scrollArea);
    installScrollAreaRightInsetSynchronizer(
        scrollArea,
        contentLayout,
        [this]() { return topLevelCardShadowSafeRightInset(state_->font_scale_percent_); });
    pageLayout->addWidget(scrollArea, 1);
    auto *cards = new DeviceCardsLayoutController(scrollArea, deviceCardsLayout, serialCard, motionCard,
                                                   summaryBodyWidget, [this] { reflowDeviceTelemetryData(); });
    connect(state_->main_page_stack_, &QStackedWidget::currentChanged, cards,
            [cards, scrollArea, formWidget, stack] {
        if (!scrollArea->isVisible()) return;
        // Target selection changes row visibility after show. Propagate the new
        // child hints before the grid measures the shared serial/motor row.
        for (auto *child : {formWidget, stack->currentWidget()}) {
            if (auto *layout = child->layout()) layout->invalidate();
            child->updateGeometry();
            VaporView::activateLayoutChain(child);
        }
        cards->refresh();
        QEvent request(QEvent::LayoutRequest);
        QCoreApplication::sendEvent(scrollArea, &request);
    });
    state_->main_page_stack_->addWidget(state_->device_config_.page);

    connect(state_->device_config_.ai8_temperature_port_combo,
            &QComboBox::currentTextChanged,
            this,
            [this](const QString&) {
                if (!state_->device_config_.ai8_temperature_port_combo ||
                    isRemoteSkyMode() ||
                    state_->device_config_.ai8_temperature_port_combo->property(
                        kLocalSerialPortManualEntryProperty).toBool())
                {
                    return;
                }
                refreshAi8TemperatureTitlePortOptions(
                    getAvailablePorts(),
                    localSerialPortComboValue(state_->device_config_.ai8_temperature_port_combo));
            });

    updateDeviceConfigTexts();
    updateDeviceConfigState();
}

void MainWindow::updateSidebarNavIcons()
{
    const bool dark = state_->dark_theme_enabled_;
    const QColor normalColor = appThemeColor(AppThemeColor::Primary, dark);
    const QColor activeColor = QColor(255, 255, 255);
    for (QPushButton *button : {state_->home_nav_btn_, state_->waveform_nav_btn_, state_->temperature_nav_btn_, state_->rtk_config_nav_btn_, state_->device_config_nav_btn_, state_->fpga_nav_btn_, state_->water_calibration_nav_btn_})
    {
        if (!button)
        {
            continue;
        }
        QString iconName = button->property(kSidebarIconNameProperty).toString();
        if (iconName.isEmpty())
        {
            button->setIcon(QIcon());
            continue;
        }
        const QColor iconColor = button->isChecked() ? activeColor : normalColor;
        if (button == state_->rtk_config_nav_btn_ && state_->rtk_service_running_)
        {
            iconName = QStringLiteral("radar");
        }
        button->setIcon(createLucideIcon(iconName, iconColor));
    }
}

void MainWindow::updateLocalDeviceConfigFromUi() const
{
    if (isRemoteSkyMode() || isFpgaRelayPath())
    {
        return;
    }
    auto capture = [this](QComboBox *port,
                          QComboBox *baud,
                          VaporView::Ground::Devices::LocalSerialDeviceSettings& out) {
        if (port) out.port = localSerialPortComboValue(port);
        if (baud)
        {
            const auto baudRate = VaporView::serialBaudRateComboValue(baud);
            if (baudRate)
            {
                out.baudText = QString::number(*baudRate);
            }
        }
    };
    capture(state_->device_config_.epsilon_port_combo, state_->device_config_.epsilon_baud_combo, state_->local_device_config_.epsilon);
    capture(state_->device_config_.ptb_port_combo, state_->device_config_.ptb_baud_combo, state_->local_device_config_.ptb);
    capture(state_->device_config_.hc2a_port_combo, state_->device_config_.hc2a_baud_combo, state_->local_device_config_.hc2a);
    capture(state_->device_config_.lidar_port_combo, state_->device_config_.lidar_baud_combo, state_->local_device_config_.lidar);
    capture(state_->device_config_.temperature_port_combo, state_->device_config_.temperature_baud_combo, state_->local_device_config_.temperatureController);
    capture(state_->device_config_.tec_remote_port_combo, state_->device_config_.tec_remote_baud_combo, state_->local_device_config_.tecRemote);
    capture(state_->device_config_.ai8_temperature_port_combo, state_->device_config_.ai8_temperature_baud_combo, state_->local_device_config_.ai8TemperatureController);
    for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
        const auto &row=it.value();auto &config=it.key()==0x43?state_->local_device_config_.bmp390:state_->local_device_config_.sht45;
        capture(qobject_cast<QComboBox*>(row[1]),qobject_cast<QComboBox*>(row[2]),config);
        const int rate=qobject_cast<QComboBox*>(row[4])->currentText().toInt();
        if(rate>=1&&rate<=20)config.sampleRateHz=rate;
        if (!isFpgaRelayPath()) config.enabled=qobject_cast<QCheckBox*>(row[5])->isChecked();
    }
    auto captureRate = [](QComboBox *combo,
                          QString& text,
                          int& value,
                          bool& skipDeviceRate) {
        if (!combo) return;
        text = combo->currentText().trimmed();
        skipDeviceRate = isRateUnspecified(text);
        value = effectiveRateOrDefault(text, value, 1000);
    };
    captureRate(state_->device_config_.ptb_rate_combo, state_->local_device_config_.ptbRateText, state_->local_device_config_.ptb.sampleRateHz, state_->local_device_config_.ptb.skipDeviceRate);
    captureRate(state_->device_config_.hc2a_rate_combo, state_->local_device_config_.hc2aRateText, state_->local_device_config_.hc2a.sampleRateHz, state_->local_device_config_.hc2a.skipDeviceRate);
    captureRate(state_->device_config_.lidar_rate_combo, state_->local_device_config_.lidarRateText, state_->local_device_config_.lidar.sampleRateHz, state_->local_device_config_.lidar.skipDeviceRate);
    captureRate(state_->device_config_.temperature_rate_combo, state_->local_device_config_.temperatureRateText, state_->local_device_config_.temperatureController.sampleRateHz, state_->local_device_config_.temperatureController.skipDeviceRate);
    captureRate(state_->device_config_.tec_remote_rate_combo, state_->local_device_config_.tecRemoteRateText, state_->local_device_config_.tecRemote.sampleRateHz, state_->local_device_config_.tecRemote.skipDeviceRate);
    captureRate(state_->device_config_.ai8_temperature_rate_combo, state_->local_device_config_.ai8RateText, state_->local_device_config_.ai8TemperatureController.sampleRateHz, state_->local_device_config_.ai8TemperatureController.skipDeviceRate);
    if (!isFpgaRelayPath()) {
        if (state_->device_config_.epsilon_enabled_check) state_->local_device_config_.epsilon.enabled = state_->device_config_.epsilon_enabled_check->isChecked();
        if (state_->device_config_.ptb_enabled_check) state_->local_device_config_.ptb.enabled = state_->device_config_.ptb_enabled_check->isChecked();
        if (state_->device_config_.hc2a_enabled_check) state_->local_device_config_.hc2a.enabled = state_->device_config_.hc2a_enabled_check->isChecked();
        if (state_->device_config_.lidar_enabled_check) state_->local_device_config_.lidar.enabled = state_->device_config_.lidar_enabled_check->isChecked();
        if (state_->device_config_.temperature_enabled_check) state_->local_device_config_.temperatureController.enabled = state_->device_config_.temperature_enabled_check->isChecked();
        if (state_->device_config_.tec_remote_enabled_check) state_->local_device_config_.tecRemote.enabled = state_->device_config_.tec_remote_enabled_check->isChecked();
        if (state_->device_config_.ai8_temperature_enabled_check) state_->local_device_config_.ai8TemperatureController.enabled = state_->device_config_.ai8_temperature_enabled_check->isChecked();
        if (state_->device_config_.tcp_wave_enabled_check) state_->local_device_config_.waveTcpEnabled = state_->device_config_.tcp_wave_enabled_check->isChecked();
    }
    if (!state_->virtual_fpga_port_ && state_->device_config_.sensor_transport_path_combo)
    {
        VaporView::SensorTransportPath path = state_->local_device_config_.sensorTransportPath;
        if (VaporView::parseSensorTransportPath(
                state_->device_config_.sensor_transport_path_combo->currentData().toString(), path))
        {
            state_->local_device_config_.sensorTransportPath = path;
        }
    }
    state_->local_device_config_.pressureSource = QStringLiteral("ptb210");
    state_->local_device_config_.humiditySource = QStringLiteral("hc2a");
    state_->local_device_config_.pressureProtocol = state_->local_device_config_.pressureSource == QStringLiteral("bmp390") ? VaporView::PressureSensorProtocol::Bmp390Serial : VaporView::PressureSensorProtocol::Ptb210;
    state_->local_device_config_.humidityProtocol = state_->local_device_config_.humiditySource == QStringLiteral("sht45") ? VaporView::HumiditySensorProtocol::Sht45Serial : VaporView::HumiditySensorProtocol::Hc2aRoAscii;
    state_->local_device_config_.pressureBySource[state_->local_device_config_.pressureSource] =
        state_->local_device_config_.ptb;
    state_->local_device_config_.humidityBySource[state_->local_device_config_.humiditySource] =
        state_->local_device_config_.hc2a;
    state_->epsilon_sample_rate_ = std::clamp(state_->local_device_config_.epsilon.sampleRateHz, 20, 200);
    state_->ptb_sample_rate_ = state_->local_device_config_.ptb.sampleRateHz;
    state_->hc2a_sample_rate_ = state_->local_device_config_.hc2a.sampleRateHz;
    state_->lidar_sample_rate_ = state_->local_device_config_.lidar.sampleRateHz;
    state_->temperature_sample_rate_ = state_->local_device_config_.temperatureController.sampleRateHz;
}

void MainWindow::refreshDeviceConfigUiFromLocalModel()
{
    const auto& c = state_->local_device_config_;
    for (const auto& entry : {qMakePair(state_->device_config_.ptb_source_combo, c.pressureSource),
                             qMakePair(state_->device_config_.hc2a_source_combo, c.humiditySource)}) {
        if (!entry.first) continue;
        const QSignalBlocker blocker(entry.first);
        entry.first->setCurrentIndex(entry.first->findData(entry.second));
        entry.first->setProperty(kSensorBaudSourceProperty, entry.second);
    }
    if (state_->device_config_.sensor_transport_path_combo)
    {
        const QSignalBlocker blocker(state_->device_config_.sensor_transport_path_combo);
        const int index = state_->device_config_.sensor_transport_path_combo->findData(
            VaporView::sensorTransportPathToString(c.sensorTransportPath));
        state_->device_config_.sensor_transport_path_combo->setCurrentIndex(index >= 0 ? index : 0);
    }
    auto apply = [this](QComboBox *port,
                        QComboBox *baud,
                        const VaporView::Ground::Devices::LocalSerialDeviceSettings& value,
                        const VaporView::BaudRateCapabilities *capabilities = nullptr) {
        if (port)
        {
            const QSignalBlocker blocker(port);
            setLocalSerialPortComboText(port, value.port);
        }
        if (baud)
        {
            const QSignalBlocker blocker(baud);
            if (capabilities)
            {
                VaporView::configureSerialBaudRateCombo(baud, *capabilities, value.baudText);
            }
            else
            {
                applyComboText(baud, value.baudText);
            }
        }
    };
    apply(state_->device_config_.epsilon_port_combo, state_->device_config_.epsilon_baud_combo, c.epsilon);
    const auto& pressureCapabilities = VaporView::pressureSensorBaudCapabilities(c.pressureSource);
    const auto& humidityCapabilities = VaporView::humiditySensorBaudCapabilities(c.humiditySource);
    apply(state_->device_config_.ptb_port_combo, state_->device_config_.ptb_baud_combo, c.ptb,
          &pressureCapabilities);
    apply(state_->device_config_.hc2a_port_combo, state_->device_config_.hc2a_baud_combo, c.hc2a,
          &humidityCapabilities);
    apply(state_->device_config_.lidar_port_combo, state_->device_config_.lidar_baud_combo, c.lidar);
    apply(state_->device_config_.temperature_port_combo, state_->device_config_.temperature_baud_combo, c.temperatureController);
    apply(state_->device_config_.tec_remote_port_combo, state_->device_config_.tec_remote_baud_combo, c.tecRemote);
    apply(state_->device_config_.ai8_temperature_port_combo, state_->device_config_.ai8_temperature_baud_combo, c.ai8TemperatureController);
    auto setText = [](QComboBox *combo, const QString& text) {
        if (combo && !text.isEmpty())
        {
            const QSignalBlocker blocker(combo);
            applyComboText(combo, text);
        }
    };
    setText(state_->device_config_.ptb_rate_combo, c.ptbRateText);
    setText(state_->device_config_.hc2a_rate_combo, c.hc2aRateText);
    setText(state_->device_config_.lidar_rate_combo, c.lidarRateText);
    setText(state_->device_config_.temperature_rate_combo, c.temperatureRateText);
    setText(state_->device_config_.tec_remote_rate_combo, c.tecRemoteRateText);
    setText(state_->device_config_.ai8_temperature_rate_combo, c.ai8RateText);
    auto setChecked = [](QCheckBox *check, bool checked) {
        if (check)
        {
            const QSignalBlocker blocker(check);
            check->setChecked(checked);
        }
    };
    setChecked(state_->device_config_.epsilon_enabled_check, c.epsilon.enabled);
    setChecked(state_->device_config_.ptb_enabled_check, c.ptb.enabled);
    setChecked(state_->device_config_.hc2a_enabled_check, c.hc2a.enabled);
    setChecked(state_->device_config_.lidar_enabled_check, c.lidar.enabled);
    setChecked(state_->device_config_.temperature_enabled_check, c.temperatureController.enabled);
    setChecked(state_->device_config_.tec_remote_enabled_check, c.tecRemote.enabled);
    setChecked(state_->device_config_.ai8_temperature_enabled_check, c.ai8TemperatureController.enabled);
    setChecked(state_->device_config_.tcp_wave_enabled_check, c.waveTcpEnabled);
    for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
        const auto &row=it.value();const auto &config=it.key()==0x43?c.bmp390:c.sht45;
        apply(qobject_cast<QComboBox*>(row[1]),qobject_cast<QComboBox*>(row[2]),config);
        setText(qobject_cast<QComboBox*>(row[4]),QString::number(config.sampleRateHz));
        setChecked(qobject_cast<QCheckBox*>(row[5]),config.enabled);
    }
}

void MainWindow::updateRemoteSkyLinkConfigFromUi() const
{
    auto& config = state_->remote_sky_link_config_;
    if (QComboBox *transport = state_->device_config_.sky_telemetry_transport_combo)
    {
        VaporView::TelemetryTransportType parsedTransport = config.transport;
        if (VaporView::parseTelemetryTransport(transport->currentData().toString(),
                                                parsedTransport))
        {
            config.transport = parsedTransport;
        }
    }
    if (QComboBox *port = state_->device_config_.sky_telemetry_port_combo;
        port && !port->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        config.serialPort = localSerialPortComboValue(port);
    }
    if (QComboBox *baud = state_->device_config_.sky_telemetry_baud_combo)
    {
        const auto value = VaporView::serialBaudRateComboValue(baud);
        if (value)
        {
            config.serialBaudRate = *value;
        }
    }
    if (QComboBox *host = state_->device_config_.sky_telemetry_tcp_host_combo)
    {
        config.tcpHost = host->currentText().trimmed();
    }
    if (QSpinBox *port = state_->device_config_.sky_telemetry_tcp_port_spin)
    {
        config.tcpPort = port->value();
    }
}

void MainWindow::refreshDeviceConfigUiFromRemoteSkyLinkModel()
{
    const auto& config = state_->remote_sky_link_config_;
    if (QComboBox *transport = state_->device_config_.sky_telemetry_transport_combo)
    {
        const QSignalBlocker blocker(transport);
        const int index = transport->findData(VaporView::telemetryTransportName(config.transport));
        transport->setCurrentIndex(index >= 0 ? index : 0);
    }
    if (QComboBox *port = state_->device_config_.sky_telemetry_port_combo)
    {
        const QSignalBlocker blocker(port);
        setLocalSerialPortComboText(port, config.serialPort);
    }
    if (QComboBox *baud = state_->device_config_.sky_telemetry_baud_combo)
    {
        const QSignalBlocker blocker(baud);
        applyComboText(baud, QString::number(config.serialBaudRate));
    }
    if (QComboBox *host = state_->device_config_.sky_telemetry_tcp_host_combo)
    {
        const QSignalBlocker blocker(host);
        host->setCurrentText(config.tcpHost);
    }
    if (QSpinBox *port = state_->device_config_.sky_telemetry_tcp_port_spin)
    {
        const QSignalBlocker blocker(port);
        port->setValue(config.tcpPort);
    }
}

void MainWindow::syncDeviceConfigTcpWaveEndpointFromPanel()
{
    if (!state_->tcp_wave_panel_ ||
        !state_->device_config_.tcp_wave_host_edit ||
        !state_->device_config_.tcp_wave_port_spin)
    {
        return;
    }

    const QSignalBlocker hostBlocker(state_->device_config_.tcp_wave_host_edit);
    const QSignalBlocker portBlocker(state_->device_config_.tcp_wave_port_spin);
    state_->device_config_.tcp_wave_host_edit->setText(state_->tcp_wave_panel_->host());
    state_->device_config_.tcp_wave_port_spin->setValue(state_->tcp_wave_panel_->port());
}

void MainWindow::applyDeviceConfigTcpWaveEndpoint()
{
    if (!state_->device_config_.tcp_wave_host_edit ||
        !state_->device_config_.tcp_wave_port_spin ||
        !state_->tcp_wave_panel_)
    {
        return;
    }

    const QString configuredHost = state_->device_config_.tcp_wave_host_edit->text().trimmed();
    const QString host = configuredHost.isEmpty()
        ? QStringLiteral("127.0.0.1")
        : configuredHost;
    const int port = state_->device_config_.tcp_wave_port_spin->value();
    if (!isRemoteSkyMode())
    {
        state_->tcp_wave_panel_->setConnectionEndpoint(host, port, !isUiTestMode());
        return;
    }

    if (!state_->remote_config_session_.loaded)
    {
        syncDeviceConfigTcpWaveEndpointFromPanel();
        return;
    }

    const bool wasUpdating = state_->remote_sky_config_updating_ui_;
    state_->remote_sky_config_updating_ui_ = true;
    if (state_->device_config_.tcp_wave_host_edit)
    {
        const QSignalBlocker blocker(state_->device_config_.tcp_wave_host_edit);
        state_->device_config_.tcp_wave_host_edit->setText(host);
    }
    if (state_->device_config_.tcp_wave_port_spin)
    {
        const QSignalBlocker blocker(state_->device_config_.tcp_wave_port_spin);
        state_->device_config_.tcp_wave_port_spin->setValue(port);
    }
    state_->tcp_wave_panel_->setConnectionEndpoint(host, port);
    state_->remote_sky_config_updating_ui_ = wasUpdating;
    markRemoteSkyConfigDirty();
}

VaporView::SensorTransportPath MainWindow::currentSensorTransportPath() const
{
    if (state_->virtual_fpga_port_) return VaporView::SensorTransportPath::FpgaRelay;
    if (!isRemoteSkyMode())
    {
        return state_->local_device_config_.sensorTransportPath;
    }
    const auto& config = state_->remote_config_session_;
    const auto *remote = state_->remote_sky_controller_.get();
    const bool hasCurrentConfig = isUiTestMode() || (remote && remote->isOpen() &&
        config.loadedGeneration == remote->linkGeneration());
    // Use the ground-side default until Sky can report the active transport.
    if (!state_->developer_options_action_->isChecked() && (!config.loaded || !hasCurrentConfig))
    {
        return VaporView::SensorTransportPath::FpgaRelay;
    }
    return config.applying ? config.baseline.sensor_transport_path : config.desired.sensor_transport_path;
}

bool MainWindow::isFpgaRelayPath() const
{
    return currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay;
}

void MainWindow::onSensorTransportPathChanged(int index)
{
    if (state_->virtual_fpga_port_) return;
    if (!state_->device_config_.sensor_transport_path_combo ||
        state_->remote_sky_config_updating_ui_)
    {
        return;
    }
    VaporView::SensorTransportPath path = currentSensorTransportPath();
    if (!VaporView::parseSensorTransportPath(
            state_->device_config_.sensor_transport_path_combo->itemData(index).toString(),
            path))
    {
        return;
    }
    if (path == currentSensorTransportPath())
    {
        updateDeviceConfigState();
        return;
    }

    const bool active = state_->is_connected_ || state_->connection_attempt_in_progress_ ||
        anyCollectorRunning() || state_->fpga_connected_ || state_->fpga_busy_ ||
        state_->fpga_replaying_ || (isRemoteSkyMode() && state_->remote_sky_controller_ &&
                                    state_->remote_sky_controller_->isOpen());
    if (!isRemoteSkyMode()) updateLocalDeviceConfigFromUi();
    // The radio TCP connection carries the configuration change to SkyCore.
    // Only local collectors/USB need to be disconnected here.
    if (active && !isUiTestMode() && !isRemoteSkyMode())
    {
        onDisconnectClicked();
    }

    const bool remoteLinkOpen = state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen();
    const bool applyRemote = isRemoteSkyMode() &&
        (isUiTestMode() || (remoteLinkOpen && state_->remote_config_session_.loaded));
    if (isRemoteSkyMode())
    {
        if (applyRemote && currentSensorTransportPath() == VaporView::SensorTransportPath::DirectDevices)
            state_->remote_config_session_.desired = remoteSkyConfigFromDeviceConfigUi();
        state_->remote_config_session_.desired.sensor_transport_path = path;
        if (path == VaporView::SensorTransportPath::FpgaRelay) state_->remote_config_session_.desired.fpga.enabled = true;
        setRemoteSkyConfigUi(state_->remote_config_session_.desired);
        if (applyRemote)
        {
            markRemoteSkyConfigDirty();
            onRemoteSkyConfigApplyClicked();
        }
    }
    else
    {
        state_->local_device_config_.sensorTransportPath = path;
        refreshDeviceConfigUiFromLocalModel();
        saveRememberedInputState();
    }
    updateDeviceConfigTexts();
    updateDeviceConfigState();
    syncRtkConfigPageState();
    if (state_->fpga_page_)
    {
        state_->fpga_page_->setSensorTransportPath(currentSensorTransportPath());
    }
    publishGroundLog(VaporView::LogLevel::Info,
                     QStringLiteral("device.configuration"),
                     QStringLiteral("sensor_transport_path_changed"),
                     applyRemote
                         ? QStringLiteral("已请求切换传感器路径，等待天空端确认。")
                         : isRemoteSkyMode() ? QStringLiteral("本地预览已切换为 %1。").arg(VaporView::sensorTransportPathToString(path))
                         : path == VaporView::SensorTransportPath::FpgaRelay
                             ? QStringLiteral("传感器路径已切换为 FPGA 中转。")
                             : QStringLiteral("传感器路径已切换为设备直连。"),
                     {{QStringLiteral("sensor_transport_path"),
                       VaporView::sensorTransportPathToString(path)},
                      {QStringLiteral("host_mode"), isRemoteSkyMode()
                           ? QStringLiteral("remote_sky")
                           : QStringLiteral("local_vaporview")}});
}

void MainWindow::updateDeviceConfigTexts()
{
    auto &config = state_->device_config_;
    if (config.restore_defaults_btn) {
        config.restore_defaults_btn->setText(state_->is_english_ ? QStringLiteral("Restore Defaults") : QStringLiteral("恢复默认"));
        config.restore_defaults_hint_lbl->setText(state_->is_english_ ? QStringLiteral("Disconnect all sensor devices to restore defaults") : QStringLiteral("恢复默认需要断开所有传感器设备"));
        fitButtonFixedWidth(config.restore_defaults_btn, kDeviceConfigAutoDetectButtonMinWidth, kDeviceConfigTopButtonPadding);
    }
    if (state_->sensor_transport_switch_)
    {
        state_->sensor_transport_switch_->setSegmentTexts(
            state_->is_english_ ? QStringLiteral("Direct") : QStringLiteral("直连"), QStringLiteral("FPGA"));
        state_->sensor_transport_switch_->setStateDescription(
            state_->is_english_ ? QStringLiteral("Sensor path") : QStringLiteral("传感器路径"),
            state_->is_english_ ? QStringLiteral(": ") : QStringLiteral("："));
    }
    if (!state_->device_config_.page)
    {
        return;
    }

    refreshLocalSerialPortManualOptionTexts();
    refreshRemoteSkySerialPortManualOptionTexts();
    const bool remote = isRemoteSkyMode();
    if (state_->device_config_.serial_title_lbl)
    {
        state_->device_config_.serial_title_lbl->setText(
            state_->is_english_ ? "Device Configuration" : "设备配置");
    }
    if (state_->device_config_.sensor_transport_path_lbl)
    {
        state_->device_config_.sensor_transport_path_lbl->setText(
            state_->is_english_ ? QStringLiteral("Sensor path:") : QStringLiteral("传感器路径："));
    }
    if (state_->device_config_.sensor_transport_path_combo)
    {
        const QSignalBlocker blocker(state_->device_config_.sensor_transport_path_combo);
        state_->device_config_.sensor_transport_path_combo->setItemText(
            0, state_->is_english_ ? QStringLiteral("Direct devices") : QStringLiteral("传感器直连"));
        state_->device_config_.sensor_transport_path_combo->setItemText(
            1, state_->is_english_ ? QStringLiteral("FPGA relay") : QStringLiteral("FPGA 中转"));
        const int index = state_->device_config_.sensor_transport_path_combo->findData(
            VaporView::sensorTransportPathToString(currentSensorTransportPath()));
        state_->device_config_.sensor_transport_path_combo->setCurrentIndex(index >= 0 ? index : 0);
        state_->device_config_.sensor_transport_path_combo->setToolTip(
            state_->is_english_
                ? QStringLiteral("Direct: VaporView or SkyCore opens each sensor. FPGA relay: sensors connect to FPGA first, then normalized data reaches the selected host.")
                : QStringLiteral("设备直连：VaporView 或 SkyCore 分别打开传感器；FPGA 中转：传感器先接入 FPGA，再由 FPGA 将标准化数据转发到当前数据源。"));
    }
    if (state_->device_config_.sky_telemetry_transport_lbl) state_->device_config_.sky_telemetry_transport_lbl->setText(state_->is_english_ ? "Sky Link:" : "天地链路:");
    updateSkyTelemetryTransportComboTexts(state_->device_config_.sky_telemetry_transport_combo, state_->is_english_);
    if (state_->device_config_.sky_telemetry_tcp_host_lbl) state_->device_config_.sky_telemetry_tcp_host_lbl->setText(state_->is_english_ ? "Sky IP:" : "天空端IP:");
    if (state_->device_config_.sky_telemetry_tcp_port_lbl) state_->device_config_.sky_telemetry_tcp_port_lbl->setText(state_->is_english_ ? "Port:" : "端口:");
    if (state_->device_config_.sky_telemetry_port_lbl) state_->device_config_.sky_telemetry_port_lbl->setText(state_->is_english_ ? "Serial:" : "串口:");
    if (state_->device_config_.sky_telemetry_baud_lbl) state_->device_config_.sky_telemetry_baud_lbl->setText(state_->is_english_ ? "Baud:" : "波特率:");
    if (state_->device_config_.device_header_lbl) state_->device_config_.device_header_lbl->setText(state_->is_english_ ? QStringLiteral("Device") : QStringLiteral("设备"));
    if (state_->device_config_.port_header_lbl) state_->device_config_.port_header_lbl->setText(state_->is_english_ ? QStringLiteral("Serial / Host") : QStringLiteral("串口/主机"));
    if (state_->device_config_.baud_header_lbl) state_->device_config_.baud_header_lbl->setText(state_->is_english_ ? QStringLiteral("Baud / Port") : QStringLiteral("波特率/端口"));
    if (state_->device_config_.rate_header_lbl) state_->device_config_.rate_header_lbl->setText(state_->is_english_ ? QStringLiteral("Rate / Poll") : QStringLiteral("频率/轮询"));
    if (state_->device_config_.enabled_header_lbl) state_->device_config_.enabled_header_lbl->setText(state_->is_english_ ? QStringLiteral("Enabled") : QStringLiteral("启用"));
    if (state_->device_config_.source_header_lbl) state_->device_config_.source_header_lbl->setText(state_->is_english_ ? QStringLiteral("Source") : QStringLiteral("来源"));
    if (state_->device_config_.action_header_lbl) state_->device_config_.action_header_lbl->setText(state_->is_english_ ? QStringLiteral("Action") : QStringLiteral("操作"));
    if (state_->device_config_.ptb_lbl)
    {
        state_->device_config_.ptb_lbl->setText(state_->is_english_
            ? QStringLiteral("PTB210\nBarometer")
            : QStringLiteral("PTB210\n气压计"));
    }
    if (state_->device_config_.hc2a_lbl)
    {
        state_->device_config_.hc2a_lbl->setText(state_->is_english_
            ? QStringLiteral("HC2A\nTemp/Humidity")
            : QStringLiteral("HC2A\n温湿度计"));
    }
    if (state_->device_config_.epsilon_lbl) state_->device_config_.epsilon_lbl->setText(state_->is_english_ ? QStringLiteral("EPSILON2-D4G\nIntegrated Navigation") : QStringLiteral("EPSILON2-D4G\n组合导航"));
    if (state_->device_config_.lidar_lbl) state_->device_config_.lidar_lbl->setText(state_->is_english_ ? QStringLiteral("SDFM300\nLiDAR") : QStringLiteral("SDFM300\n激光测距"));
    const QString thermalModel = isFpgaRelayPath() ? QStringLiteral("TEC103")
        : homeDeviceDisplayName(VaporView::SkyDeviceId::Tec103InSitu, state_->is_english_);
    if (state_->device_config_.temperature_lbl) state_->device_config_.temperature_lbl->setText(thermalModel);
    const auto remoteModel = homeDeviceDisplayName(VaporView::SkyDeviceId::Tec103Remote, state_->is_english_);
    if (state_->device_config_.tec_remote_lbl) state_->device_config_.tec_remote_lbl->setText(remoteModel);
    if (state_->device_config_.ai8_temperature_lbl) state_->device_config_.ai8_temperature_lbl->setText(state_->is_english_ ? QStringLiteral("AI-8288D92J0\n6-Channel Thermal") : QStringLiteral("AI-8288D92J0\n六路温控器"));
    if (state_->device_config_.tcp_wave_lbl) state_->device_config_.tcp_wave_lbl->setText(state_->is_english_ ? QStringLiteral("TCP Waveform") : QStringLiteral("TCP 波形"));
    if (state_->device_config_.tcp_wave_host_edit) state_->device_config_.tcp_wave_host_edit->setPlaceholderText(state_->is_english_ ? QStringLiteral("Host address") : QStringLiteral("主机地址"));
    if (state_->device_config_.tcp_wave_transport_hint_lbl) state_->device_config_.tcp_wave_transport_hint_lbl->setText(state_->is_english_ ? QStringLiteral("TCP service") : QStringLiteral("TCP 服务"));
    const QString tcpWaveHint = state_->is_english_
        ? QStringLiteral("TCP waveform host address, port, and enabled state. Changes stay synchronized with the Wave Monitor card.")
        : QStringLiteral("TCP 波形主机地址、端口和启用状态，与波形监控卡片保持同步。");
    for (QLabel *label : {state_->device_config_.tcp_wave_lbl,
                          state_->device_config_.tcp_wave_transport_hint_lbl})
    {
        if (label)
        {
            label->setToolTip(tcpWaveHint);
        }
    }
    if (state_->device_config_.tcp_wave_host_edit) state_->device_config_.tcp_wave_host_edit->setToolTip(tcpWaveHint);
    if (state_->device_config_.tcp_wave_port_spin) state_->device_config_.tcp_wave_port_spin->setToolTip(tcpWaveHint);
    auto updateEnabledCheckPresentation = [this](QCheckBox *check, const QString& deviceName) {
        if (!check)
        {
            return;
        }
        const QString name = deviceName;
        check->setAccessibleName(state_->is_english_
            ? QStringLiteral("Enable %1").arg(name)
            : QStringLiteral("启用%1").arg(name));
        check->setToolTip(isRemoteSkyMode()
            ? (state_->is_english_
                ? QStringLiteral("Include %1 when Remote Sky connects its devices.").arg(name)
                : QStringLiteral("控制天空端连接设备时是否启用%1。").arg(name))
            : (state_->is_english_
                ? QStringLiteral("Skip %1 during local connection while keeping its configured settings.").arg(name)
                : QStringLiteral("本地连接时跳过%1，但保留已配置参数。").arg(name)));
    };
    updateEnabledCheckPresentation(state_->device_config_.epsilon_enabled_check, QStringLiteral("EPSILON"));
    updateEnabledCheckPresentation(state_->device_config_.ptb_enabled_check, state_->is_english_ ? QStringLiteral("Pressure") : QStringLiteral("气压"));
    updateEnabledCheckPresentation(state_->device_config_.hc2a_enabled_check, state_->is_english_ ? QStringLiteral("Humidity") : QStringLiteral("温湿度"));
    updateEnabledCheckPresentation(state_->device_config_.lidar_enabled_check, QStringLiteral("SDFM300"));
    updateEnabledCheckPresentation(state_->device_config_.temperature_enabled_check, thermalModel);
    updateEnabledCheckPresentation(state_->device_config_.tec_remote_enabled_check, remoteModel);
    updateEnabledCheckPresentation(state_->device_config_.ai8_temperature_enabled_check, QStringLiteral("AI-8288"));
    updateEnabledCheckPresentation(state_->device_config_.tcp_wave_enabled_check,
                                   state_->is_english_ ? QStringLiteral("TCP waveform") : QStringLiteral("TCP 波形"));
    if (state_->device_config_.epsilon_rate_lbl) state_->device_config_.epsilon_rate_lbl->setText(QString());
    if (state_->device_config_.epsilon_packet_rates_btn)
    {
        state_->device_config_.epsilon_packet_rates_btn->setText(
            state_->is_english_ ? QStringLiteral("Packet Rates") : QStringLiteral("包频率设置"));
        state_->device_config_.epsilon_packet_rates_btn->setToolTip(
            state_->is_english_
                ? QStringLiteral("Open Combination Navigation > EPSILON packet-rate settings.")
                : QStringLiteral("跳转到组合导航 > EPSILON 的详细包频率设置。"));
        state_->device_config_.epsilon_packet_rates_btn->setAccessibleName(
            state_->device_config_.epsilon_packet_rates_btn->text());
    }
    if (state_->device_config_.ptb_rate_lbl) state_->device_config_.ptb_rate_lbl->setText(state_->is_english_ ? "Rate:" : "频率:");
    if (state_->device_config_.hc2a_rate_lbl) state_->device_config_.hc2a_rate_lbl->setText(state_->is_english_ ? "Rate:" : "频率:");
    if (state_->device_config_.lidar_rate_lbl) state_->device_config_.lidar_rate_lbl->setText(state_->is_english_ ? "Refresh" : "刷新");
    if (state_->device_config_.lidar_rate_combo) state_->device_config_.lidar_rate_combo->setToolTip(state_->is_english_ ? QStringLiteral("SDFM300: host refresh limit only. Device output automatically switches between 1000 and 50 Hz.") : QStringLiteral("SDFM300：仅限制主机刷新率；设备根据回波自动切换 1000 / 50 Hz，不下发频率命令。"));
    if (state_->device_config_.temperature_rate_lbl) state_->device_config_.temperature_rate_lbl->setText(state_->is_english_ ? "Poll:" : "轮询:");
    if (state_->device_config_.tec_remote_rate_lbl) state_->device_config_.tec_remote_rate_lbl->setText(state_->is_english_ ? "Poll:" : "轮询:");
    if (state_->device_config_.ai8_temperature_rate_lbl) state_->device_config_.ai8_temperature_rate_lbl->setText(state_->is_english_ ? "Poll:" : "轮询:");
    if (state_->epsilon_config_panel_)
    {
        state_->epsilon_config_panel_->setEnglish(state_->is_english_);
    }
    if (state_->device_config_.data_telemetry_summary_title_lbl)
    {
        state_->device_config_.data_telemetry_summary_title_lbl->setText(state_->is_english_
            ? "Data Source / Sky Link"
            : "数据源与天地链路");
    }
    if (state_->device_config_.remote_sky_config_title_lbl)
    {
        state_->device_config_.remote_sky_config_title_lbl->setText(state_->is_english_
            ? "Sky Services / Config Sync"
            : "天空端服务与配置同步");
    }
    const auto setRemoteSkySubcardTitle = [this](QLabel *label, const QString& text) {
        if (!label)
        {
            return;
        }
        label->setText(epsilonSideTitleText(text));
        updateEpsilonSideTitleWidth(label);
    };
    setRemoteSkySubcardTitle(state_->device_config_.remote_sky_services_title_lbl,
                             state_->is_english_ ? QStringLiteral("Sky services") : QStringLiteral("天空端服务"));
    setRemoteSkySubcardTitle(state_->device_config_.remote_sky_sync_title_lbl,
                             state_->is_english_ ? QStringLiteral("Config sync") : QStringLiteral("配置同步"));
    setRemoteSkySubcardTitle(state_->device_config_.remote_sky_advanced_title_lbl,
                             state_->is_english_ ? QStringLiteral("JSON config file") : QStringLiteral("JSON配置文件"));
    if (state_->device_config_.remote_sky_wave_downsample_lbl) state_->device_config_.remote_sky_wave_downsample_lbl->setText(state_->is_english_ ? "Preview stride:" : "预览默认步长:");
    const auto labelPreview = [&](auto& fields, const QString& name) {
        if (!fields.ratio) return;
        fields.ratioLabel->setText(name + (state_->is_english_ ? " stride:" : " 降采样:"));
        fields.rateLabel->setText(name + (state_->is_english_ ? " preview Hz:" : " 预览 Hz:"));
        const auto inherit = state_->is_english_ ? QStringLiteral("Inherit") : QStringLiteral("继承通用");
        fields.ratio->setSpecialValueText(inherit);
        fields.rate->setSpecialValueText(inherit);
    };
    labelPreview(state_->device_config_.adcPreview, QStringLiteral("ADC"));
    labelPreview(state_->device_config_.dliaPreview, QStringLiteral("DLIA"));
    if (state_->device_config_.remote_sky_telemetry_basic_lbl) state_->device_config_.remote_sky_telemetry_basic_lbl->setText(state_->is_english_ ? "Basic Hz:" : "基础遥测 Hz:");
    if (state_->device_config_.remote_sky_telemetry_waveform_lbl) state_->device_config_.remote_sky_telemetry_waveform_lbl->setText(state_->is_english_ ? "Default preview Hz:" : "默认预览 Hz:");
    if (state_->device_config_.remote_sky_telemetry_heartbeat_lbl) state_->device_config_.remote_sky_telemetry_heartbeat_lbl->setText(state_->is_english_ ? "Heartbeat Hz:" : "心跳 Hz:");
    if (state_->device_config_.remote_sky_telemetry_status_lbl) state_->device_config_.remote_sky_telemetry_status_lbl->setText(state_->is_english_ ? "Status Hz:" : "遥测状态 Hz:");
    if (state_->device_config_.remote_sky_read_btn) state_->device_config_.remote_sky_read_btn->setText(state_->is_english_ ? "Refresh" : "刷新");
    if (state_->device_config_.remote_sky_apply_btn) state_->device_config_.remote_sky_apply_btn->setText(state_->is_english_ ? "Apply Changes" : "应用更改");
    if (state_->device_config_.remote_sky_save_btn) state_->device_config_.remote_sky_save_btn->setText(state_->is_english_ ? "Save to Sky" : "保存到天空端");
    for (VaporView::SkyDeviceId device : {VaporView::SkyDeviceId::Epsilon,
                                          VaporView::SkyDeviceId::Ptb,
                                          VaporView::SkyDeviceId::Hc2a,
                                          VaporView::SkyDeviceId::Lidar,
                                          VaporView::SkyDeviceId::Tec103InSitu,
                                          VaporView::SkyDeviceId::Tec103Remote,
                                          VaporView::SkyDeviceId::Ai8TemperatureController,
                                          VaporView::SkyDeviceId::WaveTcp})
    {
        updateDeviceConfigRemoteActionButton(device);
    }

    updateDeviceConfigState();
}

void MainWindow::updateDeviceConfigState()
{
    if (!state_->device_config_.page)
    {
        return;
    }

    const bool remote = isRemoteSkyMode();
    const bool tcpTelemetry = isRemoteSkyTcpMode();
    const bool localInputsEnabled = !remote && (isUiTestMode() || !state_->is_connected_) &&
        !state_->connection_attempt_in_progress_ && !state_->port_detection_in_progress_ && !state_->epsilon_reconfigure_in_progress_;
    const bool remoteInputsEnabled = remote && (isUiTestMode() || !state_->is_connected_) && !state_->connection_attempt_in_progress_;
    const bool fpgaRelay = currentSensorTransportPath() == VaporView::SensorTransportPath::FpgaRelay;
    if (state_->device_config_.remote_sky_telemetry_feature_lbl && state_->device_config_.remote_sky_telemetry_feature_spin)
    {
        state_->device_config_.remote_sky_telemetry_feature_lbl->setText(fpgaRelay
            ? (state_->is_english_ ? "DLIA cycle features (total Hz):" : "双路 DLIA 周期特征总 Hz:")
            : (state_->is_english_ ? "TCP waveform features (Hz):" : "TCP 波形特征 Hz:"));
        const QString featureTip = !fpgaRelay
            ? (state_->is_english_ ? QStringLiteral("TCP waveform feature reports per second.") : QStringLiteral("旧 TCP 波形源每秒上报的波形特征条数。"))
            : state_->is_english_
            ? QStringLiteral("Full-cycle features include the normalized second-harmonic peak. Default 10 Hz total, about 5 Hz per channel with both active. Calibration capture streams every cycle.")
            : QStringLiteral("包含完整周期的归一化二次谐波峰值。日常监测默认合计 10 Hz，两路持续采集时轮流发送，每路约 5 Hz。单路采集时可使用全部额度。定标采集期间逐周期上传。");
        state_->device_config_.remote_sky_telemetry_feature_lbl->setToolTip(featureTip);
        state_->device_config_.remote_sky_telemetry_feature_spin->setToolTip(featureTip);
    }
    syncExternalSensorRoute();
    const bool developerOptions = state_->developer_options_action_->isChecked();
    // Direct settings remain stored separately from FPGA configuration.
    const bool sensorInputsEnabled = remote ? remoteInputsEnabled : localInputsEnabled;
    if (state_->device_config_.sensor_transport_path_combo)
    {
        const bool remoteLinkOpen = isUiTestMode() ||
            (state_->remote_sky_controller_ && state_->remote_sky_controller_->isOpen());
        const bool remoteConfigEditable = remote &&
            (!remoteLinkOpen || isUiTestMode() || state_->remote_config_session_.loaded) &&
            !state_->remote_config_session_.reading &&
            !state_->remote_config_session_.applying &&
            !state_->remote_config_session_.saving;
        state_->device_config_.sensor_transport_path_lbl->setVisible(developerOptions && !fpgaRelay);
        state_->device_config_.sensor_transport_path_combo->setVisible(developerOptions && !fpgaRelay);
        state_->device_config_.sensor_transport_path_combo->setEnabled(
            developerOptions && (remote ? remoteConfigEditable : localInputsEnabled));
    }
    if (state_->sensor_transport_switch_)
    {
        state_->sensor_transport_switch_->setSwitchChecked(fpgaRelay,
            state_->sensor_transport_switch_->switchChecked() != fpgaRelay);
    }
    const bool epsilonConfigEnabled = !state_->connection_attempt_in_progress_ &&
        !state_->port_detection_in_progress_ && !state_->epsilon_reconfigure_in_progress_;

    if (state_->device_config_.auto_detect_ports_btn)
    {
        state_->device_config_.auto_detect_ports_btn->setVisible(!fpgaRelay);
        state_->device_config_.auto_detect_ports_btn->setEnabled(
            !fpgaRelay && (remote ? remoteInputsEnabled : localInputsEnabled));
        fitButtonFixedWidth(state_->device_config_.auto_detect_ports_btn,
                            kDeviceConfigAutoDetectButtonMinWidth,
                            kDeviceConfigTopButtonPadding);
    }
    if (state_->epsilon_config_panel_)
    {
        const bool operationPending = isUiTestMode()&&!fpgaRelay ? state_->ui_test_epsilon_operation_pending_
            : state_->epsilon_device_session_ && state_->epsilon_device_session_->operationPending();
        const bool supported=!fpgaRelay || (homeFpgaExtensions()&VaporView::FpgaExtensions::EpsilonMailbox);
        state_->epsilon_config_panel_->setAvailable(epsilonConfigEnabled && !operationPending && supported &&
            !(fpgaRelay && remote && state_->remote_config_session_.pending()), fpgaRelay,
            fpgaRelay && (homeFpgaExtensions() & VaporView::FpgaExtensions::EpsilonExtendedMailbox));
        state_->epsilon_config_panel_->setToolTip(!supported
            ? (state_->is_english_ ? QStringLiteral("VLP1 does not support EPSILON parameter commands. Live navigation remains available.")
                                  : QStringLiteral("当前 VLP1 不支持 EPSILON 参数命令；导航数据显示不受影响。")) : QString());
        const QString settingsTarget = fpgaRelay?QStringLiteral("fpga:%1:%2").arg(isUiTestMode()?2:remote?1:0).arg(remote&&state_->remote_sky_controller_?state_->remote_sky_controller_->linkGeneration():0):isUiTestMode() ? QStringLiteral("ui-test") : remote
            ? QStringLiteral("remote:%1:%2:%3")
                  .arg(state_->remote_sky_controller_
                           ? state_->remote_sky_controller_->linkGeneration() : 0)
                  .arg(state_->remote_config_session_.desired.epsilon.port)
                  .arg(state_->remote_config_session_.desired.epsilon.baud_rate)
            : QStringLiteral("local:%1:%2")
                  .arg(state_->local_device_config_.epsilon.port,
                       state_->local_device_config_.epsilon.baudText);
        if (state_->epsilon_settings_target_ != settingsTarget)
        {
            state_->epsilon_settings_target_ = settingsTarget;
            state_->epsilon_settings_device_values_.clear();
            state_->epsilon_config_panel_->invalidateSettings();
            if (isUiTestMode() && !fpgaRelay)
            {
                for (auto group : VaporView::epsilonSettingsGroups())
                    state_->epsilon_config_panel_->setSettingsSnapshot(state_->ui_test_model_->epsilonSettings(group));
                state_->epsilon_config_panel_->setDgnssSnapshot(state_->ui_test_model_->epsilonDgnss());
                state_->epsilon_config_panel_->setLivePacketRates(state_->current_epsilon_);
                state_->epsilon_config_panel_->setSettingsStatus(state_->is_english_
                    ? QStringLiteral("UI test: simulated device parameters; operations update memory only.")
                    : QStringLiteral("界面测试：模拟设备参数，操作仅更新内存。"));
            }
        }
        state_->epsilon_config_panel_->setSettingsOperationPending(operationPending);
        state_->epsilon_config_panel_->setSettingsAvailable(supported && (isUiTestMode()&&!fpgaRelay
            ? state_->ui_test_model_->deviceState(VaporView::SkyDeviceId::Epsilon) == VaporView::DeviceState::Connected &&
              state_->ui_test_model_->scenario() != VaporView::Ground::Devices::UiTestScenario::DataStalled
            : epsilonConfigEnabled && !scheduledRecordingSessionOpen() &&
            state_->epsilon_device_session_ &&
            state_->epsilon_device_session_->operationsAvailable()));
    }

    const QList<QWidget *> directSensorWidgets = {
        state_->device_config_.epsilon_port_combo,
        state_->device_config_.epsilon_baud_combo,
        state_->device_config_.ptb_port_combo,
        state_->device_config_.ptb_baud_combo,
        state_->device_config_.ptb_source_combo,
        state_->device_config_.hc2a_port_combo,
        state_->device_config_.hc2a_baud_combo,
        state_->device_config_.hc2a_source_combo,
        state_->device_config_.lidar_port_combo,
        state_->device_config_.lidar_baud_combo,
        state_->device_config_.temperature_port_combo,
        state_->device_config_.tec_remote_port_combo,
        state_->device_config_.temperature_baud_combo,
        state_->device_config_.tec_remote_baud_combo,
        state_->device_config_.ai8_temperature_port_combo,
        state_->device_config_.ai8_temperature_baud_combo,
        state_->device_config_.ai8_temperature_rate_combo,
        state_->device_config_.ptb_rate_combo,
        state_->device_config_.hc2a_rate_combo,
        state_->device_config_.lidar_rate_combo
    };
    for (QWidget *widget : directSensorWidgets)
    {
        if (widget)
        {
            widget->setEnabled(sensorInputsEnabled);
        }
    }
    if (state_->device_config_.sky_telemetry_transport_combo) state_->device_config_.sky_telemetry_transport_combo->setEnabled(remoteInputsEnabled);
    if (state_->device_config_.sky_telemetry_port_combo) state_->device_config_.sky_telemetry_port_combo->setEnabled(remoteInputsEnabled && !tcpTelemetry);
    if (state_->device_config_.sky_telemetry_baud_combo) state_->device_config_.sky_telemetry_baud_combo->setEnabled(remoteInputsEnabled && !tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_host_combo) state_->device_config_.sky_telemetry_tcp_host_combo->setEnabled(remoteInputsEnabled && tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_port_spin) state_->device_config_.sky_telemetry_tcp_port_spin->setEnabled(remoteInputsEnabled && tcpTelemetry);

    if (state_->device_config_.sky_telemetry_row_widget) state_->device_config_.sky_telemetry_row_widget->setVisible(remote);
    if (state_->device_config_.sky_telemetry_transport_lbl) state_->device_config_.sky_telemetry_transport_lbl->hide();
    if (state_->device_config_.sky_telemetry_transport_combo) state_->device_config_.sky_telemetry_transport_combo->hide();
    if (state_->device_config_.sky_telemetry_port_lbl) state_->device_config_.sky_telemetry_port_lbl->setVisible(!tcpTelemetry);
    if (state_->device_config_.sky_telemetry_port_combo) state_->device_config_.sky_telemetry_port_combo->setVisible(!tcpTelemetry);
    if (state_->device_config_.sky_telemetry_baud_lbl) state_->device_config_.sky_telemetry_baud_lbl->setVisible(!tcpTelemetry);
    if (state_->device_config_.sky_telemetry_baud_combo) state_->device_config_.sky_telemetry_baud_combo->setVisible(!tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_host_lbl) state_->device_config_.sky_telemetry_tcp_host_lbl->setVisible(tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_host_combo) state_->device_config_.sky_telemetry_tcp_host_combo->setVisible(tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_port_lbl) state_->device_config_.sky_telemetry_tcp_port_lbl->setVisible(tcpTelemetry);
    if (state_->device_config_.sky_telemetry_tcp_port_spin) state_->device_config_.sky_telemetry_tcp_port_spin->setVisible(tcpTelemetry);

    if (state_->device_config_.epsilon_rate_lbl) state_->device_config_.epsilon_rate_lbl->setVisible(false);
    if (state_->device_config_.epsilon_rate_combo) state_->device_config_.epsilon_rate_combo->setVisible(false);
    if (state_->device_config_.epsilon_packet_rates_btn)
    {
        state_->device_config_.epsilon_packet_rates_btn->setVisible(true);
        state_->device_config_.epsilon_packet_rates_btn->setEnabled(epsilonConfigEnabled);
    }
    if (state_->device_config_.enabled_header_lbl) state_->device_config_.enabled_header_lbl->setVisible(true);
    if (state_->device_config_.source_header_lbl) state_->device_config_.source_header_lbl->setVisible(true);
    if (state_->device_config_.ptb_source_combo) state_->device_config_.ptb_source_combo->setVisible(true);
    if (state_->device_config_.hc2a_source_combo) state_->device_config_.hc2a_source_combo->setVisible(true);
    for (QCheckBox *check : {state_->device_config_.epsilon_enabled_check,
                             state_->device_config_.ptb_enabled_check,
                             state_->device_config_.hc2a_enabled_check,
                             state_->device_config_.lidar_enabled_check,
                             state_->device_config_.temperature_enabled_check,
                             state_->device_config_.tec_remote_enabled_check,
                             state_->device_config_.ai8_temperature_enabled_check,
                             state_->device_config_.tcp_wave_enabled_check})
    {
        if (check)
        {
            check->setVisible(true);
            check->setEnabled(remote ? remoteInputsEnabled : localInputsEnabled);
        }
    }
    const auto setTecInputs = [&](VaporView::SkyDeviceId id, std::initializer_list<QWidget*> widgets) {
        const bool editable = remote ? remoteInputsEnabled : fpgaRelay ? localInputsEnabled
            : localDeviceActionEnabled(id, false) && !homeDeviceConnected(id);
        for (auto* widget : widgets)
            if (widget) widget->setEnabled(editable);
    };
    auto& config = state_->device_config_;
    setTecInputs(VaporView::SkyDeviceId::Tec103InSitu, {config.temperature_port_combo,
        config.temperature_baud_combo, config.temperature_rate_combo, config.temperature_enabled_check});
    setTecInputs(VaporView::SkyDeviceId::Tec103Remote, {config.tec_remote_port_combo,
        config.tec_remote_baud_combo, config.tec_remote_rate_combo, config.tec_remote_enabled_check});
    const QList<QWidget *> ai8Widgets = {
        state_->device_config_.ai8_temperature_port_combo,
        state_->device_config_.ai8_temperature_baud_combo,
        state_->device_config_.ai8_temperature_rate_lbl,
        state_->device_config_.ai8_temperature_rate_combo
    };
    for (QWidget *widget : ai8Widgets)
    {
        if (widget)
        {
            widget->setVisible(true);
        }
    }
    for (QWidget *widget : {static_cast<QWidget *>(state_->device_config_.tcp_wave_lbl),
                            static_cast<QWidget *>(state_->device_config_.tcp_wave_host_edit),
                            static_cast<QWidget *>(state_->device_config_.tcp_wave_port_spin),
                            static_cast<QWidget *>(state_->device_config_.tcp_wave_transport_hint_lbl),
                            static_cast<QWidget *>(state_->device_config_.tcp_wave_enabled_check)})
    {
        if (widget)
        {
            widget->setVisible(true);
        }
    }
    for (QLabel *label : {state_->device_config_.tcp_wave_lbl,
                          state_->device_config_.tcp_wave_transport_hint_lbl})
    {
        if (label)
        {
            label->setEnabled(true);
        }
    }
    if (state_->device_config_.remote_sky_config_card)
    {
        state_->device_config_.remote_sky_config_card->setVisible(remote);
    }

    if (state_->device_config_.temperature_lbl)
    {
        state_->device_config_.temperature_lbl->setToolTip(
            fpgaRelay && !(homeFpgaExtensions()&VaporView::FpgaExtensions::Rd105)
                ? (state_->is_english_
                    ? QStringLiteral("The FPGA relay does not expose the TEC103 ports.")
                    : QStringLiteral("当前 FPGA 中转未提供 TEC103 接口。"))
                : fpgaRelay ? (state_->is_english_ ? QStringLiteral("TEC103 #1: in situ (LC0), #2: remote (LC1)")
                    : QStringLiteral("TEC103 设备1：原位（LC0），设备2：遥测（LC1）")) : QString());
    }

    for (QWidget *widget : {state_->device_config_.epsilon_remote_buttons_widget,
                            state_->device_config_.ptb_remote_buttons_widget,
                            state_->device_config_.hc2a_remote_buttons_widget,
                            state_->device_config_.lidar_remote_buttons_widget,
                            state_->device_config_.temperature_remote_buttons_widget,
                            state_->device_config_.tec_remote_remote_buttons_widget,
                            state_->device_config_.ai8_temperature_remote_buttons_widget,
                            state_->device_config_.tcp_wave_remote_buttons_widget})
    {
        if (widget)
        {
            widget->setVisible(true);
        }
    }
    for (VaporView::SkyDeviceId device : {VaporView::SkyDeviceId::Epsilon,
                                          VaporView::SkyDeviceId::Ptb,
                                          VaporView::SkyDeviceId::Hc2a,
                                          VaporView::SkyDeviceId::Lidar,
                                          VaporView::SkyDeviceId::Tec103InSitu,
                                          VaporView::SkyDeviceId::Tec103Remote,
                                          VaporView::SkyDeviceId::Ai8TemperatureController,
                                          VaporView::SkyDeviceId::WaveTcp})
    {
        updateDeviceConfigRemoteActionButton(device);
    }
    updateRemoteSkyConfigControlsState();
    state_->device_config_.restore_defaults_btn->setVisible(fpgaRelay);
    const bool busy = fpgaRelay && anySensorDeviceConnectedOrBusy();
    state_->device_config_.restore_defaults_btn->setEnabled(fpgaRelay && !busy);
    state_->device_config_.restore_defaults_hint_lbl->setVisible(busy);
    state_->device_config_.port_header_lbl->setVisible(!fpgaRelay);
    auto showDirectEndpoint = [fpgaRelay](QWidget *editor) {
        if (!editor) return;
        editor->setVisible(!fpgaRelay);
        if (fpgaRelay) editor->setEnabled(false);
    };
    for (QComboBox *port : {state_->device_config_.epsilon_port_combo,
                           state_->device_config_.ptb_port_combo,
                           state_->device_config_.hc2a_port_combo,
                           state_->device_config_.lidar_port_combo,
                           state_->device_config_.temperature_port_combo,
                           state_->device_config_.tec_remote_port_combo,
                           state_->device_config_.ai8_temperature_port_combo})
        showDirectEndpoint(port);
    showDirectEndpoint(state_->device_config_.tcp_wave_host_edit);
    for(const auto &row:state_->device_config_.internal_sensor_rows)showDirectEndpoint(row[1]);
    if (auto *form = state_->device_config_.port_header_lbl->parentWidget()) {
        form->layout()->invalidate();
        form->layout()->activate();
        form->updateGeometry();
    }
    if (state_->device_config_.tcp_wave_lbl)
        state_->device_config_.tcp_wave_lbl->setText(fpgaRelay ? QStringLiteral("ADC / DLIA")
            : state_->is_english_ ? QStringLiteral("TCP Waveform") : QStringLiteral("TCP 波形"));
    if (state_->device_config_.tcp_wave_transport_hint_lbl)
        state_->device_config_.tcp_wave_transport_hint_lbl->setText(fpgaRelay
            ? (state_->is_english_ ? QStringLiteral("FPGA waveform") : QStringLiteral("FPGA 波形"))
            : (state_->is_english_ ? QStringLiteral("TCP service") : QStringLiteral("TCP 服务")));
    if (state_->device_config_.tcp_wave_port_spin) state_->device_config_.tcp_wave_port_spin->setVisible(!fpgaRelay);
    if (state_->device_config_.tcp_wave_enabled_check) state_->device_config_.tcp_wave_enabled_check->setVisible(!fpgaRelay);
    auto& tec = state_->device_config_;
    for (QWidget *widget : std::initializer_list<QWidget *>{
             tec.device_capsules.value(VaporView::SkyDeviceId::Tec103Remote), tec.tec_remote_port_combo,
             tec.tec_remote_baud_combo, tec.tec_remote_rate_lbl, tec.tec_remote_rate_combo,
             tec.tec_remote_enabled_check, tec.tec_remote_remote_buttons_widget})
        if (widget) widget->setVisible(!fpgaRelay);
    if (state_->device_config_.temperature_remote_action_btn && fpgaRelay)
        updateDeviceConfigRemoteActionButton(VaporView::SkyDeviceId::TemperatureController);
    const QString waveHint = fpgaRelay
        ? (state_->is_english_ ? QStringLiteral("View ADC/DLIA data from FPGA. Use the home title-bar actions or FPGA page to control acquisition.")
                               : QStringLiteral("显示 FPGA 的 ADC/DLIA 波形；可在首页标题栏或 FPGA 页面启停采集。"))
        : (state_->is_english_ ? QStringLiteral("TCP waveform endpoint") : QStringLiteral("TCP 波形主机地址和端口"));
    if (state_->device_config_.tcp_wave_lbl) state_->device_config_.tcp_wave_lbl->setToolTip(waveHint);
    if (state_->device_config_.tcp_wave_transport_hint_lbl) state_->device_config_.tcp_wave_transport_hint_lbl->setToolTip(waveHint);
    if (state_->tcp_wave_panel_ && !state_->session_replay_) state_->tcp_wave_panel_->setFpgaMode(fpgaRelay);
    syncFpgaDeviceConfigUi();
}

QStringList MainWindow::getAvailablePorts()
{
    return VaporView::Ground::Devices::SerialPortDetectionService::availablePorts();
}

QString MainWindow::manualLocalSerialPortOptionText() const
{
    return state_->is_english_ ? QStringLiteral("Add Port") : QStringLiteral("手动添加");
}

QString MainWindow::normalizedLocalSerialPortText(const QString& text) const
{
    QString trimmed = text.trimmed();
    const QString zhHistoryPrefix = QStringLiteral("历史：");
    const QString zhAsciiHistoryPrefix = QStringLiteral("历史:");
    const QString englishHistoryPrefix = QStringLiteral("History:");
    if (trimmed.startsWith(zhHistoryPrefix))
    {
        trimmed = trimmed.mid(zhHistoryPrefix.size()).trimmed();
    }
    else if (trimmed.startsWith(zhAsciiHistoryPrefix))
    {
        trimmed = trimmed.mid(zhAsciiHistoryPrefix.size()).trimmed();
    }
    else if (trimmed.startsWith(englishHistoryPrefix, Qt::CaseInsensitive))
    {
        trimmed = trimmed.mid(englishHistoryPrefix.size()).trimmed();
    }
    return trimmed == QStringLiteral("未选择") ? QString() : trimmed;
}

bool MainWindow::isLocalSerialPortManualOptionText(const QString& text) const
{
    const QString trimmed = text.trimmed();
    return trimmed == QStringLiteral("Add Port") ||
           trimmed == QStringLiteral("手动添加");
}

bool MainWindow::isLocalSerialPortManualOption(const QComboBox *combo, int index) const
{
    if (!combo || index < 0 || index >= combo->count())
    {
        return false;
    }
    return combo->itemData(index).toString() == QString::fromLatin1(kLocalSerialPortManualOptionData) ||
           isLocalSerialPortManualOptionText(combo->itemText(index));
}

QString MainWindow::localSerialPortItemValue(const QComboBox *combo, int index) const
{
    if (!combo || index < 0 || index >= combo->count())
    {
        return QString();
    }

    const QString itemDataText = combo->itemData(index).toString().trimmed();
    if (!itemDataText.isEmpty() &&
        itemDataText != QString::fromLatin1(kLocalSerialPortManualOptionData))
    {
        return itemDataText;
    }

    const QString text = normalizedLocalSerialPortText(combo->itemText(index));
    if (text.isEmpty() ||
        text.startsWith(QStringLiteral("--")) ||
        isLocalSerialPortManualOptionText(text))
    {
        return QString();
    }
    return text;
}

QString MainWindow::localSerialPortComboValue(const QComboBox *combo) const
{
    if (!combo || combo->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        return QString();
    }
    return localSerialPortItemValue(combo, combo->currentIndex());
}

void MainWindow::installLocalSerialPortComboBehavior(QComboBox *combo)
{
    if (!combo)
    {
        return;
    }

    combo->setProperty(kLocalSerialPortComboProperty, true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setEditable(false);

    VaporView::installSerialPortPopupDelegate(combo);

    if (combo->property(kLocalSerialPortManualHandlerProperty).toBool())
    {
        return;
    }

    combo->setProperty(kLocalSerialPortManualHandlerProperty, true);
    const auto beginManualEntryIfSelected = [this, combo](int index) {
        const bool manualOption = isLocalSerialPortManualOption(combo, index);
        if (combo->property(kLocalSerialPortManualEntryProperty).toBool() && !manualOption)
        {
            if (QLineEdit *edit = combo->lineEdit())
            {
                edit->setProperty(kLocalSerialPortManualEntryProperty, false);
                edit->removeEventFilter(this);
            }
            combo->setProperty(kLocalSerialPortManualEntryProperty, false);
            combo->setEditable(false);
        }
        if (manualOption)
        {
            beginManualLocalSerialPortEntry(combo);
            return;
        }
        combo->setProperty(
            kLocalSerialPortManualPreviousTextProperty,
            localSerialPortItemValue(combo, index));
    };
    connect(combo,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            beginManualEntryIfSelected);
    connect(combo,
            QOverload<int>::of(&QComboBox::activated),
            this,
            beginManualEntryIfSelected);
}

void MainWindow::refreshLocalSerialPortComboOptions(QComboBox *combo,
                                                    const QStringList& ports,
                                                    const QString& preferredText)
{
    if (!combo)
    {
        return;
    }

    const bool hasExplicitPreferredText = !preferredText.isNull();
    const QString preferredValue = normalizedLocalSerialPortText(preferredText);
    const QString previousText = hasExplicitPreferredText
        ? preferredValue
        : localSerialPortComboValue(combo);
    const bool previousIsRealPort =
        !previousText.isEmpty() &&
        !previousText.startsWith(QStringLiteral("--")) &&
        !isLocalSerialPortManualOptionText(previousText);
    const bool previousIsAvailable = VaporView::serialPortListContains(ports, previousText);
    const bool previousIsHistory = VaporView::isRememberedSerialPort(previousText);
    // A persisted device setting is an explicit user choice. Keep it visible
    // while the device is temporarily disconnected, even before it appears in
    // the port history or the current hardware scan.
    const bool shouldKeepPrevious = previousIsRealPort &&
        (hasExplicitPreferredText || previousIsAvailable || previousIsHistory);

    installLocalSerialPortComboBehavior(combo);
    const QSignalBlocker blocker(combo);
    combo->setEditable(false);
    combo->clear();
    combo->addItem(state_->is_english_ ? QStringLiteral("-- Select --") : QStringLiteral("未选择"));
    for (const QString& port : ports)
    {
        const QString trimmed = port.trimmed();
        if (!trimmed.isEmpty() && combo->findText(trimmed) < 0)
        {
            combo->addItem(trimmed, trimmed);
        }
    }
    int selectedIndex = 0;
    if (shouldKeepPrevious)
    {
        for (int index = 1; index < combo->count(); ++index)
        {
            if (VaporView::serialPortNamesMatch(combo->itemData(index).toString(), previousText))
            {
                selectedIndex = index;
                break;
            }
        }
    }
    if (shouldKeepPrevious && selectedIndex == 0)
    {
        const int historyIndex = combo->count();
        combo->addItem(previousText, previousText);
        combo->setItemData(historyIndex, true, kLocalSerialPortHistoryItemRole);
        selectedIndex = historyIndex;
    }
    combo->addItem(manualLocalSerialPortOptionText(), QString::fromLatin1(kLocalSerialPortManualOptionData));

    combo->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
    combo->setProperty(
        kLocalSerialPortManualPreviousTextProperty,
        shouldKeepPrevious ? previousText : QString());
}

void MainWindow::setLocalSerialPortComboText(QComboBox *combo, const QString& text)
{
    if (!combo)
    {
        return;
    }

    installLocalSerialPortComboBehavior(combo);
    combo->setEditable(false);

    const QString trimmed = normalizedLocalSerialPortText(text);
    if (trimmed.isEmpty() ||
        trimmed.startsWith(QStringLiteral("--")) ||
        isLocalSerialPortManualOptionText(trimmed))
    {
        combo->setCurrentIndex(0);
        return;
    }

    int index = combo->findData(trimmed);
    if (index < 0)
    {
        index = combo->findText(trimmed);
    }
    if (index < 0)
    {
        for (int candidateIndex = 1; candidateIndex < combo->count(); ++candidateIndex)
        {
            if (VaporView::serialPortNamesMatch(
                    localSerialPortItemValue(combo, candidateIndex),
                    trimmed))
            {
                index = candidateIndex;
                break;
            }
        }
    }
    if (index < 0)
    {
        const bool isAvailable = VaporView::serialPortListContains(getAvailablePorts(), trimmed);
        const bool isHistory = VaporView::isRememberedSerialPort(trimmed);
        if (isAvailable || isHistory)
        {
            const int manualIndex = combo->findData(QString::fromLatin1(kLocalSerialPortManualOptionData));
            index = manualIndex >= 0 ? manualIndex : combo->count();
            combo->insertItem(index, trimmed, trimmed);
            if (!isAvailable && isHistory)
            {
                combo->setItemData(index, true, kLocalSerialPortHistoryItemRole);
            }
        }
    }
    const int selectedIndex = index >= 0 ? index : 0;
    combo->setCurrentIndex(selectedIndex);
    combo->setProperty(
        kLocalSerialPortManualPreviousTextProperty,
        localSerialPortItemValue(combo, selectedIndex));
}

void MainWindow::refreshAi8TemperatureTitlePortOptions(const QStringList& ports,
                                                       const QString& preferredText)
{
    if (!state_->ai8_temperature_title_port_combo_)
    {
        return;
    }

    QComboBox *combo = state_->ai8_temperature_title_port_combo_;
    if (isFpgaRelayPath()) {
        const QSignalBlocker blocker(combo);
        combo->clear();
        combo->addItem(QStringLiteral("FPGA"), QString());
        combo->setEnabled(false);
        updateAi8TemperatureTitlePortAppearance();
        return;
    }
    const QString preferredPort = preferredText.isNull()
        ? combo->currentData().toString().trimmed()
        : preferredText.trimmed();
    int selectedIndex = 0;
    {
        const QSignalBlocker blocker(combo);
        combo->clear();
        combo->addItem(state_->is_english_ ? QStringLiteral("No serial port")
                                           : QStringLiteral("未选择串口"),
                       QString());
        for (const QString& port : ports)
        {
            const QString trimmed = port.trimmed();
            if (trimmed.isEmpty() || combo->findData(trimmed) >= 0)
            {
                continue;
            }
            combo->addItem(trimmed, trimmed);
            if (!preferredPort.isEmpty() && VaporView::serialPortNamesMatch(trimmed, preferredPort))
            {
                selectedIndex = combo->count() - 1;
            }
        }
        if (!preferredPort.isEmpty() && selectedIndex == 0)
        {
            combo->addItem(preferredPort, preferredPort);
            selectedIndex = combo->count() - 1;
        }
        combo->setCurrentIndex(selectedIndex);
    }
    combo->setEnabled(combo->count() > 1);
    updateAi8TemperatureTitlePortAppearance();
}

void MainWindow::updateAi8TemperatureTitlePortAppearance()
{
    QComboBox *combo = state_->ai8_temperature_title_port_combo_;
    if (!combo)
    {
        return;
    }

    combo->ensurePolished();
    const QString displayText = combo->currentText();
    const int titlePortWidth = std::clamp(
        combo->fontMetrics().horizontalAdvance(displayText) +
            scalePixels(isFpgaRelayPath() ? kSerialPortWideChromeWidth : kTemperatureTitlePortChromeWidth),
        scalePixels(kTemperatureTitlePortMinimumWidth),
        scalePixels(kTemperatureTitlePortMaximumWidth));
    combo->setFixedWidth(titlePortWidth);
    const QString selectedPort = combo->currentData().toString().trimmed();
    const QString toolTip = isFpgaRelayPath()
        ? (state_->is_english_ ? QStringLiteral("AI-8 connected via FPGA relay") : QStringLiteral("AI-8 通过 FPGA 中转连接"))
        : selectedPort.isEmpty()
        ? (state_->is_english_ ? QStringLiteral("Select the AI-8 RS485 serial port")
                               : QStringLiteral("选择 AI-8 的 RS485 串口"))
        : (state_->is_english_ ? QStringLiteral("AI-8 RS485 serial port: %1").arg(selectedPort)
                               : QStringLiteral("AI-8 RS485 串口：%1").arg(selectedPort));
    combo->setToolTip(toolTip);
    combo->setAccessibleName(toolTip);
    combo->updateGeometry();
}

void MainWindow::beginManualLocalSerialPortEntry(QComboBox *combo)
{
    if (!combo || !combo->property(kLocalSerialPortComboProperty).toBool() ||
        combo->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        return;
    }

    QString previousText = combo->property(kLocalSerialPortManualPreviousTextProperty).toString();
    if (previousText.isEmpty())
    {
        previousText = combo->currentText().trimmed();
    }
    if (isLocalSerialPortManualOptionText(previousText))
    {
        previousText.clear();
    }
    combo->setProperty(kLocalSerialPortManualPreviousTextProperty, previousText);
    combo->setProperty(kLocalSerialPortManualEntryProperty, true);
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    if (QLineEdit *edit = combo->lineEdit())
    {
        edit->setProperty(kLocalSerialPortManualEntryProperty, true);
        edit->setPlaceholderText(state_->is_english_
            ? QStringLiteral("Enter...")
            : QStringLiteral("输入串口..."));
        edit->installEventFilter(this);
        edit->clear();
        edit->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::finishManualLocalSerialPortEntry(QComboBox *combo, bool accept)
{
    if (!combo || !combo->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        return;
    }

    const QString previousText = combo->property(kLocalSerialPortManualPreviousTextProperty).toString();
    const QString enteredText = combo->lineEdit() ? combo->lineEdit()->text().trimmed() : combo->currentText().trimmed();
    combo->setProperty(kLocalSerialPortManualEntryProperty, false);
    combo->setProperty(kLocalSerialPortManualPreviousTextProperty, QString());
    combo->setEditable(false);

    const bool validManualText =
        accept &&
        !enteredText.isEmpty() &&
        !enteredText.startsWith(QStringLiteral("--")) &&
        !isLocalSerialPortManualOptionText(enteredText);
    if (validManualText)
    {
        VaporView::rememberSerialPort(enteredText);
    }
    setLocalSerialPortComboText(combo, validManualText ? enteredText : previousText);

    saveRememberedInputState();
    updateHomeDeviceStatusCapsules();
    updateDeviceConfigState();
    updateTemperatureControllerTitleText();
    updateTemperatureTitleButtonsState();
    combo->setEditable(false);
    combo->setProperty(kLocalSerialPortManualEntryProperty, false);
    if (QLineEdit *edit = combo->lineEdit())
    {
        edit->setProperty(kLocalSerialPortManualEntryProperty, false);
        edit->removeEventFilter(this);
    }
}

bool MainWindow::handleLocalSerialPortManualEntryEvent(QObject *watched, QEvent *event)
{
    auto *edit = qobject_cast<QLineEdit *>(watched);
    if (!edit || !edit->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        return false;
    }

    auto *combo = qobject_cast<QComboBox *>(edit->parentWidget());
    if (!combo || !combo->property(kLocalSerialPortManualEntryProperty).toBool())
    {
        return false;
    }

    if (event->type() == QEvent::KeyPress)
    {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter)
        {
            finishManualLocalSerialPortEntry(combo, true);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Escape)
        {
            finishManualLocalSerialPortEntry(combo, false);
            return true;
        }
    }
    else if (event->type() == QEvent::FocusOut)
    {
        QTimer::singleShot(0, this, [this, combo]() {
            finishManualLocalSerialPortEntry(combo, true);
        });
    }
    return false;
}

void MainWindow::refreshLocalSerialPortManualOptionTexts()
{
    for (QComboBox *combo : {state_->device_config_.epsilon_port_combo,
                             state_->device_config_.ptb_port_combo,
                             state_->device_config_.hc2a_port_combo,
                             state_->device_config_.lidar_port_combo,
                             state_->device_config_.temperature_port_combo,
                             state_->device_config_.tec_remote_port_combo,
                             state_->device_config_.ai8_temperature_port_combo,
                             state_->device_config_.sky_telemetry_port_combo})
    {
        if (!combo || !combo->property(kLocalSerialPortComboProperty).toBool())
        {
            continue;
        }
        const QSignalBlocker blocker(combo);
        int selectIndex = combo->findText(QStringLiteral("-- Select --"));
        if (selectIndex < 0)
        {
            selectIndex = combo->findText(QStringLiteral("未选择"));
        }
        if (selectIndex >= 0)
        {
            combo->setItemText(selectIndex, state_->is_english_ ? QStringLiteral("-- Select --") : QStringLiteral("未选择"));
        }
        const int manualIndex = combo->findData(QString::fromLatin1(kLocalSerialPortManualOptionData));
        if (manualIndex >= 0)
        {
            combo->setItemText(manualIndex, manualLocalSerialPortOptionText());
        }
        else
        {
            combo->addItem(manualLocalSerialPortOptionText(), QString::fromLatin1(kLocalSerialPortManualOptionData));
        }
    }
    if (state_->ai8_temperature_title_port_combo_)
    {
        const QSignalBlocker blocker(state_->ai8_temperature_title_port_combo_);
        state_->ai8_temperature_title_port_combo_->setItemText(
            0,
            state_->is_english_ ? QStringLiteral("No serial port")
                                : QStringLiteral("未选择串口"));
        updateAi8TemperatureTitlePortAppearance();
    }
}

void MainWindow::setupConfigPanel()
{
    state_->config_group_ = new QGroupBox(this);
    state_->config_group_->setObjectName("sensorGroupBox");
    configureTopLevelCard(state_->config_group_);
    state_->config_group_->setMinimumHeight(kConfigCardMinHeight);
    state_->config_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto *config_root_layout = new QVBoxLayout(state_->config_group_);
    config_root_layout->setSpacing(0);
    config_root_layout->setContentsMargins(kHomeOverviewCardOuterPadding,
                                           0,
                                           kHomeOverviewCardOuterPadding,
                                           kConfigCardBottomPadding);

    auto *configTitleBar = new QWidget(state_->config_group_);
    configTitleBar->setObjectName("sectionTitleBar");
    configTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *configTitleLayout = new QHBoxLayout(configTitleBar);
    configTitleLayout->setContentsMargins(8, 2, 8, 2);
    configTitleLayout->setSpacing(8);

    QWidget *configTitleCluster = nullptr;
    state_->config_inline_title_lbl_ = createSectionTitleCluster(configTitleBar,
                                                         QStringLiteral("usb"),
                                                         kMainPageButtonHeight,
                                                         &configTitleCluster);
    configTitleLayout->addWidget(configTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);

    state_->data_telemetry_summary_source_pill_ = createTelemetrySummarySourcePill(configTitleBar);
    configTitleLayout->addWidget(state_->data_telemetry_summary_source_pill_,
                                 0,
                                 Qt::AlignVCenter | Qt::AlignLeft);

    configTitleLayout->addStretch(1);

    state_->data_source_mode_combo_ = createSingleLevelPopupComboBox(state_->config_group_);
    state_->data_source_mode_combo_->addItem(sourceModeDisplayText(false, 0));
    state_->data_source_mode_combo_->addItem(sourceModeDisplayText(false, 1));
    state_->data_source_mode_combo_->hide();
    connect(state_->data_source_mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onDataSourceModeChanged);
    config_root_layout->addWidget(configTitleBar);

    state_->data_telemetry_summary_card_ = new QWidget(state_->config_group_);
    state_->data_telemetry_summary_card_->setObjectName(QStringLiteral("homeTelemetrySummaryContainer"));
    state_->data_telemetry_summary_card_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    state_->data_telemetry_summary_card_->setToolTip(QString());
    auto *columns = new QHBoxLayout(state_->data_telemetry_summary_card_);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(scalePixels(4));
    auto *left = new QWidget(state_->data_telemetry_summary_card_);
    left->setObjectName("homeTelemetryLeftColumn");
    columns->addWidget(left, 1);
    columns->addWidget(new HomeRadioLinkCard(state_->data_telemetry_summary_card_));
    auto *telemetrySummaryLayout = new QVBoxLayout(left);
    telemetrySummaryLayout->setContentsMargins(0, 0, 0, 0);
    telemetrySummaryLayout->setSpacing(2);

    auto createTelemetrySection = [this, telemetrySummaryLayout](QVBoxLayout *&sectionContentLayout) {
        auto *section = new QFrame(state_->data_telemetry_summary_card_);
        section->setObjectName(QStringLiteral("homeTelemetrySectionCard"));
        section->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        section->setToolTip(QString());
        sectionContentLayout = new QVBoxLayout(section);
        sectionContentLayout->setContentsMargins(6, 2, 8, 2);
        sectionContentLayout->setSpacing(2);
        telemetrySummaryLayout->addWidget(section, 0);
    };
    createTelemetrySection(state_->data_telemetry_summary_layout_);
    createTelemetrySection(state_->data_telemetry_link_summary_layout_);
    state_->data_telemetry_link_summary_layout_->parent()->installEventFilter(this);
    state_->data_telemetry_summary_card_->setVisible(true);

    auto *homeBodyWidget = new QWidget(state_->config_group_);
    homeBodyWidget->setObjectName(QStringLiteral("homeOverviewDeviceBody"));
    auto *homeBodyLayout = new QVBoxLayout(homeBodyWidget);
    homeBodyLayout->setContentsMargins(kHomeOverviewBodyPadding,
                                       kHomeOverviewBodyPadding,
                                       kHomeOverviewBodyPadding,
                                       kConfigHomeBodyBottomPadding);
    homeBodyLayout->setSpacing(2);

    auto *homeDevicesWidget = new QWidget(homeBodyWidget);
    homeDevicesWidget->setObjectName(QStringLiteral("homeOverviewDeviceGrid"));
    homeDevicesWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *homeDevicesLayout = new QGridLayout(homeDevicesWidget);
    homeDevicesLayout->setContentsMargins(0, 0, 0, 0);
    homeDevicesLayout->setHorizontalSpacing(kHomeDeviceItemGap);
    homeDevicesLayout->setVerticalSpacing(0);

    std::array<QGridLayout *, kHomeDeviceGridColumns> homeDeviceColumnLayouts{};
    for (int column = 0; column < kHomeDeviceGridColumns; ++column)
    {
        auto *columnWidget = new QWidget(homeDevicesWidget);
        columnWidget->setObjectName(QStringLiteral("homeDeviceColumn"));
        columnWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *columnLayout = new QGridLayout(columnWidget);
        columnLayout->setContentsMargins(0, 0, 0, 0);
        columnLayout->setHorizontalSpacing(2);
        columnLayout->setVerticalSpacing(kHomeDeviceGridRowGap);
        if (column == kHomeDeviceGridColumns - 1)
        {
            columnLayout->setAlignment(Qt::AlignRight | Qt::AlignTop);
        }
        homeDeviceColumnLayouts[static_cast<std::size_t>(column)] = columnLayout;
        homeDevicesLayout->addWidget(columnWidget, 0, column, Qt::AlignTop);
        homeDevicesLayout->setColumnStretch(column, 1);
    }

    auto createHomeDeviceCapsule = [](QWidget *parent) {
        auto *label = new HomeDeviceStatusCapsule(parent);
        label->setObjectName(QStringLiteral("homeDeviceStatusCapsule"));
        label->setAlignment(Qt::AlignCenter);
        label->setTextFormat(Qt::PlainText);
        label->setFixedHeight(kHomeDeviceCapsuleHeight);
        label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        label->setWordWrap(false);
        return label;
    };

    auto createHomeDeviceActionButton = [this](QWidget *parent, VaporView::SkyDeviceId device) {
        auto *button = new DeviceActionButton(parent);
        button->setObjectName(QStringLiteral("homeDeviceActionButton"));
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(kHomeDeviceIconSize, kHomeDeviceIconSize));
        button->setFixedSize(kHomeDeviceButtonSize, kHomeDeviceButtonSize);
        button->setFocusPolicy(Qt::TabFocus);
        connect(button, &QToolButton::clicked, this, [this, device]() {
            triggerHomeDeviceAction(device, true);
        });
        return button;
    };

    std::array<int,kHomeDeviceGridColumns> nextRow{};
    int homeDeviceIndex = 0;
    auto addHomeDevice = [&](QLabel *&label, QToolButton *&button, VaporView::SkyDeviceId device) {
        // The relay-only second TEC occupies an extra row in the right column.
        const int column = device == VaporView::SkyDeviceId::Tec103Remote ? 1 : homeDeviceIndex++ % kHomeDeviceGridColumns;
        const int row = nextRow[column]++;
        auto *columnLayout = homeDeviceColumnLayouts[static_cast<std::size_t>(column)];
        QWidget *columnWidget = columnLayout->parentWidget();
        label = createHomeDeviceCapsule(columnWidget);
        button = createHomeDeviceActionButton(columnWidget, device);
        columnLayout->addWidget(label, row, 0);
        columnLayout->addWidget(button, row, 1, Qt::AlignVCenter);
    };

    addHomeDevice(state_->home_epsilon_status_lbl_, state_->home_epsilon_action_btn_, VaporView::SkyDeviceId::Epsilon);
    addHomeDevice(state_->home_ptb_status_lbl_, state_->home_ptb_action_btn_, VaporView::SkyDeviceId::Ptb);
    addHomeDevice(state_->home_hc2a_status_lbl_, state_->home_hc2a_action_btn_, VaporView::SkyDeviceId::Hc2a);
    addHomeDevice(state_->home_lidar_status_lbl_, state_->home_lidar_action_btn_, VaporView::SkyDeviceId::Lidar);
    addHomeDevice(state_->home_temperature_status_lbl_, state_->home_temperature_action_btn_, VaporView::SkyDeviceId::Tec103InSitu);
    addHomeDevice(state_->home_tec_remote_lbl_, state_->home_tec_remote_btn_, VaporView::SkyDeviceId::Tec103Remote);
    addHomeDevice(state_->home_wave_status_lbl_, state_->home_wave_action_btn_, VaporView::SkyDeviceId::WaveTcp);
    addHomeDevice(state_->home_ai8_temperature_status_lbl_, state_->home_ai8_temperature_action_btn_, VaporView::SkyDeviceId::Ai8TemperatureController);
    addHomeDevice(state_->home_bmp390_status_lbl_, state_->home_bmp390_action_btn_, VaporView::SkyDeviceId::Bmp390);
    addHomeDevice(state_->home_sht45_status_lbl_, state_->home_sht45_action_btn_, VaporView::SkyDeviceId::Sht45);
    {
        auto *columnLayout = homeDeviceColumnLayouts[static_cast<std::size_t>(homeDeviceIndex % kHomeDeviceGridColumns)];
        state_->home_motion_status_lbl_ = createHomeDeviceCapsule(columnLayout->parentWidget());
        auto *button = new DeviceActionButton(columnLayout->parentWidget());
        state_->home_motion_action_btn_ = button;
        button->setObjectName(QStringLiteral("homeDeviceActionButton"));
        button->setProperty("motionDeviceAction", true);
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(kHomeDeviceIconSize, kHomeDeviceIconSize));
        button->setFixedSize(kHomeDeviceButtonSize, kHomeDeviceButtonSize);
        button->setFocusPolicy(Qt::TabFocus);
        connect(button, &QToolButton::clicked, this, &MainWindow::triggerHomeMotionDeviceAction);
        columnLayout->addWidget(state_->home_motion_status_lbl_, nextRow[homeDeviceIndex % kHomeDeviceGridColumns], 0);
        columnLayout->addWidget(button, nextRow[homeDeviceIndex % kHomeDeviceGridColumns], 1, Qt::AlignVCenter);
    }
    state_->home_device_action_spinner_timer_ = new QTimer(this);
    state_->home_device_action_spinner_timer_->setTimerType(Qt::PreciseTimer);
    state_->home_device_action_spinner_timer_->setInterval(kHomeDeviceActionSpinnerIntervalMs);
    connect(state_->home_device_action_spinner_timer_, &QTimer::timeout, this, [this]() {
        updateHomeDeviceActionSpinnerIcons();
    });
    updateHomeDeviceStatusCapsules();
    homeDevicesLayout->activate();
    state_->config_group_->setMinimumWidth(homeDeviceOverviewContentMinimumWidth());

    homeBodyLayout->addWidget(homeDevicesWidget, 0, Qt::AlignTop);
    homeBodyLayout->addWidget(state_->data_telemetry_summary_card_, 0, Qt::AlignLeft | Qt::AlignTop);
    config_root_layout->addWidget(homeBodyWidget, 0, Qt::AlignTop);
    updateHomeDeviceStatusCapsules();
    updateRemoteTelemetrySummaryLabel();
}

void MainWindow::setupDataPanels()
{
    state_->data_group_ = new QGroupBox(this);
    state_->data_group_->setObjectName("sensorRowContainer");
    state_->data_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *data_layout = new QVBoxLayout(state_->data_group_);
    data_layout->setSpacing(0);
    data_layout->setContentsMargins(0, 0, 0, 0);

    state_->sensor_row_widget_ = new QWidget(state_->data_group_);
    state_->sensor_layout_ = new QHBoxLayout(state_->sensor_row_widget_);
    state_->sensor_layout_->setContentsMargins(0, 0, 0, 0);
    state_->sensor_layout_->setSpacing(0);
    state_->sensor_card_splitter_ = new QSplitter(Qt::Horizontal, state_->sensor_row_widget_);
    state_->sensor_card_splitter_->setObjectName(QStringLiteral("homeSensorCardSplitter"));
    state_->sensor_card_splitter_->setAttribute(Qt::WA_StyledBackground, true);
    state_->sensor_card_splitter_->setAutoFillBackground(true);
    state_->sensor_card_splitter_->setChildrenCollapsible(false);
    state_->sensor_card_splitter_->setHandleWidth(kHomeSensorSplitterHandleWidth);
    state_->sensor_card_splitter_->setOpaqueResize(true);
    state_->sensor_card_splitter_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    state_->sensor_card_splitter_->setProperty(kHomeSensorSplitterProgrammaticResizeProperty, false);
    state_->sensor_card_splitter_->setProperty(kHomeSensorSplitterUserResizedProperty, false);

    state_->home_sensor_column_ = new QWidget(state_->sensor_card_splitter_);
    state_->home_sensor_column_->setObjectName(QStringLiteral("homeSensorColumn"));
    state_->home_sensor_column_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *sensorColumnLayout = new QVBoxLayout(state_->home_sensor_column_);
    sensorColumnLayout->setContentsMargins(0, 0, 0, 0);
    sensorColumnLayout->setSpacing(kTopLevelCardGap);

    state_->epsilon_group_ = new QGroupBox(this);
    state_->epsilon_group_->setObjectName("sensorGroupBox");
    configureTopLevelCard(state_->epsilon_group_);
    state_->epsilon_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *epsilon_layout = new QVBoxLayout(state_->epsilon_group_);
    epsilon_layout->setContentsMargins(1, 0, 1, 1);
    epsilon_layout->setSpacing(0);

    auto *epsilonTitleBar = new QWidget(state_->epsilon_group_);
    epsilonTitleBar->setObjectName("sectionTitleBar");
    epsilonTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *epsilonTitleLayout = new QHBoxLayout(epsilonTitleBar);
    epsilonTitleLayout->setContentsMargins(8, 2, 8, 2);
    epsilonTitleLayout->setSpacing(8);

    QWidget *epsilonTitleCluster = nullptr;
    state_->epsilon_inline_title_lbl_ = createSectionTitleCluster(epsilonTitleBar,
                                                          QStringLiteral("compass"),
                                                          kMainPageButtonHeight,
                                                          &epsilonTitleCluster);
    epsilonTitleLayout->addWidget(epsilonTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);

    auto *epsilonRateTitleLabel = new VaporView::VisualTextLabel(epsilonTitleBar);
    epsilonRateTitleLabel->setObjectName(QStringLiteral("rateLabel"));
    epsilonRateTitleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    epsilonRateTitleLabel->setMargin(0);
    epsilonRateTitleLabel->setContentsMargins(0, 0, 0, 0);
    epsilonRateTitleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    epsilonRateTitleLabel->setWordWrap(false);
    epsilonRateTitleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    epsilonRateTitleLabel->setFixedHeight(kMainPageButtonHeight);
    epsilonTitleLayout->addWidget(epsilonRateTitleLabel, 1, Qt::AlignVCenter | Qt::AlignLeft);

    epsilon_layout->addWidget(epsilonTitleBar);
    state_->epsilon_panel_ = new EpsilonPanel(epsilonRateTitleLabel, this);
    epsilon_layout->addWidget(state_->epsilon_panel_);
    sensorColumnLayout->addWidget(state_->epsilon_group_);
    state_->home_motion_card_ = new QGroupBox(state_->home_sensor_column_);
    state_->home_motion_card_->setObjectName(QStringLiteral("homeMotionCard"));
    configureTopLevelCard(state_->home_motion_card_);
    state_->home_motion_card_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *motionLayout = new QVBoxLayout(state_->home_motion_card_);
    motionLayout->setContentsMargins(1, 0, 1, 1);
    motionLayout->setSpacing(0);
    auto *motionTitleBar = new QWidget(state_->home_motion_card_);
    motionTitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    motionTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *motionTitleLayout = new QHBoxLayout(motionTitleBar);
    motionTitleLayout->setContentsMargins(8, 2, 8, 2);
    QWidget *motionTitleCluster = nullptr;
    createSectionTitleCluster(motionTitleBar, QStringLiteral("cog"),
                              kMainPageButtonHeight, &motionTitleCluster);
    motionTitleLayout->addWidget(motionTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    motionTitleLayout->addStretch();
    motionLayout->addWidget(motionTitleBar);
    auto *subcards = new QVBoxLayout;
    subcards->setContentsMargins(2, 2, 2, 2);
    subcards->setSpacing(4);
    motionLayout->addLayout(subcards, 1);
    state_->home_motion_subcards_layout_ = subcards;

    auto *emMotorCard = new QFrame(state_->home_motion_card_);
    emMotorCard->setObjectName(QStringLiteral("homeEmMotorCard"));
    emMotorCard->setProperty("epsilonSubcard", true);
    emMotorCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *emMotorLayout = new QHBoxLayout(emMotorCard);
    emMotorLayout->setContentsMargins(2, 2, 2, 2);
    emMotorLayout->setSpacing(2);
    auto *emMotorTitle = new QLabel(epsilonSideTitleText(QStringLiteral("衰减片电机")), emMotorCard);
    emMotorTitle->setObjectName(QStringLiteral("epsilonSectionLabel"));
    emMotorTitle->setAlignment(Qt::AlignCenter);
    emMotorTitle->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);
    emMotorTitle->setMinimumWidth(kEpsilonSideTitleWidth);
    emMotorTitle->setContentsMargins(4, 0, 4, 0);
    emMotorLayout->addWidget(emMotorTitle);
    auto *emMotorBody = new QWidget(emMotorCard);
    emMotorBody->setObjectName(QStringLiteral("homeEmMotorBody"));
    auto *emMotorBodyLayout = new QVBoxLayout(emMotorBody);
    emMotorBodyLayout->setContentsMargins(0, 0, 0, 0);
    emMotorBodyLayout->setSpacing(0);
    emMotorLayout->addWidget(emMotorBody, 1);
    auto *emMotorConnectionRow = new QWidget(emMotorBody);
    auto *emMotorConnectionLayout = new QHBoxLayout(emMotorConnectionRow);
    emMotorConnectionLayout->setContentsMargins(8, 4, 8, 0);
    emMotorConnectionLayout->setSpacing(8);
    auto *motionChannelCombo = createSingleLevelPopupComboBox(emMotorConnectionRow, false);
    motionChannelCombo->setObjectName(QStringLiteral("homeMotionChannelCombo"));
    motionChannelCombo->setEditable(false);
    motionChannelCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    motionChannelCombo->setFixedHeight(kMainPageButtonHeight);
    motionChannelCombo->setCursor(Qt::PointingHandCursor);
    motionChannelCombo->setFocusPolicy(Qt::TabFocus);
    for (int channel = 1; channel <= 3; ++channel)
        motionChannelCombo->addItem(QStringLiteral("通道 %1").arg(channel), channel);
    motionChannelCombo->hide(); // Keep channel routing available internally; use channel 1 in the UI.
    auto *motionPort = createSingleLevelPopupComboBox(emMotorConnectionRow, true);
    motionPort->setObjectName(QStringLiteral("homeMotionPort"));
    motionPort->setEditable(false);
    motionPort->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    motionPort->setFixedHeight(kMainPageButtonHeight);
    motionPort->setCursor(Qt::PointingHandCursor);
    motionPort->setFocusPolicy(Qt::TabFocus);
    emMotorConnectionLayout->addWidget(motionPort, 0, Qt::AlignVCenter | Qt::AlignLeft);
    auto *motionAction = new DeviceActionButton(emMotorConnectionRow);
    state_->home_motion_title_action_btn_ = motionAction;
    motionAction->setObjectName(QStringLiteral("homeMotionActionButton"));
    motionAction->setToolButtonStyle(Qt::ToolButtonIconOnly);
    motionAction->setFixedSize(kHomeDeviceButtonSize, kHomeDeviceButtonSize);
    motionAction->setIconSize(QSize(kHomeDeviceIconSize, kHomeDeviceIconSize));
    motionAction->setFocusPolicy(Qt::TabFocus);
    motionAction->setCursor(Qt::PointingHandCursor);
    connect(motionAction, &QToolButton::clicked, this, &MainWindow::triggerHomeMotionDeviceAction);
    emMotorConnectionLayout->addWidget(motionAction, 0, Qt::AlignVCenter | Qt::AlignLeft);
    emMotorConnectionLayout->addStretch(1);
    auto *motionConnection = new QLabel(emMotorConnectionRow);
    motionConnection->setObjectName(QStringLiteral("homeMotionConnectionState"));
    motionConnection->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
    emMotorConnectionLayout->addWidget(motionConnection, 0, Qt::AlignVCenter | Qt::AlignRight);
    emMotorBodyLayout->addWidget(emMotorConnectionRow);
    subcards->addWidget(emMotorCard, 1);
    sensorColumnLayout->addWidget(state_->home_motion_card_, 1);
    state_->sensor_card_splitter_->addWidget(state_->home_sensor_column_);

    state_->gnss_group_ = nullptr;
    state_->imu_group_ = nullptr;
    state_->gnss_panel_ = nullptr;
    state_->imu_panel_ = nullptr;
    state_->gnss_inline_title_lbl_ = nullptr;
    state_->imu_inline_title_lbl_ = nullptr;

    auto *env_group = new QGroupBox(this);
    env_group->setObjectName("sensorGroupBox");
    configureTopLevelCard(env_group);
    env_group->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *env_layout = new QVBoxLayout(env_group);
    env_layout->setContentsMargins(1, 0, 1, 1);
    env_layout->setSpacing(0);

    auto *envTitleBar = new QWidget(env_group);
    envTitleBar->setObjectName("environmentSectionTitleBar");
    envTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *envTitleLayout = new QHBoxLayout(envTitleBar);
    envTitleLayout->setContentsMargins(4, 2, 4, 2);
    envTitleLayout->setSpacing(4);

    QWidget *envTitleCluster = nullptr;
    state_->env_inline_title_lbl_ = createSectionTitleCluster(envTitleBar,
                                                      QStringLiteral("mountain-snow"),
                                                      kMainPageButtonHeight,
                                                      &envTitleCluster);
    envTitleLayout->addWidget(envTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    envTitleLayout->addStretch(1);

    auto createStatusIcon = [envTitleBar]() {
        auto *label = new QLabel(envTitleBar);
        label->setObjectName(QStringLiteral("envStatusIcon"));
        label->setAlignment(Qt::AlignCenter);
        label->setFixedSize(kEnvStatusIconSize, kEnvStatusIconSize);
        label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        return label;
    };
    state_->env_lidar_status_icon_ = createStatusIcon();
    state_->env_ptb_status_icon_ = createStatusIcon();
    state_->env_hc2a_status_icon_ = createStatusIcon();
    envTitleLayout->addWidget(state_->env_lidar_status_icon_, 0, Qt::AlignVCenter);
    envTitleLayout->addWidget(state_->env_ptb_status_icon_, 0, Qt::AlignVCenter);
    envTitleLayout->addWidget(state_->env_hc2a_status_icon_, 0, Qt::AlignVCenter);
    env_layout->addWidget(envTitleBar);

    state_->lidar_panel_ = new LidarPanel(this);
    env_layout->addWidget(state_->lidar_panel_);

    state_->ptb_panel_ = new PtbPanel(this);
    env_layout->addWidget(state_->ptb_panel_, 1);

    state_->hc2a_panel_ = new Hc2aPanel(this);
    env_layout->addWidget(state_->hc2a_panel_, 2);
    updateEnvironmentStatusIcons(false, false, false);

    const int sensorCardHeight = std::max({
        state_->home_sensor_column_->sizeHint().height(),
        state_->home_sensor_column_->minimumSizeHint().height()
    });
    state_->home_sensor_column_->setFixedHeight(sensorCardHeight);
    env_group->setFixedHeight(sensorCardHeight);
    state_->sensor_row_widget_->setMinimumHeight(sensorCardHeight);

    state_->sensor_card_splitter_->insertWidget(0, env_group);
    state_->sensor_card_splitter_->setCollapsible(0, false);
    state_->sensor_card_splitter_->setCollapsible(1, false);
    state_->sensor_card_splitter_->setStretchFactor(0, kSensorEnvironmentStretch);
    state_->sensor_card_splitter_->setStretchFactor(1, kSensorNavigationStretch);
    state_->sensor_layout_->addWidget(state_->sensor_card_splitter_, 1);
    state_->sensor_card_splitter_->handle(1)->installEventFilter(this);
    connect(state_->sensor_card_splitter_, &QSplitter::splitterMoved, this, [this]() {
        if (!state_->sensor_card_splitter_ ||
            state_->sensor_card_splitter_
                ->property(kHomeSensorSplitterProgrammaticResizeProperty)
                .toBool())
        {
            return;
        }
        state_->sensor_card_splitter_->setProperty(kHomeSensorSplitterUserResizedProperty, true);
        if (state_->home_sensor_column_)
        {
            state_->home_sensor_column_->setMaximumWidth(QWIDGETSIZE_MAX);
            state_->home_sensor_column_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }
    });

    data_layout->addWidget(state_->sensor_row_widget_, 0);
    data_layout->addStretch(1);
    const int dataCardMinHeight = state_->data_group_->minimumSizeHint().height();
    state_->data_group_->setMinimumHeight(dataCardMinHeight);
    state_->data_group_->setFixedHeight(dataCardMinHeight);
    state_->env_group_ = env_group;

    state_->lidar_group_ = nullptr;
    state_->ptb_group_ = nullptr;
    state_->hc2a_group_ = nullptr;

    state_->home_temperature_overview_column_ = new QWidget(this);
    state_->home_temperature_overview_column_->setObjectName(
        QStringLiteral("homeTemperatureOverviewColumn"));
    state_->home_temperature_overview_column_->setMinimumWidth(kHomeOverviewTemperatureMinWidth);
    state_->home_temperature_overview_column_->setSizePolicy(QSizePolicy::Expanding,
                                                              QSizePolicy::Expanding);
    auto *temperatureOverviewColumnLayout =
        new QVBoxLayout(state_->home_temperature_overview_column_);
    temperatureOverviewColumnLayout->setContentsMargins(0, 0, 0, 0);
    temperatureOverviewColumnLayout->setSpacing(kTopLevelCardGap);

    state_->temperature_overview_group_ =
        new QGroupBox(state_->home_temperature_overview_column_);
    state_->temperature_overview_group_->setObjectName("sensorGroupBox");
    state_->temperature_overview_group_->setProperty("homeLaserTemperatureOverviewCard", true);
    configureTopLevelCard(state_->temperature_overview_group_);
    state_->temperature_overview_group_->setMinimumWidth(kHomeOverviewTemperatureMinWidth);
    state_->temperature_overview_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *temperatureOverviewLayout = new QVBoxLayout(state_->temperature_overview_group_);
    temperatureOverviewLayout->setContentsMargins(kHomeOverviewCardOuterPadding,
                                                 0,
                                                 kHomeOverviewCardOuterPadding,
                                                 kHomeOverviewCardOuterPadding);
    temperatureOverviewLayout->setSpacing(0);

    auto *temperatureOverviewTitleBar = new QWidget(state_->temperature_overview_group_);
    temperatureOverviewTitleBar->setObjectName("sectionTitleBar");
    temperatureOverviewTitleBar->setMinimumHeight(kMainPageTitleBarHeight);
    temperatureOverviewTitleBar->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    temperatureOverviewTitleBar->setProperty("homeLaserOverviewTitleBar", true);
    temperatureOverviewTitleBar->installEventFilter(this);
    auto *temperatureOverviewTitleLayout = new QBoxLayout(QBoxLayout::LeftToRight, temperatureOverviewTitleBar);
    temperatureOverviewTitleLayout->setContentsMargins(8, 2, 8, 2);
    temperatureOverviewTitleLayout->setSpacing(8);
    QWidget *temperatureOverviewTitleCluster = nullptr;
    state_->temperature_overview_inline_title_lbl_ = createSectionTitleCluster(temperatureOverviewTitleBar,
                                                                       QStringLiteral("thermometer"),
                                                                       kMainPageButtonHeight,
                                                                       &temperatureOverviewTitleCluster);
    state_->temperature_overview_inline_title_lbl_->setText(state_->is_english_
        ? QStringLiteral("Laser Driver Temperature Overview")
        : QStringLiteral("激光驱动温控概览"));
    temperatureOverviewTitleCluster->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    temperatureOverviewTitleLayout->addWidget(temperatureOverviewTitleCluster, 1, Qt::AlignVCenter | Qt::AlignLeft);
    temperatureOverviewLayout->addWidget(temperatureOverviewTitleBar);

    state_->temperature_overview_panel_ = createTemperatureControllerOverviewPanel(state_->temperature_overview_group_);
    auto *temperatureOverviewStatus = state_->temperature_overview_panel_->titleStatusWidget();
    temperatureOverviewTitleLayout->addWidget(temperatureOverviewStatus, 0, Qt::AlignVCenter | Qt::AlignRight);
    temperatureOverviewStatus->show();
    state_->temperature_overview_panel_->setOutputEnabledCallback([this](quint8 channel, bool enabled) {
        if (enabled)
        {
            const QMessageBox::StandardButton answer = QMessageBox::question(
                this,
                state_->is_english_ ? QStringLiteral("Enable Temperature Output") : QStringLiteral("开启温控输出"),
                (state_->is_english_
                    ? QStringLiteral("Enable %1 output? Confirm the target temperature is safe.")
                    : QStringLiteral("确定开启%1输出？请确认目标温度安全。"))
                    .arg(VaporView::Ground::Widgets::thermalEndpointLabel(isFpgaRelayPath(), channel, state_->is_english_) +
                         (isFpgaRelayPath() ? QStringLiteral(" TEC103 TC1") : QString())));
            if (answer != QMessageBox::Yes)
            {
                if (state_->temperature_overview_panel_)
                {
                    state_->temperature_overview_panel_->updateData(state_->current_temperature_controller_);
                }
                return;
            }
        }
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.output_enabled = enabled;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOutputEnabled, command);
    });
    state_->temperature_overview_panel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    temperatureOverviewLayout->addWidget(state_->temperature_overview_panel_, 0);

    state_->ai8_temperature_overview_group_ =
        new QGroupBox(state_->home_temperature_overview_column_);
    state_->ai8_temperature_overview_group_->setObjectName("sensorGroupBox");
    state_->ai8_temperature_overview_group_->setProperty("homeAi8TemperatureOverviewCard", true);
    configureTopLevelCard(state_->ai8_temperature_overview_group_);
    state_->ai8_temperature_overview_group_->setMinimumWidth(kHomeOverviewTemperatureMinWidth);
    state_->ai8_temperature_overview_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *ai8TemperatureOverviewLayout = new QVBoxLayout(state_->ai8_temperature_overview_group_);
    ai8TemperatureOverviewLayout->setContentsMargins(kHomeOverviewCardOuterPadding,
                                                      0,
                                                      kHomeOverviewCardOuterPadding,
                                                      kHomeOverviewCardOuterPadding);
    ai8TemperatureOverviewLayout->setSpacing(0);

    auto *ai8TemperatureOverviewTitleBar = new QWidget(state_->ai8_temperature_overview_group_);
    ai8TemperatureOverviewTitleBar->setObjectName("sectionTitleBar");
    ai8TemperatureOverviewTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *ai8TemperatureOverviewTitleLayout = new QHBoxLayout(ai8TemperatureOverviewTitleBar);
    ai8TemperatureOverviewTitleLayout->setContentsMargins(8, 2, 8, 2);
    ai8TemperatureOverviewTitleLayout->setSpacing(8);
    QWidget *ai8TemperatureOverviewTitleCluster = nullptr;
    state_->ai8_temperature_overview_inline_title_lbl_ = createSectionTitleCluster(
        ai8TemperatureOverviewTitleBar,
        QStringLiteral("thermometer"),
        kMainPageButtonHeight,
        &ai8TemperatureOverviewTitleCluster);
    state_->ai8_temperature_overview_inline_title_lbl_->setText(
        state_->is_english_ ? QStringLiteral("Device Temperature Overview")
                            : QStringLiteral("设备温控概览"));
    ai8TemperatureOverviewTitleLayout->addWidget(
        ai8TemperatureOverviewTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    ai8TemperatureOverviewTitleLayout->addStretch(1);
    ai8TemperatureOverviewLayout->addWidget(ai8TemperatureOverviewTitleBar);

    state_->internal_environment_row_ = new QWidget(state_->ai8_temperature_overview_group_);
    state_->internal_environment_row_->setObjectName(QStringLiteral("homeInternalEnvironment"));
    state_->internal_environment_row_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *internalEnvironmentLayout = new QHBoxLayout(state_->internal_environment_row_);
    internalEnvironmentLayout->setContentsMargins(8, 2, 8, 2);
    internalEnvironmentLayout->setSpacing(4);
    const QStringList internalEnvironmentReservations{
        QStringLiteral("-9999.99999 hPa"), QStringLiteral("-999.99999 °C"), QStringLiteral("-999.99999 %RH")};
    for (int index = 0; index < 3; ++index)
    {
        auto *pill = new QFrame(state_->internal_environment_row_);
        pill->setObjectName(QStringLiteral("homeInternalEnvironmentPill"));
        pill->setAttribute(Qt::WA_StyledBackground, true);
        auto *pillLayout = new QHBoxLayout(pill);
        pillLayout->setContentsMargins(6, 3, 6, 3);
        pillLayout->setSpacing(4);
        auto *name = new QLabel(pill);
        name->setObjectName(QStringLiteral("homeInternalEnvironmentNameLabel"));
        auto *value = new InternalEnvironmentValueLabel(internalEnvironmentReservations.at(index), pill);
        value->setObjectName(QStringLiteral("homeInternalEnvironmentValueLabel"));
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pillLayout->addWidget(name);
        pillLayout->addWidget(value, 1);
        state_->internal_environment_names_[index] = name;
        state_->internal_environment_values_[index] = value;
        internalEnvironmentLayout->addWidget(pill, 1, Qt::AlignVCenter);
    }
    ai8TemperatureOverviewLayout->addWidget(state_->internal_environment_row_, 0);
    refreshInternalEnvironment();

    state_->ai8_temperature_overview_panel_ =
        new Ai8TemperatureOverviewPanel(state_->ai8_temperature_overview_group_);
    state_->ai8_temperature_overview_panel_->setEnglish(state_->is_english_);
    state_->ai8_temperature_overview_panel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    ai8TemperatureOverviewLayout->addWidget(state_->ai8_temperature_overview_panel_, 1);

    temperatureOverviewColumnLayout->addWidget(state_->temperature_overview_group_, 0, Qt::AlignTop);
    temperatureOverviewColumnLayout->addWidget(state_->ai8_temperature_overview_group_, 1);

    state_->home_overview_splitter_ = new QSplitter(Qt::Horizontal, this);
    state_->home_overview_splitter_->setObjectName(QStringLiteral("homeOverviewSplitter"));
    state_->home_overview_splitter_->setAttribute(Qt::WA_StyledBackground, true);
    state_->home_overview_splitter_->setAutoFillBackground(true);
    state_->home_overview_splitter_->setChildrenCollapsible(false);
    state_->home_overview_splitter_->setHandleWidth(kHomeOverviewSplitterHandleWidth);
    state_->home_overview_splitter_->setOpaqueResize(true);
    state_->home_overview_splitter_->setMinimumWidth(0);
    state_->home_overview_splitter_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    state_->home_overview_splitter_->addWidget(state_->config_group_);
    state_->home_overview_splitter_->addWidget(state_->home_temperature_overview_column_);
    state_->home_overview_splitter_->setCollapsible(0, false);
    state_->home_overview_splitter_->setCollapsible(1, false);
    state_->home_overview_splitter_->setStretchFactor(0, 0);
    state_->home_overview_splitter_->setStretchFactor(1, 1);
    state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, true);
    state_->home_overview_splitter_->setSizes({state_->config_group_->minimumWidth(), kHomeOverviewTemperatureMinWidth});
    state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, false);
    state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceAutoManagedWidthProperty, true);
    connect(state_->home_overview_splitter_, &QSplitter::splitterMoved, this, [this]() {
        if (!state_->home_overview_splitter_ ||
            state_->home_overview_splitter_
                ->property(kHomeOverviewDeviceProgrammaticResizeProperty)
                .toBool())
        {
            return;
        }
        state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceAutoManagedWidthProperty, false);
    });
    state_->main_layout_->addWidget(state_->home_overview_splitter_, 0);
    auto *homeOverviewResizeGap = new QWidget(this);
    homeOverviewResizeGap->setObjectName(QStringLiteral("homeOverviewResizeGap"));
    homeOverviewResizeGap->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    homeOverviewResizeGap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    homeOverviewResizeGap->setFixedHeight(kTopLevelCardSpacerAfterResizeHandle);
    state_->main_layout_->addWidget(
        createMainCardResizeHandle(homeOverviewResizeGap,
                                   kTopLevelCardSpacerAfterResizeHandle,
                                   this),
        0);
    state_->main_layout_->addWidget(homeOverviewResizeGap, 0);
    state_->main_layout_->addWidget(state_->data_group_, 0);
    updateConfigCardHeightForSourceMode();

    state_->main_layout_->addWidget(createMainCardResizeHandle(state_->data_group_, dataCardMinHeight, this), 0);
    state_->main_layout_->addSpacing(kTopLevelCardSpacerAfterResizeHandle);

    state_->temperature_controller_group_ = new QGroupBox(this);
    state_->temperature_controller_group_->setObjectName("sensorGroupBox");
    configureTopLevelCard(state_->temperature_controller_group_);
    state_->temperature_controller_group_->setMinimumWidth(0);
    state_->temperature_controller_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *temperatureLayout = new QVBoxLayout(state_->temperature_controller_group_);
    temperatureLayout->setContentsMargins(1, 0, 1, 1);
    temperatureLayout->setSpacing(0);

    auto createTemperatureTitleActionButton = [this](QWidget *parent,
                                                     const QString& objectName,
                                                     VaporView::SkyDeviceId device) {
        auto *button = new QToolButton(parent);
        button->setObjectName(objectName);
        button->setProperty("temperatureTitleAction", true);
        button->setProperty("temperatureTitleCommand", deviceConfigRemoteActionKey(VaporView::CommandId::ConnectDevice));
        button->setProperty("temperatureTitleDevice", static_cast<int>(device));
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(kHomeDeviceIconSize, kHomeDeviceIconSize));
        button->setFixedSize(kHomeDeviceButtonSize, kHomeDeviceButtonSize);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setFocusPolicy(Qt::TabFocus);
        button->setCursor(Qt::PointingHandCursor);
        button->setText(QString());
        button->setStatusTip(QString());
        button->setIcon(createLucideIcon(deviceConfigRemoteIconName(VaporView::CommandId::ConnectDevice),
                                         toolbarColor(AppThemeColor::ToolbarGreen)));
        return button;
    };

    auto *temperatureTitleBar = new QWidget(state_->temperature_controller_group_);
    temperatureTitleBar->setObjectName("sectionTitleBar");
    temperatureTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *temperatureTitleLayout = new QHBoxLayout(temperatureTitleBar);
    temperatureTitleLayout->setContentsMargins(8, 2, 8, 2);
    temperatureTitleLayout->setSpacing(8);
    QWidget *temperatureTitleCluster = nullptr;
    state_->temperature_controller_inline_title_lbl_ = createSectionTitleCluster(temperatureTitleBar,
                                                                         QStringLiteral("thermometer"),
                                                                         kMainPageButtonHeight,
                                                                         &temperatureTitleCluster);
    temperatureTitleCluster->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    state_->temperature_controller_inline_title_lbl_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    temperatureTitleLayout->addWidget(temperatureTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);

    auto *temperatureTitlePortCombo = createSingleLevelPopupComboBox(temperatureTitleBar, false);
    state_->temperature_title_port_combo_ = temperatureTitlePortCombo;
    state_->temperature_title_port_combo_->setObjectName(QStringLiteral("temperatureTitlePortCombo"));
    state_->temperature_title_port_combo_->setEditable(false);
    state_->temperature_title_port_combo_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    state_->temperature_title_port_combo_->setFixedHeight(kMainPageButtonHeight);
    state_->temperature_title_port_combo_->setCursor(Qt::PointingHandCursor);
    state_->temperature_title_port_combo_->setFocusPolicy(Qt::TabFocus);
    connect(state_->temperature_title_port_combo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int index) {
                auto *source = selectedTemperatureDevice() == VaporView::SkyDeviceId::Tec103Remote
                    ? state_->device_config_.tec_remote_port_combo : state_->device_config_.temperature_port_combo;
                if (!source || !state_->temperature_title_port_combo_ || index < 0)
                {
                    return;
                }
                const QString selectedPort = state_->temperature_title_port_combo_->itemData(index).toString().trimmed();
                if (selectedPort.isEmpty() || localSerialPortComboValue(source) == selectedPort)
                {
                    return;
                }
                const int sourceIndex = source->findData(selectedPort);
                if (sourceIndex >= 0)
                {
                    source->setCurrentIndex(sourceIndex);
                }
                else
                {
                    setLocalSerialPortComboText(source, selectedPort);
                }
            });
    temperatureTitleLayout->addWidget(state_->temperature_title_port_combo_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    state_->temperature_title_action_btn_ = createTemperatureTitleActionButton(
        temperatureTitleBar,
        QStringLiteral("temperatureTitleActionButton"),
        VaporView::SkyDeviceId::TemperatureController);
    connect(state_->temperature_title_action_btn_, &QToolButton::clicked, this, [this]() {
        if (isFpgaRelayPath()) { triggerHomeDeviceAction(selectedTemperatureDevice()); return; }
        const VaporView::DeviceState state =
            homeDeviceActionState(selectedTemperatureDevice());
        if (state == VaporView::DeviceState::Connecting ||
            state == VaporView::DeviceState::Reconnecting ||
            state == VaporView::DeviceState::Disabled)
        {
            return;
        }
        handleTemperatureTitleButton(
            state == VaporView::DeviceState::Connected
                ? VaporView::CommandId::DisconnectDevice
                : VaporView::CommandId::ConnectDevice);
    });
    state_->temperature_controller_panel_ = new TemperatureControllerPanel(this);
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::tec103SelectionChanged, this, [this] {
        updateTemperatureControllerTitleText();
        updateTemperatureTitleButtonsState();
        state_->temperature_controller_panel_->updateData(state_->current_temperature_controller_);
    });
    temperatureTitleLayout->addWidget(state_->temperature_title_action_btn_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    auto* readFpgaTemperature=createTemperatureTitleActionButton(temperatureTitleBar,QStringLiteral("temperatureFpgaReadParameters"),VaporView::SkyDeviceId::TemperatureController);
    readFpgaTemperature->setIcon(createLucideIcon(QStringLiteral("refresh-cw"),toolbarColor(AppThemeColor::ToolbarBlue)));
    readFpgaTemperature->setToolTip(QStringLiteral("读取两台 TEC103 的参数"));readFpgaTemperature->hide();
    connect(readFpgaTemperature, &QToolButton::clicked, this, [this] {
        VaporView::TemperatureControllerCommand request;
        request.channel = isFpgaRelayPath() || selectedTemperatureDevice() == VaporView::SkyDeviceId::Tec103Remote ? 2 : 1;
        sendTemperatureCommand(VaporView::CommandId::QueryDeviceStatus, request);
    });
    if (QWidget *temperatureTitleStatus = state_->temperature_controller_panel_->titleStatusWidget())
    {
        temperatureTitleStatus->setVisible(true);
        temperatureTitleLayout->addWidget(temperatureTitleStatus, 0, Qt::AlignVCenter | Qt::AlignLeft);
    }
    temperatureTitleLayout->addWidget(readFpgaTemperature,0,Qt::AlignVCenter|Qt::AlignLeft);
    temperatureTitleLayout->addStretch(1);
    updateTemperatureControllerTitleText();
    temperatureLayout->addWidget(temperatureTitleBar);

    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::targetTemperatureRequested, this, [this](quint8 channel, double celsius) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.target_temperature_c = celsius;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureTarget, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::outputEnabledRequested, this, [this](quint8 channel, bool enabled) {
        if (enabled)
        {
            const QMessageBox::StandardButton answer = QMessageBox::question(
                this,
                state_->is_english_ ? QStringLiteral("Enable Temperature Output") : QStringLiteral("开启温控输出"),
                (state_->is_english_
                    ? QStringLiteral("Enable %1 output? Confirm the target temperature and output limit are safe.")
                    : QStringLiteral("确定开启%1输出？请确认目标温度和最大输出上限安全。"))
                    .arg(VaporView::Ground::Widgets::thermalEndpointLabel(isFpgaRelayPath(), channel, state_->is_english_) +
                         (isFpgaRelayPath() ? QStringLiteral(" TEC103 TC1") : QString())));
            if (answer != QMessageBox::Yes)
            {
                return;
            }
        }
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.output_enabled = enabled;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOutputEnabled, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::outputModeRequested, this, [this](quint8 channel, quint16 mode) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.output_mode = mode;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOutputMode, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::maxOutputPercentRequested, this, [this](quint8 channel, quint16 percent) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.max_output_percent = percent;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureMaxOutputPercent, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::pidRequested, this, [this](quint8 channel, quint32 kp, quint32 ki, quint32 kd) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.kp = kp;
        command.ki = ki;
        command.kd = kd;
        sendTemperatureCommand(VaporView::CommandId::SetTemperaturePid, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::autoPidRequested, this, [this](quint8 channel, quint16 mode) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.auto_pid_mode = mode;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureAutoPid, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::overtempUpperRequested, this, [this](quint8 channel, double celsius) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.overtemp_upper_c = celsius;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOvertempUpper, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::overtempLowerRequested, this, [this](quint8 channel, double celsius) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.overtemp_lower_c = celsius;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOvertempLower, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::temperatureSlopeRequested, this, [this](quint8 channel, double celsiusPerSecond) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.temperature_slope_c_per_s = celsiusPerSecond;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureSlope, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::startupDelayRequested, this, [this](quint8 channel, quint16 seconds) {
        VaporView::TemperatureControllerCommand command;
        command.channel = channel;
        command.startup_delay_s = seconds;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureStartupDelay, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::sensorConfigRequested, this, [this](const VaporView::TemperatureControllerCommand& command) {
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureSensorConfig, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::controllerModeRequested, this, [this](quint16 mode) {
        VaporView::TemperatureControllerCommand command;
        command.channel = 1;
        command.controller_mode = mode;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureControllerMode, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::deviceAddressRequested, this, [this](quint16 address) {
        VaporView::TemperatureControllerCommand command;
        command.channel = 1;
        command.device_address = address;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureDeviceAddress, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::rs485BaudRequested, this, [this](quint16 baudIndex) {
        VaporView::TemperatureControllerCommand command;
        command.channel = 1;
        command.rs485_baud_index = baudIndex;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureRs485Baud, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::overtempOutputModeRequested, this, [this](quint16 mode) {
        VaporView::TemperatureControllerCommand command;
        command.channel = 1;
        command.overtemp_output_mode = mode;
        sendTemperatureCommand(VaporView::CommandId::SetTemperatureOvertempOutputMode, command);
    });
    connect(state_->temperature_controller_panel_, &TemperatureControllerPanel::factoryResetRequested, this, [this]() {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this,
            state_->is_english_ ? QStringLiteral("Restore Factory Settings") : QStringLiteral("恢复出厂设置"),
            state_->is_english_
                ? QStringLiteral("Restore TEC103 factory settings? This resets the address, baud rate, and temperature parameters.")
                : QStringLiteral("确定恢复 TEC103 出厂设置？这会重置站号、波特率和温控参数。"));
        if (answer != QMessageBox::Yes)
        {
            return;
        }
        VaporView::TemperatureControllerCommand command;
        command.channel = 1;
        sendTemperatureCommand(VaporView::CommandId::RestoreTemperatureFactoryDefaults, command);
    });
    temperatureLayout->addWidget(state_->temperature_controller_panel_);

    state_->ai8_temperature_controller_group_ = new QGroupBox(this);
    state_->ai8_temperature_controller_group_->setObjectName(QStringLiteral("sensorGroupBox"));
    state_->ai8_temperature_controller_group_->setProperty("ai8TemperatureControllerCard", true);
    configureTopLevelCard(state_->ai8_temperature_controller_group_);
    state_->ai8_temperature_controller_group_->setMinimumWidth(0);
    state_->ai8_temperature_controller_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *ai8Layout = new QVBoxLayout(state_->ai8_temperature_controller_group_);
    ai8Layout->setContentsMargins(1, 0, 1, 1);
    ai8Layout->setSpacing(0);

    auto *ai8TitleBar = new QWidget(state_->ai8_temperature_controller_group_);
    ai8TitleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    ai8TitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *ai8TitleLayout = new QHBoxLayout(ai8TitleBar);
    ai8TitleLayout->setContentsMargins(8, 2, 8, 2);
    ai8TitleLayout->setSpacing(8);
    QWidget *ai8TitleCluster = nullptr;
    state_->ai8_temperature_controller_inline_title_lbl_ = createSectionTitleCluster(
        ai8TitleBar,
        QStringLiteral("thermometer"),
        kMainPageButtonHeight,
        &ai8TitleCluster);
    const QString ai8Title = state_->is_english_
        ? QStringLiteral("AI-8 Series Multi-loop Temperature Controller")
        : QStringLiteral("AI-8 系列多回路智能温控器");
    state_->ai8_temperature_controller_inline_title_lbl_->setText(
        QStringLiteral("%1 ·").arg(ai8Title));
    ai8TitleLayout->addWidget(ai8TitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);

    state_->ai8_temperature_title_port_combo_ = createSingleLevelPopupComboBox(ai8TitleBar, false);
    // Match the application menu's symmetric shadow instead of the extended
    // bottom shadow used by ordinary single-level popups.
    auto *ai8Popup = static_cast<VaporView::SingleLevelPopupComboBox *>(state_->ai8_temperature_title_port_combo_)->popupMenu();
    ai8Popup->setBottomShadowMargin(kFloatingMenuShadowMarginPx);
    // Windows' menu style adds a hard shadow underneath the custom painting.
    // Keep only our title-menu shadow, without changing the application style.
    auto *popupStyle = QStyleFactory::create(QStringLiteral("Fusion"));
    popupStyle->setParent(ai8Popup);
    ai8Popup->setStyle(popupStyle);
    state_->ai8_temperature_title_port_combo_->setObjectName(QStringLiteral("ai8TitlePortCombo"));
    state_->ai8_temperature_title_port_combo_->setEditable(false);
    state_->ai8_temperature_title_port_combo_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    state_->ai8_temperature_title_port_combo_->setFixedHeight(kMainPageButtonHeight);
    state_->ai8_temperature_title_port_combo_->setCursor(Qt::PointingHandCursor);
    state_->ai8_temperature_title_port_combo_->setFocusPolicy(Qt::TabFocus);
    connect(state_->ai8_temperature_title_port_combo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int index) {
                updateAi8TemperatureTitlePortAppearance();
                if (!state_->device_config_.ai8_temperature_port_combo || index < 0)
                {
                    return;
                }
                const QString selectedPort =
                    state_->ai8_temperature_title_port_combo_->itemData(index).toString().trimmed();
                if (localSerialPortComboValue(state_->device_config_.ai8_temperature_port_combo) != selectedPort)
                {
                    setLocalSerialPortComboText(
                        state_->device_config_.ai8_temperature_port_combo,
                        selectedPort);
                }
            });
    refreshAi8TemperatureTitlePortOptions(
        getAvailablePorts(),
        localSerialPortComboValue(state_->device_config_.ai8_temperature_port_combo));
    ai8TitleLayout->addWidget(state_->ai8_temperature_title_port_combo_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    state_->ai8_temperature_title_action_btn_ = createTemperatureTitleActionButton(
        ai8TitleBar,
        QStringLiteral("ai8TitleActionButton"),
        VaporView::SkyDeviceId::Ai8TemperatureController);
    connect(state_->ai8_temperature_title_action_btn_, &QToolButton::clicked, this, [this]() {
        const VaporView::DeviceState state =
            homeDeviceActionState(VaporView::SkyDeviceId::Ai8TemperatureController);
        if (state == VaporView::DeviceState::Connecting ||
            state == VaporView::DeviceState::Reconnecting ||
            state == VaporView::DeviceState::Disabled)
        {
            return;
        }
        triggerHomeDeviceAction(VaporView::SkyDeviceId::Ai8TemperatureController);
    });
    ai8TitleLayout->addWidget(state_->ai8_temperature_title_action_btn_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    state_->ai8_temperature_title_status_lbl_ = new QLabel(ai8TitleBar);
    state_->ai8_temperature_title_status_lbl_->setObjectName(QStringLiteral("ai8TitleOutputStatusLabel"));
    state_->ai8_temperature_title_status_lbl_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    state_->ai8_temperature_title_status_lbl_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    ai8TitleLayout->addWidget(state_->ai8_temperature_title_status_lbl_, 0, Qt::AlignVCenter | Qt::AlignLeft);
    auto *ai8DeviceSetpointLabel = new QLabel(ai8TitleBar);
    ai8DeviceSetpointLabel->setObjectName(QStringLiteral("ai8DeviceSetpointStatusLabel"));
    ai8DeviceSetpointLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    ai8TitleLayout->addWidget(ai8DeviceSetpointLabel, 0, Qt::AlignVCenter | Qt::AlignLeft);
    auto *ai8ProtocolStatusLabel = new Ai8StatusLabel(ai8TitleBar);
    ai8ProtocolStatusLabel->setObjectName(QStringLiteral("ai8ProtocolStatus"));
    ai8ProtocolStatusLabel->setProperty("protocolReady", false);
    ai8ProtocolStatusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ai8ProtocolStatusLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    ai8TitleLayout->addWidget(ai8ProtocolStatusLabel, 1);
    ai8Layout->addWidget(ai8TitleBar);

    state_->ai8_temperature_controller_panel_ = new Ai8TemperatureControllerPanel(
        state_->ai8_temperature_controller_group_);
    state_->ai8_temperature_controller_panel_->setProtocolStatusLabel(ai8ProtocolStatusLabel);
    state_->ai8_temperature_controller_panel_->setDeviceSetpointLabel(ai8DeviceSetpointLabel);
    connect(state_->ai8_temperature_controller_panel_,
            &Ai8TemperatureControllerPanel::readPageRequested,
            this,
            &MainWindow::onAi8ReadPageRequested);
    connect(state_->ai8_temperature_controller_panel_,
            &Ai8TemperatureControllerPanel::writePageRequested,
            this,
            &MainWindow::onAi8WritePageRequested);
    connect(state_->ai8_temperature_controller_panel_,
            &Ai8TemperatureControllerPanel::outputStatusChanged,
            this,
            [this]() {
                updateAi8TemperatureTitleStatus();
                updateTemperatureTitleButtonsState();
            });
    updateAi8TemperatureTitleStatus();
    ai8Layout->addWidget(state_->ai8_temperature_controller_panel_);

    state_->device_panel_coordinator_ = std::make_unique<DevicePanelCoordinator>(DevicePanelBindings{
        state_->epsilon_panel_,
        state_->gnss_panel_,
        state_->imu_panel_,
        state_->ptb_panel_,
        state_->hc2a_panel_,
        state_->lidar_panel_,
        state_->temperature_controller_panel_,
        state_->temperature_overview_panel_});

    state_->tcp_wave_group_ = new QGroupBox(this);
    state_->tcp_wave_group_->setObjectName("sensorGroupBox");
    configureTopLevelCard(state_->tcp_wave_group_);
    state_->tcp_wave_group_->setMinimumHeight(kTcpWaveCardMinHeight);
    state_->tcp_wave_group_->setFixedHeight(kTcpWaveCardMinHeight);
    state_->tcp_wave_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *tcpWaveLayout = new QVBoxLayout(state_->tcp_wave_group_);
    tcpWaveLayout->setContentsMargins(0, 0, 0, 0);
    tcpWaveLayout->setSpacing(0);

    if (!state_->water_profile_) state_->water_profile_ = std::make_shared<WaterProfileAccumulator>();
    state_->tcp_wave_panel_ = new TcpWavePanel(this, state_->water_profile_);
    using VaporView::Ground::Calibration::CalibrationService;
    const auto refreshWaterMeasurement = [this] {
        const auto view = state_->calibration_service_->view();
        auto *panel = state_->tcp_wave_panel_;
        std::array<QString, 2> selected;
        for (int channel = 0; channel < 2; ++channel) {
            const int wave = channel == 0 ? 1368 : 816;
            const auto& file = view.fileFor(wave);
            if (file.valid && file.project.wavelengths().contains(wave)) selected[channel] = file.filename;
        }
        panel->setWaterCalibrationFiles(view.measurementWavelengths, selected);
        panel->setWaterCalibration(view.selectionKey(), view.selectionNames(),
                                   view.selected.valid ? VaporView::WaterCalibrationUnits::integratedColumn : QString(),
                                   view.acquiring || view.locked || (isRemoteSkyMode() && state_->remote_recording_state_ != 0),
                                   view.error ? view.message : QString(),
                                   view.selected.valid ? VaporView::WaterCalibrationUnits::integratedColumn : QString());
        if (isRemoteSkyMode() && !view.locked && state_->remote_recording_state_ == 0 &&
            view.connected && view.selected.valid && state_->remote_sky_controller_->isOpen() &&
            state_->sent_preview_calibration_ != view.selectionKey()) {
            const auto payload = QJsonDocument(state_->calibration_service_->previewRuntime()).toJson(QJsonDocument::Compact);
            if (state_->remote_sky_controller_->sendCommand(VaporView::CommandId::SetWaterCalibration, payload))
                state_->sent_preview_calibration_ = view.selectionKey();
        }
        if (state_->flight_calibration_key_!=view.selectionKey()) {
            clearFlightMeasurements();
            state_->flight_calibration_key_=view.selectionKey();
        }
        if (!view.connected || state_->session_replay_) {
            panel->clearWaterSamples();
            return;
        }

    };
    connect(state_->calibration_service_.get(), &CalibrationService::waterSample, this,
        [this](int wavelength,const QString& key,const QString& id,quint64 time,double value,const QString& invalidReason) {
            if (state_->session_replay_ || !time || key!=state_->flight_calibration_key_) return;
            const bool local=wavelength==1368;
            auto& history=state_->flight_measurements_;
            history.fields[local ? FlightMeasurements::InSitu : FlightMeasurements::Column].add(time,value);
            const auto height=local ? history.altitude(time) : qQNaN();
            const double distance = local ? qQNaN() : history.fields[FlightMeasurements::Distance].nearest(time).value_or(qQNaN());
            state_->tcp_wave_panel_->appendWaterSample(local ? 0 : 1,id,qint64(time/1000),value,height,distance,invalidReason);
            if(local && std::isfinite(value) && !std::isfinite(height)) {
                auto& pending=state_->pending_profile_;
                pending.insert(time,{id,value});
                while(pending.size()>4096 || pending.lastKey()-pending.firstKey()>15*FlightMeasurements::toleranceUs)
                    pending.erase(pending.begin());
            }
        },Qt::QueuedConnection);
    connect(state_->calibration_service_.get(), &CalibrationService::changed, this, refreshWaterMeasurement, Qt::QueuedConnection);
    refreshWaterMeasurement();
    connect(state_->tcp_wave_panel_, &TcpWavePanel::waterCalibrationFileSelected, this,
            [this, refreshWaterMeasurement](int wavelength, const QString &filePath) {
        state_->calibration_service_->selectWaveFile(wavelength, filePath,
            [this, refreshWaterMeasurement](const QString &error) {
                if (error.isEmpty()) return;
                QMetaObject::invokeMethod(this, [this, refreshWaterMeasurement, error] {
                    refreshWaterMeasurement();
                    const bool english = state_->is_english_;
                    QMessageBox::warning(this,
                        english ? QStringLiteral("Calibration File") : QStringLiteral("定标文件"),
                        error);
                }, Qt::QueuedConnection);
            });
    });
    state_->tcp_wave_panel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    connect(state_->tcp_wave_panel_, &TcpWavePanel::connectionEndpointChanged,
            this, [this](const QString&, int) {
                syncDeviceConfigTcpWaveEndpointFromPanel();
            });
    connect(state_->tcp_wave_panel_, &TcpWavePanel::rawWaveFrameReady,
            this, &MainWindow::onTcpRawWaveFrameReady);
    connect(state_->tcp_wave_panel_, &TcpWavePanel::connectionStateChanged, this, [this](bool connected) {
        if (state_->local_connection_coordinator_)
        {
            state_->local_connection_coordinator_->waveformStateChanged(connected);
        }
        if (isUiTestMode())
        {
            state_->ui_test_model_->setDeviceState(
                VaporView::SkyDeviceId::WaveTcp,
                connected ? VaporView::DeviceState::Connected : VaporView::DeviceState::Disconnected);
        }
        if (!isRemoteSkyMode())
        {
            updateConnectionStatus(anyLocalDeviceConnected());
        }
        updateRecordingActionStates();
        updateHomeDeviceStatusCapsules();
    });
    connect(state_->tcp_wave_panel_, &TcpWavePanel::remoteWaveTcpConnectionRequested, this, [this](bool connectRequested) {
        requestRemoteWaveTcpConnection(connectRequested,
                                       state_->tcp_wave_panel_->host(),
                                       state_->tcp_wave_panel_->port());
    });
    connect(state_->tcp_wave_panel_, &TcpWavePanel::fpgaSamplingSettingsRequested, this, [this] {
        if (!state_->main_page_stack_ || !state_->fpga_page_) return;
        state_->main_page_stack_->setCurrentWidget(state_->fpga_page_);
        if (state_->fpga_nav_btn_) state_->fpga_nav_btn_->setChecked(true);
        updateSidebarNavIcons();
        updateCustomTitleBarTexts();
        state_->fpga_page_->selectSamplingTab();
    });
    connect(state_->tcp_wave_panel_, &TcpWavePanel::fpgaAcquisitionRequested,
            this, &MainWindow::requestHomeFpgaWaveAction);
    connect(state_->tcp_wave_panel_, &TcpWavePanel::remotePeakSearchRangeRequested,
            this, &MainWindow::sendRemotePeakSearchRange);
    connect(state_->tcp_wave_panel_, &TcpWavePanel::preferredPanelHeightChanged,
            this, &MainWindow::updateResponsiveHomeLayout);
    syncDeviceConfigTcpWaveEndpointFromPanel();
    tcpWaveLayout->addWidget(state_->tcp_wave_panel_);
    state_->main_layout_->addWidget(state_->tcp_wave_group_, 0);
    state_->main_layout_->addStretch(1);
}

void MainWindow::setupLogPanel()
{
    state_->log_side_panel_ = createShrinkablePanel(this);
    state_->log_side_panel_->setObjectName(QStringLiteral("logSidePanel"));
    state_->log_side_panel_->setAttribute(Qt::WA_StyledBackground, true);
    state_->log_side_panel_->setAutoFillBackground(true);
    state_->log_side_panel_->setMouseTracking(true);
    state_->log_side_panel_->installEventFilter(this);
    state_->log_side_panel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *logSideLayout = new QVBoxLayout(state_->log_side_panel_);
    // Match the main page's shadow-safe inset on the right side of the
    // scrollbar so both adjacent top-level card shadows have room to breathe.
    logSideLayout->setContentsMargins(kMainContentRightSidebarInset,
                                      kTopLevelCardOuterVerticalInset,
                                      0,
                                      kTopLevelCardOuterVerticalInset);
    logSideLayout->setSpacing(kTopLevelCardGap);

    state_->recording_status_card_ = new QFrame(state_->log_side_panel_);
    state_->recording_status_card_->setObjectName(QStringLiteral("recordingStatusCard"));
    configureTopLevelCard(state_->recording_status_card_);
    state_->recording_status_card_->setFrameShape(QFrame::NoFrame);
    state_->recording_status_card_->setAttribute(Qt::WA_StyledBackground, true);
    state_->recording_status_card_->setAutoFillBackground(true);
    state_->recording_status_card_->setMinimumWidth(0);
    state_->recording_status_card_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    auto *recordingCardLayout = new QVBoxLayout(state_->recording_status_card_);
    recordingCardLayout->setContentsMargins(1, 1, 1, 1);
    recordingCardLayout->setSpacing(0);

    auto *recordingTitleBar = new QWidget(state_->recording_status_card_);
    recordingTitleBar->setObjectName("sectionTitleBar");
    recordingTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *recordingTitleLayout = new QHBoxLayout(recordingTitleBar);
    recordingTitleLayout->setContentsMargins(8, 2, 8, 2);
    recordingTitleLayout->setSpacing(8);

    QWidget *recordingTitleCluster = nullptr;
    state_->recording_status_title_lbl_ = createSectionTitleCluster(recordingTitleBar,
                                                            QStringLiteral("pencil"),
                                                            kMainPageButtonHeight,
                                                            &recordingTitleCluster);
    recordingTitleLayout->addWidget(recordingTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    recordingTitleLayout->addStretch(1);
    recordingCardLayout->addWidget(recordingTitleBar);

    auto *recordingBody = new QWidget(state_->recording_status_card_);
    recordingBody->setObjectName(QStringLiteral("recordingStatusBody"));
    recordingBody->setAttribute(Qt::WA_StyledBackground, true);
    recordingBody->setAutoFillBackground(true);
    auto *recordingStatusLayout = new QVBoxLayout(recordingBody);
    recordingStatusLayout->setContentsMargins(6, 8, 6, 4);
    recordingStatusLayout->setSpacing(0);

    state_->recording_status_view_ = new RecordingStatusView(recordingBody);
    recordingStatusLayout->addWidget(state_->recording_status_view_);
    auto *details = new QToolButton(recordingBody);
    state_->recording_channel_details_ = details;
    details->setObjectName(QStringLiteral("recordingChannelDetails"));
    details->setAutoRaise(true);
    details->hide();
    recordingStatusLayout->addWidget(details, 0, Qt::AlignLeft);
    connect(details, &QToolButton::clicked, this, [this] {
        const auto status = state_->recording_service_->status();
        if (status.sessionDirectory.isEmpty() || status.sessionOpen) return;
        onOpenSessionViewerClicked();
        state_->session_viewer_window_->setCurrentPage(SessionViewerWindow::Page::Data);
        state_->session_viewer_window_->openSessionPath(status.sessionDirectory);
    });
    recordingCardLayout->addWidget(recordingBody);
    logSideLayout->addWidget(state_->recording_status_card_, 0);

    state_->log_group_ = new QFrame(state_->log_side_panel_);
    state_->log_group_->setObjectName("logPanelFrame");
    configureTopLevelCard(state_->log_group_);
    state_->log_group_->setFrameShape(QFrame::NoFrame);
    state_->log_group_->setAttribute(Qt::WA_StyledBackground, true);
    state_->log_group_->setAutoFillBackground(true);
    state_->log_group_->setMinimumWidth(0);
    state_->log_group_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto *log_layout = new QVBoxLayout(state_->log_group_);
    log_layout->setContentsMargins(1, 1, 1, 1);
    log_layout->setSpacing(0);

    auto *logTitleBar = new QWidget(state_->log_group_);
    logTitleBar->setObjectName("sectionTitleBar");
    logTitleBar->setFixedHeight(kMainPageTitleBarHeight);
    auto *logTitleLayout = new QHBoxLayout(logTitleBar);
    logTitleLayout->setContentsMargins(8, 2, 8, 2);
    logTitleLayout->setSpacing(8);

    QWidget *logTitleCluster = nullptr;
    state_->log_inline_title_lbl_ = createSectionTitleCluster(logTitleBar,
                                                        QStringLiteral("scroll-text"),
                                                        kMainPageButtonHeight,
                                                        &logTitleCluster);
    logTitleLayout->addWidget(logTitleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    logTitleLayout->addStretch(1);
    auto *logTitleActions = new QWidget(logTitleBar);
    logTitleActions->setObjectName(QStringLiteral("logTitleActions"));
    auto *logTitleActionsLayout = new QHBoxLayout(logTitleActions);
    logTitleActionsLayout->setContentsMargins(0, 0, 0, 0);
    logTitleActionsLayout->setSpacing(0);
    state_->log_search_menu_ = new QMenu(logTitleBar);
    state_->log_search_menu_->setObjectName(QStringLiteral("logSearchMenu"));
    auto *searchWidgetAction = new QWidgetAction(state_->log_search_menu_);
    auto *searchPopup = new QWidget(state_->log_search_menu_);
    searchPopup->setObjectName(QStringLiteral("logSearchPopup"));
    auto *searchPopupLayout = new QHBoxLayout(searchPopup);
    searchPopupLayout->setContentsMargins(10, 8, 10, 8);
    searchPopupLayout->setSpacing(0);
    state_->log_search_edit_ = new QLineEdit(searchPopup);
    state_->log_search_edit_->setObjectName(QStringLiteral("logSearchEdit"));
    state_->log_search_edit_->setClearButtonEnabled(true);
    state_->log_search_edit_->setMinimumWidth(scalePixels(190));
    state_->log_search_edit_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(state_->log_search_edit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (state_->log_filter_proxy_)
        {
            state_->log_filter_proxy_->setSearchText(text);
        }
        updateLogFollowState();
    });
    searchPopupLayout->addWidget(state_->log_search_edit_);
    searchWidgetAction->setDefaultWidget(searchPopup);
    state_->log_search_menu_->addAction(searchWidgetAction);
    state_->log_search_btn_ = new QToolButton(logTitleActions);
    state_->log_search_btn_->setObjectName(QStringLiteral("titleBarButton"));
    state_->log_search_btn_->setAccessibleName(QStringLiteral("logSearchButton"));
    state_->log_search_btn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    state_->log_search_btn_->setAutoRaise(false);
    state_->log_search_btn_->setFocusPolicy(Qt::NoFocus);
    state_->log_search_btn_->setProperty(kTitleBarHoverProperty, false);
    configureHoverParticipant(state_->log_search_btn_, kTitleBarHoverParticipantProperty, this);
    state_->log_search_btn_->setIcon(createLogSearchIcon());
    state_->log_search_btn_->setFixedSize(kMainPageButtonHeight, kMainPageButtonHeight);
    state_->log_search_btn_->setIconSize(QSize(kMainPageButtonHeight - 12, kMainPageButtonHeight - 12));
    connect(state_->log_search_btn_, &QToolButton::clicked, this, [this]() {
        if (!state_->log_search_btn_ || !state_->log_search_menu_ || !state_->log_search_edit_)
        {
            return;
        }
        if (state_->log_search_menu_->isVisible())
        {
            state_->log_search_menu_->hide();
            state_->log_search_btn_->setDown(false);
            return;
        }
        state_->log_search_btn_->setDown(true);
        updateLogFilterAction();
        const QSize menuSize = state_->log_search_menu_->sizeHint();
        const QPoint anchor = state_->log_search_btn_->mapToGlobal(
            QPoint(state_->log_search_btn_->width(), state_->log_search_btn_->height()));
        state_->log_search_menu_->popup(QPoint(anchor.x() - menuSize.width(), anchor.y() + scalePixels(4)));
        QTimer::singleShot(0, state_->log_search_edit_, [edit = state_->log_search_edit_]() {
            edit->setFocus(Qt::PopupFocusReason);
            edit->selectAll();
        });
    });
    connect(state_->log_search_menu_, &QMenu::aboutToHide, state_->log_search_btn_, [button = state_->log_search_btn_]() {
        QTimer::singleShot(0, button, [button]() {
            button->setDown(false);
            button->setChecked(false);
            button->setProperty("titleBarHover", false);
            button->clearFocus();
            button->style()->unpolish(button);
            button->style()->polish(button);
            button->update();
        });
    });
    logTitleActionsLayout->addWidget(state_->log_search_btn_, 0, Qt::AlignVCenter);
    state_->log_filter_btn_ = new QToolButton(logTitleActions);
    state_->log_filter_btn_->setObjectName(QStringLiteral("titleBarButton"));
    state_->log_filter_btn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    state_->log_filter_btn_->setAutoRaise(false);
    state_->log_filter_btn_->setFocusPolicy(Qt::NoFocus);
    state_->log_filter_btn_->setProperty(kTitleBarHoverProperty, false);
    configureHoverParticipant(state_->log_filter_btn_, kTitleBarHoverParticipantProperty, this);
    state_->log_filter_btn_->setIcon(createLogFilterIcon());
    state_->log_filter_btn_->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0px; height: 0px; }"));
    state_->log_filter_btn_->setPopupMode(QToolButton::DelayedPopup);
    if (state_->log_filter_menu_)
    {
        connect(state_->log_filter_btn_, &QToolButton::clicked, this, [this]() {
            if (!state_->log_filter_btn_ || !state_->log_filter_menu_)
            {
                return;
            }
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const qint64 lastHideMs = state_->log_filter_btn_->property("logFilterMenuHideMs").toLongLong();
            if (state_->log_filter_menu_->isVisible() || (lastHideMs > 0 && nowMs - lastHideMs < 250))
            {
                state_->log_filter_menu_->hide();
                state_->log_filter_btn_->setDown(false);
                return;
            }
            state_->log_filter_btn_->setDown(true);
            updateLogFilterAction();
            state_->log_filter_menu_->popupFrom(state_->log_filter_btn_, SingleLevelPopupAnchor::Right);
        });
        connect(state_->log_filter_menu_, &QMenu::aboutToHide, state_->log_filter_btn_, [button = state_->log_filter_btn_]() {
            button->setProperty("logFilterMenuHideMs", QDateTime::currentMSecsSinceEpoch());
            QTimer::singleShot(0, button, [button]() {
                button->setDown(false);
                button->setChecked(false);
                button->setProperty("titleBarHover", false);
                button->clearFocus();
                button->style()->unpolish(button);
                button->style()->polish(button);
                button->update();
            });
        });
    }
    state_->log_filter_btn_->setFixedSize(kMainPageButtonHeight, kMainPageButtonHeight);
    state_->log_filter_btn_->setIconSize(QSize(kMainPageButtonHeight - 12, kMainPageButtonHeight - 12));
    logTitleActionsLayout->addWidget(state_->log_filter_btn_, 0, Qt::AlignVCenter);
    state_->log_clear_btn_ = createTitleBarActionButton(state_->clear_log_action_, logTitleActions);
    state_->log_clear_btn_->setFixedSize(kMainPageButtonHeight, kMainPageButtonHeight);
    state_->log_clear_btn_->setIconSize(QSize(kMainPageButtonHeight - 12, kMainPageButtonHeight - 12));
    logTitleActionsLayout->addWidget(state_->log_clear_btn_, 0, Qt::AlignVCenter);
    logTitleLayout->addWidget(logTitleActions, 0, Qt::AlignVCenter | Qt::AlignRight);
    log_layout->addWidget(logTitleBar);

    state_->epsilon_reconfigure_progress_row_ = new QWidget(state_->log_group_);
    state_->epsilon_reconfigure_progress_row_->setObjectName(
        QStringLiteral("epsilonReconfigureProgressRow"));
    state_->epsilon_reconfigure_progress_row_->setVisible(false);
    auto *epsilonProgressLayout = new QHBoxLayout(state_->epsilon_reconfigure_progress_row_);
    epsilonProgressLayout->setContentsMargins(8, 4, 8, 4);
    epsilonProgressLayout->setSpacing(8);
    state_->epsilon_reconfigure_progress_label_ =
        new QLabel(state_->epsilon_reconfigure_progress_row_);
    state_->epsilon_reconfigure_progress_label_->setObjectName(
        QStringLiteral("epsilonReconfigureProgressLabel"));
    state_->epsilon_reconfigure_progress_label_->setSizePolicy(
        QSizePolicy::Preferred, QSizePolicy::Preferred);
    epsilonProgressLayout->addWidget(state_->epsilon_reconfigure_progress_label_,
                                     0,
                                     Qt::AlignVCenter | Qt::AlignLeft);
    state_->epsilon_reconfigure_progress_bar_ =
        new QProgressBar(state_->epsilon_reconfigure_progress_row_);
    state_->epsilon_reconfigure_progress_bar_->setObjectName(
        QStringLiteral("epsilonReconfigureProgressBar"));
    state_->epsilon_reconfigure_progress_bar_->setRange(0, 100);
    state_->epsilon_reconfigure_progress_bar_->setTextVisible(false);
    state_->epsilon_reconfigure_progress_bar_->setFixedHeight(scalePixels(8));
    state_->epsilon_reconfigure_progress_bar_->setMinimumWidth(scalePixels(72));
    state_->epsilon_reconfigure_progress_bar_->setSizePolicy(
        QSizePolicy::Expanding, QSizePolicy::Fixed);
    epsilonProgressLayout->addWidget(state_->epsilon_reconfigure_progress_bar_,
                                     1,
                                     Qt::AlignVCenter);
    log_layout->addWidget(state_->epsilon_reconfigure_progress_row_);

    state_->log_new_entries_row_ = new QWidget(state_->log_group_);
    state_->log_new_entries_row_->setObjectName(QStringLiteral("logNewEntriesRow"));
    state_->log_new_entries_row_->setVisible(false);
    auto *logNewEntriesLayout = new QHBoxLayout(state_->log_new_entries_row_);
    logNewEntriesLayout->setContentsMargins(8, 6, 8, 4);
    logNewEntriesLayout->setSpacing(0);
    state_->log_new_entries_btn_ = new QPushButton(state_->log_new_entries_row_);
    state_->log_new_entries_btn_->setObjectName(QStringLiteral("logNewEntriesButton"));
    state_->log_new_entries_btn_->setVisible(false);
    state_->log_new_entries_btn_->setFixedHeight(kMainPageButtonHeight - 6);
    connect(state_->log_new_entries_btn_, &QPushButton::clicked, this, &MainWindow::scrollLogViewToBottom);
    logNewEntriesLayout->addWidget(state_->log_new_entries_btn_, 0, Qt::AlignLeft | Qt::AlignVCenter);
    logNewEntriesLayout->addStretch(1);
    log_layout->addWidget(state_->log_new_entries_row_);

    state_->log_model_ = new VaporView::Ground::Main::UiLogModel(this);
    state_->log_model_->setHideSourceCategory(state_->log_hide_source_category_enabled_);
    state_->log_filter_proxy_ = new VaporView::Ground::Main::UiLogFilterProxyModel(this);
    state_->log_filter_proxy_->setSourceModel(state_->log_model_);
    state_->log_filter_proxy_->setViewMode(state_->log_view_mode_);
    state_->log_item_delegate_ = new VaporView::Ground::Main::UiLogItemDelegate(this);
    state_->log_list_view_ = new QListView(state_->log_group_);
    state_->log_list_view_->setObjectName(QStringLiteral("logListView"));
    state_->log_list_view_->setModel(state_->log_filter_proxy_);
    state_->log_list_view_->setItemDelegate(state_->log_item_delegate_);
    state_->log_list_view_->setFrameShape(QFrame::NoFrame);
    state_->log_list_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    state_->log_list_view_->setSelectionMode(QAbstractItemView::SingleSelection);
    state_->log_list_view_->setUniformItemSizes(false);
    state_->log_list_view_->setResizeMode(QListView::Adjust);
    state_->log_list_view_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    state_->log_list_view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    state_->log_list_view_->setWordWrap(true);
    state_->log_list_view_->setMinimumWidth(0);
    state_->log_list_view_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    if (state_->log_list_view_->viewport())
    {
        state_->log_list_view_->viewport()->installEventFilter(this);
    }
    connect(state_->log_list_view_, &QListView::clicked, this, [this](const QModelIndex& index) {
        if (!state_->log_list_view_)
        {
            return;
        }
        const bool pressedWasSelected =
            state_->log_list_view_->property("vaporViewLogPressedWasSelected").toBool();
        const int pressedRow =
            state_->log_list_view_->property("vaporViewLogPressedRow").toInt();
        if (pressedWasSelected && index.isValid() && pressedRow == index.row())
        {
            if (QItemSelectionModel *selection = state_->log_list_view_->selectionModel())
            {
                selection->clearSelection();
                selection->clearCurrentIndex();
            }
        }
        state_->log_list_view_->setProperty("vaporViewLogPressedWasSelected", false);
        state_->log_list_view_->setProperty("vaporViewLogPressedRow", -1);
    });
    if (QScrollBar *scrollBar = state_->log_list_view_->verticalScrollBar())
    {
        connect(scrollBar, &QScrollBar::valueChanged, this, [this]() {
            updateLogFollowState();
        });
    }
    log_layout->addWidget(state_->log_list_view_);
    state_->log_flush_timer_ = new QTimer(this);
    state_->log_flush_timer_->setSingleShot(true);
    state_->log_flush_timer_->setInterval(kUiLogBatchIntervalMs);
    state_->log_flush_timer_->setTimerType(Qt::CoarseTimer);
    connect(state_->log_flush_timer_, &QTimer::timeout, this, &MainWindow::flushPendingUiLogRecords);
    state_->epsilon_reconfigure_progress_timer_ = new QTimer(this);
    state_->epsilon_reconfigure_progress_timer_->setInterval(500);
    state_->epsilon_reconfigure_progress_timer_->setTimerType(Qt::CoarseTimer);
    connect(state_->epsilon_reconfigure_progress_timer_,
            &QTimer::timeout,
            this,
            &MainWindow::updateEpsilonReconfigureProgress);
    updateLogFilterAction();
    updateLogUnreadUi();
    flushPendingUiLogRecords();
    logSideLayout->addWidget(state_->log_group_, 1);
    state_->log_side_panel_->setMinimumWidth(minimumLogSidePanelWidth());
}
