#include "ground/navigation/CombinationNavigationPage.h"

#include "ground/navigation/EpsilonConfigPanel.h"
#include "ground/navigation/SatelliteSignalPanel.h"
#include "ground/rtk/RtkConfigDialog.h"
#include "ground/widgets/NavigationTabs.h"
#include "shared/theme/AppTheme.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QEvent>
#include <QFocusEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyleOptionButton>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <utility>

namespace VaporView::Ground::Navigation
{
namespace
{
constexpr int kPageHorizontalInset = 18;
constexpr int kPageVerticalInset = 4;
constexpr int kSectionGap = 12;
constexpr int kNavigationBarHeight = Widgets::NavigationMetrics::baseHeight;
constexpr int kNavigationRowHeight = kNavigationBarHeight + (kPageVerticalInset * 2);

void prepareStackPageForShow(QStackedWidget *stack, QWidget *page)
{
    if (!stack || !page)
    {
        return;
    }

    const QRect targetGeometry = stack->contentsRect();
    if (targetGeometry.isEmpty())
    {
        return;
    }

    if (page->geometry() != targetGeometry)
    {
        page->setGeometry(targetGeometry);
    }
    if (QLayout *pageLayout = page->layout())
    {
        pageLayout->invalidate();
        pageLayout->activate();
    }
    page->updateGeometry();
}

void settleStackPageForShow(QStackedWidget *stack, QWidget *page)
{
    prepareStackPageForShow(stack, page);
    // Settle child size hints before their parents consume them. A parent-first
    // pass leaves the RTK card row with another layout request after painting resumes.
    const auto children = page->findChildren<QObject *>();
    for (auto child = children.crbegin(); child != children.crend(); ++child)
    {
        QCoreApplication::sendPostedEvents(*child, QEvent::LayoutRequest);
    }
    QCoreApplication::sendPostedEvents(page, QEvent::LayoutRequest);
    prepareStackPageForShow(stack, page);
}

void prepareStyledBackground(QWidget *widget)
{
    if (!widget)
    {
        return;
    }
    widget->setAttribute(Qt::WA_StyledBackground, true);
    widget->setAutoFillBackground(true);
}

class CombinationNavigationSectionButton final : public Widgets::NavigationButton
{
public:
    using Widgets::NavigationButton::NavigationButton;

    QSize sizeHint() const override
    {
        QSize hint = minimumSizeHint();
        if (parentWidget() && !property("combinedNavigationEntry").toBool())
        {
            for (auto *button : parentWidget()->findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly))
                hint.setWidth(std::max(hint.width(), button->fontMetrics().horizontalAdvance(button->text()) + 22));
        }
        return hint;
    }

    QSize minimumSizeHint() const override
    {
        if (property("combinedNavigationEntry").toBool()) return metrics.itemSize(text());
        QSize hint = QPushButton::sizeHint();
        hint.setWidth(std::max(92, fontMetrics().horizontalAdvance(text()) + 22));
        return hint;
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        QStyleOptionButton option;
        initStyleOption(&option);
        option.state &= ~QStyle::State_HasFocus;
        const QString buttonText = option.text;
        option.text.clear();

        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        if (buttonText.isEmpty())
        {
            return;
        }

        if (property("combinedNavigationEntry").toBool()) painter.setFont(labelFont());
        const QRectF textBounds = QFontMetricsF(painter.font()).tightBoundingRect(buttonText);
        const QRectF buttonRect(rect());
        const QPointF baseline(buttonRect.center().x() - textBounds.center().x(),
                               buttonRect.center().y() - textBounds.center().y());
        const bool dark = VaporView::isDarkThemeEnabled();
        const auto accent = dark ? AppThemeColor::Primary : AppThemeColor::PrimaryHover;
        const bool combined = property("combinedNavigationEntry").toBool();
        const auto foreground = combined
            ? (isChecked() || underMouse() ? accent : AppThemeColor::Text)
            : (isChecked() ? AppThemeColor::Primary : AppThemeColor::White);
        painter.setPen(appThemeColor(isEnabled() ? foreground : AppThemeColor::TextDisabled, dark));
        painter.drawText(baseline, buttonText);

        if (isEnabled() && keyboard_focus_indicator_visible_)
        {
            painter.setPen(QPen(VaporView::appThemeColor(VaporView::AppThemeColor::Focus, dark), 1.0));
            painter.setBrush(Qt::NoBrush);
            const QRectF focusRect = buttonRect.adjusted(1.5, 1.5, -1.5, -1.5);
            const qreal radius = combined ? metrics.radius() : 12.5;
            painter.drawRoundedRect(focusRect, radius, radius);
        }
    }

