#pragma once

#include "ground/widgets/SegmentedSwitchMotion.h"
#include "shared/theme/AppTheme.h"

#include <QApplication>
#include <QFrame>
#include <QLayout>
#include <QStyleOptionButton>
#include <QPainter>
#include <QPushButton>
#include <QTabBar>
#include <QTabWidget>
#include <QVariantAnimation>

namespace VaporView::Ground::Widgets
{
inline bool navigationDarkTheme(const QWidget *widget)
{
    for (; widget; widget = widget->parentWidget())
    {
        const auto theme = widget->property(kAppDarkThemeProperty);
        if (theme.isValid()) return theme.toBool();
    }
    return isDarkThemeEnabled();
}

struct NavigationMetrics
{
    static constexpr int baseHeight = 36;
    int percent = 100;

    int px(int value) const { return qRound(value * percent / 100.0); }
    int height() const { return px(baseHeight); }
    int thumbHeight() const { return px(28); }
    int inset() const { return px(4) + px(1); }
    int top() const { return (height() - thumbHeight()) / 2; }
    int gap() const { return px(4); }
    int radius() const { return px(6); }
    int trackRadius() const { return px(8); }

    QFont font(bool selected) const
    {
        QFont label;
        label.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei"),
                           QStringLiteral("PingFang SC"), QStringLiteral("sans-serif")});
        label.setPixelSize(px(14));
        label.setWeight(selected ? QFont::DemiBold : QFont::Medium);
        return label;
    }

    QSize itemSize(const QString &text) const
    {
        return {QFontMetrics(font(true)).horizontalAdvance(text) + 2 * px(12), thumbHeight()};
    }
};

class NavigationButton : public QPushButton
{
public:
    using QPushButton::QPushButton;
    NavigationMetrics metrics;
    QFont labelFont() const { return metrics.font(isChecked()); }
    QSize sizeHint() const override { return metrics.itemSize(text()); }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        painter.setFont(labelFont());
        const bool dark = navigationDarkTheme(this);
        const auto accent = dark ? AppThemeColor::Primary : AppThemeColor::PrimaryHover;
        painter.setPen(appThemeColor(!isEnabled() ? AppThemeColor::TextDisabled :
            (isChecked() || underMouse() ? accent : AppThemeColor::Text), dark));
        painter.drawText(rect(), Qt::AlignCenter, text());
    }
};

inline void paintNavigationThumb(QPainter &painter, QRectF bounds, bool dark, int radius)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(appThemeColor(AppThemeColor::SurfaceRaised, dark));
    painter.drawRoundedRect(bounds, radius, radius);
}

// Both button tracks and native tab bars use the same interruptible motion.
class NavigationMotion final : public QVariantAnimation
{
public:
    explicit NavigationMotion(QWidget *parent) : QVariantAnimation(parent)
    {
        setDuration(kSegmentedSwitchAnimationDurationMs);
        setStartValue(0.0);
        setEndValue(1.0);
    }

    void select(const QRect &target, bool animate)
    {
        if (target.isEmpty() || target == target_) return;
        stop();
        start_ = current_;
        start_.moveLeft(target.left() >= current_.left() ? bounds_.left() : bounds_.right() - current_.width());
        startScaleX_ = scaleX_;
        startScaleY_ = scaleY_;
        target_ = target;
        if (!animate || current_.isEmpty())
        {
            current_ = bounds_ = target_;
            scaleX_ = scaleY_ = 1.0;
            return;
        }
        reduced_ = qApp->property("vaporViewReducedMotion").toBool();
        setDuration(reduced_ ? kSegmentedSwitchReducedMotionDurationMs : kSegmentedSwitchAnimationDurationMs);
        start();
    }

