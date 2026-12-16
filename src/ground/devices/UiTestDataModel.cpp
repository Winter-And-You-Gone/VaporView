#include "ground/devices/UiTestDataModel.h"
#include "EpsilonRawSatellite.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>

namespace VaporView::Ground::Devices
{
namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr int kUiTestGnssCycleIntervalMs = 3000;
constexpr qint64 kUiTestLidarWideDistanceStartMs = 3000;
constexpr qint64 kUiTestLidarDistanceCycleIntervalMs = 3000;
constexpr qint64 kUiTestLidarWideDistanceDurationMs = 2000;
constexpr double kUiTestTemperaturePidAmplitudeC = 1.25;
constexpr double kUiTestTemperaturePidAngularRate = 1.35;
constexpr double kUiTestTemperaturePidDampingPerSecond = 0.125;
constexpr double kUiTestAi8TemperatureTargetC = 25.0;

struct UiTestGnssStatus
{
    int fixCode;
    const char *fixText;
    int satellites;
    double horizontalAccuracyM;
    double verticalAccuracyM;
};

constexpr std::array<UiTestGnssStatus, 10> kUiTestGnssCycle{{
    {6, "RTK_FIXED", 24, 0.015, 0.025},
    {5, "RTK_FLOAT", 22, 0.18, 0.26},
    {9, "RTK_DUAL", 26, 0.012, 0.020},
    {4, "DGPS", 18, 0.65, 0.95},
    {3, "3D", 16, 1.20, 1.80},
    {2, "2D", 12, 2.50, std::numeric_limits<double>::quiet_NaN()},
    {8, "PPP", 20, 0.08, 0.12},
    {7, "STATIC", 21, 0.04, 0.07},
    {1, "NO_FIX", 7, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()},
    {0, "NO_GPS", 0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()},
}};

std::chrono::steady_clock::time_point sampleTimestamp(qint64 elapsedMs)
{
    return std::chrono::steady_clock::time_point(std::chrono::milliseconds(elapsedMs + 1));
}

bool connected(DeviceState state)
{
    return state == DeviceState::Connected;
}

double boundedRandom(qint64 elapsedMs, int salt, double minimum, double maximum)
{
    const qint64 bucket = std::max<qint64>(0, elapsedMs) / 350;
    std::uint64_t value =
        static_cast<std::uint64_t>(bucket + 1) * 0x9E3779B185EBCA87ull;
    value ^= static_cast<std::uint64_t>(salt + 1) * 0xC2B2AE3D27D4EB4Full;
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ull;
    value ^= value >> 33;
    const double unit =
        static_cast<double>(value & 0xFFFFFFull) / static_cast<double>(0xFFFFFFull);
    return minimum + ((maximum - minimum) * unit);
}

std::array<double, 4> quaternionFromEulerDeg(double rollDeg, double pitchDeg, double yawDeg)
{
    const double roll = rollDeg * kPi / 180.0;
    const double pitch = pitchDeg * kPi / 180.0;
    const double yaw = yawDeg * kPi / 180.0;
    const double cr = std::cos(roll * 0.5);
    const double sr = std::sin(roll * 0.5);
    const double cp = std::cos(pitch * 0.5);
    const double sp = std::sin(pitch * 0.5);
    const double cy = std::cos(yaw * 0.5);
    const double sy = std::sin(yaw * 0.5);
    return {
        cr * cp * cy + sr * sp * sy,
        sr * cp * cy - cr * sp * sy,
        cr * sp * cy + sr * cp * sy,
        cr * cp * sy - sr * sp * cy
    };
}

double attitudeDeltaDeg(double lhsRoll,
                        double lhsPitch,
                        double lhsYaw,
                        double rhsRoll,
                        double rhsPitch,
                        double rhsYaw)
{
    const double dRoll = lhsRoll - rhsRoll;
    const double dPitch = lhsPitch - rhsPitch;
    const double dYaw = lhsYaw - rhsYaw;
    return std::sqrt(dRoll * dRoll + dPitch * dPitch + dYaw * dYaw);
}

const UiTestGnssStatus& uiTestGnssStatus(qint64 elapsedMs)
{
    const qint64 bucket = std::max<qint64>(0, elapsedMs) / kUiTestGnssCycleIntervalMs;
    return kUiTestGnssCycle[static_cast<std::size_t>(
        bucket % static_cast<qint64>(kUiTestGnssCycle.size()))];
}

bool uiTestLidarUsesWideDistance(qint64 elapsedMs)
{
    const qint64 nonNegativeElapsedMs = std::max<qint64>(0, elapsedMs);
    if (nonNegativeElapsedMs < kUiTestLidarWideDistanceStartMs)
    {
        return false;
    }

    return (nonNegativeElapsedMs - kUiTestLidarWideDistanceStartMs) %
               kUiTestLidarDistanceCycleIntervalMs <
        kUiTestLidarWideDistanceDurationMs;
}

double uiTestTemperatureMeasurement(double target,
                                    double seconds,
                                    std::size_t channelIndex,
                                    bool outputEnabled)
{
    if (!std::isfinite(target))
    {
        return target;
    }

    const double channelPhase = static_cast<double>(channelIndex) * 0.35;
    if (!outputEnabled)
    {
        return target + std::sin(seconds * 0.55 + channelPhase) * 0.35;
    }

    const double dampedOscillation =
        kUiTestTemperaturePidAmplitudeC *
        std::exp(-kUiTestTemperaturePidDampingPerSecond * seconds) *
        std::sin(kUiTestTemperaturePidAngularRate * seconds - kPi / 2.0 + channelPhase);
    return target + dampedOscillation;
}

std::uint16_t uiTestFilterStatusBits(int fixCode)
{
    if (fixCode <= 0)
    {
        return 0;
    }
    std::uint16_t bits = static_cast<std::uint16_t>((fixCode & 0x0F) << 4);
    if (fixCode >= 2)
    {
        bits = static_cast<std::uint16_t>(bits | 0x000B);
    }
    if (fixCode == 9)
    {
        bits = static_cast<std::uint16_t>(bits | 0x0004);
    }
    return bits;
}

std::uint16_t uiTestUpdateStatusBits(int fixCode)
{
    switch (fixCode)
    {
    case 2:
    case 7:
        return 0x0004;
    case 3:
    case 4:
    case 8:
        return 0x000c;
    case 5:
    case 6:
    case 9:
        return 0x002c;
    default:
        return 0;
    }
}

} // namespace

