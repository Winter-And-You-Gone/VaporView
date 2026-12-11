#pragma once
#include <QWidget>
#include <QPainter>

class RadioBars : public QWidget {
public:
    explicit RadioBars(QWidget *parent) : QWidget(parent) { setFixedSize(22, 14); }
    int level = 0;
    int count = 3;
protected:
    void paintEvent(QPaintEvent *) override {
        static const QColor palette[] = { QColor("#808995"), QColor("#d75a51"), QColor("#bc851d"), QColor("#22935a") };
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < count; ++i) {
            QColor color = palette[i < level ? qMin(level, 3) : 0];
            if (i >= level) color.setAlpha(90);
            p.setBrush(color);
            p.drawRoundedRect(QRectF(1 + i * (count == 4 ? 5 : 7), count == 4 ? 10 - i * 3 : 9 - i * 4,
                                     count == 4 ? 4 : 5, count == 4 ? 4 + i * 3 : 5 + i * 4), 1.2, 1.2);
        }
    }
};
