#pragma once
#include <QString>

namespace VaporView::WaterCalibrationUnits
{
inline constexpr double defaultCellPathM = 100.0;
inline const QString integratedColumn = QStringLiteral("ppmv·m");

inline QString opticalChannel(int channel, bool english = false)
{
    if (channel == 0) return english ? QStringLiteral("CH0 · 1368 nm in-situ") : QStringLiteral("CH0 · 1368 nm 原位");
    if (channel == 1) return english ? QStringLiteral("CH1 · 816 nm remote") : QStringLiteral("CH1 · 816 nm 遥测");
    return {};
}
}