UiTestDataModel::UiTestDataModel()
{
    reset();
}

void UiTestDataModel::reset(qint64 elapsedMs)
{
    scenario_ = UiTestScenario::Normal;
    scenario_started_ms_ = elapsedMs;
    device_states_.fill(DeviceState::Connected);
    resetTemperatureState();
    epsilon_settings_.clear();
    for (auto group : epsilonSettingsGroups())
        for (const auto& descriptor : epsilonParameterDescriptors(group))
        {
            double value = descriptor.kind == EpsilonParameterKind::Boolean ? 1.0 : 0.0;
            if (descriptor.kind == EpsilonParameterKind::Enumeration && !descriptor.options.empty())
                value = descriptor.options.front().value;
            else if (descriptor.unit == "m") value = 0.25;
            else if (descriptor.unit == "deg") value = 1.5;
            else if (descriptor.unit == "Hz") value = 25.0;
            else if (descriptor.unit == "ratio") value = 1.0;
            if (descriptor.has_range) value = std::clamp(value, descriptor.minimum, descriptor.maximum);
            epsilon_settings_[descriptor.name] = value;
        }
    epsilon_settings_["COMM_BAUD1"] = 8;
    epsilon_settings_["COMM_BAUD2"] = 5;
    epsilon_settings_["COMM_STREAM_TYP1"] = 1;
    epsilon_settings_["COMM_STREAM_TYP2"] = 3;
    epsilon_settings_["MSG_OUT_NMEA"] = 4;
    epsilon_dgnss_ = {{"RTCM_TYPE", "1"}, {"NET_INFO_IMEI", "000000000000001"},
        {"NET_INFO_CCID", "00000000000000000001"}, {"NTRIP_SVR_DOMAIN", "ui-test.invalid"},
        {"NTRIP_SVR_PORT", "2101"}, {"NTRIP_MOUNT", "UI_TEST_RTCM"},
        {"NTRIP_ACCOUNT", "ui-test"}, {"NTRIP_PASSWORD", "ui-test"}, {"FDI_AUTH", "ui-test"}};
}

void UiTestDataModel::setScenario(UiTestScenario scenario, qint64 elapsedMs)
{
    scenario_ = scenario;
    scenario_started_ms_ = elapsedMs;
    device_states_.fill(DeviceState::Connected);
    resetTemperatureState();
    if (scenario == UiTestScenario::PartialFailure)
    {
        setDeviceState(SkyDeviceId::Ptb, DeviceState::Error);
        setDeviceState(SkyDeviceId::Hc2a, DeviceState::Disconnected);
        temperature_state_.error_code = 0x0004;
    }
}

UiTestScenario UiTestDataModel::scenario() const
{
    return scenario_;
}

EpsilonSettingsSnapshot UiTestDataModel::epsilonSettings(EpsilonSettingsGroup group) const
{
    EpsilonSettingsSnapshot result;
    result.group = group;
    const auto& descriptors = epsilonParameterDescriptors(group);
    for (const auto& descriptor : descriptors)
    {
        if (scenario_ == UiTestScenario::PartialFailure && &descriptor == &descriptors.back())
            result.unsupported.push_back(descriptor.name);
        else
            result.values.emplace(descriptor.name, epsilon_settings_.at(descriptor.name));
    }
    return result;
}

