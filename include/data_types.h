#ifndef VaporView_DATA_TYPES_H
#define VaporView_DATA_TYPES_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace VaporView
{

enum class ImuFrameType : uint8_t
{
  Unknown = 0,
  HI81 = 0x81,
  HI83 = 0x83,
  HI91 = 0x91,
  HI92 = 0x92
};

struct GnssData
{
  double latitude = 0.0;
  double longitude = 0.0;
  double altitude = 0.0;

  double vel_north = 0.0;
  double vel_east = 0.0;
  double vel_down = 0.0;
  double vel_ground = 0.0;
  double heading = 0.0;
  double heading_pitch = 0.0;
  double heading_length = 0.0;
  std::string heading_type;
  int heading_trackedsvs = 0;
  int heading_solnsvs = 0;
  int heading_ggl1 = 0;
  int heading_ggl1l2 = 0;

  double sigma_lat = 0.0;
  double sigma_lon = 0.0;
  double sigma_alt = 0.0;

  std::string position_status;
  int num_satellites_used = 0;
  int num_satellites_tracked = 0;

  double gdop = 0.0;
  double pdop = 0.0;
  double hdop = 0.0;
  double htdop = 0.0;
  double tdop = 0.0;
  double diff_age = 0.0;
  double undulation = 0.0;
  double elevation_cutoff = 0.0;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
  std::string raw_sentence;
};

struct ImuData
{
  std::array<double, 3> acceleration{};
  std::array<double, 3> gyroscope{};
  std::array<double, 3> rpy{};
  std::array<double, 4> quaternion{};

  double temperature = std::numeric_limits<double>::quiet_NaN();
  double air_pressure = std::numeric_limits<double>::quiet_NaN();

  uint64_t system_time_us = 0;
  uint32_t system_time_ms = 0;

  bool from_hi83 = false;
  ImuFrameType frame_type = ImuFrameType::Unknown;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
  std::string raw_sentence;
};

struct EpsilonData
{
  bool device_info_valid = false;
  uint32_t hardware_version = 0;
  uint32_t firmware_version = 0;
  std::string hardware_name;
  std::string firmware_name;
  std::array<uint32_t, 4> serial_number{};

  double latitude_deg = 0.0;
  double longitude_deg = 0.0;
  double height_m = 0.0;

  double ecef_x_m = 0.0;
  double ecef_y_m = 0.0;
  double ecef_z_m = 0.0;

  double ned_n_m = 0.0;
  double ned_e_m = 0.0;
  double ned_d_m = 0.0;

  double vel_n_mps = 0.0;
  double vel_e_mps = 0.0;
  double vel_d_mps = 0.0;

  double body_vel_x_mps = 0.0;
  double body_vel_y_mps = 0.0;
  double body_vel_z_mps = 0.0;

  double body_acc_x_mps2 = 0.0;
  double body_acc_y_mps2 = 0.0;
  double body_acc_z_mps2 = 0.0;

  double ned_acc_n_mps2 = 0.0;
  double ned_acc_e_mps2 = 0.0;
  double ned_acc_d_mps2 = 0.0;

  double imu_acc_x_mps2 = 0.0;
  double imu_acc_y_mps2 = 0.0;
  double imu_acc_z_mps2 = 0.0;

  double imu_gyr_x_radps = 0.0;
  double imu_gyr_y_radps = 0.0;
  double imu_gyr_z_radps = 0.0;

  double ang_vel_x_radps = 0.0;
  double ang_vel_y_radps = 0.0;
  double ang_vel_z_radps = 0.0;

  double mag_x_mg = 0.0;
  double mag_y_mg = 0.0;
  double mag_z_mg = 0.0;

  double roll_deg = 0.0;
  double pitch_deg = 0.0;
  double yaw_deg = 0.0;

  double quat_w = 0.0;
  double quat_x = 0.0;
  double quat_y = 0.0;
  double quat_z = 0.0;

  bool ahrs_attitude_valid = false;
  bool euler_orien_valid = false;
  bool quat_orien_valid = false;
  bool system_state_attitude_valid = false;

  std::chrono::steady_clock::time_point ahrs_attitude_timestamp{};
  std::chrono::steady_clock::time_point euler_orien_timestamp{};
  std::chrono::steady_clock::time_point quat_orien_timestamp{};
  std::chrono::steady_clock::time_point system_state_attitude_timestamp{};

  double ahrs_roll_deg = std::numeric_limits<double>::quiet_NaN();
  double ahrs_pitch_deg = std::numeric_limits<double>::quiet_NaN();
  double ahrs_yaw_deg = std::numeric_limits<double>::quiet_NaN();
  double ahrs_quat_w = std::numeric_limits<double>::quiet_NaN();
  double ahrs_quat_x = std::numeric_limits<double>::quiet_NaN();
  double ahrs_quat_y = std::numeric_limits<double>::quiet_NaN();
  double ahrs_quat_z = std::numeric_limits<double>::quiet_NaN();

  double euler_orien_roll_deg = std::numeric_limits<double>::quiet_NaN();
  double euler_orien_pitch_deg = std::numeric_limits<double>::quiet_NaN();
  double euler_orien_yaw_deg = std::numeric_limits<double>::quiet_NaN();

  double quat_orien_w = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_x = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_y = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_z = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_roll_deg = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_pitch_deg = std::numeric_limits<double>::quiet_NaN();
  double quat_orien_yaw_deg = std::numeric_limits<double>::quiet_NaN();

  double system_state_roll_deg = std::numeric_limits<double>::quiet_NaN();
  double system_state_pitch_deg = std::numeric_limits<double>::quiet_NaN();
  double system_state_yaw_deg = std::numeric_limits<double>::quiet_NaN();

  int attitude_source_count = 0;
  double attitude_delta_max_deg = std::numeric_limits<double>::quiet_NaN();
  double attitude_delta_ahrs_euler_deg = std::numeric_limits<double>::quiet_NaN();
  double attitude_delta_ahrs_quat_deg = std::numeric_limits<double>::quiet_NaN();
  double attitude_delta_euler_quat_deg = std::numeric_limits<double>::quiet_NaN();

  double imu_temp_c = std::numeric_limits<double>::quiet_NaN();
  double pressure_pa = std::numeric_limits<double>::quiet_NaN();
  double pressure_temp_c = std::numeric_limits<double>::quiet_NaN();
  double pressure_altitude_m = std::numeric_limits<double>::quiet_NaN();

  double hdop = 0.0;
  double vdop = 0.0;
  double hacc_m = 0.0;
  double vacc_m = 0.0;
  double lat_std_m = 0.0;
  double lon_std_m = 0.0;
  double height_std_m = 0.0;
  double diff_age_s = std::numeric_limits<double>::quiet_NaN();
  double gnss_speed_mps = std::numeric_limits<double>::quiet_NaN();
  double gnss_course_deg = std::numeric_limits<double>::quiet_NaN();
  double geoid_separation_m = std::numeric_limits<double>::quiet_NaN();
  bool gnss_velocity_valid = false;
  bool gnss_time_valid = false;
  bool external_gnss = false;
  bool gnss_tilt_valid = false;
  bool floating_ambiguity_heading = false;

  uint64_t device_timestamp_us = 0;
  uint64_t utc_unix_s = 0;
  uint32_t utc_microseconds = 0;

  uint16_t system_status_bits = 0;
  uint16_t filter_status_bits = 0;
  uint16_t update_status_bits = 0;

  int gnss_fix_code = 0;
  int gnss_satellites = 0;
  bool heading_valid = false;

  uint64_t raw_frame_count = 0;
  uint64_t dropped_frame_count = 0;
  uint8_t last_packet_id = 0;
  uint8_t last_serial_number = 0;
  double imu_packet_rate_hz = 0.0;
  double ahrs_packet_rate_hz = 0.0;
  double insgps_packet_rate_hz = 0.0;
  double sys_state_packet_rate_hz = 0.0;
  double status_packet_rate_hz = 0.0;
  double raw_gnss_packet_rate_hz = 0.0;
  double satellite_packet_rate_hz = 0.0;
  double geodetic_packet_rate_hz = 0.0;
  double ecef_packet_rate_hz = 0.0;
  double euler_orien_packet_rate_hz = 0.0;
  double quat_orien_packet_rate_hz = 0.0;
  double raw_satellite_epoch_rate_hz = 0.0;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string gnss_fix_text;
  std::string error_message;
};

struct PtbData
{
  double pressure_hpa = 0.0;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
};

struct Hc2aData
{
  double humidity = 0.0;
  double temperature = 0.0;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
};

struct LidarData
{
  double distance_m = 0.0;
  // Historical telemetry only; SDFM300 has no signal-strength field.
  uint16_t legacy_signal_strength = 0;

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
};

struct TemperatureControllerChannelData
{
  uint64_t sample_time_us = 0;
  double target_temperature_c = std::numeric_limits<double>::quiet_NaN();
  double measured_temperature_c = std::numeric_limits<double>::quiet_NaN();
  double output_percent = std::numeric_limits<double>::quiet_NaN();
  double output_current_a = std::numeric_limits<double>::quiet_NaN();
  int output_mode = 0;
  bool output_enabled = false;
  int max_output_percent = 0;
  int auto_pid_mode = 0;
  double overtemp_upper_c = std::numeric_limits<double>::quiet_NaN();
  double overtemp_lower_c = std::numeric_limits<double>::quiet_NaN();
  double temperature_slope_c_per_s = std::numeric_limits<double>::quiet_NaN();
  int startup_delay_s = 3;
  double sensor_resistance_ohm = std::numeric_limits<double>::quiet_NaN();
  int kp = 0;
  int ki = 0;
  int kd = 0;
  int sensor_model = 0;
  int ntc_b = 395000;
  int ntc_r0 = 10000;
  int pt_r0 = 1000000;
  int pt_a = 3908300;
  int pt_b = -577500;
  int pt_c = -41830;
  std::array<int64_t, 8> polynomial_mantissas{};
  std::array<int, 8> polynomial_exponents{};
};

struct TemperatureControllerData
{
  std::array<TemperatureControllerChannelData, 2> channels{};
  double internal_temperature_c = std::numeric_limits<double>::quiet_NaN();
  uint16_t error_code = 0;
  int controller_mode = 0;
  int device_address = 1;
  int rs485_baud_index = 1;
  int overtemp_output_mode = 1;

  // Direct serial and FPGA links keep independent TC1 snapshots.
  struct Endpoint {
    bool valid = false;
    double internal = std::numeric_limits<double>::quiet_NaN();
    uint16_t error = 0;
    int mode = 0, address = 1, baud = 1, overtemp = 1;
    std::chrono::steady_clock::time_point timestamp{};
    std::string error_message;
    double measured_hz = 0;
  };
  bool direct = false;
  std::array<Endpoint, 2> endpoints{};

  void updateTec103Endpoint(int index, const TemperatureControllerData& sample)
  {
    auto& endpoint = endpoints[index];
    const double seconds = std::chrono::duration<double>(sample.timestamp - endpoint.timestamp).count();
    double hz = 0;
    if (sample.valid && endpoint.valid && endpoint.timestamp != std::chrono::steady_clock::time_point{})
      hz = seconds > 0 ? 1.0 / seconds : (seconds == 0 ? endpoint.measured_hz : 0);
    endpoint = {sample.valid, sample.internal_temperature_c, sample.error_code,
        sample.controller_mode, sample.device_address, sample.rs485_baud_index,
        sample.overtemp_output_mode, sample.timestamp, sample.error_message, hz};
  }

  void updateTec103(int index, const TemperatureControllerData& sample)
  {
    direct = true;
    updateTec103Endpoint(index, sample);
    channels[index] = sample.valid ? sample.channels[0] : TemperatureControllerChannelData{};
    valid = endpoints[0].valid || endpoints[1].valid;
    timestamp = std::max(endpoints[0].timestamp, endpoints[1].timestamp);
    selectTec103(endpoints[0].valid ? 0 : 1);
  }

  void selectTec103(int index)
  {
    if (!direct) return;
    const auto& device = endpoints[index];
    internal_temperature_c = device.internal;
    error_code = device.error;
    controller_mode = device.mode;
    device_address = device.address;
    rs485_baud_index = device.baud;
    overtemp_output_mode = device.overtemp;
  }

  std::chrono::steady_clock::time_point timestamp{};
  bool valid = false;
  std::string error_message;
};

}

#endif