    void focusInEvent(QFocusEvent *event) override
    {
        QPushButton::focusInEvent(event);
        // These navigation entries are individual tab stops even though the
        // button group allows only one selected page.
        if (auto *navigationGroup = group())
            for (auto *entry : navigationGroup->buttons())
                entry->setFocusPolicy(Qt::TabFocus);
        const Qt::FocusReason reason = event ? event->reason() : Qt::OtherFocusReason;
        setKeyboardFocusIndicatorVisible(reason == Qt::TabFocusReason ||
                                         reason == Qt::BacktabFocusReason ||
                                         reason == Qt::ShortcutFocusReason);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        QPushButton::focusOutEvent(event);
        setKeyboardFocusIndicatorVisible(false);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (QWidget *focusWidget = QApplication::focusWidget();
            focusWidget && focusWidget != this && focusWidget->window() == window())
        {
            focusWidget->clearFocus();
        }
        clearTrackKeyboardFocusIndicators();
        setKeyboardFocusIndicatorVisible(false);
        QPushButton::mousePressEvent(event);
        clearTrackKeyboardFocusIndicators();
        setKeyboardFocusIndicatorVisible(false);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QPushButton::mouseReleaseEvent(event);
        clearTrackKeyboardFocusIndicators();
        setKeyboardFocusIndicatorVisible(false);
    }

private:
    void clearTrackKeyboardFocusIndicators()
    {
        if (QWidget *track = parentWidget())
        {
            const auto children = track->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
            for (QWidget *child : children)
            {
                if (auto *button = dynamic_cast<CombinationNavigationSectionButton *>(child))
                {
                    button->setKeyboardFocusIndicatorVisible(false);
                }
            }
        }
    }

    void setKeyboardFocusIndicatorVisible(bool visible)
    {
        setProperty("combinationNavigationKeyboardFocus", visible);
        if (keyboard_focus_indicator_visible_ == visible)
        {
            return;
        }
        keyboard_focus_indicator_visible_ = visible;
        update();
    }

    bool keyboard_focus_indicator_visible_ = false;
};

} // namespace

QPushButton *createNavigationSectionButton(QWidget *parent)
{
    auto *button = new CombinationNavigationSectionButton(parent);
    button->setCheckable(true);
    button->setAutoDefault(false);
    button->setDefault(false);
    button->setFlat(true);
    button->setFocusPolicy(Qt::TabFocus);
    button->setCursor(Qt::PointingHandCursor);
    button->setMinimumHeight(0);
    button->setContentsMargins(0, 0, 0, 0);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    return button;
}

