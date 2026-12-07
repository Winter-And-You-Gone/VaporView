#include "shared/theme/SingleLevelPopupMenu.h"

#include "shared/theme/AppTheme.h"

#include <QAction>
#include <QComboBox>
#include "shared/theme/ComboBoxStyle.h"
#include <QVariantAnimation>
#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QGraphicsDropShadowEffect>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QScrollBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmapCache>
#include <QImage>
#include <QRegion>
#include <QResizeEvent>
#include <QScreen>
#include <QSizePolicy>
#include <QShowEvent>
#include <QStyle>
#include <QTimer>
#include <QWidgetAction>

#include <algorithm>
#include <vector>

namespace VaporView
{
namespace
{
constexpr int kPopupBoundaryMargin = 8;
constexpr const char *kDefaultRowObjectName = "singleLevelPopupMenuRow";

bool isComboPopup(const QWidget *menu)
{
    return menu && qobject_cast<QComboBox *>(menu->parentWidget());
}

QListView *comboScrollList(const QMenu *menu)
{
    const auto actions = menu->actions();
    if (actions.size() != 1)
        return nullptr;
    auto *action = qobject_cast<QWidgetAction *>(actions.first());
    return action ? qobject_cast<QListView *>(action->defaultWidget()) : nullptr;
}

QRect selectedComboRow(const QMenu *menu, const QComboBox *combo)
{
    const int selected = combo->isEditable() ? combo->findText(combo->currentText(), Qt::MatchExactly)
                                             : combo->currentIndex();
    const auto actions = menu->actions();
    if (auto *list = comboScrollList(menu))
    {
        const QRect row = list->visualRect(list->currentIndex());
        return row.translated(menu->actionGeometry(actions.first()).topLeft() + list->viewport()->pos());
    }
    return menu->actionGeometry(actions.at(std::clamp(selected, 0, int(actions.size() - 1))));
}

QString accessibleNameFromText(QString text)
{
    text.remove(QLatin1Char('&'));
    return text.simplified();
}

QWidget *popupHostWindow(const QWidget *popup, QWidget *anchor)
{
    QWidget *hostCandidate = anchor;
    if (!hostCandidate && popup)
    {
        hostCandidate = popup->parentWidget();
    }
    QWidget *hostWindow = hostCandidate ? hostCandidate->window() : nullptr;
    return hostWindow && hostWindow != popup ? hostWindow : nullptr;
}

QRect popupAvailableGeometry(const QWidget *popup, QWidget *anchor)
{
    const QPoint referencePoint = anchor
        ? anchor->mapToGlobal(anchor->rect().center())
        : popup ? popup->geometry().center() : QPoint();
    QScreen *screen = QGuiApplication::screenAt(referencePoint);
    QRect available = screen
        ? screen->availableGeometry().adjusted(kPopupBoundaryMargin,
                                               kPopupBoundaryMargin,
                                               -kPopupBoundaryMargin,
                                               -kPopupBoundaryMargin)
        : QRect();

    if (QWidget *hostWindow = popup && popup->property("popupUseScreenBounds").toBool()
            ? nullptr : popupHostWindow(popup, anchor))
    {
        const QRect hostAvailable(
            hostWindow->mapToGlobal(hostWindow->rect().topLeft()),
            hostWindow->rect().size());
        const QRect insetHostAvailable = hostAvailable.adjusted(kPopupBoundaryMargin,
                                                                 kPopupBoundaryMargin,
                                                                 -kPopupBoundaryMargin,
                                                                 -kPopupBoundaryMargin);
        if (available.isValid())
        {
            const QRect sharedAvailable = available.intersected(insetHostAvailable);
            if (sharedAvailable.isValid())
            {
                available = sharedAvailable;
            }
        }
        else
        {
            available = insetHostAvailable;
        }
    }
    return available;
}

QPoint constrainedPopupTopLeft(const QWidget *popup,
                               QWidget *anchor,
                               const QPoint& desiredTopLeft,
                               const QSize& popupSize)
{
    const QRect available = popupAvailableGeometry(popup, anchor);
    if (!available.isValid() || !popupSize.isValid())
    {
        return desiredTopLeft;
    }

    return QPoint(
        std::clamp(desiredTopLeft.x(),
                   available.left(),
                   std::max(available.left(), available.right() - popupSize.width() + 1)),
        std::clamp(desiredTopLeft.y(),
                   available.top(),
                   std::max(available.top(), available.bottom() - popupSize.height() + 1)));
}

void constrainPopupToHostWindow(QWidget *popup)
{
    if (!popup)
    {
        return;
    }
    const QPoint constrained = constrainedPopupTopLeft(popup, nullptr, popup->pos(), popup->size());
    if (constrained != popup->pos())
    {
        popup->move(constrained);
    }
}

QImage boxBlurredAlpha(const QSize& size,
                       const QRectF& sourceRect,
                       qreal radius,
                       int horizontalBlurRadius,
                       int verticalBlurRadius,
                       int iterations)
{
    QImage alpha(size, QImage::Format_ARGB32_Premultiplied);
    alpha.fill(Qt::transparent);
    {
        QPainter maskPainter(&alpha);
        maskPainter.setRenderHint(QPainter::Antialiasing, true);
        maskPainter.setPen(Qt::NoPen);
        maskPainter.setBrush(Qt::black);
        QPainterPath path;
        path.addRoundedRect(sourceRect, radius, radius);
        maskPainter.fillPath(path, Qt::black);
    }

    const int w = alpha.width();
    const int h = alpha.height();
    if (w <= 0 || h <= 0 || horizontalBlurRadius <= 0 || verticalBlurRadius <= 0)
    {
        return alpha;
    }

    std::vector<uchar> src(static_cast<size_t>(w * h));
    std::vector<uchar> tmp(src.size());
    std::vector<uchar> dst(src.size());
    for (int y = 0; y < h; ++y)
    {
        const auto *line = reinterpret_cast<const QRgb *>(alpha.constScanLine(y));
        for (int x = 0; x < w; ++x)
        {
            src[static_cast<size_t>(y * w + x)] = static_cast<uchar>(qAlpha(line[x]));
        }
    }

    const int horizontalDiameter = horizontalBlurRadius * 2 + 1;
    const int verticalDiameter = verticalBlurRadius * 2 + 1;
    for (int pass = 0; pass < iterations; ++pass)
    {
        for (int y = 0; y < h; ++y)
        {
            int sum = 0;
            for (int x = -horizontalBlurRadius; x <= horizontalBlurRadius; ++x)
            {
                const int cx = std::clamp(x, 0, w - 1);
                sum += src[static_cast<size_t>(y * w + cx)];
            }
            for (int x = 0; x < w; ++x)
            {
                tmp[static_cast<size_t>(y * w + x)] = static_cast<uchar>(sum / horizontalDiameter);
                const int removeX = std::clamp(x - horizontalBlurRadius, 0, w - 1);
                const int addX = std::clamp(x + horizontalBlurRadius + 1, 0, w - 1);
                sum += src[static_cast<size_t>(y * w + addX)] - src[static_cast<size_t>(y * w + removeX)];
            }
        }

        for (int x = 0; x < w; ++x)
        {
            int sum = 0;
            for (int y = -verticalBlurRadius; y <= verticalBlurRadius; ++y)
            {
                const int cy = std::clamp(y, 0, h - 1);
                sum += tmp[static_cast<size_t>(cy * w + x)];
            }
            for (int y = 0; y < h; ++y)
            {
                dst[static_cast<size_t>(y * w + x)] = static_cast<uchar>(sum / verticalDiameter);
                const int removeY = std::clamp(y - verticalBlurRadius, 0, h - 1);
                const int addY = std::clamp(y + verticalBlurRadius + 1, 0, h - 1);
                sum += tmp[static_cast<size_t>(addY * w + x)] - tmp[static_cast<size_t>(removeY * w + x)];
            }
        }
        src.swap(dst);
    }

    QImage blurred(size, QImage::Format_ARGB32_Premultiplied);
    blurred.fill(Qt::transparent);
    for (int y = 0; y < h; ++y)
    {
        auto *line = reinterpret_cast<QRgb *>(blurred.scanLine(y));
        for (int x = 0; x < w; ++x)
        {
            const int a = src[static_cast<size_t>(y * w + x)];
            line[x] = qRgba(0, 0, 0, a);
        }
    }
    return blurred;
}

void drawTintedAlphaImage(QPainter& painter,
                          const QImage& alpha,
                          const QColor& tint,
                          int maxAlpha)
{
    if (alpha.isNull() || maxAlpha <= 0)
    {
        return;
    }

    QImage tinted(alpha.size(), QImage::Format_ARGB32_Premultiplied);
    tinted.fill(Qt::transparent);
    for (int y = 0; y < alpha.height(); ++y)
    {
        const auto *srcLine = reinterpret_cast<const QRgb *>(alpha.constScanLine(y));
        auto *dstLine = reinterpret_cast<QRgb *>(tinted.scanLine(y));
        for (int x = 0; x < alpha.width(); ++x)
        {
            const int a = (qAlpha(srcLine[x]) * maxAlpha) / 255;
            dstLine[x] = qRgba(tint.red(), tint.green(), tint.blue(), a);
        }
    }
    painter.drawImage(QPoint(0, 0), tinted);
}
}

void ComboBoxStyle::drawPopupShadow(QPainter& painter, const QSize& size, const QRectF& panel, int radius)
{
    // ZCode shadow-md: 0 4px 6px -1px and 0 2px 4px -2px, both black at 10%.
    const auto layer = [&](int offset, int inset, int blur) {
        const QRectF shape = panel.adjusted(inset, inset, -inset, -inset).translated(0, offset);
        drawTintedAlphaImage(painter, boxBlurredAlpha(size, shape, radius - inset,
                                                  blur, blur, 3), Qt::black, 26);
    };
    layer(4, 1, 3);
    layer(2, 2, 2);
}

SingleLevelPopupMenuRow::SingleLevelPopupMenuRow(QWidget *parent)
    : QToolButton(parent)
    , text_label_(new QLabel(this))
    , check_label_(new QLabel(this))
{
    setObjectName(QString::fromLatin1(kDefaultRowObjectName));
    setAttribute(Qt::WA_Hover, true);
    setAttribute(Qt::WA_StyledBackground, false);
    setAutoFillBackground(false);
    setAutoRaise(false);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setStyleSheet(QStringLiteral(
        "QToolButton { background: transparent; border: none; padding: 0px; margin: 0px; }"
        "QToolButton:focus { outline: none; }"
        "QToolButton::menu-indicator { image: none; width: 0px; }"));

    text_label_->setObjectName(QStringLiteral("singleLevelPopupMenuText"));
    text_label_->setMargin(0);
    text_label_->setIndent(0);
    text_label_->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    check_label_->setObjectName(QStringLiteral("singleLevelPopupMenuCheck"));
    check_label_->setAlignment(Qt::AlignCenter);
    check_label_->setMargin(0);
    check_label_->setIndent(0);
    check_label_->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    setProperty("textAlignment", QStringLiteral("left"));
    setProperty("checkIconAlignment", QStringLiteral("right"));
    setProperty("selected", false);
    setProperty("hasCheckIcon", false);
    setProperty("hasUncheckedIcon", false);
    setProperty("hovered", false);
    setProperty("keyboardFocus", false);
    setProperty("menuRow", true);

    connect(this, &QToolButton::toggled, this, &SingleLevelPopupMenuRow::updateCheckedState);
    connect(this, &QToolButton::pressed, this, [this]() {
        update();
    });
    connect(this, &QToolButton::released, this, [this]() {
        update();
    });

    refreshTheme();
    layoutChildren();
}

QString SingleLevelPopupMenuRow::text() const
{
    return text_label_->text();
}

void SingleLevelPopupMenuRow::setText(const QString& text)
{
    if (!syncing_from_action_)
    {
        if (QAction *action = defaultAction())
        {
            if (action->text() != text)
            {
                action->setText(text);
            }
        }
    }
    QToolButton::setText(text);
    text_label_->setText(text);
    const QString accessible = accessibleNameFromText(text);
    if (!accessible.isEmpty())
    {
        setAccessibleName(accessible);
    }
    updateGeometry();
    layoutChildren();
}

void SingleLevelPopupMenuRow::setChecked(bool checked)
{
    if (!syncing_from_action_)
    {
        if (QAction *action = defaultAction())
        {
            if (action->isCheckable() && action->isChecked() != checked)
            {
                action->setChecked(checked);
            }
        }
    }
    if (isCheckable())
    {
        QToolButton::setChecked(checked);
    }
    updateCheckedState(checked);
}

bool SingleLevelPopupMenuRow::isChecked() const
{
    return checked_;
}

void SingleLevelPopupMenuRow::setCheckIcon(const QIcon& icon)
{
    check_icon_ = icon;
    updateCheckIcon();
}

void SingleLevelPopupMenuRow::setUncheckedIcon(const QIcon& icon)
{
    unchecked_icon_ = icon;
    updateCheckIcon();
}

void SingleLevelPopupMenuRow::setCheckIconSize(const QSize& size)
{
    if (size.isValid() && !size.isEmpty())
    {
        check_icon_size_ = size;
        updateCheckIcon();
    }
}

void SingleLevelPopupMenuRow::setTextAlignment(SingleLevelPopupTextAlignment alignment)
{
    text_alignment_ = alignment;
    text_label_->setAlignment((alignment == SingleLevelPopupTextAlignment::Center ? Qt::AlignCenter
                                                                                  : Qt::AlignLeft | Qt::AlignVCenter));
    setProperty("textAlignment", alignment == SingleLevelPopupTextAlignment::Center ? QStringLiteral("center")
                                                                                   : QStringLiteral("left"));
    layoutChildren();
}

void SingleLevelPopupMenuRow::setTextFixedWidth(int width)
{
    text_fixed_width_ = std::max(0, width);
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setCheckSlotWidth(int width)
{
    check_slot_width_ = std::max(0, width);
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setHorizontalPadding(int left, int right)
{
    left_padding_ = std::max(0, left);
    right_padding_ = std::max(0, right);
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setRowSpacing(int spacing)
{
    row_spacing_ = std::max(0, spacing);
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setRowHeight(int height)
{
    row_height_ = std::max(1, height);
    setFixedHeight(row_height_);
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setMinimumRowWidth(int width)
{
    minimum_row_width_ = std::max(1, width);
    setMinimumWidth(minimum_row_width_);
    if (this->width() < minimum_row_width_)
    {
        resize(minimum_row_width_, height() > 0 ? height() : row_height_);
    }
    layoutChildren();
    updateGeometry();
}

void SingleLevelPopupMenuRow::setCloseOnClick(bool close)
{
    close_on_click_ = close;
}

bool SingleLevelPopupMenuRow::closeOnClick() const
{
    return close_on_click_;
}

QLabel *SingleLevelPopupMenuRow::textLabel() const
{
    return text_label_;
}

QLabel *SingleLevelPopupMenuRow::checkLabel() const
{
    return check_label_;
}

void SingleLevelPopupMenuRow::clearHover()
{
    setHovered(false);
}

void SingleLevelPopupMenuRow::syncFromDefaultAction()
{
    QAction *action = defaultAction();
    if (!action)
    {
        updateCheckedState(isChecked());
        return;
    }

    syncing_from_action_ = true;

    if (!action->objectName().isEmpty() && objectName() != action->objectName())
    {
        setObjectName(action->objectName());
    }

    const QString actionText = action->text();
    if (!actionText.isEmpty() || text_label_->text().isEmpty())
    {
        QToolButton::setText(actionText);
        text_label_->setText(actionText);
        const QString accessible = accessibleNameFromText(actionText);
        if (!accessible.isEmpty())
        {
            setAccessibleName(accessible);
        }
    }
    if (!action->toolTip().isEmpty())
    {
        setToolTip(action->toolTip());
        setAccessibleDescription(action->toolTip());
    }
    else if (!action->statusTip().isEmpty())
    {
        setAccessibleDescription(action->statusTip());
    }

    setIcon(action->icon());
    setEnabled(action->isEnabled());
    setVisible(action->isVisible());
    setCheckable(action->isCheckable());
    if (action->isCheckable())
    {
        QToolButton::setChecked(action->isChecked());
        updateCheckedState(action->isChecked());
    }
    else
    {
        updateCheckedState(checked_);
    }

    syncing_from_action_ = false;
    updateGeometry();
    layoutChildren();
    update();
}

void SingleLevelPopupMenuRow::setKeyboardFocusHighlight(bool active)
{
    if (keyboard_focus_highlight_ == active)
    {
        return;
    }
    keyboard_focus_highlight_ = active;
    setProperty("keyboardFocus", keyboard_focus_highlight_);
    update();
}

void SingleLevelPopupMenuRow::refreshTheme()
{
    updateLabelStyles();
    updateCheckIcon();
    update();
}

QSize SingleLevelPopupMenuRow::sizeHint() const
{
    const QFontMetrics metrics(text_label_->font());
    const int textWidth = text_fixed_width_ > 0 ? text_fixed_width_ : metrics.horizontalAdvance(text_label_->text());
    const int width = std::max(minimum_row_width_,
                               left_padding_ + textWidth + row_spacing_ + check_slot_width_ + right_padding_);
    return QSize(width, row_height_);
}

QSize SingleLevelPopupMenuRow::minimumSizeHint() const
{
    return sizeHint();
}

void SingleLevelPopupMenuRow::changeEvent(QEvent *event)
{
    QToolButton::changeEvent(event);
    if (event && (event->type() == QEvent::FontChange ||
                  event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange ||
                  event->type() == QEvent::EnabledChange))
    {
        refreshTheme();
        layoutChildren();
    }
}

void SingleLevelPopupMenuRow::enterEvent(QEnterEvent *event)
{
    QToolButton::enterEvent(event);
    setHovered(true);
}

void SingleLevelPopupMenuRow::focusInEvent(QFocusEvent *event)
{
    QToolButton::focusInEvent(event);
    setKeyboardFocusHighlight(event && event->reason() != Qt::MouseFocusReason);
}

void SingleLevelPopupMenuRow::focusOutEvent(QFocusEvent *event)
{
    QToolButton::focusOutEvent(event);
    setKeyboardFocusHighlight(false);
}

void SingleLevelPopupMenuRow::leaveEvent(QEvent *event)
{
    QToolButton::leaveEvent(event);
    setHovered(false);
}

void SingleLevelPopupMenuRow::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool active = isEnabled();
    const bool comboRow = isComboPopup(parentWidget());
    if (active && (hovered_ || keyboard_focus_highlight_ || isDown() || (comboRow && checked_)))
    {
        QColor fill = comboRow ? ComboBoxStyle::highlight(isDarkThemeEnabled())
                               : appThemeColor(AppThemeColor::MenuHover, isDarkThemeEnabled());
        if (isDown())
        {
            fill = fill.darker(isDarkThemeEnabled() ? 118 : 104);
        }
        if (comboRow)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawRoundedRect(rect().adjusted(0, 1, 0, -1), 6, 6);
        }
        else
            painter.fillRect(rect(), fill);
    }
    if (comboRow && checked_)
        ComboBoxStyle::drawCheck(painter, check_label_->geometry(), isDarkThemeEnabled());
}

void SingleLevelPopupMenuRow::resizeEvent(QResizeEvent *event)
{
    QToolButton::resizeEvent(event);
    layoutChildren();
}

void SingleLevelPopupMenuRow::layoutChildren()
{
    const int h = height() > 0 ? height() : row_height_;
    const int checkX = std::max(left_padding_, width() - right_padding_ - check_slot_width_);
    check_label_->setGeometry(checkX, 0, check_slot_width_, h);

    int textX = left_padding_;
    const int availableTextWidth = std::max(0, checkX - row_spacing_ - textX);
    int textWidth = availableTextWidth;
    if (text_alignment_ == SingleLevelPopupTextAlignment::Center)
    {
        textX = left_padding_ + check_slot_width_ + row_spacing_;
        textWidth = std::max(0, width() - textX - right_padding_ - check_slot_width_ - row_spacing_);
    }
    if (text_fixed_width_ > 0 && text_alignment_ != SingleLevelPopupTextAlignment::Center)
    {
        textWidth = std::min(text_fixed_width_, availableTextWidth);
    }
    text_label_->setGeometry(textX, 0, textWidth, h);
}

void SingleLevelPopupMenuRow::updateCheckIcon()
{
    setProperty("hasCheckIcon", checked_ && !check_icon_.isNull());
    setProperty("hasUncheckedIcon", !checked_ && !unchecked_icon_.isNull());
    const QIcon& icon = checked_ ? check_icon_ : unchecked_icon_;
    if (isComboPopup(parentWidget()) || icon.isNull())
    {
        check_label_->clear();
        return;
    }
    check_label_->setPixmap(icon.pixmap(check_icon_size_));
}

void SingleLevelPopupMenuRow::updateLabelStyles()
{
    const bool dark = isDarkThemeEnabled();
    const QString textColor = isComboPopup(parentWidget()) && isEnabled() ? ComboBoxStyle::text(dark).name()
        : appThemeColorName(isEnabled() ? AppThemeColor::MenuText
                                                           : AppThemeColor::MenuDisabledText,
                                                dark);
    const QString checkColor = appThemeColorName(isEnabled() ? AppThemeColor::MenuCheckText
                                                            : AppThemeColor::MenuDisabledText,
                                                 dark);
    text_label_->setFont(font());
    check_label_->setFont(font());
    text_label_->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; border: none; padding: 0px; margin: 0px; }")
        .arg(textColor));
    check_label_->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; border: none; padding: 0px; margin: 0px; }")
        .arg(checkColor));
    text_label_->setEnabled(isEnabled());
    check_label_->setEnabled(isEnabled());
}

