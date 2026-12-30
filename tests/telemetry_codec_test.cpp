#include "SkyConfig.h"
#include "TelemetryCodec.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testProtocolEnumValues()
{
    require(static_cast<quint8>(VaporView::MsgType::TelemetryBasic) == 0x01, "MsgType TelemetryBasic value");
    require(static_cast<quint8>(VaporView::MsgType::WaveformDownsampled) == 0x02, "MsgType WaveformDownsampled value");
    require(static_cast<quint8>(VaporView::MsgType::WaveformFeature) == 0x03, "MsgType WaveformFeature value");
    require(static_cast<quint8>(VaporView::MsgType::TelemetryStatus) == 0x04, "MsgType TelemetryStatus value");
    require(static_cast<quint8>(VaporView::MsgType::TemperatureControllerStatus) == 0x07, "MsgType TemperatureControllerStatus value");
    require(static_cast<quint8>(VaporView::MsgType::Ai8TemperatureControllerStatus) == 0x08, "MsgType Ai8TemperatureControllerStatus value");
    require(static_cast<quint8>(VaporView::MsgType::DeviceOperationResponse) == 0x09, "MsgType DeviceOperationResponse value");
    require(static_cast<quint8>(VaporView::MsgType::RtcmCorrectionData) == 0x0A, "MsgType RtcmCorrectionData value");
    require(static_cast<quint8>(VaporView::MsgType::Command) == 0x10, "MsgType Command value");
    require(static_cast<quint8>(VaporView::MsgType::CommandAck) == 0x11, "MsgType CommandAck value");
    require(static_cast<quint8>(VaporView::MsgType::DeviceOperationResponseContext) == 0x13, "MsgType context response value");
    require(static_cast<quint8>(VaporView::MsgType::SkyConfigApplyResultContext) == 0x14, "MsgType config result context value");
    require(static_cast<quint8>(VaporView::MsgType::SkyConfigContext) == 0x15, "MsgType config read context value");
    require(static_cast<quint16>(VaporView::CommandId::StartRecording) == 1, "CommandId StartRecording value");
    require(static_cast<quint16>(VaporView::CommandId::RequestStatus) == 10, "CommandId RequestStatus value");
    require(static_cast<quint16>(VaporView::CommandId::RebootDevice) == 11, "CommandId RebootDevice value");
    require(static_cast<quint16>(VaporView::CommandId::ConnectDevice) == 21, "CommandId ConnectDevice value");
    require(static_cast<quint16>(VaporView::CommandId::SetPeakSearchRange) == 34, "CommandId SetPeakSearchRange value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureTarget) == 40, "CommandId SetTemperatureTarget value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureAutoPid) == 45, "CommandId SetTemperatureAutoPid value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureControllerMode) == 46, "CommandId SetTemperatureControllerMode value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureDeviceAddress) == 47, "CommandId SetTemperatureDeviceAddress value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureRs485Baud) == 48, "CommandId SetTemperatureRs485Baud value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureOvertempOutputMode) == 49, "CommandId SetTemperatureOvertempOutputMode value");
    require(static_cast<quint16>(VaporView::CommandId::RestoreTemperatureFactoryDefaults) == 50, "CommandId RestoreTemperatureFactoryDefaults value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureOvertempUpper) == 52, "CommandId SetTemperatureOvertempUpper value");
    require(static_cast<quint16>(VaporView::CommandId::SetTemperatureStartupDelay) == 55, "CommandId SetTemperatureStartupDelay value");
    require(static_cast<quint16>(VaporView::CommandId::DeviceOperation) == 60, "CommandId DeviceOperation value");
    require(static_cast<quint16>(VaporView::CommandId::ShutdownCore) == 90, "CommandId ShutdownCore value");
    require(static_cast<quint8>(VaporView::DeviceOperation::ReadParameters) == 1, "DeviceOperation ReadParameters value");
    require(static_cast<quint8>(VaporView::DeviceOperation::WriteParameters) == 2, "DeviceOperation WriteParameters value");
    require(static_cast<quint8>(VaporView::DeviceOperation::FactoryReset) == 3, "DeviceOperation FactoryReset value");
    require(static_cast<quint8>(VaporView::DeviceOperation::ConfigureEpsilonPacketRates) == 10, "DeviceOperation ConfigureEpsilonPacketRates value");
    require(static_cast<quint8>(VaporView::DeviceOperation::ConfigureEpsilonMainAntennaLeverArm) == 11, "DeviceOperation ConfigureEpsilonMainAntennaLeverArm value");
    require(static_cast<quint8>(VaporView::DeviceOperation::ConfigureEpsilonRtcmInput) == 12, "DeviceOperation ConfigureEpsilonRtcmInput value");
    require(static_cast<quint8>(VaporView::DeviceOperation::CalibrateEpsilonLevel) == 16, "DeviceOperation CalibrateEpsilonLevel append value");
    require(static_cast<quint8>(VaporView::DeviceOperation::CalibrateEpsilonAccelerometer) == 17, "DeviceOperation CalibrateEpsilonAccelerometer append value");
    require(static_cast<quint8>(VaporView::DeviceOperation::CalibrateEpsilonGyroscope) == 18, "DeviceOperation CalibrateEpsilonGyroscope append value");
    require(static_cast<quint8>(VaporView::SkyDeviceId::Ai8TemperatureController) == 7, "SkyDeviceId AI-8 value");
}

void testFrameRoundTrip()
{
    VaporView::TelemetryCodec codec;
    VaporView::TelemetryBasic basic;
    basic.host_time_us = 11;
    basic.epsilon_time_us = 22;
    basic.latitude_deg = 31.25;
    basic.longitude_deg = 121.5;
    basic.height_m = 1234.5;
    basic.ecef_x_m = 1.0;
    basic.ecef_y_m = 2.0;
    basic.ecef_z_m = 3.0;
    basic.lidar_distance_m = 44.0f;
    basic.temperature_c = 25.0f;
    basic.humidity_percent = 60.0f;
    basic.pressure_hpa = 900.0f;
    basic.status_bits = 0x55AA;
    basic.filter_status_bits = 0x0060;
    basic.update_status_bits = 0x0003;
    basic.gnss_fix_code = 6;
    basic.gnss_satellites = 18;
    basic.legacy_lidar_signal_strength = 180;
    basic.hdop = 0.75f;
    basic.vdop = 1.25f;
    basic.hacc_m = 0.012f;
    basic.vacc_m = 0.034f;
    basic.heading_valid = true;
    basic.vel_n_mps = 1.25f;
    basic.vel_e_mps = -2.5f;
    basic.vel_d_mps = 0.75f;
    basic.imu_acc_x_mps2 = 9.1f;
    basic.imu_acc_y_mps2 = -0.2f;
    basic.imu_acc_z_mps2 = 0.3f;
    basic.imu_gyr_x_radps = 0.004f;
    basic.imu_gyr_y_radps = -0.005f;
    basic.imu_gyr_z_radps = 0.006f;
    basic.roll_deg = 1.25f;
    basic.pitch_deg = -2.5f;
    basic.yaw_deg = 88.75f;
    basic.raw_frame_count = 1234;
    basic.dropped_frame_count = 5;
    basic.imu_packet_rate_hz = 100.0f;
    basic.ahrs_packet_rate_hz = 40.0f;
    basic.insgps_packet_rate_hz = 41.0f;
    basic.sys_state_packet_rate_hz = 42.0f;
    basic.status_packet_rate_hz = 43.0f;
    basic.raw_gnss_packet_rate_hz = 50.0f;
    basic.satellite_packet_rate_hz = 59.0f;
    basic.geodetic_packet_rate_hz = 10.0f;
    basic.ecef_packet_rate_hz = 11.0f;
    basic.euler_orien_packet_rate_hz = 63.0f;
    basic.quat_orien_packet_rate_hz = 64.0f;
    basic.raw_satellite_epoch_rate_hz = 5.0f;
    basic.validity_flags = VaporView::BasicHasEpsilonTime |
                           VaporView::BasicHasPosition |
                           VaporView::BasicHasEcef |
                           VaporView::BasicHasLidar |
                           VaporView::BasicHasTemperature |
                           VaporView::BasicHasHumidity |
                           VaporView::BasicHasPressure |
                           VaporView::BasicHasGnssQuality |
                           VaporView::BasicHasNedVelocity |
                           VaporView::BasicHasImu |
                           VaporView::BasicHasAttitude |
                           VaporView::BasicHasLegacyLidarStrength |
                           VaporView::BasicHasEpsilonDiagnostics;

    const QByteArray payload = VaporView::TelemetryCodec::serializeBasicTelemetry(basic);
    auto raw = basic;
    raw.validity_flags &= ~(VaporView::BasicHasPosition | VaporView::BasicHasEcef);
    raw.validity_flags |= VaporView::BasicHasRawGnssPosition;
    const auto rawPayload = VaporView::TelemetryCodec::serializeBasicTelemetry(raw);
    VaporView::TelemetryBasic rawParsed;
    require(rawPayload.size() == payload.size() &&
            VaporView::TelemetryCodec::parseBasicTelemetry(rawPayload, rawParsed) &&
            rawParsed.validity_flags == raw.validity_flags && rawParsed.latitude_deg == raw.latitude_deg &&
            rawParsed.longitude_deg == raw.longitude_deg && rawParsed.height_m == raw.height_m,
            "raw GNSS uses the existing LLH fields and validity word");

    VaporView::TelemetryBasic parsedLegacy;
    require(VaporView::TelemetryCodec::parseBasicTelemetry(payload.left(91), parsedLegacy), "parse legacy basic telemetry");
    require(parsedLegacy.gnss_satellites == 0, "legacy basic satellites default");
    VaporView::TelemetryBasic parsedEightRate;
    require(VaporView::TelemetryCodec::parseBasicTelemetry(payload.left(payload.size() - 16), parsedEightRate),
            "parse pre-live-rate-extension telemetry");
    require(std::fabs(parsedEightRate.ecef_packet_rate_hz - basic.ecef_packet_rate_hz) < 0.000001f &&
                parsedEightRate.status_packet_rate_hz == 0.0f &&
                parsedEightRate.euler_orien_packet_rate_hz == 0.0f &&
                parsedEightRate.quat_orien_packet_rate_hz == 0.0f,
            "pre-live-rate-extension telemetry keeps the original eight rates and defaults new rates");
    VaporView::TelemetryBasic parsedBeforePpk;
    require(VaporView::TelemetryCodec::parseBasicTelemetry(payload.left(payload.size() - 4), parsedBeforePpk) &&
                parsedBeforePpk.quat_orien_packet_rate_hz == basic.quat_orien_packet_rate_hz &&
                parsedBeforePpk.raw_satellite_epoch_rate_hz == 0.0f,
            "legacy eleven-rate telemetry remains compatible without PPK epoch rates");
    const QByteArray frame = codec.encodeFrame(VaporView::MsgType::TelemetryBasic, payload, 7, 99);
    const QByteArray noisy = QByteArray("noise") + frame.left(frame.size() / 2);
    require(codec.feedBytes(noisy).isEmpty(), "partial frame should not decode");
    const QVector<VaporView::TelemetryFrame> frames = codec.feedBytes(frame.mid(frame.size() / 2) + frame);
    require(frames.size() == 2, "sticky frame decode count");
    VaporView::TelemetryBasic parsed;
    require(VaporView::TelemetryCodec::parseBasicTelemetry(frames.front().payload, parsed), "parse basic telemetry");
    require(parsed.host_time_us == basic.host_time_us, "basic host time");
    require(std::fabs(parsed.latitude_deg - basic.latitude_deg) < 0.000001, "basic latitude");
    require(parsed.filter_status_bits == basic.filter_status_bits, "basic filter status");
    require(parsed.gnss_fix_code == basic.gnss_fix_code, "basic gnss fix");
    require(parsed.validity_flags == basic.validity_flags, "basic validity flags");
    require(parsed.gnss_satellites == basic.gnss_satellites, "basic satellites");
    require(parsed.legacy_lidar_signal_strength == basic.legacy_lidar_signal_strength, "basic lidar strength");
    require(std::fabs(parsed.hacc_m - basic.hacc_m) < 0.000001f, "basic hacc");
    require(parsed.heading_valid == basic.heading_valid, "basic heading valid");
    require(std::fabs(parsed.vel_e_mps - basic.vel_e_mps) < 0.000001f, "basic ned velocity");
    require(std::fabs(parsed.imu_acc_x_mps2 - basic.imu_acc_x_mps2) < 0.000001f, "basic imu accel");
    require(std::fabs(parsed.imu_gyr_z_radps - basic.imu_gyr_z_radps) < 0.000001f, "basic imu gyro");
    require(std::fabs(parsed.yaw_deg - basic.yaw_deg) < 0.000001f, "basic attitude");
    require(parsed.raw_frame_count == basic.raw_frame_count, "basic raw frame count");
    require(parsed.dropped_frame_count == basic.dropped_frame_count, "basic dropped frame count");
    auto identityBasic = basic;
    identityBasic.device_info_valid = true;
    identityBasic.hardware_name = QStringLiteral("EPSILON");
    identityBasic.firmware_name = QStringLiteral("EPSILON2");
    identityBasic.hardware_version = 123;
    identityBasic.firmware_version = 456;
    identityBasic.serial_number = {1, 2, 3, 4};
    const auto identityPayload = VaporView::TelemetryCodec::serializeBasicTelemetry(identityBasic);
    VaporView::TelemetryBasic identityParsed;
    require(identityPayload.left(payload.size()) == payload &&
            VaporView::TelemetryCodec::parseBasicTelemetry(identityPayload, identityParsed) &&
            identityParsed.device_info_valid && identityParsed.hardware_name == identityBasic.hardware_name &&
            identityParsed.firmware_name == identityBasic.firmware_name &&
            identityParsed.firmware_version == 456 && identityParsed.serial_number[3] == 4,
            "optional version tail preserves existing telemetry prefix and identity");
    require(VaporView::TelemetryCodec::parseBasicTelemetry(identityPayload.left(payload.size()), identityParsed) &&
            !identityParsed.device_info_valid, "old Sky telemetry does not fabricate identity");
    require(!VaporView::TelemetryCodec::parseBasicTelemetry(identityPayload.chopped(1), identityParsed),
            "reject truncated identity extension");
    auto timed = identityBasic;
    timed.position_sample_us=1500000001234567ULL;
    timed.environment_sample_us=timed.position_sample_us+1;
    timed.pressure_sample_us=timed.position_sample_us-51;
    timed.lidar_sample_us=timed.position_sample_us+37;
    const auto timedPayload=VaporView::TelemetryCodec::serializeBasicTelemetry(timed);
    require(VaporView::TelemetryCodec::parseBasicTelemetry(timedPayload,identityParsed) &&
            identityParsed.position_sample_us==timed.position_sample_us && identityParsed.environment_sample_us==timed.environment_sample_us &&
            identityParsed.pressure_sample_us==timed.pressure_sample_us && identityParsed.lidar_sample_us==timed.lidar_sample_us,
            "airborne sample timestamps survive transport independently of packet time");
    require(VaporView::TelemetryCodec::parseBasicTelemetry(identityPayload,identityParsed) && identityParsed.position_sample_us==0,
            "old telemetry never fabricates a sample timestamp");
    auto invalidIdentity = identityPayload;
    invalidIdentity[payload.size() + 20] = '\1';
    require(!VaporView::TelemetryCodec::parseBasicTelemetry(invalidIdentity, identityParsed),
            "reject unsafe version text in telemetry");
    require(!std::isfinite(parsed.diff_age_s), "Legacy telemetry does not fabricate differential age");
    for (bool identity : {false, true})
    {
        auto extended = identity ? identityBasic : basic;
        extended.diff_age_s = 3.25f;
        const auto extendedPayload = VaporView::TelemetryCodec::serializeBasicTelemetry(extended);
        VaporView::TelemetryBasic roundTrip;
        require(VaporView::TelemetryCodec::parseBasicTelemetry(extendedPayload, roundTrip) &&
            roundTrip.diff_age_s == extended.diff_age_s && roundTrip.device_info_valid == identity,
            "Differential age round-trips alongside optional device identity");
        require(!VaporView::TelemetryCodec::parseBasicTelemetry(extendedPayload.chopped(1), roundTrip),
            "Truncated differential age is rejected");
        require(VaporView::TelemetryCodec::parseBasicTelemetry(extendedPayload.chopped(4), roundTrip) &&
            !std::isfinite(roundTrip.diff_age_s), "Old payloads remain readable without differential age");
    }
    require(std::fabs(parsed.imu_packet_rate_hz - basic.imu_packet_rate_hz) < 0.000001f, "basic imu packet rate");
    require(std::fabs(parsed.ecef_packet_rate_hz - basic.ecef_packet_rate_hz) < 0.000001f, "basic ecef packet rate");
    require(std::fabs(parsed.status_packet_rate_hz - basic.status_packet_rate_hz) < 0.000001f, "basic status packet rate");
    require(std::fabs(parsed.euler_orien_packet_rate_hz - basic.euler_orien_packet_rate_hz) < 0.000001f, "basic euler packet rate");
    require(std::fabs(parsed.quat_orien_packet_rate_hz - basic.quat_orien_packet_rate_hz) < 0.000001f, "basic quaternion packet rate");
    require(std::fabs(parsed.raw_satellite_epoch_rate_hz - basic.raw_satellite_epoch_rate_hz) < 0.000001f,
            "PPK complete epoch rate survives Remote telemetry");
}