CombinationNavigationPage::CombinationNavigationPage(QWidget *differentialPage, QWidget *parent)
    : QWidget(parent)
    , differential_page_(differentialPage)
{
    Q_ASSERT(differential_page_ != nullptr);
    setObjectName(QStringLiteral("combinationNavigationPage"));
    prepareStyledBackground(this);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto *rootLayout = new QGridLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto *navigationRow = new QWidget(this);
    navigation_row_ = navigationRow;
    navigationRow->setObjectName(QStringLiteral("combinationNavigationNavigationRow"));
    prepareStyledBackground(navigationRow);
    navigationRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *navigationRowLayout = new QHBoxLayout(navigationRow);
    navigationRowLayout->setContentsMargins(kPageHorizontalInset,
                                            kPageVerticalInset,
                                            kPageHorizontalInset,
                                            kPageVerticalInset);
    navigationRowLayout->setSpacing(0);

    auto *navigationBar = new QFrame(navigationRow);
    navigationBar->setObjectName(QStringLiteral("combinationNavigationNavigationBar"));
    navigationBar->setFixedHeight(kNavigationBarHeight);
    navigationBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *navigationBarLayout = new QHBoxLayout(navigationBar);
    navigationBarLayout->setSpacing(0);

    auto *navigationTrack = new QFrame(navigationBar);
    navigationTrack->setObjectName(QStringLiteral("combinationNavigationNavigationTrack"));
    navigationTrack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    navigation_track_ = navigationTrack;
    navigationBarLayout->addWidget(navigationTrack);

    auto *navigationLayout = new QHBoxLayout(navigationTrack);
    navigationLayout->setContentsMargins(0, 0, 0, 0);
    navigationTrack->setProperty("nestedNavigationTrack", true);

    section_group_ = new QButtonGroup(this);
    section_group_->setExclusive(true);
    auto createSectionButton = [this, navigationTrack, navigationLayout](
                                   const QString& objectName,
                                   Section section) {
        auto *button = createNavigationSectionButton(navigationTrack);
        button->setObjectName(objectName);
        button->setProperty("combinedNavigationEntry", true);
        section_group_->addButton(button, static_cast<int>(section));
        navigationLayout->addWidget(button);
        return button;
    };

    status_button_ = createSectionButton(
        QStringLiteral("combinationNavigationStatusButton"), Section::Status);
    differential_button_ = createSectionButton(
        QStringLiteral("combinationNavigationDifferentialButton"), Section::Differential);
    satellite_button_ = createSectionButton(
        QStringLiteral("combinationNavigationSatelliteButton"), Section::Satellites);
    status_button_->raise();
    differential_button_->raise();
    navigationRowLayout->addWidget(navigationBar, 0, Qt::AlignLeft | Qt::AlignVCenter);

    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("combinationNavigationStack"));
    prepareStyledBackground(stack_);
    stack_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    status_page_ = createStatusPage();

    epsilon_page_ = new QWidget(stack_);
    epsilon_page_->setObjectName(QStringLiteral("combinationNavigationEpsilonPage"));
    prepareStyledBackground(epsilon_page_);
    auto *epsilonPageLayout = new QVBoxLayout(epsilon_page_);
    epsilonPageLayout->setContentsMargins(0, 0, 0, 0);
    epsilonPageLayout->setSpacing(0);
    auto *epsilonScrollArea = new QScrollArea(epsilon_page_);
    epsilonScrollArea->setObjectName(QStringLiteral("epsilonConfigScrollArea"));
    epsilonScrollArea->viewport()->setObjectName(QStringLiteral("epsilonConfigViewport"));
    prepareStyledBackground(epsilonScrollArea->viewport());
    epsilonScrollArea->setWidgetResizable(true);
    epsilonScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Reserve the rail across all sub-pages so switching pages never changes
    // the available card width for a frame while the scrollbar range settles.
    epsilonScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    epsilonScrollArea->setFrameShape(QFrame::NoFrame);
    epsilonScrollArea->setMinimumWidth(0);
    epsilonScrollArea->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto *epsilonContent = new QWidget(epsilonScrollArea);
    epsilonContent->setObjectName(QStringLiteral("epsilonConfigContent"));
    prepareStyledBackground(epsilonContent);
    auto *epsilonContentLayout = new QVBoxLayout(epsilonContent);
    epsilonContentLayout->setContentsMargins(kPageHorizontalInset,
                                             kNavigationRowHeight + kPageVerticalInset,
                                             kPageHorizontalInset,
                                             kPageVerticalInset);
    epsilonContentLayout->setSpacing(kSectionGap);
    epsilon_config_panel_ = new EpsilonConfigPanel(epsilonContent);
    const QVector<QPushButton *> epsilonNavigationButtons =
        epsilon_config_panel_->takeSettingsNavigationButtons(navigationTrack);
    int settingsButtonId = static_cast<int>(Section::Satellites) + 1;
    for (QPushButton *button : epsilonNavigationButtons)
    {
        if (!button)
        {
            continue;
        }

        button->setProperty("combinedNavigationEntry", true);
        if (!epsilon_button_)
            epsilon_button_ = button;
        navigationLayout->addWidget(button);
        if (button->isCheckable())
        {
            section_group_->addButton(button, settingsButtonId++);
        }
        button->raise();
    }
    navigation_selection_thumb_ = new Widgets::NavigationThumb(
        navigationTrack, QStringLiteral("combinationNavigationNavigation"));
    epsilon_config_panel_->setSettingsNavigationVisible(true);
    epsilonContentLayout->addWidget(epsilon_config_panel_);
    epsilonContentLayout->addStretch(1);
    epsilonScrollArea->setWidget(epsilonContent);
    epsilonPageLayout->addWidget(epsilonScrollArea, 1);

    stack_->addWidget(status_page_);
    stack_->addWidget(epsilon_page_);
    stack_->addWidget(differential_page_);
    rtk_scroll_ = differential_page_->findChild<QScrollArea *>(QStringLiteral("rtkConfigScrollArea"));
    auto *satelliteScroll = new QScrollArea(stack_);
    satelliteScroll->setObjectName(QStringLiteral("satelliteSignalScrollArea"));
    satelliteScroll->setFrameShape(QFrame::NoFrame);
    satelliteScroll->setWidgetResizable(true);
    satelliteScroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    satelliteScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    satellite_panel_ = new SatelliteSignalPanel();
    satellite_panel_->layout()->setContentsMargins(kPageHorizontalInset, kNavigationRowHeight + kPageVerticalInset,
                                                   kPageHorizontalInset, kPageVerticalInset);
    satelliteScroll->setWidget(satellite_panel_);
    stack_->addWidget(satelliteScroll);
    if (auto *rtkPage = qobject_cast<RtkConfigDialog *>(differential_page_.data()))
    {
        rtkPage->setCombinationNavigationTopInset(kNavigationRowHeight);
    }
    rootLayout->addWidget(stack_, 0, 0);
    rootLayout->addWidget(navigationRow, 0, 0, Qt::AlignLeft | Qt::AlignTop);
    navigationRow->raise();

    connect(section_group_, &QButtonGroup::idClicked, this, [this](int id) {
        if (id <= static_cast<int>(Section::Satellites))
            setCurrentSection(static_cast<Section>(id));
        else
            activateNavigationPage(Section::Epsilon, qobject_cast<QPushButton *>(section_group_->button(id)));
    });
    QWidget::setTabOrder(status_button_, differential_button_);
    QWidget::setTabOrder(differential_button_, satellite_button_);
    QWidget::setTabOrder(satellite_button_, epsilon_button_);

    status_refresh_timer_ = new QTimer(this);
    status_refresh_timer_->setInterval(1000);
    status_refresh_timer_->setTimerType(Qt::CoarseTimer);
    connect(status_refresh_timer_, &QTimer::timeout,
            this, &CombinationNavigationPage::refreshStatus);
    status_refresh_timer_->start();

    setCurrentSection(Section::Status);
    updateTexts();
    applyAppearance();
    setStatusSnapshot(StatusSnapshot{});
}