void SingleLevelPopupMenuRow::updateCheckedState(bool checked)
{
    checked_ = checked;
    setProperty("selected", checked_);
    updateCheckIcon();
    update();
}

void SingleLevelPopupMenuRow::setHovered(bool hovered)
{
    if (hovered_ == hovered)
    {
        return;
    }
    hovered_ = hovered;
    setProperty("hovered", hovered_);
    update();
}

SingleLevelPopupMenu::SingleLevelPopupMenu(QWidget *parent)
    : QMenu(parent)
{
    corner_radius_ = 10;
    panel_padding_ = 12;
    setObjectName(QStringLiteral("singleLevelPopupMenu"));
    setWindowFlag(Qt::FramelessWindowHint, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_StyledBackground, false);
    setAutoFillBackground(false);
    setWindowFlag(Qt::NoDropShadowWindowHint, true);
    refreshTheme();
}

QWidgetAction *SingleLevelPopupMenu::addRow(SingleLevelPopupMenuRow *row)
{
    if (!row)
    {
        return nullptr;
    }

    row->setParent(this);
    auto *action = new QWidgetAction(this);
    action->setText(row->text());
    if (action->objectName().isEmpty() &&
        !row->objectName().isEmpty() &&
        row->objectName() != QString::fromLatin1(kDefaultRowObjectName))
    {
        action->setObjectName(row->objectName());
    }
    action->setDefaultWidget(row);
    row->setDefaultAction(action);
    row->installEventFilter(this);
    QMenu::addAction(action);

    connect(action, &QAction::changed, row, &SingleLevelPopupMenuRow::syncFromDefaultAction);
    connect(action, &QObject::objectNameChanged, row, [row]() {
        row->syncFromDefaultAction();
    });
    connect(row, &QToolButton::pressed, this, [this, row]() {
        if (!row->closeOnClick())
        {
            prepareKeepOpenAfterTrigger(row);
        }
    });
    QPointer<SingleLevelPopupMenuRow> rowGuard(row);
    connect(action, &QObject::destroyed, this, [rowGuard]() {
        if (rowGuard)
        {
            rowGuard->setDefaultAction(nullptr);
            rowGuard->syncFromDefaultAction();
            rowGuard->deleteLater();
        }
    });
    connect(action, &QAction::triggered, this, [this, row]() {
        if (row->closeOnClick())
        {
            keep_open_after_trigger_ = false;
            keep_open_focus_row_.clear();
            hide();
            return;
        }
        prepareKeepOpenAfterTrigger(row);
        QTimer::singleShot(0, this, &SingleLevelPopupMenu::restoreKeptOpenPopup);
    });
    row->syncFromDefaultAction();
    return action;
}

