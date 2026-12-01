#pragma once

#include <QWidget>
#include <QVariantAnimation>
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace VaporView::ComboPopupReveal
{
inline void applyClip(QWidget *popup, const QRegion& region)
{
    popup->setMask(region);
#ifdef Q_OS_WIN
    // The Qt backing store can otherwise leave the newly exposed child rows stale.
    RedrawWindow(reinterpret_cast<HWND>(popup->winId()), nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_FRAME);
#endif
    popup->update();
}

inline QVariantAnimation *animation(QWidget *popup)
{
    return popup->findChild<QVariantAnimation *>(QStringLiteral("comboRowReveal"), Qt::FindDirectChildrenOnly);
}

inline bool running(QWidget *popup)
{
    auto *effect = animation(popup);
    return effect && effect->state() == QAbstractAnimation::Running;
}

inline void stop(QWidget *popup)
{
    if (auto *effect = animation(popup))
        delete effect;
}

// The finished list is laid out once. Reveal its actual rows around the trigger
// without resizing the list, scrolling its model or moving text between frames.
inline void start(QWidget *popup, QWidget *anchor)
{
    stop(popup);
    const QRect full = popup->rect();
    const QRect trigger(popup->mapFromGlobal(anchor->mapToGlobal(QPoint())), anchor->size());
    const int top = std::clamp(trigger.top(), 0, full.bottom());
    const int bottom = std::clamp(trigger.bottom(), top, full.bottom());
    const QRegion finalMask = popup->mask();
    const QRegion shape = finalMask.isEmpty() ? QRegion(full) : finalMask;
    auto *effect = new QVariantAnimation(popup);
    effect->setObjectName(QStringLiteral("comboRowReveal"));
    effect->setDuration(150);
    effect->setStartValue(0.0);
    effect->setEndValue(1.0);
    effect->setEasingCurve(QEasingCurve::OutCubic);
    const auto clip = [=](qreal progress) {
        QRect slice = full;
        slice.setTop(qRound(top * (1.0 - progress)));
        slice.setBottom(bottom + qRound((full.bottom() - bottom) * progress));
        applyClip(popup, shape.intersected(slice));
    };
    QObject::connect(effect, &QVariantAnimation::valueChanged, popup, [clip](const QVariant& value) { clip(value.toReal()); });
    QObject::connect(effect, &QVariantAnimation::finished, popup, [popup, finalMask] { applyClip(popup, finalMask); });
    clip(0.0);
    effect->start(QAbstractAnimation::DeleteWhenStopped);
}
}