void testCrcError()
{
    VaporView::TelemetryCodec encoder;
    VaporView::TelemetryCodec decoder;
    QByteArray frame = encoder.encodeFrame(VaporView::MsgType::Heartbeat, QByteArray("abc"), 1, 2);
    frame[frame.size() - 1] = static_cast<char>(frame.at(frame.size() - 1) ^ 0x7F);
    require(decoder.feedBytes(frame).isEmpty(), "bad crc should drop frame");
    require(decoder.crcErrorCount() > 0, "crc error count");
}

void testCommandAndDevicePayload()
{
    VaporView::CommandMessage command;
    command.command_id = VaporView::CommandId::ConnectDevice;
    command.command_seq = 42;
    command.payload = VaporView::TelemetryCodec::serializeDeviceCommand(VaporView::SkyDeviceId::Ai8TemperatureController);
    VaporView::CommandMessage parsed;
    require(VaporView::TelemetryCodec::parseCommand(VaporView::TelemetryCodec::serializeCommand(command), parsed), "parse command");
    require(parsed.command_id == VaporView::CommandId::ConnectDevice, "command id");
    VaporView::SkyDeviceId id = VaporView::SkyDeviceId::All;
    require(VaporView::TelemetryCodec::parseDeviceCommand(parsed.payload, id), "parse device payload");
    require(id == VaporView::SkyDeviceId::Ai8TemperatureController, "AI-8 device id");
    const QByteArray legacy = VaporView::TelemetryCodec::serializeCommand(command);
    command.correlation_id = QStringLiteral("unique-operation-1");
    command.session_id = QStringLiteral("active-session");
    command.typed_response_context_requested = true;
    command.config_result_context_requested = true;
    command.config_ack_session_omission_supported = true;
    command.extended_ack_context_requested = true;
    command.extended_result_context_requested = true;
    const QByteArray extended = VaporView::TelemetryCodec::serializeCommand(command);
    require(extended.startsWith(legacy), "extension preserves legacy command prefix");
    require(VaporView::TelemetryCodec::parseCommand(extended, parsed) &&
            parsed.correlation_id == command.correlation_id && parsed.session_id == command.session_id &&
            parsed.payload == command.payload && parsed.typed_response_context_requested && parsed.config_result_context_requested &&
            parsed.config_ack_session_omission_supported && parsed.extended_ack_context_requested && parsed.extended_result_context_requested,
            "command context round trips independently of device payload");
    require(VaporView::TelemetryCodec::parseCommand(legacy, parsed) &&
            parsed.correlation_id.isEmpty() && parsed.session_id.isEmpty() && !parsed.typed_response_context_requested &&
            !parsed.config_result_context_requested && !parsed.config_ack_session_omission_supported && !parsed.extended_ack_context_requested &&
            !parsed.extended_result_context_requested,
            "legacy command clears reused context and capability");
    command.typed_response_context_requested = false;
    command.config_result_context_requested = false;
    command.config_ack_session_omission_supported = false;
    command.extended_ack_context_requested = false;
    command.extended_result_context_requested = false;
    require(VaporView::TelemetryCodec::parseCommand(VaporView::TelemetryCodec::serializeCommand(command), parsed) &&
            !parsed.typed_response_context_requested, "older context extension does not imply capability");

    VaporView::CommandAck ack;
    ack.command_id = command.command_id;
    ack.command_seq = command.command_seq;
    ack.result = 1;
    ack.error_code = VaporView::CommandErrorCode::DeviceConnectFailed;
    VaporView::CommandAck parsedAck;
    require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck), "parse ack");
    require(parsedAck.error_code == VaporView::CommandErrorCode::DeviceConnectFailed, "ack error");
    const QByteArray legacyAck = VaporView::TelemetryCodec::serializeCommandAck(ack);
    ack.correlation_id = QStringLiteral("ack-operation");
    ack.session_id = QStringLiteral("ack-session");
    ack.typed_response_context_supported = true;
    const QByteArray extendedAck = VaporView::TelemetryCodec::serializeCommandAck(ack);
    require(extendedAck.startsWith(legacyAck), "ACK extension preserves legacy prefix");
    require(VaporView::TelemetryCodec::parseCommandAck(extendedAck, parsedAck) &&
            parsedAck.correlation_id == ack.correlation_id && parsedAck.session_id == ack.session_id &&
            parsedAck.typed_response_context_supported,
            "ACK context round trips");
    require(VaporView::TelemetryCodec::parseCommandAck(legacyAck, parsedAck) &&
            parsedAck.correlation_id.isEmpty() && parsedAck.session_id.isEmpty() && !parsedAck.typed_response_context_supported &&
            !parsedAck.config_result_context_expected.has_value(),
            "legacy ACK clears reused context and capability");
    for (const bool expected : {false, true}) {
        ack.config_result_context_expected = expected;
        require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck) &&
                parsedAck.config_result_context_expected.has_value() && *parsedAck.config_result_context_expected == expected,
                "ACK config result expectation round trips");
    }
    ack.config_result_context_expected.reset();
    ack.typed_response_context_supported = false;
    require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck) &&
            !parsedAck.typed_response_context_supported, "older ACK extension does not imply capability");
    ack.session_id = QString(1300, QLatin1Char('s'));
    require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck) &&
            parsedAck.correlation_id.isEmpty() && !parsedAck.session_id_omitted,
            "unnegotiated oversized ACK stays legacy compatible");
    ack.allow_session_id_omission = true;
    require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck) &&
            parsedAck.correlation_id == ack.correlation_id && parsedAck.session_id.isEmpty() && parsedAck.session_id_omitted,
            "negotiated oversized ACK preserves identity and explicitly omits session");
    const QByteArray forwardedAck = VaporView::TelemetryCodec::serializeCommandAck(parsedAck);
    require(VaporView::TelemetryCodec::parseCommandAck(forwardedAck, parsedAck) && parsedAck.session_id_omitted &&
            parsedAck.correlation_id == ack.correlation_id, "re-encoding preserves the omission marker");
    require(VaporView::TelemetryCodec::parseCommandAck(legacyAck, parsedAck) && !parsedAck.session_id_omitted,
            "legacy ACK clears omission marker");

    ack.extended_ack_context_allowed = true;
    ack.session_id = QString(1500, QChar(0x4e2d)) + QString(200, QChar(1));
    const QByteArray longAck = VaporView::TelemetryCodec::serializeCommandAck(ack);
    require(longAck.size() > 1028 && VaporView::TelemetryCodec::parseCommandAck(longAck, parsedAck) &&
            parsedAck.extended_ack_context && parsedAck.correlation_id == ack.correlation_id &&
            parsedAck.session_id == ack.session_id && !parsedAck.session_id_omitted,
            "negotiated extended ACK preserves escaped and multibyte session");
    const auto reencodedLongAck = VaporView::TelemetryCodec::serializeCommandAck(parsedAck);
    require(VaporView::TelemetryCodec::parseCommandAck(reencodedLongAck, parsedAck) &&
            parsedAck.extended_ack_context && parsedAck.session_id == ack.session_id,
            "re-encoding extended ACK preserves its context");
    QByteArray invalidMarker = longAck;
    invalidMarker.replace("\"ack_context_version\":2", "\"ack_context_version\":1");
    require(!VaporView::TelemetryCodec::parseCommandAck(invalidMarker, parsedAck),
            "oversized metadata requires version marker");
    QByteArray invalidJson = longAck;
    invalidJson[14] = '?';
    require(!VaporView::TelemetryCodec::parseCommandAck(invalidJson, parsedAck),
            "oversized invalid JSON cannot fall back to legacy ACK");
    QJsonObject extendedMetadata{{QStringLiteral("ack_context_version"), 2},
                                 {QStringLiteral("correlation_id"), ack.correlation_id},
                                 {QStringLiteral("padding"), QString(1100, QLatin1Char('p'))}};
    const auto encodeMetadata = [&legacyAck](const QJsonObject& value) {
        return legacyAck + QByteArrayLiteral("VLC1") + QJsonDocument(value).toJson(QJsonDocument::Compact);
    };
    require(!VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck),
            "extended ACK rejects missing session without omission marker");
    extendedMetadata.insert(QStringLiteral("session_id"), 42);
    require(!VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck),
            "extended ACK rejects non-string session");
    extendedMetadata.insert(QStringLiteral("session_id"), QString());
    require(VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck) &&
            parsedAck.extended_ack_context && parsedAck.session_id.isEmpty(),
            "extended ACK accepts an explicitly empty session");
    extendedMetadata.insert(QStringLiteral("session_id_omitted"), true);
    require(!VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck),
            "extended ACK rejects contradictory session omission");
    extendedMetadata.remove(QStringLiteral("session_id"));
    require(VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck) &&
            parsedAck.session_id_omitted, "extended ACK accepts explicit omission");
    extendedMetadata.insert(QStringLiteral("session_id_omitted"), QStringLiteral("true"));
    require(!VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck),
            "extended ACK rejects non-boolean omission");
    extendedMetadata.insert(QStringLiteral("session_id_omitted"), true);
    extendedMetadata.insert(QStringLiteral("correlation_id"), 12);
    require(!VaporView::TelemetryCodec::parseCommandAck(encodeMetadata(extendedMetadata), parsedAck),
            "extended ACK rejects non-string correlation ID");
    const QByteArray oversizedExtension = legacyAck + QByteArrayLiteral("VLC1") + QByteArray(256 * 1024 + 1, 'x');
    require(!VaporView::TelemetryCodec::parseCommandAck(oversizedExtension, parsedAck),
            "oversized metadata is rejected before parsing");
    require(VaporView::TelemetryCodec::parseCommandAck(legacyAck + QByteArray(1100, 'x'), parsedAck) &&
            parsedAck.correlation_id.isEmpty(), "non-VLC1 trailing bytes retain legacy behavior");
    require(VaporView::TelemetryCodec::parseCommandAck(legacyAck, parsedAck) && !parsedAck.extended_ack_context,
            "legacy ACK clears reused extended marker");
    ack.session_id = QString(256 * 1024, QLatin1Char('s'));
    require(VaporView::TelemetryCodec::parseCommandAck(VaporView::TelemetryCodec::serializeCommandAck(ack), parsedAck) &&
            !parsedAck.extended_ack_context && parsedAck.session_id_omitted,
            "oversized extended ACK falls back to negotiated omission");

    command.correlation_id = QStringLiteral("bounded-request");
    command.extended_ack_context_requested = true;
    bool strippedExtendedCapability = false;
    for (int length = 900; length < 1024 && !strippedExtendedCapability; ++length) {
        command.session_id = QString(length, QLatin1Char('s'));
        require(VaporView::TelemetryCodec::parseCommand(VaporView::TelemetryCodec::serializeCommand(command), parsed),
                "parse bounded request");
        strippedExtendedCapability = !parsed.correlation_id.isEmpty() && !parsed.extended_ack_context_requested;
    }
    require(strippedExtendedCapability, "oversized capability is removed before existing request metadata");
}