QList<SingleLevelPopupMenuRow *> SingleLevelPopupMenu::rows() const
{
    QList<SingleLevelPopupMenuRow *> result;
    for (QAction *action : actions())
    {
        auto *widgetAction = qobject_cast<QWidgetAction *>(action);
        auto *row = widgetAction ? qobject_cast<SingleLevelPopupMenuRow *>(widgetAction->defaultWidget()) : nullptr;
        if (row)
        {
            result.push_back(row);
        }
    }
    return result;
}

void SingleLevelPopupMenu::setCornerRadius(int radius)
{
    corner_radius_ = std::max(0, radius);
    refreshTheme();
    applyRoundedMask();
}

int SingleLevelPopupMenu::cornerRadius() const
{
    return corner_radius_;
}

void SingleLevelPopupMenu::setPanelPadding(int padding)
{
    panel_padding_ = std::max(0, padding);
    refreshTheme();
    updateGeometry();
}

int SingleLevelPopupMenu::panelPadding() const
{
    return panel_padding_;
}

void SingleLevelPopupMenu::setShadowMargin(int margin)
{
    shadow_margin_ = std::max(0, margin);
    refreshTheme();
    updateGeometry();
}

void SingleLevelPopupMenu::setBottomShadowMargin(int margin)
{
    bottom_shadow_margin_ = std::max(0, margin);
    refreshTheme();
    updateGeometry();
}

