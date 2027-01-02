#pragma once

#include "EpsilonMaintenance.h"
#include "EpsilonSettings.h"
#include <QString>
#include <utility>

namespace VaporView
{
struct EpsilonConfigurationResult
{
    bool command_succeeded = false;
    bool live_stream_restarted = false;
    QString error_message;
    VaporView::EpsilonSettingsSnapshot settings_snapshot;
    VaporView::EpsilonMaintenanceResult maintenance_result;
    VaporView::EpsilonDgnssSnapshot dgnss_snapshot;

    bool succeeded() const
    {
        return command_succeeded && live_stream_restarted;
    }
};

class FpgaEpsilon
{
public:
    explicit FpgaEpsilon(EpsilonSettingsExchange exchange) : exchange_(std::move(exchange)) {}

    EpsilonConfigurationResult configurePacketRates(const std::map<uint8_t, int>& rates) const;
    EpsilonConfigurationResult readSettings(EpsilonSettingsGroup group) const;
    EpsilonConfigurationResult applySettings(const EpsilonSettingsOperation& settings) const;
    static EpsilonConfigurationResult rebootDevice();
    static QString magneticCalibrationUnsupported();
    EpsilonConfigurationResult calibrateMaintenance(EpsilonMaintenanceAction action,
        EpsilonMaintenanceProgress progress = {}, std::function<bool()> cancelled = {}) const;
    EpsilonConfigurationResult readDgnss() const;
    EpsilonConfigurationResult applyDgnss(const EpsilonDgnssOperation& settings) const;
    EpsilonConfigurationResult applyMainAntennaLeverArm(double x, double y, double z) const;
    EpsilonConfigurationResult configureRtcmPort(int port, int baud) const;

private:
    EpsilonSettingsExchange exchange_;
};
} // namespace VaporView
