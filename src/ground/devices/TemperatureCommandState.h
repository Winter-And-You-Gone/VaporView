#pragma once

#include "TelemetryTypes.h"
#include "data_types.h"

#include <optional>

namespace VaporView::Ground::Devices
{

inline bool isInSituTemperatureDevice(SkyDeviceId device)
{
    return device == SkyDeviceId::TemperatureController || device == SkyDeviceId::Tec103InSitu;
}

inline bool isInSituTemperatureCommand(CommandId command, const TemperatureControllerCommand& payload)
{
    return isInSituTemperatureDevice(payload.device_id) && payload.channel <= 1 &&
           (command == CommandId::QueryDeviceStatus ||
            (command >= CommandId::SetTemperatureTarget && command <= CommandId::SetTemperatureStartupDelay));
}

struct TemperatureSerialSettingsUpdate
{
    std::optional<int> slaveAddress;
    std::optional<int> baudRate;
};

int temperatureRs485BaudRateForIndex(quint16 index);

TemperatureSerialSettingsUpdate applyConfirmedTemperatureCommand(
    TemperatureControllerData& state,
    CommandId command,
    const TemperatureControllerCommand& payload);

void persistTemperatureSerialSettings(const TemperatureSerialSettingsUpdate& update, bool remote = false);

}  // namespace VaporView::Ground::Devices
