#include "ground/devices/RemoteTelemetryDecoder.h"

#include "geo/CoordinateTransform.h"

#include <QCoreApplication>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{

void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    VaporView::TelemetryBasic telemetry;
    telemetry.host_time_us = 1234567;
    telemetry.epsilon_time_us = 1230000;
    telemetry.validity_flags = VaporView::BasicHasEpsilonTime |
                               VaporView::BasicHasPosition |
                               VaporView::BasicHasGnssQuality |
                               VaporView::BasicHasNedVelocity |
                               VaporView::BasicHasAttitude |
                               VaporView::BasicHasEpsilonDiagnostics;
    telemetry.latitude_deg = 30.25;
    telemetry.longitude_deg = 120.15;
    telemetry.height_m = 42.0;
    telemetry.filter_status_bits = 0x60;
    telemetry.gnss_fix_code = 0;
    telemetry.gnss_satellites = 15;
    telemetry.hdop = 0.8f;
    telemetry.diff_age_s = 1.25f;
    telemetry.vel_n_mps = 1.0f;
    telemetry.vel_e_mps = 2.0f;
    telemetry.vel_d_mps = -0.5f;
    telemetry.roll_deg = 1.0f;
    telemetry.pitch_deg = -2.0f;
    telemetry.yaw_deg = 93.0f;
    telemetry.raw_frame_count = 99;
    telemetry.device_info_valid = true;
    telemetry.hardware_name = QStringLiteral("EPSILON");
    telemetry.firmware_name = QStringLiteral("EPSILON2");
    telemetry.hardware_version = 123;
    telemetry.firmware_version = 456;
    telemetry.serial_number = {1, 2, 3, 4};

    const auto decoded = VaporView::Ground::decodeRemoteEpsilonTelemetry(
        telemetry, std::chrono::steady_clock::time_point{});
    require(decoded.available && decoded.hasPosition, "position telemetry is marked available");
    require(decoded.data.valid && decoded.data.device_timestamp_us == 1230000,
            "remote timestamps and validity are preserved");
    require(decoded.data.device_info_valid && decoded.data.hardware_name == "EPSILON" &&
            decoded.data.firmware_version == 456 && decoded.data.serial_number[3] == 4,
            "remote device identity reaches the EPSILON view model");
    require(decoded.data.gnss_fix_code == 6 && decoded.data.gnss_fix_text == "RTK_FIXED",
            "zero fix code falls back to filter status bits");
    require(VaporView::Geo::isPlausibleEcef(decoded.data.ecef_x_m,
                                             decoded.data.ecef_y_m,
                                             decoded.data.ecef_z_m),
            "position-only telemetry derives plausible ECEF coordinates");
    require(decoded.data.gnss_satellites == 15 && decoded.data.vel_e_mps == 2.0 &&
                decoded.data.yaw_deg == 93.0 && decoded.data.raw_frame_count == 99 && decoded.data.diff_age_s == 1.25,
            "quality, velocity, attitude, and diagnostics fields are copied");

    auto raw = telemetry;
    raw.validity_flags = VaporView::BasicHasRawGnssPosition;
    const auto full = VaporView::Ground::decodeRemoteEpsilonTelemetry(raw, {});
    require(full.available && full.hasPosition && full.data.latitude_deg == raw.latitude_deg &&
            full.data.longitude_deg == raw.longitude_deg && full.data.height_m == raw.height_m &&
            VaporView::Geo::isPlausibleEcef(full.data.ecef_x_m, full.data.ecef_y_m, full.data.ecef_z_m),
            "raw-only 3D GNSS provides LLH and ECEF");
    raw.height_m = std::numeric_limits<double>::quiet_NaN();
    const auto horizontal = VaporView::Ground::decodeRemoteEpsilonTelemetry(raw, {});
    require(horizontal.available && !horizontal.hasPosition && std::isnan(horizontal.data.ecef_x_m) &&
            std::isnan(horizontal.data.ecef_y_m) && std::isnan(horizontal.data.ecef_z_m),
            "horizontal GNSS cannot supply 3D coordinates");

    VaporView::TelemetryBasic ecefOnly;
    ecefOnly.validity_flags = VaporView::BasicHasEcef;
    ecefOnly.ecef_x_m = -2170000.0;
    ecefOnly.ecef_y_m = 4380000.0;
    ecefOnly.ecef_z_m = 4070000.0;
    const auto ecefDecoded = VaporView::Ground::decodeRemoteEpsilonTelemetry(
        ecefOnly, std::chrono::steady_clock::time_point{});
    require(ecefDecoded.available && !ecefDecoded.hasPosition &&
                std::isnan(ecefDecoded.data.latitude_deg) && std::isnan(ecefDecoded.data.longitude_deg) &&
                std::isnan(ecefDecoded.data.height_m) &&
                ecefDecoded.data.ecef_x_m == ecefOnly.ecef_x_m,
            "ECEF-only telemetry remains available without inventing LLH");

    VaporView::TelemetryBasic fixOnly;
    fixOnly.validity_flags = VaporView::BasicHasEpsilonTime | VaporView::BasicHasGnssQuality;
    fixOnly.gnss_fix_code = 3;
    const auto fixDecoded = VaporView::Ground::decodeRemoteEpsilonTelemetry(
        fixOnly, std::chrono::steady_clock::time_point{});
    require(fixDecoded.available && !fixDecoded.hasPosition &&
                std::isnan(fixDecoded.data.latitude_deg) && std::isnan(fixDecoded.data.longitude_deg) &&
                std::isnan(fixDecoded.data.height_m) && std::isnan(fixDecoded.data.ecef_x_m) &&
                std::isnan(fixDecoded.data.ecef_y_m) && std::isnan(fixDecoded.data.ecef_z_m),
            "3D fix quality alone supplies neither LLH nor ECEF");

    const auto emptyDecoded = VaporView::Ground::decodeRemoteEpsilonTelemetry(
        VaporView::TelemetryBasic{}, std::chrono::steady_clock::time_point{});
    require(!emptyDecoded.available && !emptyDecoded.data.valid,
            "empty telemetry is rejected as unavailable");

    std::cout << "remote_telemetry_decoder_test passed\n";
    return 0;
}