int SingleLevelPopupMenu::shadowMargin() const
{
    return (panel_padding_ >= 8 || isComboPopup(this)) ? shadow_margin_ : 0;
}

int SingleLevelPopupMenu::bottomShadowMargin() const
{
    return (panel_padding_ >= 8 || isComboPopup(this)) ? bottom_shadow_margin_ : 0;
}

void SingleLevelPopupMenu::setPanelContentWidth(int width)
{
    setFixedWidth(std::max(1, width) + shadowMargin() * 2);
}

QSize SingleLevelPopupMenu::sizeHint() const
{
    const QSize fallback = QMenu::sizeHint();
    const QList<SingleLevelPopupMenuRow *> menuRows = rows();
    if (menuRows.isEmpty() || shadowMargin() == 0)
    {
        return fallback;
    }

    int contentWidth = 0;
    int contentHeight = 0;
    for (const SingleLevelPopupMenuRow *row : menuRows)
    {
        if (!row || !row->isVisible())
        {
            continue;
        }
        const QSize rowHint = row->sizeHint();
        contentWidth = std::max(contentWidth, rowHint.width());
        contentHeight += std::max(1, rowHint.height());
    }
    if (contentHeight <= 0)
    {
        return fallback;
    }

    int width = contentWidth + shadowMargin() * 2;
    if (minimumWidth() == maximumWidth() && minimumWidth() > 0)
    {
        width = minimumWidth();
    }
    else
    {
        width = std::max(width, fallback.width());
    }

    const int height = contentHeight + panel_padding_ * 2 + shadowMargin() + bottomShadowMargin();
    return QSize(width, height);
}