void testSkyConfigContext()
{
    using VaporView::TelemetryCodec;
    const QJsonObject config{{"sensor_transport_path", "fpga_relay"}, {"command_seq", 3}};
    const auto encoded = TelemetryCodec::serializeSkyConfigContext(config, QStringLiteral("read-id"), 42);
    QJsonObject decoded;
    QString correlation;
    quint16 sequence = 0;
    require(TelemetryCodec::parseSkyConfigContext(encoded, decoded, correlation, sequence) &&
            decoded == config && sequence == 42 && correlation == QStringLiteral("read-id"),
            "read context preserves config and request identity");
    require(TelemetryCodec::serializeSkyConfigContext(config, {}, 42).isEmpty(), "read context rejects missing identity");
    for (const QByteArray invalid : {
             QByteArray(R"({"version":1,"config":{},"command_seq":1.5,"correlation_id":"id","session_id":""})"),
             QByteArray(R"({"version":1,"config":[],"command_seq":42,"correlation_id":"id","session_id":""})"),
             QByteArray(R"({"version":1,"result":{},"command_seq":42,"correlation_id":"id","session_id":""})")}) {
        require(!TelemetryCodec::parseSkyConfigContext(invalid, decoded, correlation, sequence),
                "read context rejects malformed envelopes and apply results");
    }
}

void testSkyConfigApplyResultContext()
{
    using VaporView::TelemetryCodec;
    const QJsonObject original{{QStringLiteral("correlation_id"), QStringLiteral("business-id")},
                               {QStringLiteral("session_id"), QStringLiteral("business-session")},
                               {QStringLiteral("command_seq"), 27}, {QStringLiteral("version"), 5},
                               {QStringLiteral("result"), QJsonObject{{QStringLiteral("nested"), true}}}};
    const QString expectedCorrelation(256, QLatin1Char('c'));
    const QString expectedSession(4096, QLatin1Char('s'));
    const QByteArray encoded = TelemetryCodec::serializeSkyConfigApplyResultContext(original, expectedCorrelation, expectedSession, 65535);
    QJsonObject decoded; QString correlation, session; quint16 sequence = 0;
    require(!encoded.isEmpty() && TelemetryCodec::parseSkyConfigApplyResultContext(encoded, decoded, correlation, session, sequence) &&
            decoded == original && correlation == expectedCorrelation && session == expectedSession && sequence == 65535,
            "config context preserves metadata bounds and all same-named business fields");
    require(TelemetryCodec::serializeSkyConfigApplyResultContext(original, {}, {}, 0).isEmpty(), "config context rejects empty ID");
    require(TelemetryCodec::serializeSkyConfigApplyResultContext(original, QString(257, QLatin1Char('c')), {}, 0).isEmpty(), "config context rejects long ID");
    require(TelemetryCodec::serializeSkyConfigApplyResultContext(original, QStringLiteral("id"), QString(4097, QLatin1Char('s')), 0).isEmpty(), "config context rejects long session");
    for (int length : {4096, 4097, 65535, 65536}) {
        const QString value(length, QLatin1Char('s'));
        bool version2 = false;
        const auto wire = TelemetryCodec::serializeSkyConfigApplyResultContext(original, QStringLiteral("id"), value, 7, true);
        require(!wire.isEmpty() && TelemetryCodec::parseSkyConfigApplyResultContext(wire, decoded, correlation, session, sequence, &version2) &&
                version2 == (length > 4096) && session == value && sequence == 7,
                "config v2 boundary round trip");
    }
    const QString unicodeSession = QString(2000, QChar(0x4e2d)) + QString(20, QChar(1));
    bool configExtended = false;
    const auto unicodeConfig = TelemetryCodec::serializeSkyConfigApplyResultContext(original, QStringLiteral("id"), unicodeSession, 4, true);
    require(TelemetryCodec::parseSkyConfigApplyResultContext(unicodeConfig, decoded, correlation, session, sequence, &configExtended) &&
            configExtended && session == unicodeSession, "config v2 retains unicode and escaped session");
    require(TelemetryCodec::serializeSkyConfigApplyResultContext(original, QStringLiteral("id"), QString(256 * 1024 + 1, QLatin1Char('s')), 0, true).isEmpty(),
            "config v2 session limit");
    require(TelemetryCodec::serializeSkyConfigApplyResultContext({{QStringLiteral("x"), QString(512 * 1024, QLatin1Char('x'))}}, QStringLiteral("id"), {}, 0).isEmpty(), "config context rejects oversized result");
    for (const QByteArray& invalid : {QByteArray(), QByteArray("{}"), QByteArray("[]"), QByteArray("{broken"), QByteArray(512 * 1024 + 1, ' '),
            QByteArray(R"({"version":2,"command_seq":1,"correlation_id":"id","session_id":"","result":{}})"),
            QByteArray(R"({"version":1,"command_seq":1.5,"correlation_id":"id","session_id":"","result":{}})"),
            QByteArray(R"({"version":1,"command_seq":65536,"correlation_id":"id","session_id":"","result":{}})"),
            QByteArray(R"({"version":1,"command_seq":1,"correlation_id":"","session_id":"","result":{}})"),
            QByteArray(R"({"version":1,"command_seq":1,"correlation_id":"id","session_id":"","result":[]})")})
        require(!TelemetryCodec::parseSkyConfigApplyResultContext(invalid, decoded, correlation, session, sequence), "config context rejects malformed envelope");
}

