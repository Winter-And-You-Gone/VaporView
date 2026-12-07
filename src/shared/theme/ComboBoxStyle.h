#pragma once

#include <QColor>
#include <QPainter>
#include <QPainterPath>

namespace VaporView::ComboBoxStyle
{
inline QColor panel(bool dark) { return dark ? QColor(43, 43, 43) : QColor(255, 255, 255); }
inline QColor border(bool dark) { return dark ? QColor(65, 65, 65) : QColor(230, 230, 230); }
inline QColor text(bool dark) { return dark ? QColor(245, 245, 245) : QColor(23, 23, 23); }
inline QColor highlight(bool dark) { return dark ? QColor(54, 54, 54) : QColor(240, 240, 240); }
inline QColor indicator(bool dark) { return dark ? QColor(146, 146, 146) : QColor(115, 115, 115); }

void drawPopupShadow(QPainter& painter, const QSize& size, const QRectF& panel, int radius);

inline void drawCheck(QPainter& painter, const QRectF& bounds, bool dark)
{
    painter.save();
    painter.translate(bounds.center());
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(indicator(dark), 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    QPainterPath path;
    path.moveTo(-5, 0);
    path.lineTo(-2, 3);
    path.lineTo(5.5, -4);
    painter.drawPath(path);
    painter.restore();
}
}
