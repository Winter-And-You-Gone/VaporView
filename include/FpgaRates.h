#pragma once

#include <QtGlobal>

namespace VaporView::FpgaRates {
constexpr quint32 Clock = 100000000;
constexpr quint32 AdcMaxRequest = 2000000;
constexpr quint32 AdcFast = Clock / 51;
constexpr quint32 FastProfile = 0x00040103;
constexpr quint32 SpiDefault = 20000000;
constexpr quint32 SpiDdrRequest = 22222223;
constexpr quint32 DdrCapacity = (Clock + 112) / 113;

constexpr quint32 ceilDiv(quint32 n, quint32 d) { return d ? n / d + (n % d != 0) : 0; }
constexpr quint32 adcActual(quint32 request)
{
    return request ? Clock / qMax(51u, ceilDiv(Clock, request)) : 0;
}
constexpr bool builtinSupported(quint32 input, quint32 cutoff)
{
    return input == AdcFast || input == 1000000 || (input && input < 1000000 && cutoff == 1000);
}
constexpr bool validSpi(quint32 request)
{
    return (request && request <= SpiDefault) || request == SpiDdrRequest;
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
    if (minor == 5 && spi == SpiDdrRequest) return DdrCapacity;
    if (!spi || spi > SpiDefault) return 0;
    return minor >= 4 && spi == SpiDefault ? Clock / 125 : legacyCapacity(spi);
}
constexpr quint32 spiActual(quint32 spi, quint32 update)
{
    if (!validSpi(spi)) return 0;
    if (spi == SpiDdrRequest && update > Clock / 125) return 22222222;
    if (spi >= SpiDefault && update > legacyCapacity(spi)) return SpiDefault;
    return Clock / (2 * ceilDiv(Clock, 2 * spi));
}
}