EpsilonDgnssSnapshot UiTestDataModel::epsilonDgnss() const
{
    EpsilonDgnssSnapshot result;
    result.values = epsilon_dgnss_;
    if (scenario_ == UiTestScenario::PartialFailure)
    {
        result.values.erase("FDI_AUTH");
        result.unsupported.push_back("FDI_AUTH");
    }
    return result;
}

RtcmStatusSnapshot UiTestDataModel::rtcmStatus(qint64 elapsedMs, bool remote) const
{
    const bool stalled = scenario_ == UiTestScenario::DataStalled;
    const bool degraded = scenario_ == UiTestScenario::PartialFailure;
    RtcmStatusSnapshot result;
    result.remote = remote;
    result.available = true;
    result.health = !remote ? RtcmHealth::Local : stalled ? RtcmHealth::Interrupted
        : degraded ? RtcmHealth::Warning : RtcmHealth::Normal;
    result.ageMs = stalled ? 6000 : degraded ? 1800 : 150;
    result.bytesPerSecond = stalled ? 0.0 : degraded ? 512.0 : 2048.0;
    result.lossAvailable = remote;
    result.lossPercent = degraded ? 7.5 : 0.2;
    result.lossWarning = degraded;
    const qint64 sampleMs = stalled ? scenario_started_ms_ : elapsedMs;
    result.receivedChunks = static_cast<quint64>(std::max<qint64>(0, sampleMs) / 1000 + 1);
    result.receivedBytes = result.receivedChunks * 2048;
    result.linkFramesReceived = result.receivedChunks * 10;
    result.linkFramesLost = degraded ? result.receivedChunks : 0;
    result.droppedChunks = degraded ? result.receivedChunks : 0;
    result.droppedBytes = result.droppedChunks * 256;
    return result;
}

bool UiTestDataModel::applyEpsilonSettings(const EpsilonSettingsOperation& operation, std::string& error)
{
    if (!validateEpsilonSettings(operation, error)) return false;
    const auto snapshot = epsilonSettings(operation.group);
    for (const auto& entry : operation.values)
        if (snapshot.values.find(entry.first) == snapshot.values.end())
        {
            error = "UI test parameter is unsupported: " + entry.first;
            return false;
        }
    for (const auto& entry : operation.values) epsilon_settings_[entry.first] = entry.second;
    return true;
}

bool UiTestDataModel::applyEpsilonDgnss(const EpsilonDgnssOperation& operation, std::string& error)
{
    if (!validateEpsilonDgnss(operation, error)) return false;
    const auto snapshot = epsilonDgnss();
    for (const auto& entry : operation.values)
        if (snapshot.values.find(entry.first) == snapshot.values.end())
        {
            error = "UI test DGNSS field is unsupported: " + entry.first;
            return false;
        }
    for (const auto& entry : operation.values) epsilon_dgnss_[entry.first] = entry.second;
    return true;
}

void UiTestDataModel::setAllDevicesConnected(bool isConnected)
{
    device_states_.fill(isConnected ? DeviceState::Connected
                                    : DeviceState::Disconnected);
}

void UiTestDataModel::setDeviceState(SkyDeviceId device, DeviceState state)
{
    const int index = deviceIndex(device);
    if (index >= 0)
    {
        device_states_[static_cast<std::size_t>(index)] = state;
    }
}

DeviceState UiTestDataModel::deviceState(SkyDeviceId device) const
{
    const int index = deviceIndex(device);
    return index >= 0
        ? device_states_[static_cast<std::size_t>(index)]
        : DeviceState::Disabled;
}