void SingleLevelPopupMenu::refreshTheme()
{
    if (objectName().isEmpty())
    {
        setObjectName(QStringLiteral("singleLevelPopupMenu"));
    }

    const bool dark = isDarkThemeEnabled();
    const int horizontalPadding = isComboPopup(this) || panel_padding_ < 8 ? panel_padding_ : 0;
    const bool floatingPanel = shadowMargin() > 0;
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, floatingPanel);
    setAttribute(Qt::WA_StyledBackground, !floatingPanel);
    setAutoFillBackground(false);
    const int margin = shadowMargin();
    const int bottomMargin = bottomShadowMargin();
    setContentsMargins(margin, margin, margin, bottomMargin);
    setProperty("floatingPanelChrome", floatingPanel);
    setProperty("shadowMargin", margin);
    setProperty("shadowBottomMargin", bottomMargin);

    const QString panelRule = floatingPanel
        ? QStringLiteral("background-color: transparent; border: none; border-radius: %1px; padding: %2px %3px;")
              .arg(corner_radius_)
              .arg(panel_padding_)
              .arg(horizontalPadding)
        : QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: %3px; padding: %4px %5px;")
              .arg(isComboPopup(this) ? ComboBoxStyle::panel(dark).name() : appThemeColorName(AppThemeColor::MenuPanel, dark),
                   isComboPopup(this) ? ComboBoxStyle::border(dark).name() : appThemeColorName(AppThemeColor::Border, dark))
              .arg(corner_radius_)
              .arg(panel_padding_)
              .arg(horizontalPadding);
    const QString styleSheet = QStringLiteral(
        "QMenu#%1 { %2 }"
        "QMenu#%1::item { background-color: transparent; padding: 0px; margin: 0px; }"
        "QMenu#%1::item:selected { background-color: transparent; }")
        .arg(objectName(), panelRule);
    setStyleSheet(styleSheet);
    // The Windows 11 style installs its own offset shadow during polish.
    if (isComboPopup(this) && qobject_cast<QGraphicsDropShadowEffect *>(graphicsEffect()))
        setGraphicsEffect(nullptr);

    for (SingleLevelPopupMenuRow *row : rows())
    {
        row->refreshTheme();
    }
}

