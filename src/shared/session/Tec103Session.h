#pragma once

#include "TelemetryTypes.h"
#include "data_types.h"
#include <QStringList>
#include <cmath>

namespace VaporView::Session
{
// TC1 registers keep the existing 1xxx/2xxx mapping. Common registers use
// 0xxx for in-situ and 3xxx for remote, leaving legacy RD105 records intact.
constexpr quint16 tec103RawRecordType(bool remote, quint16 reg)
{
    if (!remote) return reg;
    return (reg & 0x0fff) | (reg < 0x1000 ? 0x3000 : 0x2000);
}

inline void appendTec103Fields(QStringList& row, const TemperatureControllerData& data)
{
    for (int i = 0; i < 2; ++i) {
        if (!data.direct) {
            row << QString() << QString() << QString() << QString() << QString();
            continue;
        }
        const auto& endpoint = data.endpoints[i];
        row << QString::number(int(i ? SkyDeviceId::Tec103Remote : SkyDeviceId::Tec103InSitu))
            << (endpoint.valid ? QStringLiteral("true") : QStringLiteral("false"))
            << (std::isfinite(endpoint.internal) ? QString::number(endpoint.internal, 'f', 6) : QString())
            << QString::number(endpoint.error) << QString::number(data.channels[i].sample_time_us);
    }
}
}
