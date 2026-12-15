#pragma once

#include "Ai8TemperatureControllerProtocol.h"

#include <algorithm>
#include <cmath>

namespace VaporView::Ground
{
inline constexpr int kAi8DisplayChannels = 6;

inline bool hasVisibleAi8Measurement(const Ai8TemperatureControllerProtocol::LiveData& data)
{
    return data.valid && std::any_of(data.measuredC.begin(), data.measuredC.begin() + kAi8DisplayChannels,
                                     [](double value) { return std::isfinite(value); });
}

inline bool hasVisibleAi8State(const Ai8TemperatureControllerProtocol::LiveData& data)
{
    return (data.detailedChannel >= 1 && data.detailedChannel <= kAi8DisplayChannels) ||
        std::any_of(data.controlStates.begin(), data.controlStates.begin() + kAi8DisplayChannels, [](auto state) {
            return state != Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
        });
}
}