void testWaveform()
{
    QVector<float> original;
    original.resize(50000);
    for (int i = 0; i < original.size(); ++i)
    {
        original[i] = static_cast<float>(i);
    }
    VaporView::DownsampledWaveform waveform;
    waveform.original_point_count = static_cast<quint32>(original.size());
    waveform.channel_id = 4;
    waveform.x_step = 10.0f;
    for (int i = 0; i < original.size(); i += 10)
    {
        waveform.samples.push_back(original.at(i));
    }
    waveform.downsampled_point_count = static_cast<quint32>(waveform.samples.size());
    VaporView::DownsampledWaveform parsed;
    require(VaporView::TelemetryCodec::parseDownsampledWaveform(VaporView::TelemetryCodec::serializeDownsampledWaveform(waveform), parsed), "parse waveform");
    require(parsed.samples.size() == 5000, "downsample count");
    require(parsed.samples.at(1234) == 12340.0f, "downsample value");

    VaporView::WaveformFeature feature;
    feature.host_time_us = 100;
    feature.epsilon_time_us = 90;
    feature.original_point_count = 50000;
    feature.search_start_index = 1000;
    feature.search_end_index = 8000;
    feature.channel_id = 4;
    feature.peak = 0.5f;
    feature.mean = 0.1f;
    feature.rms = 0.2f;
    feature.peak_index = 1200.0f;
    feature.peak_x = 1200.0f;
    feature.min_value = -0.1f;
    feature.max_value = 1.0f;
    feature.quality_flags = 3;
    VaporView::WaveformFeature parsedFeature;
    require(VaporView::TelemetryCodec::parseWaveformFeature(VaporView::TelemetryCodec::serializeWaveformFeature(feature), parsedFeature), "parse feature");
    require(parsedFeature.search_start_index == feature.search_start_index, "feature search start");
    require(parsedFeature.search_end_index == feature.search_end_index, "feature search end");

    VaporView::PeakSearchRange range;
    range.start_index = 123;
    range.end_index = 456;
    VaporView::PeakSearchRange parsedRange;
    require(VaporView::TelemetryCodec::parsePeakSearchRange(VaporView::TelemetryCodec::serializePeakSearchRange(range), parsedRange), "parse peak search range");
    require(parsedRange.start_index == 123 && parsedRange.end_index == 456, "peak search range values");

    VaporView::TemperatureControllerCommand command;
    command.channel = 2;
    command.target_temperature_c = 25.5;
    command.output_enabled = true;
    command.output_mode = 3;
    command.max_output_percent = 80;
    command.kp = 11;
    command.ki = 22;
    command.kd = 33;
    command.auto_pid_mode = 1;
    command.controller_mode = 3;
    command.device_address = 9;
    command.rs485_baud_index = 5;
    command.overtemp_output_mode = 1;
    command.overtemp_upper_c = 499.12345;
    command.overtemp_lower_c = -40.54321;
    command.temperature_slope_c_per_s = 1.234;
    command.startup_delay_s = 15;
    command.sensor_model = 1;
    command.ntc_b = 395000;
    command.ntc_r0 = 10000;
    command.pt_r0 = 1000000;
    command.pt_a = 3908300;
    command.pt_b = -577500;
    command.pt_c = -41830;
    command.polynomial_mantissas[0] = 5412000000000LL;
    command.polynomial_exponents[0] = -1;
    command.polynomial_mantissas[1] = -2245952000000LL;
    command.polynomial_exponents[1] = -2;
    VaporView::TemperatureControllerCommand parsedCommand;
    require(VaporView::TelemetryCodec::parseTemperatureControllerCommand(
                VaporView::TelemetryCodec::serializeTemperatureControllerCommand(command), parsedCommand),
            "parse temperature controller command");
    require(parsedCommand.channel == 2, "temperature command channel");
    require(std::fabs(parsedCommand.target_temperature_c - 25.5) < 0.000001, "temperature command target");
    require(parsedCommand.output_enabled, "temperature command output enabled");
    require(parsedCommand.output_mode == 3 && parsedCommand.max_output_percent == 80, "temperature command output values");
    require(parsedCommand.kp == 11 && parsedCommand.ki == 22 && parsedCommand.kd == 33, "temperature command pid values");
    require(parsedCommand.auto_pid_mode == 1 && parsedCommand.controller_mode == 3, "temperature command advanced values");
    require(parsedCommand.device_address == 9 &&
                parsedCommand.rs485_baud_index == 5 &&
                parsedCommand.overtemp_output_mode == 1,
            "temperature command common settings values");
    require(std::fabs(parsedCommand.overtemp_upper_c - 499.12345) < 0.000001 &&
                std::fabs(parsedCommand.overtemp_lower_c + 40.54321) < 0.000001 &&
                std::fabs(parsedCommand.temperature_slope_c_per_s - 1.234) < 0.000001 &&
                parsedCommand.startup_delay_s == 15,
            "temperature command professional parameter values");
    require(parsedCommand.sensor_model == 1 &&
                parsedCommand.ntc_b == 395000 &&
                parsedCommand.ntc_r0 == 10000 &&
                parsedCommand.pt_r0 == 1000000,
            "temperature command sensor resistance values");
    require(parsedCommand.pt_a == 3908300 &&
                parsedCommand.pt_b == -577500 &&
                parsedCommand.pt_c == -41830,
            "temperature command PT coefficient values");
    require(parsedCommand.polynomial_mantissas[0] == 5412000000000LL &&
                parsedCommand.polynomial_exponents[0] == -1 &&
                parsedCommand.polynomial_mantissas[1] == -2245952000000LL &&
                parsedCommand.polynomial_exponents[1] == -2,
            "temperature command polynomial values");

    command.device_id = VaporView::SkyDeviceId::Tec103Remote;
    command.channel = 2;
    require(VaporView::TelemetryCodec::parseTemperatureControllerCommand(
                VaporView::TelemetryCodec::serializeTemperatureControllerCommand(command), parsedCommand) &&
            parsedCommand.device_id == command.device_id && parsedCommand.channel == 2,
            "direct TEC103 commands carry the explicit device ID");
    VaporView::TemperatureControllerData pair, tc1;
    tc1.valid = true;
    tc1.internal_temperature_c = 26;
    tc1.channels[0].measured_temperature_c = 22;
    pair.updateTec103(0, tc1);
    tc1.internal_temperature_c = 30;
    tc1.error_code = 12;
    tc1.channels[0].measured_temperature_c = 27;
    pair.updateTec103(1, tc1);
    VaporView::TemperatureControllerData decoded;
    require(VaporView::TelemetryCodec::parseTemperatureControllerStatus(
                VaporView::TelemetryCodec::serializeTemperatureControllerStatus(pair), decoded) &&
            decoded.direct && decoded.channels[0].measured_temperature_c == 22 &&
            decoded.channels[1].measured_temperature_c == 27 && decoded.endpoints[0].internal == 26 &&
            decoded.endpoints[1].internal == 30 && decoded.endpoints[1].error == 12,
            "each TC1 and internal sensor survives telemetry independently");

    VaporView::TemperatureControllerData status;
    status.valid = true;
    status.internal_temperature_c = 32.25;
    status.error_code = 7;
    status.controller_mode = 2;
    status.device_address = 9;
    status.rs485_baud_index = 5;
    status.overtemp_output_mode = 1;
    status.channels[0].target_temperature_c = 25.0;
    status.channels[0].measured_temperature_c = 24.9;
    status.channels[0].output_enabled = true;
    status.channels[0].output_mode = 1;
    status.channels[0].max_output_percent = 70;
    status.channels[0].auto_pid_mode = 1;
    status.channels[0].overtemp_upper_c = 500.0;
    status.channels[0].overtemp_lower_c = -35.0;
    status.channels[0].temperature_slope_c_per_s = 0.125;
    status.channels[0].startup_delay_s = 12;
    status.channels[0].sensor_resistance_ohm = 11948.4923;
    status.channels[0].kp = 100;
    status.channels[0].sensor_model = 2;
    status.channels[0].ntc_b = 395000;
    status.channels[0].ntc_r0 = 10000;
    status.channels[0].pt_r0 = 1000000;
    status.channels[0].pt_a = 3908300;
    status.channels[0].pt_b = -577500;
    status.channels[0].pt_c = -41830;
    status.channels[0].polynomial_mantissas[3] = 12345000000000LL;
    status.channels[0].polynomial_exponents[3] = -4;
    status.channels[1].target_temperature_c = 26.0;
    status.channels[1].output_percent = 12.5;
    status.channels[1].auto_pid_mode = 2;
    status.channels[1].sensor_model = 3;
    status.channels[1].ntc_b = 410000;
    status.channels[1].ntc_r0 = 22000;
    status.channels[1].pt_r0 = 1000100;
    status.channels[1].pt_a = 3908301;
    status.channels[1].pt_b = -577501;
    status.channels[1].pt_c = -41831;
    status.channels[1].polynomial_mantissas[7] = -9876500000000LL;
    status.channels[1].polynomial_exponents[7] = 5;
    VaporView::TemperatureControllerData parsedStatus;
    require(VaporView::TelemetryCodec::parseTemperatureControllerStatus(
                VaporView::TelemetryCodec::serializeTemperatureControllerStatus(status), parsedStatus),
            "parse temperature controller status");
    require(parsedStatus.valid, "temperature status valid");
    require(parsedStatus.error_code == 7, "temperature status error code");
    require(std::fabs(parsedStatus.internal_temperature_c - 32.25) < 0.000001, "temperature status internal temp");
    require(parsedStatus.controller_mode == 2, "temperature status controller mode");
    require(parsedStatus.device_address == 9 &&
                parsedStatus.rs485_baud_index == 5 &&
                parsedStatus.overtemp_output_mode == 1,
            "temperature status common settings");
    auto unknownSettings=status;
    unknownSettings.controller_mode=unknownSettings.device_address=unknownSettings.rs485_baud_index=unknownSettings.overtemp_output_mode=-1;
    VaporView::TemperatureControllerData unknownReadback;
    require(VaporView::TelemetryCodec::parseTemperatureControllerStatus(
        VaporView::TelemetryCodec::serializeTemperatureControllerStatus(unknownSettings),unknownReadback)
        &&unknownReadback.controller_mode==-1 &&unknownReadback.device_address==-1
        &&unknownReadback.rs485_baud_index==-1 &&unknownReadback.overtemp_output_mode==-1,
        "independent TEC103 unknown common settings survive telemetry without becoming zero");
    require(parsedStatus.channels[0].output_enabled && parsedStatus.channels[0].kp == 100 && parsedStatus.channels[0].auto_pid_mode == 1, "temperature status channel one");
    require(std::fabs(parsedStatus.channels[0].overtemp_upper_c - 500.0) < 0.000001 &&
                std::fabs(parsedStatus.channels[0].overtemp_lower_c + 35.0) < 0.000001 &&
                std::fabs(parsedStatus.channels[0].temperature_slope_c_per_s - 0.125) < 0.000001 &&
                parsedStatus.channels[0].startup_delay_s == 12 &&
                std::fabs(parsedStatus.channels[0].sensor_resistance_ohm - 11948.4923) < 0.000001,
            "temperature status channel one professional parameters");
    require(std::fabs(parsedStatus.channels[1].output_percent - 12.5) < 0.000001 && parsedStatus.channels[1].auto_pid_mode == 2, "temperature status channel two");
    require(parsedStatus.channels[0].sensor_model == 2 &&
                parsedStatus.channels[0].ntc_b == 395000 &&
                parsedStatus.channels[0].ntc_r0 == 10000 &&
                parsedStatus.channels[0].pt_r0 == 1000000 &&
                parsedStatus.channels[0].pt_a == 3908300 &&
                parsedStatus.channels[0].pt_b == -577500 &&
                parsedStatus.channels[0].pt_c == -41830,
            "temperature status channel one sensor config");
    require(parsedStatus.channels[0].polynomial_mantissas[3] == 12345000000000LL &&
                parsedStatus.channels[0].polynomial_exponents[3] == -4,
            "temperature status channel one polynomial config");
    require(parsedStatus.channels[1].sensor_model == 3 &&
                parsedStatus.channels[1].ntc_b == 410000 &&
                parsedStatus.channels[1].ntc_r0 == 22000 &&
                parsedStatus.channels[1].pt_r0 == 1000100 &&
                parsedStatus.channels[1].pt_a == 3908301 &&
                parsedStatus.channels[1].pt_b == -577501 &&
                parsedStatus.channels[1].pt_c == -41831,
            "temperature status channel two independent sensor config");
    require(parsedStatus.channels[1].polynomial_mantissas[7] == -9876500000000LL &&
                parsedStatus.channels[1].polynomial_exponents[7] == 5,
            "temperature status channel two polynomial config");
}

