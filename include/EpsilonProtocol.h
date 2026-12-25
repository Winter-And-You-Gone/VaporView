#ifndef VAPORVIEW_EPSILON_PROTOCOL_H
#define VAPORVIEW_EPSILON_PROTOCOL_H

#include "data_types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <map>

namespace VaporView::EpsilonProtocol
{

// This EPSILON has no barometer. Clear the summary only for a pressure-only fault.
inline constexpr std::uint16_t systemStatus(std::uint16_t bits)
{
    constexpr std::uint16_t pressureFailure = 1u << 4;
    return bits == (1u | pressureFailure) ? 0 : bits & ~pressureFailure;
}

inline bool navigationFaultBlocksIns(const EpsilonData& data)
{
    return (systemStatus(data.system_status_bits) & 1u) != 0;
}

// Shared by the serial collector and FPGA adapter. Callers set data.timestamp
// to the current monotonic frame time before decoding attitude-bearing packets.
bool decodeCorePacket(EpsilonData& data,
                      std::uint8_t packetId,
                      const std::uint8_t *payload,
                      std::size_t payloadSize);

void resolveAttitudeState(EpsilonData& data,
                          std::chrono::steady_clock::time_point now);

bool packetRateCommandAccepted(const std::string& response,
                               std::uint8_t packetId,
                               int expectedRateHz);
std::map<std::uint8_t,int> parseFmsgRates(const std::string& response);

}  // namespace VaporView::EpsilonProtocol

#endif