    QRect bounds() const { return bounds_.toRect(); }

protected:
    void updateCurrentValue(const QVariant &value) override
    {
        const qreal progress = value.toReal();
        const auto motion = sampleSegmentedSwitchMotion(progress, start_.left(), target_.left(),
            startScaleX_, startScaleY_, std::clamp(target_.width() * 0.028, 2.0, 3.5), reduced_);
        scaleX_ = motion.scale_x;
        scaleY_ = motion.scale_y;
        current_ = QRectF(motion.position, target_.top(),
            start_.width() + (target_.width() - start_.width()) * progress, target_.height());
        bounds_ = current_;
        const qreal width = current_.width() * scaleX_;
        if (target_.left() >= start_.left()) bounds_.setWidth(width);
        else bounds_.setLeft(bounds_.right() - width);
        bounds_.setHeight(current_.height() * scaleY_);
        bounds_.moveCenter({bounds_.center().x(), current_.center().y()});
    }

private:
    QRectF current_, start_, target_, bounds_;
    qreal scaleX_ = 1, scaleY_ = 1, startScaleX_ = 1, startScaleY_ = 1;
    bool reduced_ = false;
};

class NavigationThumb final : public QFrame
{
public:
    explicit NavigationThumb(QWidget *track, const QString &prefix = {})
        : QFrame(track), motion_(this)
    {
        const auto name = prefix.isEmpty() ? track->objectName() : prefix;
        setObjectName(name + QStringLiteral("SelectionThumb"));
        motion_.setObjectName(name + QStringLiteral("SelectionAnimation"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_TranslucentBackground);
        lower();
        applyScale(100);
        connect(&motion_, &QVariantAnimation::valueChanged, this, [this] { setGeometry(motion_.bounds()); });
        for (auto *button : track->findChildren<QPushButton *>(Qt::FindDirectChildrenOnly))
        {
            button->setCursor(Qt::PointingHandCursor);
            button->installEventFilter(this);
            connect(button, &QPushButton::clicked, this, [this, button] {
                if (button->isChecked()) select(button);
            });
            connect(button, &QPushButton::toggled, this, [this, button](bool checked) {
                if (checked) select(button);
            });
            if (button->isChecked()) select(button);
        }
    }

    void applyScale(int percent)
    {
        metrics_ = {percent};
        auto *track = parentWidget();
        auto *bar = track->property("nestedNavigationTrack").toBool()
            ? track->parentWidget() : track;
        bar->setFixedHeight(metrics_.height());
        const QString corners = QStringLiteral("QFrame#%1 { border-radius: %2px; } "
                                               "QFrame#%1 QPushButton { border-radius: %3px; }")
            .arg(bar->objectName()).arg(metrics_.trackRadius()).arg(metrics_.radius());
        if (bar->styleSheet() != corners) bar->setStyleSheet(corners);
        const int side = metrics_.inset() - metrics_.px(1);
        const int top = metrics_.top() - metrics_.px(1);
        bar->layout()->setContentsMargins(side, top, side,
            metrics_.height() - metrics_.thumbHeight() - metrics_.top() - metrics_.px(1));
        track->layout()->setSpacing(metrics_.gap());
        for (auto *child : track->findChildren<QPushButton *>(Qt::FindDirectChildrenOnly))
        {
            auto *button = dynamic_cast<NavigationButton *>(child);
            if (!button) continue;
            button->metrics = metrics_;
            button->setFixedHeight(metrics_.thumbHeight());
            button->setFont(metrics_.font(false));
            button->updateGeometry();
        }
    }

    void select(QPushButton *button)
    {
        if (!button) return;
        motion_.select(button->geometry(), isVisible() && selected_ && selected_ != button);
        selected_ = button;
        setGeometry(motion_.bounds());
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        // Some pages deliberately block toggled() during programmatic selection.
        auto *button = static_cast<QPushButton *>(watched);
        if ((event->type() == QEvent::Move || event->type() == QEvent::Resize ||
             event->type() == QEvent::Show || (event->type() == QEvent::Paint && selected_ != button)) &&
            button->isChecked()) select(button);
        return false;
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        paintNavigationThumb(painter, rect(), navigationDarkTheme(this), metrics_.radius());
    }

private:
    NavigationMetrics metrics_;
    NavigationMotion motion_;
    QPushButton *selected_ = nullptr;
};

class NavigationTabBar final : public QTabBar
{
public:
    explicit NavigationTabBar(QWidget *parent) : QTabBar(parent), motion_(this)
    {
        setObjectName(QStringLiteral("qt_tabwidget_tabbar"));
        motion_.setObjectName(QStringLiteral("navigationTabSelectionAnimation"));
        const int percent = qApp->property("navigationFontScale").toInt();
        applyScale(percent > 0 ? percent : 100);
        setDrawBase(false);
        setExpanding(false);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        connect(this, &QTabBar::currentChanged, this, [this](int index) {
            if (index >= 0) motion_.select(segment(index), isVisible());
        });
        connect(&motion_, &QVariantAnimation::valueChanged, this, [this] { update(); });
    }

