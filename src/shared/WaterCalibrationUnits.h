#pragma once
#include <QString>

namespace VaporView::WaterCalibrationUnits
{
inline constexpr double defaultCellPathM = 0.10;
inline const QString integratedColumn = QStringLiteral("ppmv·m");

inline QString opticalChannel(int channel, bool english = false)
{
    if (channel == 0) return english ? QStringLiteral("CH0 · 1368 nm in-situ") : QStringLiteral("CH0 · 1368 nm 原位");
    return {};
}
}
