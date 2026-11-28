#pragma once
#include <QString>

namespace VaporView::WaterCalibrationUnits
{
inline constexpr double effectiveCellPathM = 100.0;
inline const QString integratedColumn = QStringLiteral("ppmv·m");

// Older calibrations use the column unit for both wavelengths.
inline QString forWavelength(const QString& columnUnit, int wavelength)
{
    return wavelength == 1368 && columnUnit == integratedColumn ? QStringLiteral("ppmv") : columnUnit;
}
}
