#pragma once

#include <QDebug>
#include <cstdio>
#include <QEventLoop>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

namespace VaporViewTest {

template<class Measure>
bool stableFirstFrame(const char *name, Measure measure)
{
    const auto first = measure();
    QEventLoop delay;
    QTimer::singleShot(180, &delay, &QEventLoop::quit);
    delay.exec();
    const auto settled = measure();
    std::fprintf(stderr, "%s first=%s settled=%s\n", name,
                 qPrintable(QDebug::toString(first)), qPrintable(QDebug::toString(settled)));
    return first == settled;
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
