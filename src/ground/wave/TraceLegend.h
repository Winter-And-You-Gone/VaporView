#pragma once

#include "WavePlotFrame.h"
#include <QAbstractButton>
#include <QEvent>
#include <QHBoxLayout>
#include <QVariantAnimation>

namespace VaporView
{
class TraceSwatch final : public QAbstractButton
{
public:
    explicit TraceSwatch(AppThemeColor color) : color_(color)
    {
        setFixedSize(20, 18);
        setCheckable(true);
        setChecked(true);
        setCursor(Qt::PointingHandCursor);
        zoom_.setDuration(120);
        zoom_.setStartValue(0.0);
        zoom_.setEndValue(1.0);
        connect(&zoom_, &QVariantAnimation::valueChanged, this, [this] { update(); });
    }

private:
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::Enter || event->type() == QEvent::Leave || event->type() == QEvent::Hide) {
            const bool entering = event->type() == QEvent::Enter;
            zoom_.setDirection(entering ? QAbstractAnimation::Forward : QAbstractAnimation::Backward);
            if (event->type() == QEvent::Hide) {
                zoom_.stop();
                zoom_.setCurrentTime(0);
            } else if (zoom_.state() != QAbstractAnimation::Running) zoom_.start();
        }
        return QAbstractButton::event(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto color = appThemeColor(color_, WavePlotFrame::plotThemeFor(this).dark);
        painter.setPen(QPen(color, 1.5));
        if (isChecked()) painter.setBrush(color);
        const qreal inset = 3.5 - 2.0 * zoom_.currentValue().toReal() + (isDown() ? 1 : 0);
        painter.drawRoundedRect(QRectF(rect()).adjusted(inset, inset+1, -inset, -inset-1), 2, 2);
    }
    AppThemeColor color_;
    QVariantAnimation zoom_;
};

struct TraceLegend
{
    void attach(QHBoxLayout *header)
    {
        before = new TraceSwatch(AppThemeColor::PlotSeriesWaveBlue);
        after = new TraceSwatch(AppThemeColor::PlotSeriesWaveOrange);
        before->setObjectName(QStringLiteral("traceBefore"));
        after->setObjectName(QStringLiteral("traceAfter"));
        for (auto *swatch : {before, after}) {
            header->addWidget(swatch, 0, Qt::AlignVCenter);
            swatch->hide();
        }
    }

    void showPair(bool visible, const QString &input, const QString &output)
    {
        before->setVisible(visible);
        after->setVisible(visible);
        if (!visible) return;
        if (before->toolTip() != input) before->setToolTip(input);
        if (after->toolTip() != output) after->setToolTip(output);
    }

    TraceSwatch *before = nullptr, *after = nullptr;
};
}