void testAi8TemperatureControllerStatus()
{
    namespace Ai8 = VaporView::Ai8TemperatureControllerProtocol;

    Ai8::LiveData status;
    status.valid = true;
    status.controlStatesValid = true;
    status.alarmStatusValid = true;
    status.mainStatusValid = true;
    status.mainStatusRaw = 0x1234;
    for (int index = 0; index < Ai8::kChannelCount; ++index)
    {
        status.measuredC[static_cast<size_t>(index)] = 20.0 + index * 1.25;
        status.controlStates[static_cast<size_t>(index)] =
            index % 3 == 0 ? Ai8::ChannelControlState::AutoTuning :
            index % 3 == 1 ? Ai8::ChannelControlState::ApidOutput :
                             Ai8::ChannelControlState::Stopped;
    }
    for (int index = 0; index < Ai8::kAlarmStatusRegisterCount; ++index)
    {
        status.alarmStatusRegisters[static_cast<size_t>(index)] =
            static_cast<quint16>(0x0100 + index);
    }

    const QByteArray payload =
        VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(status);
    Ai8::LiveData parsed;
    require(VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(payload, parsed),
            "parse AI-8 status");
    require(parsed.valid && parsed.controlStatesValid && parsed.alarmStatusValid &&
                parsed.mainStatusValid,
            "AI-8 status validity flags");
    require(parsed.mainStatusRaw == 0x1234, "AI-8 main status raw");
    require(std::fabs(parsed.measuredC[7] - status.measuredC[7]) < 0.000001,
            "AI-8 channel temperature round-trip");
    require(parsed.controlStates[0] == Ai8::ChannelControlState::AutoTuning &&
                parsed.controlStates[1] == Ai8::ChannelControlState::ApidOutput &&
                parsed.controlStates[2] == Ai8::ChannelControlState::Stopped,
            "AI-8 channel control states round-trip");
    require(parsed.alarmStatusRegisters[3] == 0x0103, "AI-8 alarm registers round-trip");
    require(!parsed.setpointsValid, "legacy status without targets remains readable");

    status.setpointsValid = true;
    for (int index = 0; index < 8; ++index) status.setpointsC[index] = -30.5 + index;
    status.setpointsC[7] = std::numeric_limits<double>::quiet_NaN();
    const auto targets = VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(status);
    require(VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(targets, parsed) &&
                parsed.setpointsValid && parsed.setpointsC[0] == -30.5 && parsed.setpointsC[6] == -24.5 &&
                std::isnan(parsed.setpointsC[7]), "per-channel targets and unavailable scan channels survive remote transport");
    require(!VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(targets.chopped(1), parsed),
            "truncated target extension is rejected");

    status.detailedChannel=3;status.setpointC=26.5;status.displayedSetpointC=26.0;status.outputRaw=501;status.alarmRaw=2;status.controlRaw=1;
    const auto details=VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(status);
    require(VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(details,parsed) && parsed.detailedChannel==3 && parsed.setpointC==26.5 && parsed.displayedSetpointC==26.0 && parsed.outputRaw==501 && parsed.alarmRaw==2,"selected FPGA AI8 channel details survive remote transport");
    require(parsed.setpointsValid && parsed.setpointsC[0] == -30.5,
            "per-channel targets coexist with the selected channel details");
    auto legacyDetails = status;
    legacyDetails.setpointsValid = false;
    require(VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(
                VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(legacyDetails), parsed) &&
                parsed.detailedChannel == 3 && !parsed.setpointsValid,
            "legacy FPGA details without a target array remain readable");
    Ai8::LiveData partialScan;
    partialScan.valid = true;
    partialScan.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    partialScan.measuredC[0] = 24.5;
    partialScan.controlStates[0] = Ai8::ChannelControlState::ApidOutput;
    partialScan.controlStates[1] = Ai8::ChannelControlState::Stopped;
    partialScan.alarmStatusRegisters[0] = 0x0001;
    partialScan.mainStatusValid = true;
    partialScan.mainStatusRaw = 0x0200;
    partialScan.detailedChannel = 2;
    partialScan.alarmRaw = 1;
    require(VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(
                VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(partialScan), parsed) &&
                parsed.valid && !parsed.controlStatesValid && !parsed.alarmStatusValid &&
                parsed.measuredC[0] == 24.5 && std::isnan(parsed.measuredC[1]) &&
                parsed.controlStates[0] == Ai8::ChannelControlState::ApidOutput &&
                parsed.controlStates[1] == Ai8::ChannelControlState::Stopped &&
                parsed.controlStates[2] == Ai8::ChannelControlState::Unknown &&
                parsed.alarmStatusRegisters[0] == 1 && parsed.mainStatusRaw == 0x0200 &&
                parsed.detailedChannel == 2 && parsed.alarmRaw == 1,
            "partial scan preserves a healthy PV and a different channel's input alarm without inventing unseen channels");
    status.detailedChannel=9;require(!VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(VaporView::TelemetryCodec::serializeAi8TemperatureControllerStatus(status),parsed),"invalid selected channel rejected");
    Ai8::LiveData ignored;
    require(!VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(payload.left(payload.size() - 1), ignored),
            "AI-8 status rejects truncated payload");
    QByteArray badVersion = payload;
    badVersion[0] = static_cast<char>(2);
    require(!VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(badVersion, ignored),
            "AI-8 status rejects unknown version");
    QByteArray badState = payload;
    constexpr qsizetype kFirstControlStateOffset =
        1 + 1 + 2 + Ai8::kChannelCount * static_cast<int>(sizeof(double));
    badState[kFirstControlStateOffset] = static_cast<char>(0xFE);
    require(!VaporView::TelemetryCodec::parseAi8TemperatureControllerStatus(badState, ignored),
            "AI-8 status rejects invalid control state");
}

void testSkyConfigDiff()
{
    VaporView::SkyConfig a = VaporView::SkyConfig::defaults();
    require(a.sensor_transport_path == VaporView::SensorTransportPath::DirectDevices,
            "sky config defaults to direct sensor path");
    require(a.temperature_controller.baud_rate == 38400, "sky config RD105 default baud");
    require(a.ptb.source == QStringLiteral("ptb210") &&
                a.hc2a.source == QStringLiteral("hc2a") &&
                !a.ai8_temperature_controller.enabled,
            "sky config source and AI-8 defaults");
    VaporView::SkyConfig b = a;
    require(!a.diff(b).epsilon_changed, "unchanged epsilon");
    b.epsilon.packet_rates[0x40] = 200;
    const VaporView::SkyConfigDiff packetRateDiff = a.diff(b);
    require(!packetRateDiff.epsilon_changed && packetRateDiff.epsilon_packet_rates_changed,
            "EPSILON packet-rate change is independent from serial endpoint change");
    b.epsilon.baud_rate = 115200;
    const VaporView::SkyConfigDiff diff = a.diff(b);
    require(diff.epsilon_changed, "epsilon changed");
    require(!diff.ptb_changed && !diff.telemetry_changed, "other config unchanged");

    b.sensor_transport_path = VaporView::SensorTransportPath::FpgaRelay;
    require(a.diff(b).sensor_transport_path_changed,
            "sky config diff detects sensor transport path change");

    b.ptb.source = QStringLiteral("bmp390");
    b.hc2a.source = QStringLiteral("sht45");
    b.ai8_temperature_controller = {true, QStringLiteral("/dev/ttyAI8"), 115200, 12.0, 7};
    b.epsilon_rtcm = {true, 3, QStringLiteral("/dev/ttyRTCM"), 230400};
    const VaporView::SkyConfigDiff sourceDiff = a.diff(b);
    require(sourceDiff.ptb_changed && sourceDiff.hc2a_changed &&
                sourceDiff.ai8_temperature_controller_changed &&
                sourceDiff.epsilon_rtcm_changed,
            "sky config diff detects source, AI-8, and EPSILON RTCM changes");

    const QJsonObject json = b.toJson();
    const QJsonObject epsilonJson = json.value(QStringLiteral("epsilon")).toObject();
    require(!epsilonJson.contains(QStringLiteral("frequency_hz")) &&
                epsilonJson.value(QStringLiteral("packet_rates")).isArray() &&
                epsilonJson.value(QStringLiteral("packet_rates")).toArray().size() ==
                    static_cast<int>(a.epsilon.packet_rates.size()),
            "sky config serializes the EPSILON packet-rate profile");
    VaporView::SkyConfig parsed;
    QString error;
    require(VaporView::SkyConfig::fromJson(json, parsed, &error), "sky config parse");
    require(parsed.epsilon.baud_rate == 115200, "sky config baud");
    require(parsed.sensor_transport_path == VaporView::SensorTransportPath::FpgaRelay,
            "sky config sensor transport path round-trip");
    require(parsed.epsilon.packet_rates == b.epsilon.packet_rates,
            "sky config EPSILON packet-rate profile round-trip");
    require(parsed.ptb.source == QStringLiteral("ptb210") &&
                parsed.hc2a.source == QStringLiteral("hc2a") &&
                parsed.ai8_temperature_controller.enabled &&
                parsed.ai8_temperature_controller.port == QStringLiteral("/dev/ttyAI8") &&
                parsed.ai8_temperature_controller.slave_address == 7 &&
                parsed.epsilon_rtcm.enabled &&
                parsed.epsilon_rtcm.device_port_index == 3 &&
                parsed.epsilon_rtcm.forward_port == QStringLiteral("/dev/ttyRTCM") &&
                parsed.epsilon_rtcm.baud_rate == 230400,
            "sky config source, AI-8, and EPSILON RTCM round-trip");

    QJsonObject legacy = a.toJson();
    QJsonObject legacyPtb = legacy.value(QStringLiteral("ptb")).toObject();
    legacyPtb.remove(QStringLiteral("source"));
    legacy.insert(QStringLiteral("ptb"), legacyPtb);
    QJsonObject legacyHc2a = legacy.value(QStringLiteral("hc2a")).toObject();
    legacyHc2a.remove(QStringLiteral("source"));
    legacy.insert(QStringLiteral("hc2a"), legacyHc2a);
    legacy.remove(QStringLiteral("ai8_temperature_controller"));
    QJsonObject legacyEpsilon = legacy.value(QStringLiteral("epsilon")).toObject();
    legacyEpsilon.remove(QStringLiteral("rtcm"));
    legacyEpsilon.remove(QStringLiteral("packet_rates"));
    legacyEpsilon.insert(QStringLiteral("frequency_hz"), 100.0);
    legacy.insert(QStringLiteral("epsilon"), legacyEpsilon);
    legacy.remove(QStringLiteral("epsilon_rtcm"));
    legacy.remove(QStringLiteral("sensor_transport_path"));
    error.clear();
    require(VaporView::SkyConfig::fromJson(legacy, parsed, &error), "sky config legacy parse");
    require(parsed.ptb.source == QStringLiteral("ptb210") &&
                parsed.hc2a.source == QStringLiteral("hc2a") &&
                !parsed.ai8_temperature_controller.enabled &&
                !parsed.epsilon_rtcm.enabled &&
                parsed.epsilon_rtcm.device_port_index == 2 &&
                parsed.epsilon.packet_rates == VaporView::defaultSkyEpsilonPacketRates() &&
                parsed.sensor_transport_path == VaporView::SensorTransportPath::DirectDevices &&
                !parsed.toJson().value(QStringLiteral("epsilon")).toObject().contains(QStringLiteral("frequency_hz")),
            "sky config legacy source, AI-8, EPSILON frequency, and EPSILON RTCM defaults");
}

