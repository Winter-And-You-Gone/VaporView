#pragma once

#include "ground/widgets/SegmentedSwitchMotion.h"
#include "shared/theme/AppTheme.h"

#include <QApplication>
#include <QFrame>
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

inline void paintNavigationThumb(QPainter &painter, QRectF bounds, bool dark)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(appThemeColor(AppThemeColor::SurfaceRaised, dark));
    painter.drawRoundedRect(bounds.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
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
        paintNavigationThumb(painter, rect(), navigationDarkTheme(this));
    }

private:
    NavigationMotion motion_;
    QPushButton *selected_ = nullptr;
};

class NavigationTabBar final : public QTabBar
{
public:
    explicit NavigationTabBar(QWidget *parent, bool compact) : QTabBar(parent), compact_(compact), motion_(this)
    {
        setObjectName(QStringLiteral("qt_tabwidget_tabbar"));
        motion_.setObjectName(QStringLiteral("navigationTabSelectionAnimation"));
        setDrawBase(false);
        setExpanding(false);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        connect(this, &QTabBar::currentChanged, this, [this](int index) {
            if (index >= 0) motion_.select(segment(index), isVisible());
        });
        connect(&motion_, &QVariantAnimation::valueChanged, this, [this] { update(); });
    }

protected:
    QSize tabSizeHint(int index) const override
    {
        QFont bold = font();
        bold.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(bold);
        return {metrics.horizontalAdvance(tabText(index)) + (compact_ ? 20 : 28),
                qMax(36, metrics.height() + 10)};
    }

    void paintEvent(QPaintEvent *) override
    {
        if (currentIndex() < 0) return;
        motion_.select(segment(currentIndex()), false);
        const bool dark = navigationDarkTheme(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(appThemeColor(AppThemeColor::Border, dark));
        painter.setBrush(appThemeColor(AppThemeColor::SurfaceAlt, dark));
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), 8, 8);
        const int hover = underMouse() ? tabAt(mapFromGlobal(QCursor::pos())) : -1;
        if (hover >= 0 && hover != currentIndex())
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(appThemeColor(AppThemeColor::PrimarySubtle, dark));
            painter.drawRoundedRect(segment(hover), 6, 6);
        }
        paintNavigationThumb(painter, motion_.bounds(), dark);
        const auto accent = dark ? AppThemeColor::Primary : AppThemeColor::PrimaryHover;
        for (int i = 0; i < count(); ++i)
        {
            const bool selected = i == currentIndex();
            QFont label = font();
            label.setWeight(selected ? QFont::DemiBold : QFont::Medium);
            painter.setFont(label);
            painter.setPen(appThemeColor(!isTabEnabled(i) ? AppThemeColor::TextDisabled :
                (selected || i == hover ? accent : AppThemeColor::Text), dark));
            painter.drawText(segment(i), Qt::AlignCenter, tabText(i));
            if (selected && hasFocus() && testAttribute(Qt::WA_KeyboardFocusChange))
            {
                painter.setPen(appThemeColor(AppThemeColor::Focus, dark));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(segment(i).adjusted(1, 1, -1, -1), 6, 6);
            }
        }
    }

private:
    QRect segment(int index) const
    {
        const int inset = compact_ ? 2 : 3;
        return tabRect(index).adjusted(index == 0 ? inset + 1 : 2, inset,
                                       index == count() - 1 ? -inset - 1 : -2, -inset);
    }
    bool compact_;
    NavigationMotion motion_;
};

class NavigationTabs : public QTabWidget
{
public:
    explicit NavigationTabs(QWidget *parent, bool compact = false) : QTabWidget(parent)
    {
        setTabBar(new NavigationTabBar(this, compact));
    }
};
} // namespace VaporView::Ground::Widgets
