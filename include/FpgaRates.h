#pragma once

#include <QtGlobal>

namespace VaporView::FpgaRates {
constexpr quint32 Clock = 100000000;
constexpr quint32 NativeCycleCapacity = 20480;
constexpr quint32 NativeMinFragment = 128;
constexpr quint32 AdcMaxRequest = 2000000;
constexpr quint32 AdcFast = Clock / 51;
constexpr quint32 AdcIndependent = 1997395;
constexpr quint32 IndependentProfile = 0x00040104;
constexpr quint32 FastProfile = 0x00040103;
constexpr quint32 SpiDefault = 20000000;
constexpr quint32 SpiDdrRequest = 22222223;
constexpr quint32 SpiSerialRequest = 24600000;
constexpr quint32 SerialCapacity = 1000000;
constexpr quint32 DdrCapacity = (Clock + 112) / 113;

constexpr quint32 ceilDiv(quint32 n, quint32 d) { return d ? n / d + (n % d != 0) : 0; }
constexpr quint32 adcActual(quint32 request, bool independent)
{
    if (independent && request >= AdcIndependent && request <= AdcMaxRequest) return AdcIndependent;
    return request ? Clock / qMax(51u, ceilDiv(Clock, request)) : 0;
}
constexpr quint32 builtinProfile(quint32 input)
{
    return input == AdcIndependent ? IndependentProfile : input == AdcFast ? FastProfile : 0x00040101;
}
constexpr bool builtinSupported(quint32 input, quint32 cutoff)
{
    return input == AdcIndependent || input == AdcFast || input == 1000000 || (input && input < 1000000 && cutoff == 1000);
}
constexpr bool validSpi(quint32 request)
{
    return (request && request <= SpiDefault) || request == SpiDdrRequest || request == SpiSerialRequest;
}
constexpr quint32 dacId(int channel, quint32 minor)
{
    return ((0x12u + channel) << 16) | 0x100u | minor;
}
constexpr quint32 legacyCapacity(quint32 spi)
{
    if (!validSpi(spi)) return 0;
    return quint32(Clock / (48ull * ceilDiv(Clock, 2 * spi) + 20));
}
constexpr quint32 capacity(quint32 spi, quint32 minor)
{
    if (minor == 6 && spi == SpiSerialRequest) return SerialCapacity;
    if ((minor == 5 || minor == 6) && spi == SpiDdrRequest) return DdrCapacity;
    if (!spi || spi > SpiDefault) return 0;
    return minor >= 4 && spi == SpiDefault ? Clock / 125 : legacyCapacity(spi);
}
constexpr quint32 spiActual(quint32 spi, quint32 update, quint32 minor = 5)
{
    if (!validSpi(spi)) return 0;
    if (spi == SpiSerialRequest && minor != 6) return 0;
    if (spi == SpiSerialRequest && update > Clock / 113) return SpiSerialRequest;
    if (spi >= SpiDdrRequest && update > Clock / 125) return 22222222;
    if (spi >= SpiDefault && update > legacyCapacity(spi)) return SpiDefault;
    const auto half = ceilDiv(Clock, 2 * spi);
    if (minor == 6) return quint32(246000000 / ((492ull * half + 99) / 100));
    return Clock / (2 * half);
}
}