void testSkyConfigRejectsInvalidJsonTypes()
{
    VaporView::SkyConfig parsed;
    QString error;

    QJsonObject sectionType = VaporView::SkyConfig::defaults().toJson();
    sectionType.insert(QStringLiteral("epsilon"), QJsonArray{});
    require(!VaporView::SkyConfig::fromJson(sectionType, parsed, &error), "sky config rejects non-object section");
    require(error.contains(QStringLiteral("epsilon")) && error.contains(QStringLiteral("object")),
            "sky config section type error message");

    QJsonObject badBaud = VaporView::SkyConfig::defaults().toJson();
    QJsonObject epsilon = badBaud.value(QStringLiteral("epsilon")).toObject();
    epsilon.insert(QStringLiteral("baud"), QStringLiteral("bad"));
    badBaud.insert(QStringLiteral("epsilon"), epsilon);
    error.clear();
    require(!VaporView::SkyConfig::fromJson(badBaud, parsed, &error), "sky config rejects string baud");
    require(error.contains(QStringLiteral("epsilon.baud")) && error.contains(QStringLiteral("integer")),
            "sky config baud type error message");

    for (double invalidBaud : {0.0, -1.0, 115200.5, 2147483648.0})
    {
        QJsonObject invalidBaudConfig = VaporView::SkyConfig::defaults().toJson();
        QJsonObject invalidEpsilon = invalidBaudConfig.value(QStringLiteral("epsilon")).toObject();
        invalidEpsilon.insert(QStringLiteral("baud"), invalidBaud);
        invalidBaudConfig.insert(QStringLiteral("epsilon"), invalidEpsilon);
        error.clear();
        require(!VaporView::SkyConfig::fromJson(invalidBaudConfig, parsed, &error),
                "sky config rejects non-positive, fractional, or overflowing host baud");
    require(error.contains(QStringLiteral("epsilon.baud")) ||
                    error.contains(QStringLiteral("epsilon baud")),
                "sky config invalid baud error identifies the affected field");
    }

    QJsonObject unsupportedAi8Baud = VaporView::SkyConfig::defaults().toJson();
    QJsonObject ai8 = unsupportedAi8Baud.value(
        QStringLiteral("ai8_temperature_controller")).toObject();
    ai8.insert(QStringLiteral("baud"), 256000);
    unsupportedAi8Baud.insert(QStringLiteral("ai8_temperature_controller"), ai8);
    error.clear();
    require(!VaporView::SkyConfig::fromJson(unsupportedAi8Baud, parsed, &error),
            "sky config rejects unsupported AI-8288 connection baud");
    require(error.contains(QStringLiteral("ai8_temperature_controller")),
            "AI-8288 unsupported baud error identifies the affected section");

    QJsonObject unsupportedPtbBaud = VaporView::SkyConfig::defaults().toJson();
    QJsonObject ptbFixed = unsupportedPtbBaud.value(QStringLiteral("ptb")).toObject();
    ptbFixed.insert(QStringLiteral("baud"), 256000);
    unsupportedPtbBaud.insert(QStringLiteral("ptb"), ptbFixed);
    error.clear();
    require(!VaporView::SkyConfig::fromJson(unsupportedPtbBaud, parsed, &error),
            "sky config rejects unsupported PTB210 connection baud");
    ptbFixed.insert(QStringLiteral("source"), QStringLiteral("bmp390"));
    unsupportedPtbBaud.insert(QStringLiteral("ptb"), ptbFixed);
    error.clear();
    require(VaporView::SkyConfig::fromJson(unsupportedPtbBaud, parsed, &error),
            "legacy BMP preset migrates to fixed environmental PTB");

    require(parsed.ptb.source==QStringLiteral("ptb210") && parsed.ptb.baud_rate==9600,
        "legacy internal adapter baud is not applied to PTB210");
    QJsonObject badEnabled = VaporView::SkyConfig::defaults().toJson();
    QJsonObject wave = badEnabled.value(QStringLiteral("wave_tcp")).toObject();
    wave.insert(QStringLiteral("enabled"), QStringLiteral("true"));
    badEnabled.insert(QStringLiteral("wave_tcp"), wave);
    error.clear();
    require(!VaporView::SkyConfig::fromJson(badEnabled, parsed, &error), "sky config rejects string bool");
    require(error.contains(QStringLiteral("wave_tcp.enabled")) && error.contains(QStringLiteral("boolean")),
            "sky config bool type error message");

    QJsonObject badSource = VaporView::SkyConfig::defaults().toJson();
    QJsonObject ptb = badSource.value(QStringLiteral("ptb")).toObject();
    ptb.insert(QStringLiteral("source"), QStringLiteral("bmp180"));
    badSource.insert(QStringLiteral("ptb"), ptb);
    error.clear();
    require(!VaporView::SkyConfig::fromJson(badSource, parsed, &error),
            "sky config rejects invalid pressure source");
    require(error.contains(QStringLiteral("ptb source")), "sky config source error message");

    QJsonObject badSensorPath = VaporView::SkyConfig::defaults().toJson();
    badSensorPath.insert(QStringLiteral("sensor_transport_path"), QStringLiteral("unknown"));
    error.clear();
    require(!VaporView::SkyConfig::fromJson(badSensorPath, parsed, &error),
            "sky config rejects invalid sensor transport path");
    require(error.contains(QStringLiteral("transport path")),
            "sensor transport path error message");
}

void testTelemetryStatus()
{
    VaporView::TelemetryStatus status;
    status.recording_state = 1;
    status.session_name = QStringLiteral("test-session");
    status.disk_free_bytes = 123456789;
    status.telemetry_basic_rate_hz = 10.0f;
    status.waveform_rate_hz = 1.0f;
    status.feature_rate_hz = 20.0f;
    status.heartbeat_rate_hz = 1.0f;
    status.status_rate_hz = 2.0f;
    status.wave_tcp_actual_rate_hz = 199.5f;
    status.recording_start_time_us = 123000000;
    status.recording_elapsed_ms = 4567;
    status.telemetry_record_count = 12;
    status.waveform_feature_record_count = 3;
    status.waveform_snapshot_record_count = 4;
    status.raw_navigation_record_count = 100;
    status.raw_pressure_record_count = 20;
    status.raw_temperature_humidity_record_count = 30;
    status.raw_distance_record_count = 40;
    status.raw_waveform_record_count = 50;
    status.rtcm_correction_bytes_received = 4096;
    status.rtcm_correction_chunks_received = 7;
    status.rtcm_correction_dropped_bytes = 128;
    status.rtcm_correction_dropped_chunks = 2;
    status.rtcm_correction_last_receive_time_us = 987654321;
    status.raw_laser_temperature_controller_record_count = 60;
    status.raw_system_temperature_controller_record_count = 70;
    VaporView::DeviceStatusItem ai8;
    ai8.device_id = VaporView::SkyDeviceId::Ai8TemperatureController;
    ai8.state = VaporView::DeviceState::Connected;
    ai8.rx_count = 42;
    status.devices.push_back(ai8);

    VaporView::TelemetryStatus parsed;
    require(VaporView::TelemetryCodec::parseTelemetryStatus(VaporView::TelemetryCodec::serializeTelemetryStatus(status), parsed),
            "parse telemetry status");
    require(parsed.session_name == status.session_name, "status session");
    require(parsed.devices.size() == 1 && parsed.devices.front().device_id == VaporView::SkyDeviceId::Ai8TemperatureController, "status AI-8 device");
    require(std::fabs(parsed.wave_tcp_actual_rate_hz - status.wave_tcp_actual_rate_hz) < 0.001f,
            "status wave tcp actual rate");
    require(parsed.recording_elapsed_ms == status.recording_elapsed_ms, "status recording elapsed");
    require(parsed.raw_navigation_record_count == status.raw_navigation_record_count, "status raw epsilon count");
    require(parsed.raw_waveform_record_count == status.raw_waveform_record_count, "status raw tcp wave count");
    require(parsed.raw_laser_temperature_controller_record_count ==
                status.raw_laser_temperature_controller_record_count &&
                parsed.raw_system_temperature_controller_record_count ==
                status.raw_system_temperature_controller_record_count,
            "status raw temperature controller counts");
    require(parsed.rtcm_correction_bytes_received == status.rtcm_correction_bytes_received &&
                parsed.rtcm_correction_chunks_received == status.rtcm_correction_chunks_received &&
                parsed.rtcm_correction_dropped_bytes == status.rtcm_correction_dropped_bytes &&
                parsed.rtcm_correction_dropped_chunks == status.rtcm_correction_dropped_chunks &&
                parsed.rtcm_correction_last_receive_time_us == status.rtcm_correction_last_receive_time_us,
            "status RTCM correction counters");
}

