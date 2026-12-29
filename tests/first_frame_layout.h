#pragma once

#include <QDebug>
#include <cstdio>
#include <QEvent>
#include <QEventLoop>
#include <optional>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

namespace VaporViewTest {

template<class Trigger, class Measure>
bool stableFirstFrame(const char *name, QWidget *target, Trigger trigger, Measure measure)
{
    struct FirstPaint final : QObject {
        explicit FirstPaint(Measure &sample) : sample(sample) {}
        Measure &sample;
        std::optional<decltype(measure())> metrics;
        bool eventFilter(QObject *, QEvent *event) override
        {
            if (!metrics && event->type() == QEvent::Paint)
                metrics = sample();
            return false;
        }
    } paint(measure);
    target->installEventFilter(&paint);
    trigger();
    const auto first = measure();
    QEventLoop delay;
    QTimer::singleShot(180, &delay, &QEventLoop::quit);
    delay.exec();
    const auto settled = measure();
    std::fprintf(stderr, "%s first=%s paint=%s settled=%s\n", name,
                 qPrintable(QDebug::toString(first)),
                 paint.metrics ? qPrintable(QDebug::toString(*paint.metrics)) : "missing",
                 qPrintable(QDebug::toString(settled)));
    return first == settled && paint.metrics == settled;
}

inline QList<int> cardGeometry(QScrollArea *scroll, std::initializer_list<QWidget *> cards)
{
    QList<int> result{scroll->verticalScrollBar()->value(), scroll->horizontalScrollBar()->value()};
    for (auto *card : cards) {
        if (!card || !card->isVisible()) qFatal("Missing first-frame card");
        result << card->mapTo(scroll->viewport(), QPoint()).y() << card->height();
    }
    return result;
}

} // namespace VaporViewTest