CombinationNavigationPage::Section CombinationNavigationPage::currentSection() const
{
    if (bt982_mode_) return Section::Status;
    return stack_ ? static_cast<Section>(stack_->currentIndex()) : Section::Status;
}

QWidget *CombinationNavigationPage::differentialPage() const
{
    return differential_page_.data();
}

EpsilonConfigPanel *CombinationNavigationPage::epsilonConfigPanel() const
{
    return epsilon_config_panel_;
}

void CombinationNavigationPage::setBt982Mode(bool enabled)
{
    if (bt982_mode_ == enabled) return;
    const Section previous = currentSection();
    bt982_mode_ = enabled;
    navigation_row_->setVisible(!enabled);
    satellite_button_->setVisible(!enabled);
    epsilon_config_panel_->setSettingsNavigationVisible(!enabled);
    status_panel_->setBt982Mode(enabled);

    // Keep RTK controls inside the dialog: its existing scroll area owns the whole BT page.
    if (auto *rtk = qobject_cast<RtkConfigDialog *>(differential_page_.data()))
        rtk->setCombinationNavigationTopInset(enabled ? 0 : kNavigationRowHeight);
    if (rtk_scroll_)
    {
        auto *rtkLayout = qobject_cast<QVBoxLayout *>(rtk_scroll_->widget()->layout());
        Q_ASSERT(rtkLayout);
        (enabled ? rtkLayout : status_layout_)->insertWidget(0, status_panel_);
        status_panel_->show();
        rtk_scroll_->setHorizontalScrollBarPolicy(enabled ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
        rtk_scroll_->verticalScrollBar()->setValue(0);
    }
    else
    {
        // Plain differential widgets have no scroll area of their own.
        auto margins = status_layout_->contentsMargins();
        margins.setTop(kPageVerticalInset + (enabled ? 0 : kNavigationRowHeight));
        status_layout_->setContentsMargins(margins);
        if (enabled)
        {
            stack_->setCurrentWidget(status_page_);
            stack_->removeWidget(differential_page_);
            status_layout_->insertWidget(1, differential_page_);
            differential_page_->show();
        }
        else
            stack_->insertWidget(static_cast<int>(Section::Differential), differential_page_);
    }
    stack_->setCurrentWidget(enabled && rtk_scroll_ ? differential_page_.data() : status_page_);
    updateTexts();
    showStatusPage();
    if (previous != Section::Status) emit currentSectionChanged(Section::Status);
}

void CombinationNavigationPage::setCurrentSection(Section section)
{
    if (bt982_mode_)
    {
        // Both shortcuts address anchors on the same logical Status section.
        refreshStatus();
        auto *scroll = rtk_scroll_ ? rtk_scroll_ : status_scroll_;
        int top = 0;
        if (section == Section::Differential)
        {
            scroll->widget()->layout()->activate();
            QCoreApplication::sendPostedEvents(scroll, QEvent::LayoutRequest);
            top = status_panel_->geometry().bottom() + 1;
        }
        scroll->verticalScrollBar()->setValue(top);
        return;
    }
    if (section == Section::Epsilon)
    {
        epsilon_button_->click();
        return;
    }
    activateNavigationPage(section, qobject_cast<QPushButton *>(section_group_->button(static_cast<int>(section))));
}

void CombinationNavigationPage::activateNavigationPage(Section section, QPushButton *selection)
{
    if (bt982_mode_ && (section == Section::Epsilon || section == Section::Satellites)) return;
    const int index = static_cast<int>(section);
    if (!stack_ || index < 0 || index >= stack_->count())
    {
        return;
    }

    const bool changed = stack_->currentIndex() != index;
    const bool freezeUpdatesForSwitch =
        changed && section == Section::Differential && updatesEnabled();
    if (freezeUpdatesForSwitch)
    {
        setUpdatesEnabled(false);
    }
    if (changed)
    {
        prepareStackPageForShow(stack_, stack_->widget(index));
    }
    stack_->setCurrentIndex(index);
    if (epsilon_config_panel_)
    {
        epsilon_config_panel_->setSettingsNavigationVisible(!bt982_mode_);
        if (section != Section::Epsilon)
        {
            epsilon_config_panel_->clearSettingsNavigationSelection();
        }
        navigation_track_->layout()->invalidate();
        navigation_track_->layout()->activate();
        navigation_track_->updateGeometry();
    }
    if (freezeUpdatesForSwitch)
    {
        settleStackPageForShow(stack_, stack_->widget(index));
    }
    if (selection)
    {
        const QSignalBlocker blocker(selection);
        selection->setChecked(true);
    }
    navigation_selection_thumb_->select(selection);
    if (section == Section::Epsilon && epsilon_config_panel_) {
        epsilon_config_panel_->refreshOverviewLayout();
        epsilon_config_panel_->refreshPacketLayout();
    }
    if (section == Section::Status || section == Section::Epsilon)
    {
        refreshStatus();
    }
    if (changed)
    {
        emit currentSectionChanged(section);
    }
    if (freezeUpdatesForSwitch)
    {
        setUpdatesEnabled(true);
        update();
    }
}

void CombinationNavigationPage::showStatusPage()
{
    setCurrentSection(Section::Status);
}

void CombinationNavigationPage::showDifferentialPage()
{
    setCurrentSection(Section::Differential);
}

void CombinationNavigationPage::setEnglish(bool english)
{
    is_english_ = english;
    updateTexts();
    setStatusSnapshot(status_snapshot_);
}

void CombinationNavigationPage::setStatusProvider(StatusProvider provider)
{
    status_provider_ = std::move(provider);
}

void CombinationNavigationPage::setStatusSnapshot(const StatusSnapshot& snapshot)
{
    status_snapshot_ = snapshot;
    if (status_panel_)
    {
        status_panel_->setSnapshot(snapshot);
    }
}

void CombinationNavigationPage::refreshStatus()
{
    if (status_provider_)
    {
        setStatusSnapshot(status_provider_());
    }
}

void CombinationNavigationPage::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event &&
        (event->type() == QEvent::ApplicationPaletteChange ||
         event->type() == QEvent::PaletteChange))
    {
        QTimer::singleShot(0, this, [this]() { applyAppearance(); });
    }
}