void testAi8DeviceOperation()
{
    using namespace VaporView;
    Ai8TemperatureControllerProtocol::PageData page;
    page.page = Ai8TemperatureControllerProtocol::Page::Global;
    page.selection = {7, 3, 4};
    page.channel.setpointC = 42.5;
    page.channel.proportionalBand = 12.5;
    page.input.scaleLow = -40.0;
    page.input.scaleHigh = 120.0;
    page.output.outputLowPercent = 5;
    page.output.outputHighPercent = 95;
    page.global.address = 7;
    page.global.baudRate = 115200;
    page.global.runStateWriteRequested = true;
    page.global.runStateWriteValue = 1;
    page.global.serialNumber = 12345678;

    const QByteArray pagePayload = TelemetryCodec::serializeAi8PageData(page);
    Ai8TemperatureControllerProtocol::PageData parsedPage;
    require(TelemetryCodec::parseAi8PageData(pagePayload, parsedPage),
            "parse AI-8 page data");
    require(parsedPage.page == page.page && parsedPage.selection.channel == 7 &&
                parsedPage.selection.inputGroup == 3 && parsedPage.selection.outputGroup == 4,
            "AI-8 page identity round-trip");
    require(std::fabs(parsedPage.channel.setpointC - 42.5) < 0.000001 &&
                parsedPage.output.outputHighPercent == 95 &&
                parsedPage.global.baudRate == 115200 &&
                parsedPage.global.serialNumber == 12345678,
            "AI-8 page values round-trip");

    DeviceOperationRequest request;
    request.request_id = 0x12345678;
    request.device_id = SkyDeviceId::Ai8TemperatureController;
    request.operation = DeviceOperation::WriteParameters;
    request.payload = pagePayload;
    const QByteArray requestPayload = TelemetryCodec::serializeDeviceOperationRequest(request);
    DeviceOperationRequest parsedRequest;
    require(TelemetryCodec::parseDeviceOperationRequest(requestPayload, parsedRequest),
            "parse DeviceOperation request");
    require(parsedRequest.request_id == request.request_id &&
                parsedRequest.device_id == request.device_id &&
                parsedRequest.operation == request.operation &&
                parsedRequest.payload == request.payload,
            "DeviceOperation request round-trip");
    DeviceOperationRequest changes = request;
    changes.operation = DeviceOperation::WriteAi8ParameterChanges;
    auto changedPage = page;
    changedPage.writeFields = Ai8TemperatureControllerProtocol::writeFieldBit(
        Ai8TemperatureControllerProtocol::WriteField::DecimalPoint);
    changes.payload = TelemetryCodec::serializeAi8PageData(changedPage);
    require(TelemetryCodec::parseDeviceOperationRequest(
                TelemetryCodec::serializeDeviceOperationRequest(changes), parsedRequest) &&
                parsedRequest.operation == DeviceOperation::WriteAi8ParameterChanges &&
                TelemetryCodec::parseAi8PageData(parsedRequest.payload, parsedPage) &&
                parsedPage.writeFields == changedPage.writeFields,
            "AI-8 changed-field operation and its full-width mask survive serialization");
    QByteArray invalidOperation = requestPayload;
    invalidOperation[5] = static_cast<char>(99);
    require(!TelemetryCodec::parseDeviceOperationRequest(invalidOperation, parsedRequest),
            "reject unknown DeviceOperation value");
    require(!TelemetryCodec::parseDeviceOperationRequest(requestPayload.chopped(1), parsedRequest),
            "reject truncated DeviceOperation request");

    DeviceOperationResponse response;
    response.request_id = request.request_id;
    response.device_id = request.device_id;
    response.operation = request.operation;
    response.error_code = CommandErrorCode::ConfigApplyFailed;
    response.error_message = QStringLiteral("write failed");
    response.payload = pagePayload;
    DeviceOperationResponse parsedResponse;
    require(TelemetryCodec::parseDeviceOperationResponse(
                TelemetryCodec::serializeDeviceOperationResponse(response), parsedResponse),
            "parse DeviceOperation response");
    require(parsedResponse.request_id == response.request_id &&
                parsedResponse.error_code == response.error_code &&
                parsedResponse.error_message == response.error_message &&
                parsedResponse.payload == response.payload,
            "DeviceOperation response round-trip");
    response.correlation_id = QStringLiteral("operation-uuid");
    response.session_id = QStringLiteral("session-path");
    const QByteArray contextPayload = TelemetryCodec::serializeDeviceOperationResponseContext(response);
    require(!contextPayload.isEmpty() && TelemetryCodec::parseDeviceOperationResponseContext(contextPayload, parsedResponse) &&
            parsedResponse.request_id == response.request_id && parsedResponse.device_id == response.device_id &&
            parsedResponse.operation == response.operation && parsedResponse.error_code == response.error_code &&
            parsedResponse.error_message == response.error_message && parsedResponse.payload == response.payload &&
            parsedResponse.correlation_id == response.correlation_id && parsedResponse.session_id == response.session_id,
            "context response preserves legacy result and both identifiers");
    require(!TelemetryCodec::parseDeviceOperationResponse(contextPayload, parsedResponse),
            "legacy typed parser cannot mistake envelope for a legacy response");
    for (int length : {4096, 4097, 65535, 65536}) {
        response.session_id = QString(length, QLatin1Char('s'));
        bool version2 = false;
        const auto wire = TelemetryCodec::serializeDeviceOperationResponseContext(response, true);
        require(!wire.isEmpty() && TelemetryCodec::parseDeviceOperationResponseContext(wire, parsedResponse, &version2) &&
                version2 == (length > 4096) && parsedResponse.session_id == response.session_id,
                "typed v2 boundary round trip");
        require(!TelemetryCodec::parseDeviceOperationResponseContext(wire.chopped(1), parsedResponse), "typed v2 rejects truncation");
    }
    response.session_id = QString(2000, QChar(0x4e2d)) + QString(20, QChar(1));
    bool typedExtended = false;
    const auto unicodeTyped = TelemetryCodec::serializeDeviceOperationResponseContext(response, true);
    require(TelemetryCodec::parseDeviceOperationResponseContext(unicodeTyped, parsedResponse, &typedExtended) &&
            typedExtended && parsedResponse.session_id == response.session_id, "typed v2 retains unicode session");
    require(TelemetryCodec::serializeDeviceOperationResponseContext(response).isEmpty(), "legacy typed context rejects long session");
    response.session_id = QStringLiteral("session-path");
    require(TelemetryCodec::parseDeviceOperationResponseContext(contextPayload, parsedResponse), "restore typed context fixture");
    require(!TelemetryCodec::parseDeviceOperationResponseContext(contextPayload.chopped(1), parsedResponse) &&
            !TelemetryCodec::parseDeviceOperationResponseContext(contextPayload + 'x', parsedResponse),
            "context response rejects truncation and trailing bytes");
    QByteArray badMagic = contextPayload; badMagic[0] = 'X';
    require(!TelemetryCodec::parseDeviceOperationResponseContext(badMagic, parsedResponse), "context response rejects bad magic");
    QByteArray zeroCorrelation = contextPayload; zeroCorrelation[8] = 0; zeroCorrelation[9] = 0;
    require(!TelemetryCodec::parseDeviceOperationResponseContext(zeroCorrelation, parsedResponse), "context response rejects empty correlation");
    QByteArray excessiveCorrelation = contextPayload; excessiveCorrelation[8] = 1; excessiveCorrelation[9] = 1;
    require(!TelemetryCodec::parseDeviceOperationResponseContext(excessiveCorrelation, parsedResponse), "context response rejects oversized correlation length");
    QByteArray excessiveSession = contextPayload; excessiveSession[10] = 1; excessiveSession[11] = 16;
    require(!TelemetryCodec::parseDeviceOperationResponseContext(excessiveSession, parsedResponse), "context response rejects oversized session length");
    QByteArray badLegacy = contextPayload; badLegacy[17] = char(99);
    require(!TelemetryCodec::parseDeviceOperationResponseContext(badLegacy, parsedResponse), "context response validates enclosed typed payload");
    require(!TelemetryCodec::parseDeviceOperationResponseContext(QByteArray(TelemetryCodec::kDefaultMaxPayloadSize + 1, 'x'), parsedResponse),
            "context decoder rejects oversized frames");
    QByteArray badUtf8 = contextPayload;
    badUtf8[badUtf8.size() - response.session_id.toUtf8().size() - response.correlation_id.toUtf8().size()] = char(0xff);
    require(!TelemetryCodec::parseDeviceOperationResponseContext(badUtf8, parsedResponse), "context response rejects invalid UTF-8");
    require(parsedResponse.correlation_id == response.correlation_id && parsedResponse.session_id == response.session_id,
            "rejected context payload leaves output untouched");
    response.correlation_id.clear();
    require(TelemetryCodec::serializeDeviceOperationResponseContext(response).isEmpty(), "context response requires correlation");
    response.correlation_id = QString(257, QLatin1Char('x'));
    require(TelemetryCodec::serializeDeviceOperationResponseContext(response).isEmpty(), "context correlation is bounded");
    response.correlation_id = QStringLiteral("id"); response.session_id = QString(4097, QLatin1Char('x'));
    require(TelemetryCodec::serializeDeviceOperationResponseContext(response).isEmpty(), "context session is bounded");
    response.session_id.clear(); response.payload = QByteArray(TelemetryCodec::kDefaultMaxPayloadSize, 'x');
    require(TelemetryCodec::serializeDeviceOperationResponseContext(response).isEmpty(), "context envelope is frame bounded");
}

void testEpsilonDeviceOperationPayloads()
{
    using namespace VaporView;

    EpsilonPacketRatesOperation packetRates;
    packetRates.output_rate_hz = 100;
    packetRates.callback_rate_hz = 250;
    packetRates.packet_rates = {{0x40, 250}, {0x50, 100}, {0x5C, 10}};
    packetRates.packet_rate_signature = QStringLiteral("40=250;50=100;5C=10");
    EpsilonPacketRatesOperation parsedPacketRates;
    require(TelemetryCodec::parseEpsilonPacketRatesOperation(
                TelemetryCodec::serializeEpsilonPacketRatesOperation(packetRates),
                parsedPacketRates),
            "parse EPSILON packet-rate operation");
    require(parsedPacketRates.output_rate_hz == packetRates.output_rate_hz &&
                parsedPacketRates.callback_rate_hz == packetRates.callback_rate_hz &&
                parsedPacketRates.packet_rates == packetRates.packet_rates &&
                parsedPacketRates.packet_rate_signature == packetRates.packet_rate_signature,
            "EPSILON packet-rate operation round-trip");
    require(!TelemetryCodec::parseEpsilonPacketRatesOperation(QByteArrayLiteral("{}"), parsedPacketRates),
            "reject invalid EPSILON packet-rate operation");

    EpsilonMainAntennaLeverArmOperation leverArm{1.25, -0.5, 0.75};
    EpsilonMainAntennaLeverArmOperation parsedLeverArm;
    require(TelemetryCodec::parseEpsilonMainAntennaLeverArmOperation(
                TelemetryCodec::serializeEpsilonMainAntennaLeverArmOperation(leverArm),
                parsedLeverArm),
            "parse EPSILON lever-arm operation");
    require(std::fabs(parsedLeverArm.x_m - leverArm.x_m) < 0.000001 &&
                std::fabs(parsedLeverArm.y_m - leverArm.y_m) < 0.000001 &&
                std::fabs(parsedLeverArm.z_m - leverArm.z_m) < 0.000001,
            "EPSILON lever-arm operation round-trip");

    EpsilonRtcmInputOperation rtcmInput;
    rtcmInput.device_port_index = 3;
    rtcmInput.forward_port = QStringLiteral("/dev/ttyRTCM");
    rtcmInput.forward_baud = 230400;
    EpsilonRtcmInputOperation parsedRtcmInput;
    require(TelemetryCodec::parseEpsilonRtcmInputOperation(
                TelemetryCodec::serializeEpsilonRtcmInputOperation(rtcmInput),
                parsedRtcmInput),
            "parse EPSILON RTCM operation");
    require(parsedRtcmInput.device_port_index == rtcmInput.device_port_index &&
                parsedRtcmInput.forward_port == rtcmInput.forward_port &&
                parsedRtcmInput.forward_baud == rtcmInput.forward_baud,
            "EPSILON RTCM operation round-trip");

    const QByteArray rtcmBytes = QByteArray::fromHex("D30000123456");
    QByteArray parsedRtcmBytes;
    require(TelemetryCodec::parseRtcmCorrectionData(
                TelemetryCodec::serializeRtcmCorrectionData(rtcmBytes),
                parsedRtcmBytes),
            "parse RTCM correction data");
    require(parsedRtcmBytes == rtcmBytes, "RTCM correction data round-trip");
    require(!TelemetryCodec::parseRtcmCorrectionData(QByteArray(), parsedRtcmBytes),
            "reject empty RTCM correction payload");

    DeviceOperationRequest request;
    request.request_id = 0x5555;
    request.device_id = SkyDeviceId::Epsilon;
    request.operation = DeviceOperation::ConfigureEpsilonRtcmInput;
    request.payload = TelemetryCodec::serializeEpsilonRtcmInputOperation(rtcmInput);
    DeviceOperationRequest parsedRequest;
    require(TelemetryCodec::parseDeviceOperationRequest(
                TelemetryCodec::serializeDeviceOperationRequest(request),
                parsedRequest),
            "parse EPSILON DeviceOperation request");
    require(parsedRequest.device_id == SkyDeviceId::Epsilon &&
                parsedRequest.operation == DeviceOperation::ConfigureEpsilonRtcmInput &&
                parsedRequest.payload == request.payload,
            "EPSILON DeviceOperation request round-trip");
}