    void applyScale(int percent)
    {
        metrics_ = {percent};
        setFixedHeight(metrics_.height());
        setFont(metrics_.font(false));
        updateGeometry();
    }

    QFont labelFont(int index) const { return metrics_.font(index == currentIndex()); }

    QRect segment(int index) const
    {
        const int left = leftInset(index);
        return QRect(tabRect(index).topLeft() + QPoint(left, metrics_.top()),
                     QSize(tabRect(index).width() - left - rightInset(index), metrics_.thumbHeight()));
    }

protected:
    QSize tabSizeHint(int index) const override
    {
        return {metrics_.itemSize(tabText(index)).width() + leftInset(index) + rightInset(index), metrics_.height()};
    }

    QSize minimumTabSizeHint(int index) const override { return tabSizeHint(index); }

    void paintEvent(QPaintEvent *) override
    {
        if (currentIndex() < 0) return;
        motion_.select(segment(currentIndex()), false);
        const bool dark = navigationDarkTheme(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(appThemeColor(AppThemeColor::Border, dark));
        painter.setBrush(appThemeColor(AppThemeColor::SurfaceAlt, dark));
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), metrics_.trackRadius(), metrics_.trackRadius());
        const int hover = underMouse() ? tabAt(mapFromGlobal(QCursor::pos())) : -1;
        if (hover >= 0 && hover != currentIndex())
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(appThemeColor(AppThemeColor::PrimarySubtle, dark));
            painter.drawRoundedRect(segment(hover), metrics_.radius(), metrics_.radius());
        }
        paintNavigationThumb(painter, motion_.bounds(), dark, metrics_.radius());
        const auto accent = dark ? AppThemeColor::Primary : AppThemeColor::PrimaryHover;
        for (int i = 0; i < count(); ++i)
        {
            const bool selected = i == currentIndex();
            painter.setFont(labelFont(i));
            painter.setPen(appThemeColor(!isTabEnabled(i) ? AppThemeColor::TextDisabled :
                (selected || i == hover ? accent : AppThemeColor::Text), dark));
            painter.drawText(segment(i), Qt::AlignCenter, tabText(i));
            if (selected && hasFocus() && testAttribute(Qt::WA_KeyboardFocusChange))
            {
                painter.setPen(appThemeColor(AppThemeColor::Focus, dark));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(segment(i).adjusted(1, 1, -1, -1), metrics_.radius(), metrics_.radius());
            }
        }
    }

private:
    int leftInset(int index) const { return index == 0 ? metrics_.inset() : metrics_.gap() / 2; }
    int rightInset(int index) const
    {
        return index == count() - 1 ? metrics_.inset() : metrics_.gap() - metrics_.gap() / 2;
    }
    NavigationMetrics metrics_;
    NavigationMotion motion_;
};

class NavigationTabs : public QTabWidget
{
public:
    explicit NavigationTabs(QWidget *parent) : QTabWidget(parent)
    {
        setTabBar(new NavigationTabBar(this));
    }
};
inline void scaleNavigation(QWidget *root, int percent)
{
    for (auto *frame : root->findChildren<QFrame *>())
        if (auto *thumb = dynamic_cast<NavigationThumb *>(frame)) thumb->applyScale(percent);
    for (auto *bar : root->findChildren<QTabBar *>())
        if (auto *tabs = dynamic_cast<NavigationTabBar *>(bar)) tabs->applyScale(percent);
}
} // namespace VaporView::Ground::Widgets
