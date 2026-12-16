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

// EPSILON2 sections 11.4.2 and 11.4.3. Keep the original status for diagnostics.
inline bool navigationFaultBlocksIns(const EpsilonData& data)
{
    constexpr std::uint16_t systemFailure = 1u << 0;
    constexpr std::uint16_t pressureFailure = 1u << 4;
    constexpr std::uint16_t pressureAltitudeEnabled = 1u << 12;
    const auto status = data.system_status_bits;
    if (status == (systemFailure | pressureFailure) || status == pressureFailure)
        return (data.filter_status_bits & pressureAltitudeEnabled) != 0;
    return (status & (systemFailure | pressureFailure)) != 0;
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
