#pragma once
#include <QtGlobal>

namespace VaporView::FpgaParameterStorage {
inline constexpr quint32 ApiAddress = 0xa100, Status = 0xa104, Command = 0xa108;
inline constexpr quint32 Api = 0x4e560101;
inline constexpr quint32 Adc = 1, Wms = 2, Dlia0 = 4, Dlia1 = 8, Common = 16;
constexpr quint32 sensor(unsigned source) { return source >= 0x40 && source <= 0x46 ? 32u << (source-0x40) : 0; }
constexpr quint32 saveLast(quint32 groups) { return (groups << 4) | 1u; }
inline constexpr quint32 SaveDefaults = 2, RestoreDefaults = 3;
}