void testEpsilonSettingsPayloads()
{
    using namespace VaporView;
    require(static_cast<int>(DeviceOperation::ReadEpsilonDgnss) == 19 &&
            static_cast<int>(DeviceOperation::ApplyEpsilonDgnss) == 20 &&
            static_cast<int>(DeviceOperation::CalibrateEpsilonMagnetic2D) == 21 &&
            static_cast<int>(DeviceOperation::CalibrateEpsilonMagnetic3D) == 22 &&
            static_cast<int>(DeviceOperation::CancelEpsilonMagneticCalibration) == 23,
            "D4G and magnetic operations append without renumbering old commands");
    EpsilonSettingsOperation operation{EpsilonSettingsGroup::Installation, {{"GNSS_L_IMU_ANT1_X", 1.25}}};
    EpsilonSettingsOperation parsed;
    DeviceOperationRequest request;
    request.device_id = SkyDeviceId::Epsilon;
    request.operation = DeviceOperation::ReadEpsilonSettings;
    request.payload = TelemetryCodec::serializeEpsilonSettingsRead(EpsilonSettingsGroup::Fusion);
    const int count = static_cast<int>(epsilonParameterDescriptors(EpsilonSettingsGroup::Fusion).size());
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) >= 3000 * (count + 6) + 30000,
            "settings read budget includes vendor delay, read timeout and stream recovery");
    request.operation = DeviceOperation::ApplyEpsilonSettings;
    request.payload = TelemetryCodec::serializeEpsilonSettingsOperation(operation);
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) >=
            3000 * (2 * static_cast<int>(epsilonParameterDescriptors(operation.group).size()) + 7) + 30000,
            "apply budget covers pre-read, writes, save, readback and recovery");
    request.operation = DeviceOperation::RestartEpsilonDevice;
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) == 45000, "restart has a bounded recovery budget");
    request.operation = DeviceOperation::CalibrateEpsilonAccelerometer;
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) == 45000,
            "maintenance waits for command acknowledgement and stream recovery without a short legacy timeout");
    request.operation = DeviceOperation::ConfigureEpsilonPacketRates;
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) == 15000, "legacy operation timing is unchanged");
    EpsilonMaintenanceAction action = EpsilonMaintenanceAction::Level;
    require(TelemetryCodec::parseEpsilonMaintenanceAction(TelemetryCodec::serializeEpsilonMaintenanceAction(EpsilonMaintenanceAction::Gyroscope), action) &&
            action == EpsilonMaintenanceAction::Gyroscope, "maintenance action round-trip");
    require(!TelemetryCodec::parseEpsilonMaintenanceAction(QByteArray(2, '\0'), action), "maintenance rejects malformed action");
    EpsilonMaintenanceResult maintenance{EpsilonMaintenanceAction::Level, EpsilonMaintenanceStatus::Completed, 100, {}};
    EpsilonMaintenanceResult parsedMaintenance;
    require(TelemetryCodec::parseEpsilonMaintenanceResult(TelemetryCodec::serializeEpsilonMaintenanceResult(maintenance), parsedMaintenance) &&
            parsedMaintenance.succeeded(), "maintenance result round-trip distinguishes completed");
    maintenance.status = EpsilonMaintenanceStatus::SentUnverified;
    maintenance.saved = true;
    maintenance.restart_required = true;
    require(TelemetryCodec::parseEpsilonMaintenanceResult(TelemetryCodec::serializeEpsilonMaintenanceResult(maintenance), parsedMaintenance) &&
            parsedMaintenance.status == EpsilonMaintenanceStatus::SentUnverified && parsedMaintenance.saved &&
            parsedMaintenance.restart_required && !parsedMaintenance.succeeded(),
            "sent-unverified maintenance preserves save and restart flags without completed status");
    QByteArray invalidFlags = TelemetryCodec::serializeEpsilonMaintenanceResult(maintenance);
    invalidFlags[7] = '\2';
    require(!TelemetryCodec::parseEpsilonMaintenanceResult(invalidFlags, parsedMaintenance), "maintenance rejects nonboolean restart flag");
    QByteArray malformedMaintenance = QByteArray::fromHex("0003ff000000");
    require(!TelemetryCodec::parseEpsilonMaintenanceResult(malformedMaintenance, parsedMaintenance), "maintenance rejects invalid status and progress");
    maintenance.action = EpsilonMaintenanceAction::Magnetic3D;
    maintenance.status = EpsilonMaintenanceStatus::Running;
    maintenance.progress_known = true;
    maintenance.progress_percent = 42;
    maintenance.fit_error_known = true;
    maintenance.fit_error = 0.75;
    maintenance.algorithm = "3D";
    require(TelemetryCodec::parseEpsilonMaintenanceResult(TelemetryCodec::serializeEpsilonMaintenanceResult(maintenance), parsedMaintenance) &&
            parsedMaintenance.progress_known && parsedMaintenance.progress_percent == 42 &&
            parsedMaintenance.fit_error_known && parsedMaintenance.fit_error == 0.75 && parsedMaintenance.algorithm == "3D",
            "magnetic progress carries measured fit and known-state flags");
    auto invalidKnownState = maintenance;
    invalidKnownState.fit_error_known = false;
    require(TelemetryCodec::serializeEpsilonMaintenanceResult(invalidKnownState).isEmpty(),
            "unknown fit cannot carry a stale measured fit value");
    invalidKnownState = maintenance;
    invalidKnownState.fit_error = -0.1;
    require(TelemetryCodec::serializeEpsilonMaintenanceResult(invalidKnownState).isEmpty(), "negative fit is invalid");
    request.operation = DeviceOperation::CalibrateEpsilonMagnetic3D;
    require(TelemetryCodec::epsilonDeviceOperationTimeoutMs(request) == 420000, "magnetic timeout covers bounded 300 second workflow and recovery");
    EpsilonDgnssOperation dgnss{{{"NTRIP_SVR_DOMAIN", "synthetic.invalid"}, {"NTRIP_SVR_PORT", "2101"}}};
    EpsilonDgnssOperation parsedDgnss;
    require(TelemetryCodec::parseEpsilonDgnssOperation(TelemetryCodec::serializeEpsilonDgnssOperation(dgnss), parsedDgnss) &&
            parsedDgnss.values == dgnss.values, "DGNSS strings round-trip independently of numeric settings");
    require(!TelemetryCodec::parseEpsilonDgnssOperation(R"({"version":1,"values":{"RTCM_TYPE":"2"}})", parsedDgnss), "ambiguous RTCM source enum remains read-only");
    require(!TelemetryCodec::parseEpsilonDgnssOperation(R"({"version":1,"values":{"NTRIP_SVR_PORT":2101}})", parsedDgnss), "DGNSS requires typed strings");
    require(!TelemetryCodec::parseEpsilonDgnssOperation(QByteArray(16385, ' '), parsedDgnss), "DGNSS rejects oversized payloads");
    EpsilonDgnssSnapshot dgnssSnapshot{dgnss.values, {"NET_INFO_IMEI"}, true, false, true};
    EpsilonDgnssSnapshot parsedDgnssSnapshot;
    require(TelemetryCodec::parseEpsilonDgnssSnapshot(TelemetryCodec::serializeEpsilonDgnssSnapshot(dgnssSnapshot), parsedDgnssSnapshot) &&
            parsedDgnssSnapshot.values == dgnss.values && parsedDgnssSnapshot.saved && parsedDgnssSnapshot.restart_required,
            "partial DGNSS snapshot retains save and restart facts");
    require(TelemetryCodec::parseEpsilonSettingsOperation(TelemetryCodec::serializeEpsilonSettingsOperation(operation), parsed) &&
            parsed.values == operation.values, "EPSILON settings typed round-trip");
    require(!TelemetryCodec::parseEpsilonSettingsOperation(R"({"version":1,"group":2,"values":{"GNSS_L_IMU_ANT1_X":1}})", parsed), "settings rejects invalid group");
    require(!TelemetryCodec::parseEpsilonSettingsOperation(R"({"version":1,"group":0,"values":{"unknown":1}})", parsed), "settings rejects unknown key");
    require(!TelemetryCodec::parseEpsilonSettingsOperation(R"({"version":1,"group":0,"values":{"GNSS_L_IMU_ANT1_X":"1"}})", parsed), "settings rejects string number");
    require(!TelemetryCodec::parseEpsilonSettingsOperation(R"({"version":1,"group":0,"values":{"GNSS_L_IMU_ANT1_X":1e999}})", parsed), "settings rejects nonfinite value");
    EpsilonSettingsGroup group;
    for (const auto expectedGroup : epsilonSettingsGroups())
    {
        require(TelemetryCodec::parseEpsilonSettingsRead(TelemetryCodec::serializeEpsilonSettingsRead(expectedGroup), group) &&
                group == expectedGroup, "all seven EPSILON groups round-trip safely");
        EpsilonSettingsSnapshot expectedSnapshot;
        expectedSnapshot.group = expectedGroup;
        for (const auto& descriptor : epsilonParameterDescriptors(expectedGroup))
            expectedSnapshot.values[descriptor.name] = 0;
        EpsilonSettingsSnapshot parsedSnapshot;
        require(TelemetryCodec::parseEpsilonSettingsSnapshot(TelemetryCodec::serializeEpsilonSettingsSnapshot(expectedSnapshot), parsedSnapshot) &&
                parsedSnapshot.group == expectedGroup && parsedSnapshot.values == expectedSnapshot.values,
                "all seven parameter snapshots round-trip including read-only fields");
    }
    require(!TelemetryCodec::parseEpsilonSettingsRead(R"({"version":1,"group":8})", group), "settings rejects group beyond registered groups");
    require(!TelemetryCodec::parseEpsilonSettingsRead(R"({"version":1,"group":256})", group), "settings rejects group truncation into uint8");
    require(TelemetryCodec::parseEpsilonSettingsOperation(R"({"version":1,"group":6,"values":{"USER_DEFINE_L_IMU_POINT_X":1.5}})", parsed),
            "advanced writable settings operation is decoded");
    require(!TelemetryCodec::parseEpsilonSettingsRead(QByteArray(8193, ' '), group), "settings rejects oversized payload");
    EpsilonSettingsSnapshot snapshot;
    snapshot.group = operation.group;
    snapshot.values = operation.values;
    snapshot.unsupported = {"GNSS_L_IMU_ANT1_Y"};
    snapshot.saved = true;
    snapshot.readback_verified = true;
    snapshot.restart_required = true;
    EpsilonSettingsSnapshot decoded;
    require(TelemetryCodec::parseEpsilonSettingsSnapshot(TelemetryCodec::serializeEpsilonSettingsSnapshot(snapshot), decoded) &&
            decoded.values == snapshot.values && decoded.unsupported == snapshot.unsupported && decoded.saved && decoded.readback_verified,
            "settings snapshot preserves partial support and verification");
    snapshot.unsupported = {"unknown"};
    require(!TelemetryCodec::parseEpsilonSettingsSnapshot(TelemetryCodec::serializeEpsilonSettingsSnapshot(snapshot), decoded), "snapshot rejects unknown unsupported key");
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    testProtocolEnumValues();
    testFrameRoundTrip();
    testCrcError();
    testCommandAndDevicePayload();
    testSkyConfigContext();
    testSkyConfigApplyResultContext();
    testWaveform();
    testAi8TemperatureControllerStatus();
    testSkyConfigDiff();
    testSkyConfigRejectsInvalidJsonTypes();
    testTelemetryStatus();
    testAi8DeviceOperation();
    testEpsilonDeviceOperationPayloads();
    testEpsilonSettingsPayloads();
    std::cout << "telemetry_codec_test passed\n";
    return 0;
}
