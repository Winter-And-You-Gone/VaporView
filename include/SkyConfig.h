#ifndef VaporView_SKY_CONFIG_H_
#define VaporView_SKY_CONFIG_H_

#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <map>
#include <array>
#include "EpsilonRawSatellite.h"
#include "FpgaControlConfig.h"
#include "SensorTransportPath.h"

namespace VaporView
{

constexpr double kDefaultEpsilonCallbackRateHz = 250.0;

inline std::map<uint8_t, int> defaultSkyEpsilonPacketRates()
{
    return {
        {0x40, 250},
        {0x41, 50},
        {0x42, 100},
        {0x50, 100},
        {0x53, 100},
        {0x59, 10},
        {0x5A, 1},
        {0x5C, 10},
        {0x5D, 10},
        {0x63, 50},
        {0x64, 50},
        {Ppk::kMsgRawSatellite, Ppk::kDefaultObservationRateHz},
    };
}

struct SerialDeviceConfig
{
    bool enabled = true;
    QString port;
    int baud_rate = 115200;
    double frequency_hz = 10.0;
    QString source;

    bool operator==(const SerialDeviceConfig& other) const;
    bool operator!=(const SerialDeviceConfig& other) const;
};

struct EpsilonSerialConfig
{
    bool enabled = true;
    QString port;
    int baud_rate = 921600;
    std::map<uint8_t, int> packet_rates = defaultSkyEpsilonPacketRates();
    std::array<double,3> imu_to_main_antenna_body_m{};

    bool operator==(const EpsilonSerialConfig& other) const;
    bool operator!=(const EpsilonSerialConfig& other) const;
};

struct EpsilonRtcmConfig
{
    bool enabled = false;
    int device_port_index = 2;
    QString forward_port;
    int baud_rate = 115200;

    bool operator==(const EpsilonRtcmConfig& other) const;
    bool operator!=(const EpsilonRtcmConfig& other) const;
};

struct TemperatureControllerConfig
{
    bool enabled = false;
    QString port;
    int baud_rate = 9600;
    double frequency_hz = 5.0;
    int slave_address = 1;

    bool operator==(const TemperatureControllerConfig& other) const;
    bool operator!=(const TemperatureControllerConfig& other) const;
};

struct WaveTcpConfig
{
    bool enabled = true;
    QString host = QStringLiteral("127.0.0.1");
    int port = 8888;
    int downsample_ratio = 10;
    int peak_search_start_index = 0;
    int peak_search_end_index = 0;

    bool operator==(const WaveTcpConfig& other) const;
    bool operator!=(const WaveTcpConfig& other) const;
};

struct FpgaPreviewSettings
{
    // Zero inherits the common waveform setting from the Sky profile.
    int downsample_ratio = 0;
    double rate_hz = 0.0;
    bool operator==(const FpgaPreviewSettings& other) const {
        return downsample_ratio == other.downsample_ratio && rate_hz == other.rate_hz;
    }
};

struct TelemetryRateConfig
{
    double basic_rate_hz = 10.0;
    double feature_rate_hz = 10.0;
    double waveform_rate_hz = 1.0;
    double heartbeat_rate_hz = 1.0;
    double status_rate_hz = 1.0;
    FpgaPreviewSettings adc_preview;
    FpgaPreviewSettings dlia_preview;

    bool operator==(const TelemetryRateConfig& other) const;
    bool operator!=(const TelemetryRateConfig& other) const;
};

struct SkyConfigDiff
{
    bool fpga_changed = false;
    bool epsilon_changed = false;
    bool epsilon_packet_rates_changed = false;
    bool epsilon_rtcm_changed = false;
    bool ptb_changed = false;
    bool hc2a_changed = false;
    bool bmp390_changed = false;
    bool sht45_changed = false;
    bool lidar_changed = false;
    bool temperature_controller_changed = false;
    bool tec103_remote_changed = false;
    bool ai8_temperature_controller_changed = false;
    bool wave_tcp_changed = false;
    bool telemetry_changed = false;
    bool sensor_transport_path_changed = false;
};

struct SkyConfig
{
    SensorTransportPath sensor_transport_path = SensorTransportPath::DirectDevices;
    struct FpgaConfig {
        bool enabled = false;
        QString locator;
        int tec103StartupPorts = 1;
        FpgaControlConfig configuration;
    } fpga;
    EpsilonSerialConfig epsilon;
    EpsilonRtcmConfig epsilon_rtcm;
    SerialDeviceConfig ptb;
    SerialDeviceConfig bmp390{false,{},115200,1.0,{}};
    SerialDeviceConfig sht45{false,{},115200,1.0,{}};
    SerialDeviceConfig hc2a;
    SerialDeviceConfig lidar{false};
    TemperatureControllerConfig temperature_controller;
    TemperatureControllerConfig tec103_remote;
    TemperatureControllerConfig ai8_temperature_controller;
    WaveTcpConfig wave_tcp;
    TelemetryRateConfig telemetry;

    static SkyConfig defaults();
    static bool loadFromFile(const QString& filename, SkyConfig& config, QString *errorMessage = nullptr);
    bool saveToFile(const QString& filename, QString *errorMessage = nullptr) const;
    static bool fromJson(const QJsonObject& object, SkyConfig& config, QString *errorMessage = nullptr);
    QJsonObject toJson() const;
    bool validate(QString *errorMessage = nullptr) const;
    void normalizeEnvironmentalDevices();
    SkyConfigDiff diff(const SkyConfig& other) const;
};

}  // namespace VaporView

#endif