void SingleLevelPopupMenu::popupFrom(QWidget *anchor, SingleLevelPopupAnchor anchorEdge, const QPoint& offset)
{
    if (!anchor)
    {
        return;
    }

    focus_restore_widget_ = anchor;
    refreshTheme();
    clearRowHoverStates();
    ensurePolished();
    adjustSize();
    const QSize popupSize = sizeHint();
    const QRect anchorRect(anchor->mapToGlobal(QPoint(0, 0)), anchor->size());
    const int margin = shadowMargin();
    const int bottomMargin = bottomShadowMargin();
    QPoint popupTopLeft = anchor->mapToGlobal(QPoint(-margin, anchor->height() - margin));
    if (anchorEdge == SingleLevelPopupAnchor::Right)
    {
        popupTopLeft = anchor->mapToGlobal(QPoint(anchor->width() - popupSize.width() + margin,
                                                 anchor->height() - margin));
    }
    const QRect available = popupAvailableGeometry(this, anchor);
    auto *combo = qobject_cast<QComboBox *>(anchor);
    if (combo && !actions().isEmpty())
    {
        // Position the finished list before mapping it. QMenu::popup would also
        // run the platform menu animation before our selected-row reveal.
        const QRect row = selectedComboRow(this, combo);
        popupTopLeft.setY(anchorRect.center().y() - row.center().y());
        const QPoint position = constrainedPopupTopLeft(this, anchor, popupTopLeft + offset, popupSize);
        if (auto *list = comboScrollList(this))
        {
            auto *bar = list->verticalScrollBar();
            bar->setValue(bar->value() + position.y() - (popupTopLeft.y() + offset.y()));
        }
        setGeometry(QRect(position, popupSize));
        show();
        return;
    }
    if (available.isValid())
    {
        const bool exceedsBottom = popupTopLeft.y() + popupSize.height() > available.bottom() + 1;
        if (exceedsBottom)
        {
            const int upwardTop = anchorRect.top() - popupSize.height() + bottomMargin;
            if (upwardTop >= available.top())
            {
                popupTopLeft.setY(upwardTop);
            }
        }
    }
    popupTopLeft += offset;
    popupTopLeft = constrainedPopupTopLeft(this, anchor, popupTopLeft, popupSize);
    popup(popupTopLeft);
    move(popupTopLeft);
    applyRoundedMask();
}

void SingleLevelPopupMenu::startRowReveal(const QRect& selectedRow)
{
    const QRect panel = panelRect();
    // Only the vertical span drives the reveal. QMenu can report a wider action
    // than the fixed-width panel (e.g. the editable frequency selector).
    if (selectedRow.isEmpty() || selectedRow.top() < panel.top() || selectedRow.bottom() > panel.bottom() ||
        qobject_cast<QComboBox *>(parentWidget())->count() < 2)
        return;

    // Keep the composited window and row positions stable. Clip only child widgets
    // and paint the panel edges around the visible rows as the list opens.
    row_reveal_ = new QVariantAnimation(this);
    row_reveal_->setDuration(150);
    row_reveal_->setEasingCurve(QEasingCurve::OutCubic);
    QList<QWidget *> contents;
    for (auto *action : actions())
        if (auto *item = qobject_cast<QWidgetAction *>(action))
            contents.append(item->defaultWidget());
    const auto reveal = [this, panel, selectedRow, contents](qreal progress) {
        revealed_panel_ = panel.adjusted(0, qRound((selectedRow.top() - panel.top()) * (1 - progress)),
                                         0, -qRound((panel.bottom() - selectedRow.bottom()) * (1 - progress)));
        for (auto *row : contents)
        {
            const QRect clip = revealed_panel_.translated(-row->pos()).intersected(row->rect());
            if (clip == row->rect())
                row->clearMask();
            else
                row->setMask(QRegion(clip.isEmpty() ? QRect(-1, -1, 1, 1) : clip));
        }
        update();
    };
    row_reveal_->setStartValue(0.0);
    row_reveal_->setEndValue(1.0);
    connect(row_reveal_, &QVariantAnimation::valueChanged, this,
            [reveal](const QVariant& value) { reveal(value.toReal()); });
    reveal(0);
    row_reveal_->start();
}

void SingleLevelPopupMenu::applyRoundedMask()
{
    if (shadowMargin() > 0 || bottomShadowMargin() > 0)
    {
        clearMask();
        setProperty("roundedMaskApplied", false);
        return;
    }

    const QSize menuSize = maskSize();
    if (!menuSize.isValid() || menuSize.isEmpty())
    {
        return;
    }

    QPainterPath path;
    path.addRoundedRect(QRectF(QPointF(0.0, 0.0), QSizeF(menuSize)).adjusted(0.0, 0.0, -1.0, -1.0),
                        corner_radius_,
                        corner_radius_);
    setMask(QRegion(path.toFillPolygon().toPolygon()));
    setProperty("roundedMaskApplied", !mask().isEmpty());
}