void UiTestDataModel::applyTemperatureCommand(
    CommandId command,
    const TemperatureControllerCommand& payload)
{
    const int channelIndex = std::clamp<int>(payload.channel, 1, 2) - 1;
    TemperatureControllerChannelData& channel =
        temperature_state_.channels[static_cast<std::size_t>(channelIndex)];
    switch (command)
    {
    case CommandId::SetTemperatureTarget:
        channel.target_temperature_c = payload.target_temperature_c;
        break;
    case CommandId::SetTemperatureOutputEnabled:
        channel.output_enabled = payload.output_enabled;
        break;
    case CommandId::SetTemperatureOutputMode:
        channel.output_mode = payload.output_mode;
        break;
    case CommandId::SetTemperatureMaxOutputPercent:
        channel.max_output_percent = payload.max_output_percent;
        break;
    case CommandId::SetTemperaturePid:
        channel.kp = payload.kp;
        channel.ki = payload.ki;
        channel.kd = payload.kd;
        break;
    case CommandId::SetTemperatureAutoPid:
        channel.auto_pid_mode = payload.auto_pid_mode;
        break;
    case CommandId::SetTemperatureOvertempUpper:
        channel.overtemp_upper_c = payload.overtemp_upper_c;
        break;
    case CommandId::SetTemperatureOvertempLower:
        channel.overtemp_lower_c = payload.overtemp_lower_c;
        break;
    case CommandId::SetTemperatureSlope:
        channel.temperature_slope_c_per_s = payload.temperature_slope_c_per_s;
        break;
    case CommandId::SetTemperatureStartupDelay:
        channel.startup_delay_s = payload.startup_delay_s;
        break;
    case CommandId::SetTemperatureSensorConfig:
        channel.sensor_model = payload.sensor_model;
        channel.ntc_b = payload.ntc_b;
        channel.ntc_r0 = payload.ntc_r0;
        channel.pt_r0 = payload.pt_r0;
        channel.pt_a = payload.pt_a;
        channel.pt_b = payload.pt_b;
        channel.pt_c = payload.pt_c;
        channel.polynomial_mantissas = payload.polynomial_mantissas;
        for (std::size_t index = 0; index < channel.polynomial_exponents.size(); ++index)
        {
            channel.polynomial_exponents[index] = payload.polynomial_exponents[index];
        }
        break;
    case CommandId::SetTemperatureControllerMode:
        temperature_state_.controller_mode = payload.controller_mode;
        break;
    case CommandId::SetTemperatureDeviceAddress:
        temperature_state_.device_address = payload.device_address;
        break;
    case CommandId::SetTemperatureRs485Baud:
        temperature_state_.rs485_baud_index = payload.rs485_baud_index;
        break;
    case CommandId::SetTemperatureOvertempOutputMode:
        temperature_state_.overtemp_output_mode = payload.overtemp_output_mode;
        break;
    case CommandId::RestoreTemperatureFactoryDefaults:
        resetTemperatureState(false);
        break;
    default:
        break;
    }
}

bool UiTestDataModel::dataStalled(qint64 elapsedMs) const
{
    return scenario_ == UiTestScenario::DataStalled && elapsedMs - scenario_started_ms_ >= 3000;
}

