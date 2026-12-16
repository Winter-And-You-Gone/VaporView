#include "shared/session/SessionPackageLayout.h"

#include "shared/session/UnifiedRawDat.h"

#include <QDir>

namespace VaporView::Session
{

const SessionPackageLayout& standardSessionPackageLayout()
{
    static const SessionPackageLayout layout{
        QStringLiteral("session.json"),
        QStringLiteral("sensors/sensor_summary.csv"),
        QStringLiteral("sensors/laser_temperature_controller.csv"),
        QStringLiteral("sensors/system_temperature_controller.csv"),
        QStringLiteral("sensors/waveform_features.csv"),
        QStringLiteral("raw/navigation.dat"),
        QStringLiteral("raw/pressure.dat"),
        QStringLiteral("raw/temperature_humidity.dat"),
        QStringLiteral("raw/distance.dat"),
        QStringLiteral("raw/waveform.dat"),
        QStringLiteral("raw/laser_temperature_controller.dat"),
        QStringLiteral("raw/system_temperature_controller.dat"),
        QStringLiteral("raw/waveform_peaks.csv"),
        QStringLiteral("logs/event_log.csv"),
        QStringLiteral("logs/error_log.txt"),
        QStringLiteral("config/device_config.json"),
        QStringLiteral("raw_dat_format.md"),
        QStringLiteral("sensors/navigation_status.csv")
    };
    return layout;
}

QStringList standardSessionDirectories()
{
    return {
        QStringLiteral("sensors"),
        QStringLiteral("raw"),
        QStringLiteral("logs"),
        QStringLiteral("config")
    };
}

QStringList standardSessionFiles()
{
    const SessionPackageLayout& layout = standardSessionPackageLayout();
    return {
        layout.manifestPath,
        layout.rawFormatDocumentPath,
        layout.sensorSummaryCsvPath,
        layout.navigationStatusCsvPath,
        layout.laserTemperatureControllerCsvPath,
        layout.systemTemperatureControllerCsvPath,
        layout.waveformFeaturesCsvPath,
        layout.navigationRawPath,
        layout.pressureRawPath,
        layout.temperatureHumidityRawPath,
        layout.distanceRawPath,
        layout.waveformRawPath,
        layout.laserTemperatureControllerRawPath,
        layout.systemTemperatureControllerRawPath,
        layout.waveformPeaksCsvPath,
        layout.eventLogPath,
        layout.errorLogPath,
        layout.deviceConfigPath
    };
}

QVector<RawFileDefinition> standardRawFileDefinitions()
{
    const SessionPackageLayout& layout = standardSessionPackageLayout();
    return {
        {QStringLiteral("navigation"), layout.navigationRawPath,
         SessionFileKind::NavigationRaw, SessionRawDat::kSourceNavigation},
        {QStringLiteral("pressure"), layout.pressureRawPath,
         SessionFileKind::PressureRaw, SessionRawDat::kSourcePressure},
        {QStringLiteral("temperature_humidity"), layout.temperatureHumidityRawPath,
         SessionFileKind::TemperatureHumidityRaw, SessionRawDat::kSourceTemperatureHumidity},
        {QStringLiteral("distance"), layout.distanceRawPath,
         SessionFileKind::DistanceRaw, SessionRawDat::kSourceDistance},
        {QStringLiteral("waveform"), layout.waveformRawPath,
         SessionFileKind::WaveformRaw, SessionRawDat::kSourceWaveform},
        {QStringLiteral("laser_temperature_controller"), layout.laserTemperatureControllerRawPath,
         SessionFileKind::LaserTemperatureControllerRaw,
         SessionRawDat::kSourceLaserTemperatureController},
        {QStringLiteral("system_temperature_controller"), layout.systemTemperatureControllerRawPath,
         SessionFileKind::SystemTemperatureControllerRaw,
         SessionRawDat::kSourceSystemTemperatureController}
    };
}

const SessionPathAliases& sessionPathAliases(SessionFileKind kind)
{
    const SessionPackageLayout& layout = standardSessionPackageLayout();
    static const QVector<SessionPathAliases> aliases{
        {layout.sensorSummaryCsvPath,
         {QStringLiteral("sensors/devices.csv")},
         {QStringLiteral("sensor_summary_csv"), QStringLiteral("devices_csv")},
         {}},
        {layout.laserTemperatureControllerCsvPath,
         {QStringLiteral("sensors/temperature_controller.csv"),
          QStringLiteral("sensors/rd105_temperature_controller.csv")},
         {QStringLiteral("laser_temperature_controller_csv"),
          QStringLiteral("temperature_controller_csv")},
         {}},
        {layout.systemTemperatureControllerCsvPath,
         {QStringLiteral("sensors/ai8_temperature_controller.csv"),
          QStringLiteral("sensors/ai8288_temperature_controller.csv")},
         {QStringLiteral("system_temperature_controller_csv"),
          QStringLiteral("ai8_temperature_controller_csv"),
          QStringLiteral("ai8288_temperature_controller_csv")},
         {}},
        {layout.waveformFeaturesCsvPath,
         {},
         {QStringLiteral("waveform_features_csv")},
         {}},
        {layout.navigationRawPath,
         {QStringLiteral("raw/epsilon.dat")},
         {QStringLiteral("navigation_raw"), QStringLiteral("epsilon_raw")},
         {QStringLiteral("navigation"), QStringLiteral("epsilon")}},
        {layout.pressureRawPath,
         {QStringLiteral("raw/ptb.dat")},
         {QStringLiteral("pressure_raw"), QStringLiteral("ptb_raw")},
         {QStringLiteral("pressure"), QStringLiteral("ptb")}},
        {layout.temperatureHumidityRawPath,
         {QStringLiteral("raw/hc2a.dat"), QStringLiteral("raw/hmp.dat")},
         {QStringLiteral("temperature_humidity_raw"), QStringLiteral("hc2a_raw"), QStringLiteral("hmp_raw")},
         {QStringLiteral("temperature_humidity"), QStringLiteral("hc2a"), QStringLiteral("hmp")}},
        {layout.distanceRawPath,
         {QStringLiteral("raw/lidar.dat")},
         {QStringLiteral("distance_raw"), QStringLiteral("lidar_raw")},
         {QStringLiteral("distance"), QStringLiteral("lidar")}},
        {layout.waveformRawPath,
         {QStringLiteral("raw/tcp_wave.dat")},
         {QStringLiteral("waveform_raw"), QStringLiteral("tcp_wave_raw")},
         {QStringLiteral("waveform"), QStringLiteral("tcp_wave")}},
        {layout.laserTemperatureControllerRawPath,
         {QStringLiteral("raw/rd105.dat")},
         {QStringLiteral("laser_temperature_controller_raw"),
          QStringLiteral("rd105_raw")},
         {QStringLiteral("laser_temperature_controller"),
          QStringLiteral("rd105")}},
        {layout.systemTemperatureControllerRawPath,
         {QStringLiteral("raw/ai8.dat"),
          QStringLiteral("raw/ai8288.dat")},
         {QStringLiteral("system_temperature_controller_raw"),
          QStringLiteral("ai8_temperature_controller_raw"),
          QStringLiteral("ai8288_raw")},
         {QStringLiteral("system_temperature_controller"),
          QStringLiteral("ai8_temperature_controller"),
          QStringLiteral("ai8288")}},
        {layout.waveformPeaksCsvPath,
         {QStringLiteral("raw/tcp_wave_peaks.csv")},
         {QStringLiteral("waveform_peaks_csv"),
          QStringLiteral("tcp_wave_peaks_csv"),
          QStringLiteral("waveform_peak_index")},
         {}}
    };
    return aliases.at(static_cast<int>(kind));
}

QString sessionPackageFilePath(const QString& sessionDirectory, const QString& relativePath)
{
    return QDir::fromNativeSeparators(QDir(sessionDirectory).filePath(relativePath));
}

QString waveformFeaturesCsvHeader()
{
    return QStringLiteral(
        "host_time_us,epsilon_time_us,original_point_count,search_start_index,search_end_index,"
        "channel_id,peak,mean,rms,peak_index,peak_x,min_value,max_value,quality_flags,"
        "source,component,algorithm_version,cycle_id,segment_id,fpga_tick,waveform_sequence\n");
}

QString laserTemperatureControllerCsvHeader()
{
    return QStringLiteral(
        "host_time_us,valid,internal_temperature_c,error_code,"
        "ch1_target_c,ch1_measured_c,ch1_output_percent,ch1_output_current_a,ch1_enabled,"
        "ch1_mode,ch1_max_output_percent,ch1_kp,ch1_ki,ch1_kd,"
        "ch2_target_c,ch2_measured_c,ch2_output_percent,ch2_output_current_a,ch2_enabled,"
        "ch2_mode,ch2_max_output_percent,ch2_kp,ch2_ki,ch2_kd,"
        "ch1_device_id,ch1_valid,ch1_internal_temperature_c,ch1_error_code,ch1_sample_time_us,"
        "ch2_device_id,ch2_valid,ch2_internal_temperature_c,ch2_error_code,ch2_sample_time_us\n");
}

QString systemTemperatureControllerCsvHeader()
{
    return QStringLiteral(
        "host_time_us,valid,"
        "ch1_measured_c,ch2_measured_c,ch3_measured_c,ch4_measured_c,"
        "ch5_measured_c,ch6_measured_c,ch7_measured_c,ch8_measured_c,"
        "control_states_valid,"
        "ch1_control_state,ch2_control_state,ch3_control_state,ch4_control_state,"
        "ch5_control_state,ch6_control_state,ch7_control_state,ch8_control_state,"
        "alarm_status_valid,"
        "alarm_status_reg1,alarm_status_reg2,alarm_status_reg3,alarm_status_reg4,"
        "main_status_valid,main_status_raw,error_message\n");
}

QString waveformPeaksCsvHeader()
{
    return QStringLiteral("host_time_us,peak_value,peak_index,point_count,search_start_index,search_end_index\n");
}

QString eventLogCsvHeader()
{
    return QStringLiteral("timestamp_utc,timestamp_us,level,message\n");
}

QString rawDatFormatDocumentText()
{
    return QStringLiteral(
        "# VaporView RAW DAT Format\n\n"
        "This session package uses the built-in VaporView unified RAW DAT format.\n\n"
        "- Format version: 2\n"
        "- File magic: VVRAWDAT\n"
        "- File header size: 20 bytes\n"
        "- Record header size: 36 bytes\n"
        "- Timestamp unit: microseconds\n"
        "- Standard sources: navigation=1, pressure=2, temperature_humidity=3, distance=4, waveform=5, laser_temperature_controller=6, system_temperature_controller=7\n"
        "- temperature_humidity type 1 stores complete HC2A RO-ASCII RDD responses including CR; type 3 is a legacy HMP Modbus RTU response.\n"
        "  (the historical source ID values are unchanged)\n\n"
        "- raw/waveform.dat source=5: type=1 retains the direct TCP raw/harmonic payload layout; type=2 stores FPGA H1/H2, type=4 stores original FPGA ADC codes and fragment positions.\n"
        "  Type-2 little-endian prefix (48 bytes): uint16 payload_version=1, header_size=48, channel_id, sample_type;\n"
        "  uint32 cycle_id, sample_rate_hz, original_points, stored_points; uint64 fpga_tick, segment_id;\n"
        "  uint32 quality_flags; uint16 input_format, reserved=0. Then stored_points interleaved H1,H2 pairs.\n"
        "  sample_type=1 int32 preserves FPGA H1/H2; sample_type=2 float64 stores hypot magnitudes for IQ-only input.\n"
        "  Invalid cycles store zero pairs plus quality flags; missing samples are not filled with zeros.\n"
        "  FPGA tick is a uint64 100 MHz local counter, not UTC; the outer host timestamp remains epoch microseconds.\n"
        "  waveform_features.csv records full-cycle H2/mean(H1) statistics, quality, channel, cycle, segment and waveform sequence.\n"
        "  Normalized waveforms are calculated on demand, never stored separately. Configuration/segment snapshots use event_log.csv.\n"
        "- Legacy source=8 raw/fpga_vlp1.dat remains readable, but new sessions do not write USB/VLP1 archives.\n\n"
        "- laser_temperature_controller payloads are complete verified Modbus RTU response frames; record_type is the starting register address.\n"
        "- system_temperature_controller payloads are complete verified Modbus RTU response frames; record_type 1=MeasuredValues, 2=AlarmStatus, 3=MainStatus, 4=ControlStatus.\n\n"
        "Zero-record files still contain a valid file header for their source. "
        "The byte layout, source IDs, record types and flags are defined by "
        "VaporView::SessionRawDat and are shared by ground and sky recordings.\n");
}

}  // namespace VaporView::Session