void SingleLevelPopupMenu::paintEvent(QPaintEvent *event)
{
    if (shadowMargin() <= 0 && bottomShadowMargin() <= 0)
    {
        QMenu::paintEvent(event);
        return;
    }

    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setCompositionMode(QPainter::CompositionMode_Clear);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const QRectF fullPanel = panelRect();
    const QRectF panel = revealed_panel_.isValid() ? QRectF(revealed_panel_) : fullPanel;
    if (!panel.isValid() || panel.isEmpty())
    {
        return;
    }

    const bool dark = isDarkThemeEnabled();
    // Cache the logical-pixel shadow only; the panel and its rows still paint at native DPI.
    const QString key = QStringLiteral("vaporview/menu-shadow/%1/%2/%3/%4/%5/%6/%7")
        .arg(width()).arg(height()).arg(shadowMargin()).arg(bottomShadowMargin()).arg(corner_radius_).arg(dark).arg(isComboPopup(this));
    QPixmap shadow;
    if (!QPixmapCache::find(key, &shadow))
    {
        shadow = QPixmap(size());
        shadow.fill(Qt::transparent);
        QPainter shadowPainter(&shadow);
        if (isComboPopup(this))
        {
            ComboBoxStyle::drawPopupShadow(shadowPainter, size(), fullPanel, corner_radius_);
        }
        else
        {
            const bool extended = bottomShadowMargin() > shadowMargin();
            const int blurX = std::min(extended ? 7 : 9, std::max(1, shadowMargin() / 3));
            const int blurY = std::min(extended ? 14 : 9, std::max(1, bottomShadowMargin() / 3));
            const QImage soft = boxBlurredAlpha(size(),
                panel.adjusted(-1, std::min(7, blurY), 1, extended ? 0 : 10),
                corner_radius_ + 2, blurX, blurY, 3);
            const QImage contact = boxBlurredAlpha(size(), panel.adjusted(0, 1, 0, extended ? 0 : 2),
                corner_radius_, std::min(extended ? 3 : 4, blurX), std::min(extended ? 7 : 4, blurY), 2);
            drawTintedAlphaImage(shadowPainter, soft, Qt::black, dark ? 82 : 38);
            drawTintedAlphaImage(shadowPainter, contact, Qt::black, dark ? 48 : 14);
        }
        shadowPainter.end();
        QPixmapCache::insert(key, shadow);
    }
    // Translate the two halves of the cached shadow with the moving panel edges.
    const int split = qRound(panel.center().y());
    const int topOffset = qRound(panel.top() - fullPanel.top());
    const int bottomOffset = qRound(panel.bottom() - fullPanel.bottom());
    const QRect upper(0, 0, width(), split);
    const QRect lower(0, split, width(), height() - split);
    painter.drawPixmap(upper, shadow, upper.translated(0, -topOffset));
    painter.drawPixmap(lower, shadow, lower.translated(0, -bottomOffset));

    QPainterPath panelPath;
    panelPath.addRoundedRect(panel, corner_radius_, corner_radius_);
    if (isComboPopup(this))
    {
        painter.fillPath(panelPath, ComboBoxStyle::panel(dark));
        painter.setBrush(Qt::NoBrush);
        painter.setPen(ComboBoxStyle::border(dark));
        painter.drawRoundedRect(panel.adjusted(0.5, 0.5, -0.5, -0.5), corner_radius_, corner_radius_);
    }
    else
        painter.fillPath(panelPath, dark ? appThemeColor(AppThemeColor::MenuPanel, dark) : QColor(255, 255, 255));

}

bool SingleLevelPopupMenu::eventFilter(QObject *object, QEvent *event)
{
    auto *row = qobject_cast<SingleLevelPopupMenuRow *>(object);
    if (row && event && event->type() == QEvent::KeyPress)
    {
        if (handleNavigationKey(static_cast<QKeyEvent *>(event), row))
        {
            return true;
        }
    }
    return QMenu::eventFilter(object, event);
}

void SingleLevelPopupMenu::hideEvent(QHideEvent *event)
{
    delete row_reveal_;
    row_reveal_ = nullptr;
    revealed_panel_ = {};
    for (auto *row : rows())
        row->clearMask();
    const bool keepOpenAfterTrigger = keep_open_after_trigger_;
    clearRowHoverStates();
    for (SingleLevelPopupMenuRow *row : rows())
    {
        if (row)
        {
            row->setKeyboardFocusHighlight(false);
        }
    }

    if (keepOpenAfterTrigger)
    {
        QMenu::hideEvent(event);
        QTimer::singleShot(0, this, &SingleLevelPopupMenu::restoreKeptOpenPopup);
        return;
    }

    QPointer<QWidget> restoreTarget = focus_restore_widget_;
    focus_restore_widget_.clear();
    QMenu::hideEvent(event);

    if (restoreTarget && restoreTarget->isVisible() && restoreTarget->isEnabled())
    {
        QTimer::singleShot(0, restoreTarget, [restoreTarget]() {
            if (restoreTarget && restoreTarget->isVisible() && restoreTarget->isEnabled())
            {
                restoreTarget->setFocus(Qt::PopupFocusReason);
            }
        });
    }
}

void SingleLevelPopupMenu::keyPressEvent(QKeyEvent *event)
{
    if (handleNavigationKey(event, qobject_cast<SingleLevelPopupMenuRow *>(QApplication::focusWidget())))
    {
        return;
    }
    QMenu::keyPressEvent(event);
}

void SingleLevelPopupMenu::resizeEvent(QResizeEvent *event)
{
    QMenu::resizeEvent(event);
    syncRowWidths();
    applyRoundedMask();
}

void SingleLevelPopupMenu::showEvent(QShowEvent *event)
{
    QMenu::showEvent(event);
    setFocus(Qt::PopupFocusReason);
    clearRowHoverStates();
    refreshTheme();
    syncRowWidths();
    applyRoundedMask();
    if (auto *combo = qobject_cast<QComboBox *>(parentWidget()); combo && !actions().isEmpty())
    {
        if (auto *list = comboScrollList(this))
            list->setFocus(Qt::PopupFocusReason);
        startRowReveal(selectedComboRow(this, combo));
        return;
    }
    constrainPopupToHostWindow(this);
    QTimer::singleShot(0, this, [this]() {
        syncRowWidths();
        applyRoundedMask();
        constrainPopupToHostWindow(this);
    });
}