UiTestSnapshot UiTestDataModel::snapshot(qint64 elapsedMs) const
{
    UiTestSnapshot result;
    const bool stalled = dataStalled(elapsedMs);
    const qint64 sampleElapsedMs = stalled ? scenario_started_ms_ + 3000 : elapsedMs;
    const qint64 nonNegativeElapsedMs = std::max<qint64>(0, sampleElapsedMs);
    const double seconds = std::max<qint64>(0, sampleElapsedMs) / 1000.0;
    const double slow = std::sin(seconds * 0.35);
    const double medium = std::sin(seconds * 0.9);
    const auto timestamp = sampleTimestamp(sampleElapsedMs);
    result.dataStalled = stalled;

    result.epsilon = EpsilonData();
    result.epsilon.valid = connected(deviceState(SkyDeviceId::Epsilon)) && !stalled;
    result.epsilon.device_info_valid = result.epsilon.valid;
    result.epsilon.hardware_name = "UI-TEST-EPSILON-D4G";
    result.epsilon.firmware_name = "UI-TEST";
    result.epsilon.hardware_version = 1;
    result.epsilon.firmware_version = 1;
    result.epsilon.serial_number = {0x55495445, 0x53540000, 0, 1};
    result.epsilon.timestamp = timestamp;
    result.epsilon.latitude_deg = 30.24620 + slow * 0.00012;
    result.epsilon.longitude_deg = 120.14530 + std::cos(seconds * 0.35) * 0.00015;
    result.epsilon.height_m = 42.5 + medium * 1.2;
    result.epsilon.ned_n_m = slow * 14.0;
    result.epsilon.ned_e_m = std::cos(seconds * 0.35) * 14.0;
    result.epsilon.vel_n_mps = std::cos(seconds * 0.35) * 1.8;
    result.epsilon.vel_e_mps = -slow * 1.8;
    result.epsilon.vel_d_mps = std::sin(seconds * 0.2) * 0.08;
    result.epsilon.imu_acc_x_mps2 = std::sin(seconds * 2.1) * 0.12;
    result.epsilon.imu_acc_y_mps2 = std::cos(seconds * 1.8) * 0.10;
    result.epsilon.imu_acc_z_mps2 = 9.80665 + std::sin(seconds * 1.4) * 0.04;
    result.epsilon.imu_gyr_x_radps = std::sin(seconds) * 0.01;
    result.epsilon.imu_gyr_y_radps = std::cos(seconds * 0.8) * 0.01;
    result.epsilon.imu_gyr_z_radps = 0.02 + std::sin(seconds * 0.5) * 0.005;
    result.epsilon.roll_deg = slow * 3.0;
    result.epsilon.pitch_deg = medium * 2.0;
    result.epsilon.yaw_deg = std::fmod(seconds * 7.0, 360.0);
    result.epsilon.ahrs_attitude_valid = result.epsilon.valid;
    result.epsilon.euler_orien_valid = result.epsilon.valid;
    result.epsilon.system_state_attitude_valid = result.epsilon.valid;
    result.epsilon.ahrs_roll_deg = result.epsilon.roll_deg;
    result.epsilon.ahrs_pitch_deg = result.epsilon.pitch_deg;
    result.epsilon.ahrs_yaw_deg = result.epsilon.yaw_deg;
    result.epsilon.euler_orien_roll_deg = result.epsilon.roll_deg + 0.02;
    result.epsilon.euler_orien_pitch_deg = result.epsilon.pitch_deg - 0.01;
    result.epsilon.euler_orien_yaw_deg = result.epsilon.yaw_deg + 0.03;
    result.epsilon.system_state_roll_deg = result.epsilon.roll_deg;
    result.epsilon.system_state_pitch_deg = result.epsilon.pitch_deg;
    result.epsilon.system_state_yaw_deg = result.epsilon.yaw_deg;
    result.epsilon.quat_orien_valid = result.epsilon.valid;
    result.epsilon.quat_orien_roll_deg = result.epsilon.roll_deg - 0.01;
    result.epsilon.quat_orien_pitch_deg = result.epsilon.pitch_deg + 0.02;
    result.epsilon.quat_orien_yaw_deg = result.epsilon.yaw_deg - 0.02;
    const auto epsilonQuaternion = quaternionFromEulerDeg(
        result.epsilon.quat_orien_roll_deg,
        result.epsilon.quat_orien_pitch_deg,
        result.epsilon.quat_orien_yaw_deg);
    result.epsilon.quat_orien_w = epsilonQuaternion[0];
    result.epsilon.quat_orien_x = epsilonQuaternion[1];
    result.epsilon.quat_orien_y = epsilonQuaternion[2];
    result.epsilon.quat_orien_z = epsilonQuaternion[3];
    result.epsilon.quat_w = epsilonQuaternion[0];
    result.epsilon.quat_x = epsilonQuaternion[1];
    result.epsilon.quat_y = epsilonQuaternion[2];
    result.epsilon.quat_z = epsilonQuaternion[3];
    result.epsilon.attitude_source_count = 3;
    result.epsilon.attitude_delta_ahrs_euler_deg =
        attitudeDeltaDeg(result.epsilon.ahrs_roll_deg,
                         result.epsilon.ahrs_pitch_deg,
                         result.epsilon.ahrs_yaw_deg,
                         result.epsilon.euler_orien_roll_deg,
                         result.epsilon.euler_orien_pitch_deg,
                         result.epsilon.euler_orien_yaw_deg);
    result.epsilon.attitude_delta_ahrs_quat_deg =
        attitudeDeltaDeg(result.epsilon.ahrs_roll_deg,
                         result.epsilon.ahrs_pitch_deg,
                         result.epsilon.ahrs_yaw_deg,
                         result.epsilon.quat_orien_roll_deg,
                         result.epsilon.quat_orien_pitch_deg,
                         result.epsilon.quat_orien_yaw_deg);
    result.epsilon.attitude_delta_euler_quat_deg =
        attitudeDeltaDeg(result.epsilon.euler_orien_roll_deg,
                         result.epsilon.euler_orien_pitch_deg,
                         result.epsilon.euler_orien_yaw_deg,
                         result.epsilon.quat_orien_roll_deg,
                         result.epsilon.quat_orien_pitch_deg,
                         result.epsilon.quat_orien_yaw_deg);
    result.epsilon.attitude_delta_max_deg =
        std::max({result.epsilon.attitude_delta_ahrs_euler_deg,
                  result.epsilon.attitude_delta_ahrs_quat_deg,
                  result.epsilon.attitude_delta_euler_quat_deg});
    result.epsilon.device_timestamp_us =
        500'000'000ULL + static_cast<uint64_t>(nonNegativeElapsedMs) * 1000ULL;
    result.epsilon.utc_unix_s =
        1'787'184'000ULL + static_cast<uint64_t>(nonNegativeElapsedMs / 1000);
    result.epsilon.utc_microseconds =
        static_cast<uint32_t>((nonNegativeElapsedMs % 1000) * 1000);
    const UiTestGnssStatus& gnssStatus = uiTestGnssStatus(nonNegativeElapsedMs);
    result.epsilon.gnss_fix_code = gnssStatus.fixCode;
    result.epsilon.gnss_fix_text = gnssStatus.fixText;
    result.epsilon.gnss_satellites = result.epsilon.valid ? gnssStatus.satellites : 0;
    result.epsilon.heading_valid = true;
    result.epsilon.hdop = 0.62;
    result.epsilon.vdop = 0.88;
    result.epsilon.diff_age_s = 0.4 + std::abs(slow) * 0.2;
    result.epsilon.hacc_m = gnssStatus.horizontalAccuracyM;
    result.epsilon.vacc_m = gnssStatus.verticalAccuracyM;
    result.epsilon.imu_temp_c = 34.0 + slow;
    result.epsilon.pressure_pa = 101325.0 + medium * 25.0;
    result.epsilon.raw_frame_count = static_cast<uint64_t>(seconds * 100.0);
    result.epsilon.system_status_bits = 0x0000;
    result.epsilon.filter_status_bits = uiTestFilterStatusBits(result.epsilon.gnss_fix_code);
    result.epsilon.update_status_bits = uiTestUpdateStatusBits(result.epsilon.gnss_fix_code);
    result.epsilon.imu_packet_rate_hz = result.epsilon.valid ? 100.0 : 0.0;
    result.epsilon.ahrs_packet_rate_hz = result.epsilon.valid ? 100.0 : 0.0;
    result.epsilon.insgps_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    result.epsilon.sys_state_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    result.epsilon.status_packet_rate_hz = result.epsilon.valid ? 10.0 : 0.0;
    result.epsilon.euler_orien_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    result.epsilon.quat_orien_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    result.epsilon.raw_gnss_packet_rate_hz = result.epsilon.valid ? 5.0 : 0.0;
    result.epsilon.raw_satellite_epoch_rate_hz = result.epsilon.valid ? Ppk::kDefaultObservationRateHz : 0.0;
    result.epsilon.satellite_packet_rate_hz = result.epsilon.valid ? 1.0 : 0.0;
    result.epsilon.geodetic_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    result.epsilon.ecef_packet_rate_hz = result.epsilon.valid ? 20.0 : 0.0;
    if (!result.epsilon.valid)
    {
        result.epsilon.error_message = stalled ? "UI test data stalled" : "UI test device disconnected";
    }

    result.gnss.valid = result.epsilon.valid;
    result.gnss.timestamp = timestamp;
    result.gnss.latitude = result.epsilon.latitude_deg;
    result.gnss.longitude = result.epsilon.longitude_deg;
    result.gnss.altitude = result.epsilon.height_m;
    result.gnss.vel_north = result.epsilon.vel_n_mps;
    result.gnss.vel_east = result.epsilon.vel_e_mps;
    result.gnss.vel_down = result.epsilon.vel_d_mps;
    result.gnss.vel_ground = std::hypot(result.gnss.vel_north, result.gnss.vel_east);
    result.gnss.heading = result.epsilon.yaw_deg;
    result.gnss.heading_pitch = result.epsilon.pitch_deg;
    result.gnss.heading_length = 1.425;
    result.gnss.heading_type = "RTK_DUAL";
    result.gnss.heading_trackedsvs = 28;
    result.gnss.heading_solnsvs = 18;
    result.gnss.sigma_lat = result.epsilon.hacc_m;
    result.gnss.sigma_lon = result.epsilon.hacc_m * 1.15;
    result.gnss.sigma_alt = result.epsilon.vacc_m;
    result.gnss.position_status = gnssStatus.fixText;
    result.gnss.num_satellites_used = result.epsilon.gnss_satellites;
    result.gnss.num_satellites_tracked =
        result.epsilon.gnss_satellites > 0 ? result.epsilon.gnss_satellites + 4 : 0;
    result.gnss.gdop = 1.12;
    result.gnss.pdop = 1.04;
    result.gnss.hdop = result.epsilon.hdop;
    result.gnss.htdop = 0.74;
    result.gnss.tdop = 0.52;
    result.gnss.diff_age = 0.4 + std::abs(slow) * 0.2;
    result.gnss.undulation = 8.72;
    result.gnss.elevation_cutoff = 10.0;

    result.imu.valid = result.epsilon.valid;
    result.imu.timestamp = timestamp;
    result.imu.acceleration = {result.epsilon.imu_acc_x_mps2,
                               result.epsilon.imu_acc_y_mps2,
                               result.epsilon.imu_acc_z_mps2};
    result.imu.gyroscope = {result.epsilon.imu_gyr_x_radps,
                            result.epsilon.imu_gyr_y_radps,
                            result.epsilon.imu_gyr_z_radps};
    result.imu.rpy = {result.epsilon.roll_deg,
                      result.epsilon.pitch_deg,
                      result.epsilon.yaw_deg};
    result.imu.quaternion = quaternionFromEulerDeg(result.imu.rpy[0],
                                                   result.imu.rpy[1],
                                                   result.imu.rpy[2]);
    result.imu.temperature = result.epsilon.imu_temp_c;
    result.imu.air_pressure = result.epsilon.pressure_pa;
    result.imu.system_time_ms = static_cast<uint32_t>(std::min<qint64>(
        nonNegativeElapsedMs,
        std::numeric_limits<uint32_t>::max()));
    result.imu.frame_type = ImuFrameType::HI91;

    result.ptb.valid = connected(deviceState(SkyDeviceId::Ptb)) && !stalled;
    result.ptb.timestamp = timestamp;
    result.ptb.pressure_hpa = 1013.25 + slow * 0.45;
    if (!result.ptb.valid)
    {
        result.ptb.error_message = scenario_ == UiTestScenario::PartialFailure
            ? "UI test pressure sensor error"
            : "UI test data stalled";
    }

    result.hc2a.valid = connected(deviceState(SkyDeviceId::Hc2a)) && !stalled;
    result.hc2a.timestamp = timestamp;
    result.hc2a.temperature = 23.8 + medium * 0.8;
    result.hc2a.humidity = 56.0 + slow * 3.0;
    if (!result.hc2a.valid)
    {
        result.hc2a.error_message = scenario_ == UiTestScenario::PartialFailure
            ? "UI test humidity sensor disconnected"
            : "UI test data stalled";
    }

    result.lidar.valid = connected(deviceState(SkyDeviceId::Lidar)) && !stalled;
    result.lidar.timestamp = timestamp;
    const double lidarDistanceBaseM = uiTestLidarUsesWideDistance(nonNegativeElapsedMs)
        ? 297.0
        : 120.0;
    result.lidar.distance_m = lidarDistanceBaseM + std::sin(seconds * 0.7) * 2.5;
    if (!result.lidar.valid)
    {
        result.lidar.error_message = "UI test data stalled";
    }

    result.temperature = temperature_state_;
    result.temperature.valid = connected(deviceState(SkyDeviceId::TemperatureController)) && !stalled;
    result.temperature.timestamp = timestamp;
    result.temperature.internal_temperature_c = 31.5 + slow * 0.6;
    for (std::size_t index = 0; index < result.temperature.channels.size(); ++index)
    {
        TemperatureControllerChannelData& channel = result.temperature.channels[index];
        const double target = channel.target_temperature_c;
        channel.measured_temperature_c = uiTestTemperatureMeasurement(
            target, seconds, index, channel.output_enabled);
        channel.output_percent = channel.output_enabled ? 32.0 + 8.0 * medium : 0.0;
        channel.output_current_a = channel.output_enabled ? channel.output_percent * 0.012 : 0.0;
        channel.sensor_resistance_ohm = 10000.0 + channel.measured_temperature_c * 18.0;
    }
    for (int index = 0; index < 2; ++index) {
        auto sample = result.temperature;
        sample.valid = !stalled && connected(deviceState(index ? SkyDeviceId::Tec103Remote : SkyDeviceId::Tec103InSitu));
        sample.channels[0] = sample.channels[index];
        result.temperature.updateTec103(index, sample);
    }
    if (!result.temperature.valid)
    {
        result.temperature.error_message = "UI test temperature data stalled";
    }

    result.ai8Temperature.valid =
        connected(deviceState(SkyDeviceId::Ai8TemperatureController)) && !stalled;
    result.ai8Temperature.controlStatesValid = result.ai8Temperature.valid;
    result.ai8Temperature.setpointsValid = result.ai8Temperature.valid;
    result.ai8Temperature.setpointsC.fill(kUiTestAi8TemperatureTargetC);
    result.ai8Temperature.controlStates.fill(
        Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput);
    for (int index = 0; index < Ai8TemperatureControllerProtocol::kChannelCount; ++index)
    {
        result.ai8Temperature.measuredC[static_cast<std::size_t>(index)] =
            uiTestTemperatureMeasurement(kUiTestAi8TemperatureTargetC,
                                         seconds,
                                         static_cast<std::size_t>(index),
                                         true);
    }
    if (!result.ai8Temperature.valid)
    {
        result.ai8Temperature.errorMessage = stalled
            ? QStringLiteral("UI test AI-8 data stalled")
            : QStringLiteral("UI test AI-8 device disconnected");
    }

    result.rawWaveform.reserve(512);
    result.harmonicWaveform.reserve(512);
    for (int index = 0; index < 512; ++index)
    {
        const double x = static_cast<double>(index) / 511.0;
        const double carrier = std::sin(2.0 * kPi * (5.0 * x + seconds * 0.4));
        const double envelope = std::exp(-std::pow((x - 0.48) / 0.16, 2.0));
        result.rawWaveform.push_back(static_cast<float>(0.15 * carrier + 1.1 * envelope));
        result.harmonicWaveform.push_back(static_cast<float>(
            0.08 * std::sin(2.0 * kPi * (10.0 * x + seconds * 0.3)) + 0.55 * envelope));
    }
    if (!connected(deviceState(SkyDeviceId::WaveTcp)) || stalled)
    {
        result.rawWaveform.clear();
        result.harmonicWaveform.clear();
    }
    result.waveformFeature.host_time_us = static_cast<quint64>(std::max<qint64>(1, sampleElapsedMs) * 1000);
    result.waveformFeature.original_point_count = 512;
    result.waveformFeature.search_start_index = 80;
    result.waveformFeature.search_end_index = 430;
    result.waveformFeature.channel_id = 4;
    result.waveformFeature.peak = static_cast<float>(0.55 + slow * 0.04);
    result.waveformFeature.mean = 0.16f;
    result.waveformFeature.rms = 0.24f;
    result.waveformFeature.peak_index = 245.0f + static_cast<float>(slow * 3.0);
    result.waveformFeature.peak_x = result.waveformFeature.peak_index;
    result.waveformFeature.min_value = -0.08f;
    result.waveformFeature.max_value = result.waveformFeature.peak;
    result.waveformFeature.quality_flags =
        scenario_ == UiTestScenario::PartialFailure ? 1u : 0u;

    const bool waveFresh = connected(deviceState(SkyDeviceId::WaveTcp)) && !stalled;
    result.epsilonRateHz = result.epsilon.valid ? boundedRandom(sampleElapsedMs, 1, 120.0, 180.0) : 0.0;
    result.gnssRateHz = result.gnss.valid ? boundedRandom(sampleElapsedMs, 2, 100.0, 140.0) : 0.0;
    result.imuRateHz = result.imu.valid ? boundedRandom(sampleElapsedMs, 3, 190.0, 240.0) : 0.0;
    result.ptbRateHz = result.ptb.valid ? boundedRandom(sampleElapsedMs, 4, 100.0, 135.0) : 0.0;
    result.hc2aRateHz = result.hc2a.valid ? boundedRandom(sampleElapsedMs, 5, 100.0, 135.0) : 0.0;
    result.lidarRateHz = result.lidar.valid ? (uiTestLidarUsesWideDistance(nonNegativeElapsedMs) ? 50.0 : 1000.0) : 0.0;
    result.temperatureRateHz = result.temperature.valid ? boundedRandom(sampleElapsedMs, 7, 100.0, 130.0) : 0.0;
    result.waveformFeatureRateHz = waveFresh ? boundedRandom(sampleElapsedMs, 8, 110.0, 160.0) : 0.0;
    result.telemetryStatusRateHz = !stalled ? boundedRandom(sampleElapsedMs, 9, 100.0, 130.0) : 0.0;
    result.rawWaveformRateHz = waveFresh ? boundedRandom(sampleElapsedMs, 10, 115.0, 170.0) : 0.0;
    result.harmonicWaveformRateHz = waveFresh ? boundedRandom(sampleElapsedMs, 11, 100.0, 145.0) : 0.0;
    result.waveCaptureRateHz = waveFresh ? boundedRandom(sampleElapsedMs, 12, 110.0, 165.0) : 0.0;
    result.receiveBitsPerSecond = !stalled ? boundedRandom(sampleElapsedMs, 13, 140'000'000.0, 360'000'000.0) : 0.0;
    result.transmitBitsPerSecond = !stalled ? boundedRandom(sampleElapsedMs, 14, 130'000'000.0, 330'000'000.0) : 0.0;
    return result;
}