QWidget *CombinationNavigationPage::createStatusPage()
{
    auto *page = new QWidget(stack_);
    page->setObjectName(QStringLiteral("combinationNavigationStatusPage"));
    prepareStyledBackground(page);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(0);

    auto *scrollArea = new QScrollArea(page);
    status_scroll_ = scrollArea;
    scrollArea->setObjectName(QStringLiteral("navigationStatusScrollArea"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setMinimumWidth(0);
    scrollArea->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);

    auto *content = new QWidget(scrollArea);
    content->setObjectName(QStringLiteral("navigationStatusContent"));
    prepareStyledBackground(content);
    auto *contentLayout = new QVBoxLayout(content);
    status_layout_ = contentLayout;
    contentLayout->setContentsMargins(kPageHorizontalInset,
                                      kNavigationRowHeight + kPageVerticalInset,
                                      kPageHorizontalInset,
                                      kPageVerticalInset);
    contentLayout->setSpacing(0);
    status_panel_ = new NavigationStatusPanel(content);
    contentLayout->addWidget(status_panel_);
    contentLayout->addStretch(1);
    scrollArea->setWidget(content);
    pageLayout->addWidget(scrollArea, 1);
    return page;
}

void CombinationNavigationPage::updateTexts()
{
    const QString pageName = is_english_
        ? QStringLiteral("Combination Navigation")
        : QStringLiteral("组合导航");
    setAccessibleName(pageName);

    const std::array<std::pair<QPushButton *, QString>, 3> sectionButtons{{
        {status_button_, is_english_ ? QStringLiteral("Status") : QStringLiteral("状态")},
        {differential_button_, is_english_ ? QStringLiteral("Differential Positioning")
                                           : QStringLiteral("差分定位")},
        {satellite_button_, is_english_ ? QStringLiteral("Signals") : QStringLiteral("卫星信号")},
    }};
    satellite_panel_->setEnglish(is_english_);
    for (const auto& [button, text] : sectionButtons)
    {
        button->setText(text);
        button->setToolTip(text);
        button->setAccessibleName(text);
    }
    for (const auto& entry : sectionButtons) entry.first->updateGeometry();
    navigation_track_->layout()->invalidate();
    navigation_track_->parentWidget()->layout()->invalidate();
    navigation_track_->parentWidget()->updateGeometry();
    if (status_panel_)
    {
        status_panel_->setEnglish(is_english_);
    }
    if (epsilon_config_panel_)
    {
        epsilon_config_panel_->setEnglish(is_english_);
        navigation_track_->layout()->invalidate();
        navigation_track_->layout()->activate();
        navigation_track_->updateGeometry();
    }
}

void CombinationNavigationPage::applyAppearance()
{
    const bool dark = VaporView::isDarkThemeEnabled();
    const QString style = QStringLiteral(
        "QWidget#combinationNavigationPage, QWidget#combinationNavigationStatusPage, "
        "QWidget#navigationStatusContent, "
        "QWidget#combinationNavigationEpsilonPage, QWidget#epsilonConfigContent, QWidget#epsilonConfigViewport, "
        "QScrollArea#satelliteSignalScrollArea, QScrollArea#satelliteSignalScrollArea > QWidget > QWidget, "
        "QStackedWidget#combinationNavigationStack, QScrollArea#navigationStatusScrollArea, "
        "QScrollArea#navigationStatusScrollArea > QWidget > QWidget, QScrollArea#epsilonConfigScrollArea, "
        "QScrollArea#epsilonConfigScrollArea > QWidget > QWidget { "
        "background-color: @vv-window; border: none; }"
        "QWidget#combinationNavigationNavigationRow { background-color: transparent; border: none; }"
        "QScrollArea#navigationStatusScrollArea QScrollBar:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar:vertical { "
        "background-color: @vv-window; width: 8px; border: none; border-radius: 4px; margin: 0px; }"
        "QScrollArea#navigationStatusScrollArea QScrollBar::handle:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::handle:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::handle:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::handle:vertical { "
        "background-color: @vv-scrollbar-handle; min-height: 30px; border: none; border-radius: 4px; margin: 0px; }"
        "QScrollArea#navigationStatusScrollArea QScrollBar::handle:vertical:hover, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::handle:vertical:hover, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::handle:vertical:hover, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::handle:vertical:hover { "
        "background-color: @vv-scrollbar-handle-hover; }"
        "QScrollArea#navigationStatusScrollArea QScrollBar::add-page:vertical, "
        "QScrollArea#navigationStatusScrollArea QScrollBar::sub-page:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::add-page:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::add-page:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::sub-page:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::sub-page:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::add-page:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::sub-page:vertical { "
        "background-color: @vv-window; border-radius: 4px; }"
        "QScrollArea#navigationStatusScrollArea QScrollBar::add-line:vertical, "
        "QScrollArea#navigationStatusScrollArea QScrollBar::sub-line:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::add-line:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::add-line:vertical, "
        "QScrollArea#satelliteSignalScrollArea QScrollBar::sub-line:vertical, "
        "QScrollArea#epsilonConfigScrollArea QScrollBar::sub-line:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::add-line:vertical, "
        "QScrollArea#rtkConfigScrollArea QScrollBar::sub-line:vertical { "
        "background-color: @vv-window; border: none; height: 0px; }"
        "QFrame#combinationNavigationNavigationBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "QFrame#combinationNavigationNavigationTrack { background-color: transparent; border: none; }"
        "QFrame#combinationNavigationNavigationTrack QPushButton { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; font-weight: 500; margin: 0; min-height: 0; padding: 0; outline: none; }"
        "QFrame#combinationNavigationNavigationTrack QPushButton:checked { font-weight: 600; }"
        "QFrame#combinationNavigationNavigationTrack QPushButton:!checked:hover { background-color: @vv-primary-subtle; }");
    const QString resolvedStyle =
        VaporView::applyAppThemeTokens(style, dark);
    if (styleSheet() != resolvedStyle)
    {
        setStyleSheet(resolvedStyle);
    }
}

} // namespace VaporView::Ground::Navigation