QRect SingleLevelPopupMenu::panelRect() const
{
    const int margin = shadowMargin();
    return rect().adjusted(margin, margin, -margin, -bottomShadowMargin());
}

QSize SingleLevelPopupMenu::maskSize() const
{
    QSize menuSize = size();
    if (!menuSize.isValid() || menuSize.isEmpty())
    {
        menuSize = sizeHint();
    }
    return menuSize;
}

QList<SingleLevelPopupMenuRow *> SingleLevelPopupMenu::focusableRows() const
{
    QList<SingleLevelPopupMenuRow *> result;
    for (SingleLevelPopupMenuRow *row : rows())
    {
        if (row && row->isVisible() && row->isEnabled())
        {
            result.push_back(row);
        }
    }
    return result;
}

void SingleLevelPopupMenu::focusRow(SingleLevelPopupMenuRow *targetRow, Qt::FocusReason reason)
{
    if (!targetRow)
    {
        return;
    }
    for (SingleLevelPopupMenuRow *row : rows())
    {
        if (row)
        {
            row->setKeyboardFocusHighlight(row == targetRow);
        }
    }
    targetRow->setFocus(reason);
}

bool SingleLevelPopupMenu::handleNavigationKey(QKeyEvent *event, SingleLevelPopupMenuRow *sourceRow)
{
    if (!event)
    {
        return false;
    }

    const QList<SingleLevelPopupMenuRow *> candidates = focusableRows();
    auto focusCandidate = [&]() -> SingleLevelPopupMenuRow * {
        if (sourceRow && candidates.contains(sourceRow))
        {
            return sourceRow;
        }
        for (SingleLevelPopupMenuRow *row : candidates)
        {
            if (row && row->hasFocus())
            {
                return row;
            }
        }
        return nullptr;
    };
    auto focusByOffset = [&](int offset) {
        if (candidates.isEmpty())
        {
            return;
        }
        SingleLevelPopupMenuRow *current = focusCandidate();
        int index = candidates.indexOf(current);
        const int count = candidates.size();
        if (index < 0)
        {
            focusRow(candidates.at(offset >= 0 ? 0 : count - 1), Qt::OtherFocusReason);
            return;
        }
        const int nextIndex = (index + offset + count) % count;
        focusRow(candidates.at(nextIndex), Qt::OtherFocusReason);
    };

    switch (event->key())
    {
    case Qt::Key_Down:
        focusByOffset(1);
        event->accept();
        return true;
    case Qt::Key_Up:
        focusByOffset(-1);
        event->accept();
        return true;
    case Qt::Key_Home:
        if (!candidates.isEmpty())
        {
            focusRow(candidates.first(), Qt::OtherFocusReason);
        }
        event->accept();
        return true;
    case Qt::Key_End:
        if (!candidates.isEmpty())
        {
            focusRow(candidates.last(), Qt::OtherFocusReason);
        }
        event->accept();
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (SingleLevelPopupMenuRow *row = focusCandidate())
        {
            row->click();
        }
        event->accept();
        return true;
    case Qt::Key_Escape:
        hide();
        event->accept();
        return true;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        hide();
        event->accept();
        return true;
    case Qt::Key_Right:
        if (SingleLevelPopupMenuRow *row = focusCandidate())
        {
            if (QAction *action = row->defaultAction())
            {
                if (auto *submenu = qobject_cast<SingleLevelPopupMenu *>(action->menu()))
                {
                    submenu->popupFrom(row, SingleLevelPopupAnchor::Right);
                    event->accept();
                    return true;
                }
            }
        }
        return false;
    case Qt::Key_Left:
        hide();
        event->accept();
        return true;
    default:
        return false;
    }
}

void SingleLevelPopupMenu::prepareKeepOpenAfterTrigger(SingleLevelPopupMenuRow *row)
{
    keep_open_after_trigger_ = true;
    keep_open_position_ = pos();
    keep_open_focus_row_ = row;
}

void SingleLevelPopupMenu::restoreKeptOpenPopup()
{
    if (!keep_open_after_trigger_)
    {
        return;
    }

    keep_open_after_trigger_ = false;
    const QPoint restorePosition = keep_open_position_;
    QPointer<SingleLevelPopupMenuRow> focusRowAfterRestore = keep_open_focus_row_;
    keep_open_focus_row_.clear();

    if (!isVisible())
    {
        popup(restorePosition);
        move(restorePosition);
        applyRoundedMask();
        syncRowWidths();
    }
    if (focusRowAfterRestore && focusRowAfterRestore->isVisible() && focusRowAfterRestore->isEnabled())
    {
        focusRow(focusRowAfterRestore, Qt::OtherFocusReason);
    }
}

void SingleLevelPopupMenu::syncRowWidths()
{
    if (shadowMargin() == 0)
    {
        return;
    }
    if (!isVisible())
    {
        return;
    }
    const int availableWidth = std::max(1, panelRect().width() - (isComboPopup(this) ? 2 * panel_padding_ : 0));
    for (SingleLevelPopupMenuRow *row : rows())
    {
        if (!row)
        {
            continue;
        }
        if (row->width() != availableWidth ||
            row->minimumWidth() != availableWidth ||
            row->maximumWidth() != availableWidth)
        {
            row->setMinimumRowWidth(availableWidth);
            row->setFixedWidth(availableWidth);
        }
    }
}

void SingleLevelPopupMenu::clearRowHoverStates()
{
    for (SingleLevelPopupMenuRow *row : rows())
    {
        if (row)
        {
            row->clearHover();
        }
    }
}

}