int UiTestDataModel::deviceIndex(SkyDeviceId device)
{
    switch (device)
    {
    case SkyDeviceId::Epsilon: return 0;
    case SkyDeviceId::Ptb: return 1;
    case SkyDeviceId::Hc2a: return 2;
    case SkyDeviceId::Lidar: return 3;
    case SkyDeviceId::WaveTcp: return 4;
    case SkyDeviceId::Tec103Remote: return 9;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController: return 5;
    case SkyDeviceId::Ai8TemperatureController: return 6;
    case SkyDeviceId::Bmp390: return 7;
    case SkyDeviceId::Sht45: return 8;
    case SkyDeviceId::All: return -1;
    }
    return -1;
}

void UiTestDataModel::resetTemperatureState(bool outputEnabled)
{
    temperature_state_ = TemperatureControllerData();
    temperature_state_.valid = true;
    temperature_state_.device_address = 1;
    temperature_state_.rs485_baud_index = 1;
    temperature_state_.controller_mode = 1;
    temperature_state_.overtemp_output_mode = 1;
    for (std::size_t index = 0; index < temperature_state_.channels.size(); ++index)
    {
        TemperatureControllerChannelData& channel = temperature_state_.channels[index];
        channel.target_temperature_c = index == 0 ? 25.0 : 27.0;
        channel.measured_temperature_c = channel.target_temperature_c;
        channel.output_percent = outputEnabled ? 32.0 : 0.0;
        channel.output_current_a = outputEnabled ? channel.output_percent * 0.012 : 0.0;
        channel.output_mode = 1;
        channel.output_enabled = outputEnabled;
        channel.max_output_percent = 80;
        channel.auto_pid_mode = 1;
        channel.overtemp_upper_c = 45.0;
        channel.overtemp_lower_c = -10.0;
        channel.temperature_slope_c_per_s = 0.5;
        channel.startup_delay_s = 3;
        channel.sensor_resistance_ohm = 10450.0;
        channel.kp = 120;
        channel.ki = 30;
        channel.kd = 5;
        channel.sensor_model = 0;
    }
}

} // namespace VaporView::Ground::Devices
