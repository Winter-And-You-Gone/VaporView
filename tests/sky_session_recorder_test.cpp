#include "SkySessionRecorder.h"
#include "data_collector.h"
#include "LogService.h"
#include "FailingRecordingStorage.h"
#include "geo/CoordinateTransform.h"
#include "shared/session/SessionDeviceConfig.h"
#include "shared/session/SessionPackageLayout.h"
#include "shared/session/SessionSensorCsv.h"
#include "shared/session/UnifiedRawDat.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <iostream>

namespace VaporView {
class SkyRuntimeStorageFailureTestAccess {
public:
    static void setSessionDirectory(SkySessionRecorder& recorder, const QString& value)
    {
        std::lock_guard<std::recursive_mutex> recordingLock(recorder.recording_mutex_);
        std::lock_guard<std::mutex> filesLock(recorder.files_mutex_);
        recorder.session_directory_ = value;
    }
};
}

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

quint64 currentTimestampUs()
{
    return static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
}

VaporView::WaveformFeature waveformFeatureAt(quint64 hostTimeUs)
{
    VaporView::WaveformFeature feature;
    feature.host_time_us = hostTimeUs;
    feature.epsilon_time_us = hostTimeUs;
    feature.original_point_count = 50000;
    feature.search_start_index = 0;
    feature.search_end_index = 50000;
    feature.channel_id = 4;
    feature.peak = 0.125f;
    feature.mean = 0.25f;
    feature.rms = 0.5f;
    feature.peak_index = 1249.0f;
    feature.peak_x = 1249.0f;
    feature.min_value = -0.75f;
    feature.max_value = 1.25f;
    return feature;
}

QStringList waveformFeatureLines(const QString& sessionDirectory)
{
    QFile file(sessionDirectory + QStringLiteral("/sensors/waveform_features.csv"));
    require(file.open(QIODevice::ReadOnly | QIODevice::Text), "open waveform feature boundary csv");
    return QString::fromUtf8(file.readAll()).trimmed().split('\n');
}

void verifySelectiveRecording()
{
    using namespace VaporView;
    QTemporaryDir root;
    SkySessionRecorder recorder;
    Session::RecordingSelection options;
    options.sensors = options.rawPtb = options.rawEpsilon = options.observations = false;
    options.tcpWave = options.logs = options.navigationStatus = false;
    QString error;
    require(recorder.start(root.path(), "", 0, &error, "serial", "", options), "start selective session");
    const auto directory = recorder.sessionDirectory();
    const auto t = recorder.recordingStartTimeUs();
    recorder.recordBasicTelemetry({});
    recorder.recordRawPtbResponse(t, "ignored");
    recorder.recordRawHc2aResponse(t, "saved");
    recorder.recordRawEpsilonFrame(t, 0x50, 1, "ignored");
    recorder.recordEpsilonObservationEpoch("ignored");
    require(recorder.recordNavigationStatus({}) && recorder.appendEvent({}), "skipped writes are successful");
    LogRecord record;
    record.message = "retained error";
    require(recorder.appendError(record), "errors remain enabled");
    recorder.recordRawTcpWaveFrame(t, {}, QByteArray::fromHex("0000803f00000040"), TcpFloatEncoding::LittleEndian);
    recorder.recordWaveformSnapshot(t, 0, {}, {3.0f});
    recorder.recordWaveformFeature(waveformFeatureAt(t));
    recorder.pause();
    require(recorder.start(root.path(), "", 0, &error), "resume retains selection");
    recorder.recordRawPtbResponse(currentTimestampUs(), "still ignored");
    recorder.recordWaveformSnapshot(currentTimestampUs(), 0, {}, {4.0f});
    require(recorder.stop(&error) && !recorder.storageFailed(), "selective session complete");
    require(!recorder.telemetryRecordCount() && !recorder.rawPressureRecordCount() &&
            !recorder.rawNavigationRecordCount() && recorder.rawTemperatureHumidityRecordCount() == 1,
            "sensor summary and individual raw sources are independent");
    require(!recorder.rawWaveformRecordCount() && recorder.waveformFeatureRecordCount() == 1,
            "TCP features without waveforms");
    const auto contents = [&](const QString& relative) {
        QFile file(directory + relative);
        require(file.open(QIODevice::ReadOnly), "read selective session output");
        return file.readAll();
    };
    const auto peaks = contents("/raw/waveform_peaks.csv").trimmed().split('\n');
    require(peaks.size() == 2 && peaks.last().contains(",2,1,2,"), "one native TCP peak, no duplicate preview");
    require(contents("/logs/error_log.txt").contains("retained error"), "error survives log filter");
    const auto manifest = QJsonDocument::fromJson(contents("/session.json")).object();
    require(manifest["waveform_processing"].toObject()["recording_selection"].toObject() == options.toJson() &&
            manifest["counts"].toObject()["event_rows"].toString() == "0", "selection archived without events");
    require(recorder.start(root.path(), "", 0, &error), "start legacy session");
    recorder.recordRawPtbResponse(currentTimestampUs(), "saved");
    recorder.recordWaveformSnapshot(currentTimestampUs(), 0, {}, {1.0f});
    require(recorder.stop(&error) && recorder.rawPressureRecordCount() == 1 && recorder.rawWaveformRecordCount() == 1,
            "new session defaults to all sources");
}

void verifyWaveformFeatureRecordingBoundaries()
{
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temporary waveform feature boundary directory");

    VaporView::SkySessionRecorder recorder;
    QString error;
    require(recorder.start(tempDir.path(), QStringLiteral("COM51"), 921600, &error),
            "start waveform feature boundary recorder");
    const quint64 startTimeUs = recorder.recordingStartTimeUs();

    require(!VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                startTimeUs - 1, startTimeUs, 0),
            "feature before start is outside an open recording window");
    require(VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                startTimeUs, startTimeUs, 0),
            "feature exactly at start is inside an open recording window");
    require(VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                startTimeUs + 1, startTimeUs, 0),
            "feature after start is inside an open recording window");

    recorder.recordWaveformFeature(waveformFeatureAt(startTimeUs - 30000));
    recorder.recordWaveformFeature(waveformFeatureAt(startTimeUs));
    QThread::msleep(15);
    const quint64 liveFeatureTimeUs = currentTimestampUs();
    recorder.recordWaveformFeature(waveformFeatureAt(liveFeatureTimeUs));
    const quint64 preStopFeatureTimeUs = currentTimestampUs();
    recorder.recordWaveformFeature(waveformFeatureAt(preStopFeatureTimeUs));

    require(recorder.stop(&error), "stop waveform feature boundary recorder");
    require(error.isEmpty(), "stop waveform feature boundary recorder error");
    const QString sessionDirectory = recorder.sessionDirectory();

    QFile manifestFile(sessionDirectory + QStringLiteral("/session.json"));
    require(manifestFile.open(QIODevice::ReadOnly), "open waveform feature boundary manifest");
    const QJsonObject manifest = QJsonDocument::fromJson(manifestFile.readAll()).object();
    const quint64 endTimeUs = manifest.value(QStringLiteral("end_time_us")).toString().toULongLong();
    require(VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                endTimeUs - 10000, startTimeUs, endTimeUs),
            "feature before stop is inside a closed recording window");
    require(VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                endTimeUs, startTimeUs, endTimeUs),
            "feature exactly at stop is inside a closed recording window");
    require(!VaporView::SkySessionRecorder::isTimestampInsideRecordingWindow(
                endTimeUs + 1000, startTimeUs, endTimeUs),
            "feature after stop is outside a closed recording window");

    recorder.recordWaveformFeature(waveformFeatureAt(endTimeUs + 1000));
    const QStringList lines = waveformFeatureLines(sessionDirectory);
    require(lines.size() == 4, "only valid waveform features are written");
    for (int index = 1; index < lines.size(); ++index)
    {
        const quint64 timestampUs = lines.at(index).section(',', 0, 0).toULongLong();
        require(timestampUs >= startTimeUs && timestampUs <= endTimeUs,
                "written waveform feature timestamp is inside manifest window");
    }

    VaporView::SkySessionRecorder pauseRecorder;
    require(pauseRecorder.start(tempDir.path(), QStringLiteral("COM52"), 921600, &error),
            "start pause resume waveform feature recorder");
    pauseRecorder.recordWaveformFeature(waveformFeatureAt(pauseRecorder.recordingStartTimeUs()));
    const quint64 originalPauseStart = pauseRecorder.recordingStartTimeUs();
    pauseRecorder.pause();
    pauseRecorder.recordWaveformFeature(waveformFeatureAt(currentTimestampUs()));
    require(pauseRecorder.start(tempDir.path(), QStringLiteral("COM52"), 921600, &error),
            "resume waveform feature recorder");
    require(pauseRecorder.recordingStartTimeUs() == originalPauseStart,
            "resume preserves the original absolute recording origin");
    pauseRecorder.recordWaveformFeature(waveformFeatureAt(currentTimestampUs()));
    require(pauseRecorder.stop(&error), "stop pause resume waveform feature recorder");
    require(waveformFeatureLines(pauseRecorder.sessionDirectory()).size() == 3,
            "pause drops features and resume keeps new features");
}

}

void verifyObservationCloseCanAppendSessionLog()
{
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temporary observation/log close directory");
    VaporView::LogService logs(QStringLiteral("SkyRecorderCloseTest"), nullptr,
                               tempDir.path() + QStringLiteral("/diagnostics"), tempDir.path());
    VaporView::SkySessionRecorder recorder;
    int completionEvents = 0;
    const auto connection = QObject::connect(&logs, &VaporView::LogService::recordPublished,
        QCoreApplication::instance(), [&](const VaporView::LogRecord& record) {
            if (!recorder.isRecording() && !recorder.isPaused()) return;
            require(recorder.appendEvent(record), "synchronous PPK log appends to session");
            if (record.fields.value(QStringLiteral("event")) == QStringLiteral("ppk_rover_observation_completed"))
                ++completionEvents;
        }, Qt::DirectConnection);
    QString error;
    require(recorder.start(tempDir.path(), QStringLiteral("tcp://127.0.0.1:39100"), 0,
                           &error, QStringLiteral("tcp"), QStringLiteral("tcp://127.0.0.1:39100")),
            "start recorder with live logging");
    VaporView::Ppk::RawSatelliteEpoch epoch;
    epoch.unixSeconds = static_cast<quint32>(QDateTime::currentSecsSinceEpoch());
    epoch.hostTimestampUs = currentTimestampUs();
    recorder.recordEpsilonObservationEpoch(VaporView::Ppk::encodeEpoch(epoch));
    require(recorder.stop(&error), "stop recorder after observations with synchronous logging");
    require(completionEvents == 1, "PPK close completion log written before event file closes");
    QObject::disconnect(connection);
    QFile eventFile(recorder.sessionDirectory() + QStringLiteral("/logs/event_log.csv"));
    require(eventFile.open(QIODevice::ReadOnly), "read closed session event log");
    require(eventFile.readAll().contains(QStringLiteral("完成 PPK Rover 原始观测记录。").toUtf8()),
            "completed observation log persisted in session");
}

void verifyLongSessionLogIsolation()
{
    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temporary long session log directory");
    VaporView::LogService logs(QStringLiteral("LongSessionIsolationTest"), nullptr,
                               tempDir.path() + QStringLiteral("/diagnostics"), tempDir.path());
    VaporView::SkySessionRecorder recorder;
    QString error;
    require(recorder.start(tempDir.path(), QStringLiteral("test"), 0, &error),
            "start recorder for synthetic session identity test");
    const QString actualDirectory = recorder.sessionDirectory();
    QString first = QStringLiteral("C:/");
    for (int i = 0; i < 130; ++i) first += QString(240, QChar(0x4e2d)) + QLatin1Char('/');
    const QString second = first + QStringLiteral("second");
    first += QStringLiteral("first");
    require(first.size() < 32767 && first.toUtf8().size() > 64 * 1024,
            "synthetic session identities exceed previous logging limit");
    VaporView::SkyRuntimeStorageFailureTestAccess::setSessionDirectory(recorder, first);
    const auto connection = QObject::connect(&logs, &VaporView::LogService::recordPublished,
        QCoreApplication::instance(), [&](const VaporView::LogRecord& record) {
            if (record.category == QStringLiteral("long.session.isolation"))
                require(recorder.appendEvent(record), "append bounded event to synthetic session sink");
        }, Qt::DirectConnection);
    logs.publish(VaporView::LogLevel::Info, QStringLiteral("SkyCore"),
                 QStringLiteral("long.session.isolation"), QStringLiteral("first-session-event"), {},
                 QStringLiteral("first-id"), first);
    logs.publish(VaporView::LogLevel::Info, QStringLiteral("SkyCore"),
                 QStringLiteral("long.session.isolation"), QStringLiteral("other-session-event"), {},
                 QStringLiteral("other-id"), second);
    QObject::disconnect(connection);
    VaporView::SkyRuntimeStorageFailureTestAccess::setSessionDirectory(recorder, actualDirectory);
    require(recorder.stop(&error), "stop synthetic session fixture");
    QFile events(actualDirectory + QStringLiteral("/logs/event_log.csv"));
    require(events.open(QIODevice::ReadOnly), "read synthetic session event file");
    const QByteArray contents = events.readAll();
    require(contents.contains("first-session-event") && !contents.contains("other-session-event"),
            "long session events are kept separate using the full identity");
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    for (bool failAtFlush : {false, true})
    {
        QTemporaryDir faultDirectory;
        auto storage = std::make_shared<FailingRecordingStorage>();
        VaporView::SkySessionRecorder faultRecorder(storage);
        QString storageError;
        if (!failAtFlush)
        {
            storage->failWrites.store(true);
            require(!faultRecorder.start(faultDirectory.path(), QStringLiteral("test"), 115200, &storageError),
                    "short header write rejects Sky recording startup");
            storage->failWrites.store(false);
            storageError.clear();
        }
        require(faultRecorder.start(faultDirectory.path(), QStringLiteral("test"), 115200, &storageError),
                "start storage fault fixture");
        storage->failWrites.store(!failAtFlush);
        storage->failFlush.store(failAtFlush);
        if (!failAtFlush)
        {
            faultRecorder.recordWaveformFeature(waveformFeatureAt(faultRecorder.recordingStartTimeUs()));
            require(faultRecorder.storageFailed() && faultRecorder.waveformFeatureRecordCount() == 0,
                    "short CSV write latches fault without counting success");
            storage->failWrites.store(false);
        }
        require(!faultRecorder.stop(&storageError) && !storageError.isEmpty(),
                "stop reports previous loss even when storage recovered");
        QFile manifest(QDir(faultRecorder.sessionDirectory()).filePath(QStringLiteral("session.json")));
        require(manifest.open(QIODevice::ReadOnly), "read failed Sky session manifest");
        require(QJsonDocument::fromJson(manifest.readAll()).object().value(QStringLiteral("state")) ==
                    QJsonValue(QStringLiteral("incomplete")), "Sky storage failure cannot produce complete manifest");
    }
    app.setApplicationName(QStringLiteral("sky_session_recorder_test"));
    app.setApplicationVersion(QStringLiteral("test"));

    QTemporaryDir tempDir;
    require(tempDir.isValid(), "temporary recording directory");

    VaporView::SkySessionRecorder recorder;
    QString error;
    require(recorder.start(tempDir.path(), QStringLiteral("COM50"), 921600, &error), "start recorder");
    require(error.isEmpty(), "start recorder error text");
    require(recorder.isRecording(), "recorder state");
    require(!recorder.sessionName().isEmpty(), "session name");

    verifySelectiveRecording();
    verifyWaveformFeatureRecordingBoundaries();
    verifyObservationCloseCanAppendSessionLog();
    verifyLongSessionLogIsolation();

    VaporView::LogRecord eventRecord;
    eventRecord.timestamp_utc = QStringLiteral("2026-07-30T12:00:00.000Z");
    eventRecord.timestamp_us = 123456;
    eventRecord.level = VaporView::LogLevel::Info;
    eventRecord.source = QStringLiteral("SkyCore");
    eventRecord.category = QStringLiteral("test");
    eventRecord.message = QStringLiteral("session event");
    require(recorder.appendEvent(eventRecord), "append session event");

    VaporView::LogRecord errorRecord = eventRecord;
    errorRecord.level = VaporView::LogLevel::Error;
    errorRecord.message = QStringLiteral("session error");
    require(recorder.appendError(errorRecord), "append session error");
    VaporView::EpsilonData epsilon;
    epsilon.valid = true;
    epsilon.device_timestamp_us = 900;
    epsilon.utc_unix_s = 100;
    epsilon.utc_microseconds = 200;
    epsilon.latitude_deg = 31.230412345;
    epsilon.longitude_deg = 121.473712345;
    epsilon.height_m = 1200.1234567;
    epsilon.ecef_x_m = 365504425.008990;
    epsilon.ecef_y_m = 13374370.950326;
    epsilon.ecef_z_m = 58160.200631;
    epsilon.ned_n_m = 1.25;
    epsilon.ned_e_m = -2.5;
    epsilon.ned_d_m = 0.75;
    epsilon.vel_n_mps = 0.5;
    epsilon.vel_e_mps = -0.25;
    epsilon.vel_d_mps = 0.125;
    epsilon.body_vel_x_mps = 0.6;
    epsilon.body_vel_y_mps = -0.35;
    epsilon.body_vel_z_mps = 0.225;
    epsilon.body_acc_x_mps2 = 0.01;
    epsilon.body_acc_y_mps2 = -0.02;
    epsilon.body_acc_z_mps2 = 0.03;
    epsilon.roll_deg = 1.25;
    epsilon.pitch_deg = -2.5;
    epsilon.yaw_deg = 88.75;
    epsilon.quat_w = 0.75;
    epsilon.quat_x = 0.01;
    epsilon.quat_y = -0.02;
    epsilon.quat_z = 0.03;
    epsilon.attitude_source_count = 3;
    epsilon.attitude_delta_max_deg = 0.42;
    epsilon.attitude_delta_ahrs_euler_deg = 0.12;
    epsilon.attitude_delta_ahrs_quat_deg = 0.42;
    epsilon.attitude_delta_euler_quat_deg = 0.31;
    epsilon.ang_vel_x_radps = 0.001;
    epsilon.ang_vel_y_radps = -0.002;
    epsilon.ang_vel_z_radps = 0.003;
    epsilon.imu_acc_x_mps2 = 9.1;
    epsilon.imu_acc_y_mps2 = -0.2;
    epsilon.imu_acc_z_mps2 = 0.3;
    epsilon.imu_gyr_x_radps = 0.004;
    epsilon.imu_gyr_y_radps = -0.005;
    epsilon.imu_gyr_z_radps = 0.006;
    epsilon.mag_x_mg = 280.5;
    epsilon.mag_y_mg = -35.25;
    epsilon.mag_z_mg = 410.125;
    epsilon.gnss_fix_text = "RTK_FIXED";
    epsilon.gnss_satellites = 18;
    epsilon.hdop = 0.75;
    epsilon.vdop = 1.25;
    epsilon.hacc_m = 0.0123;
    epsilon.vacc_m = 0.0456;
    epsilon.lat_std_m = 0.0111;
    epsilon.lon_std_m = 0.0222;
    epsilon.height_std_m = 0.0333;
    epsilon.diff_age_s = 0.5;
    epsilon.heading_valid = true;
    epsilon.filter_status_bits = 96;
    epsilon.gnss_fix_code = 6;
    epsilon.imu_packet_rate_hz = 100.0;
    epsilon.ahrs_packet_rate_hz = 40.0;
    epsilon.insgps_packet_rate_hz = 41.0;
    epsilon.sys_state_packet_rate_hz = 42.0;
    epsilon.raw_gnss_packet_rate_hz = 50.0;
    epsilon.satellite_packet_rate_hz = 59.0;
    epsilon.geodetic_packet_rate_hz = 10.0;
    epsilon.ecef_packet_rate_hz = 11.0;

    VaporView::PtbData ptb;
    ptb.valid = true;
    ptb.pressure_hpa = 900.75;
    VaporView::Hc2aData hc2a;
    hc2a.valid = true;
    hc2a.temperature = 23.5;
    hc2a.humidity = 45.25;
    VaporView::LidarData lidar;
    lidar.valid = true;
    lidar.distance_m = 120.125;
    lidar.legacy_signal_strength = 180;
    recorder.recordDeviceSnapshot(1100, 1000, epsilon, true, ptb, true, hc2a, true, lidar, true);
    VaporView::WaveformFeature feature;
    feature.host_time_us = recorder.recordingStartTimeUs();
    feature.epsilon_time_us = 900;
    feature.original_point_count = 50000;
    feature.search_start_index = 1000;
    feature.search_end_index = 1250;
    feature.channel_id = 4;
    feature.peak = 0.125f;
    feature.mean = 0.25f;
    feature.rms = 0.5f;
    feature.peak_index = 1249.0f;
    feature.peak_x = 1249.0f;
    feature.min_value = -0.75f;
    feature.max_value = 1.25f;
    recorder.recordWaveformFeature(feature);
    recorder.recordWaveformSnapshot(1000,
                                    900,
                                    QVector<float>{10.0f, 11.0f},
                                    QVector<float>{1.0f, 2.0f, 3.0f, 4.0f});
    VaporView::Ai8TemperatureControllerProtocol::LiveData ai8;
    ai8.valid = true;
    ai8.controlStatesValid = true;
    ai8.alarmStatusValid = true;
    ai8.mainStatusValid = true;
    ai8.mainStatusRaw = 0x1234;
    ai8.errorMessage = QStringLiteral("故障 \"AI8\"");
    for (int index = 0; index < VaporView::Ai8TemperatureControllerProtocol::kChannelCount; ++index)
    {
        ai8.measuredC[static_cast<size_t>(index)] = 20.0 + index;
        ai8.controlStates[static_cast<size_t>(index)] =
            index % 2 == 0
                ? VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput
                : VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::Stopped;
    }
    for (int index = 0; index < VaporView::Ai8TemperatureControllerProtocol::kAlarmStatusRegisterCount; ++index)
    {
        ai8.alarmStatusRegisters[static_cast<size_t>(index)] = static_cast<quint16>(index + 1);
    }
    VaporView::TemperatureControllerData dual;
    VaporView::TemperatureControllerCollector collector;
    collector.setRegisterBackend([](uint16_t, uint16_t count, std::vector<uint16_t>& values) {
        values.assign(count, 0);
        return true;
    }, {});
    const auto wallTimeUs = [] {
        return static_cast<quint64>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    };
    const auto startUs = wallTimeUs();
    for (int i : {0, 1}) {
        require(collector.refreshTc1(), "collect a complete TEC103 register snapshot");
        dual.updateTec103(i, collector.getLatestData());
        const auto stamp = dual.channels[i].sample_time_us;
        require(stamp >= startUs && stamp <= wallTimeUs(),
                "each collected TC1 has a wall-clock microsecond timestamp");
    }
    dual.endpoints[0] = {true, 19.5, 1};
    dual.endpoints[1] = {true, 31.5, 8};
    recorder.recordTemperatureControllerStatus(1250, dual);
    recorder.recordAi8TemperatureControllerStatus(1300, ai8);
    const QByteArray laserResponse = QByteArray::fromHex("01030411223344");
    const QByteArray systemResponse = QByteArray::fromHex("0103080001000200030004");
    recorder.recordRawLaserTemperatureControllerResponse(
        1400,
        0x0120,
        laserResponse);
    for (quint16 recordType = 1; recordType <= 4; ++recordType)
    {
        recorder.recordRawSystemTemperatureControllerResponse(
            1500 + recordType,
            recordType,
            systemResponse);
    }

    const QString sessionDir = recorder.sessionDirectory();
    require(QFileInfo::exists(sessionDir), "session directory");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/session.json")), "session metadata");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/sensors/sensor_summary.csv")), "sensor summary csv");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/sensors/laser_temperature_controller.csv")),
            "laser temperature controller csv");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/sensors/system_temperature_controller.csv")),
            "system temperature controller csv");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/sensors/waveform_features.csv")), "waveform features csv");
    require(!QFileInfo::exists(sessionDir + QStringLiteral("/waveform_index.csv")), "no waveform index csv");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/logs/event_log.csv")), "event log");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/logs/error_log.txt")), "error log");
    require(!QFileInfo::exists(sessionDir + QStringLiteral("/waveforms")), "no waveform bin directory");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/raw/navigation.dat")), "navigation raw dat");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/raw/waveform.dat")), "waveform raw dat");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/raw/laser_temperature_controller.dat")),
            "laser temperature controller raw dat");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/raw/system_temperature_controller.dat")),
            "system temperature controller raw dat");
    require(QFileInfo::exists(sessionDir + QStringLiteral("/raw/waveform_peaks.csv")), "waveform peaks csv");

    recorder.stop();
    require(!recorder.isRecording(), "recorder stopped");

    QFile devicesFile(sessionDir + QStringLiteral("/sensors/sensor_summary.csv"));
    require(devicesFile.open(QIODevice::ReadOnly | QIODevice::Text), "open sensor summary csv");
    const QStringList deviceLines = QString::fromUtf8(devicesFile.readAll()).trimmed().split('\n');
    require(deviceLines.size() == 2, "devices csv row count");
    require(deviceLines.at(0) + QLatin1Char('\n') == VaporView::SessionSensorCsv::header(),
            "sky sensor summary uses shared header exactly");
    const QStringList deviceHeaders = deviceLines.at(0).split(',');
    require(deviceHeaders.size() == 76, "devices csv header column count");
    require(deviceHeaders.contains(QStringLiteral("gnss_satellites")), "devices csv has satellites");
    require(deviceHeaders.contains(QStringLiteral("imu_acc_x_mps2")), "devices csv has imu accel");
    require(deviceHeaders.contains(QStringLiteral("attitude_source_count")), "devices csv has attitude source count");
    require(deviceHeaders.contains(QStringLiteral("attitude_delta_max_deg")), "devices csv has attitude max delta");
    require(deviceHeaders.contains(QStringLiteral("epsilon_imu_packet_rate_hz")), "devices csv has epsilon packet rates");
    require(deviceHeaders.contains(QStringLiteral("sdfm300_distance_m")) && !deviceHeaders.contains(QStringLiteral("lidar_signal_strength")), "SDFM300 CSV records distance without fabricated strength");
    const QStringList deviceCells = deviceLines.at(1).split(',');
    require(deviceCells.size() == 76, "devices csv column count");
    require(deviceCells.at(5) == QStringLiteral("31.230412345"), "latitude csv precision");
    require(deviceCells.at(6) == QStringLiteral("121.473712345"), "longitude csv precision");
    require(deviceCells.at(7) == QStringLiteral("1200.123457"), "height csv precision");
    VaporView::Geo::EcefPoint expectedEcef;
    require(VaporView::Geo::deriveEcefFromLlh(epsilon.latitude_deg,
                                              epsilon.longitude_deg,
                                              epsilon.height_m,
                                              expectedEcef),
            "derive recorder ECEF from LLH");
    require(deviceCells.at(8) == QString::number(expectedEcef.xM, 'f', 6), "derived ecef x csv precision");
    require(deviceCells.at(9) == QString::number(expectedEcef.yM, 'f', 6), "derived ecef y csv precision");
    require(deviceCells.at(10) == QString::number(expectedEcef.zM, 'f', 6), "derived ecef z csv precision");
    require(deviceCells.at(11) == QStringLiteral("1.250000"), "ned n csv value");
    require(deviceCells.at(23) == QStringLiteral("1.250000"), "roll csv value");
    require(deviceCells.at(30) == QStringLiteral("3"), "attitude source count csv value");
    require(deviceCells.at(31) == QStringLiteral("0.420000"), "attitude max delta csv value");
    require(deviceCells.at(32) == QStringLiteral("0.120000"), "ahrs/euler delta csv value");
    require(deviceCells.at(33) == QStringLiteral("0.420000"), "ahrs/quat delta csv value");
    require(deviceCells.at(34) == QStringLiteral("0.310000"), "euler/quat delta csv value");
    require(deviceCells.at(38) == QStringLiteral("9.100000"), "imu acc x csv value");
    require(deviceCells.at(47) == QStringLiteral("RTK_FIXED"), "gnss fix text");
    require(deviceCells.at(48) == QStringLiteral("18"), "satellites csv value");
    require(deviceCells.at(51) == QStringLiteral("0.0123"), "hacc csv value");
    require(deviceCells.at(57) == QStringLiteral("true"), "heading valid csv value");
    require(deviceCells.at(61) == QStringLiteral("100.0000"), "epsilon imu packet rate csv value");
    require(deviceCells.at(62) == QStringLiteral("40.0000"), "epsilon ahrs packet rate csv value");
    require(deviceCells.at(63) == QStringLiteral("41.0000"), "epsilon insgps packet rate csv value");
    require(deviceCells.at(64) == QStringLiteral("42.0000"), "epsilon sys state packet rate csv value");
    require(deviceCells.at(65) == QStringLiteral("50.0000"), "epsilon raw gnss packet rate csv value");
    require(deviceCells.at(66) == QStringLiteral("59.0000"), "epsilon satellite packet rate csv value");
    require(deviceCells.at(67) == QStringLiteral("10.0000"), "epsilon geodetic packet rate csv value");
    require(deviceCells.at(68) == QStringLiteral("11.0000"), "epsilon ecef packet rate csv value");
    require(deviceCells.at(71) == QStringLiteral("23.500000"), "temperature csv precision");
    require(deviceCells.at(72) == QStringLiteral("45.250000"), "humidity csv precision");
    require(deviceCells.at(73) == QStringLiteral("900.750000"), "pressure csv precision");
    require(deviceCells.at(74) == QStringLiteral("120.125000"), "lidar csv precision");
    require(deviceCells.at(75) == QStringLiteral("true"), "SDFM300 validity csv value");

    QFile featuresFile(sessionDir + QStringLiteral("/sensors/waveform_features.csv"));
    require(featuresFile.open(QIODevice::ReadOnly | QIODevice::Text), "open waveform features csv");
    const QStringList featureLines = QString::fromUtf8(featuresFile.readAll()).trimmed().split('\n');
    require(featureLines.size() == 2, "waveform features csv row count");
    const QStringList featureCells = featureLines.at(1).split(',');
    require(featureCells.size() == 21, "waveform features retain 14 original columns and append 7 source fields");
    require(featureCells.at(14) == QStringLiteral("tcp") && featureCells.at(15) == QStringLiteral("harmonic"),
            "direct features remain identifiable beside FPGA normalized features");
    require(featureCells.at(6) == QStringLiteral("0.125000"), "feature peak csv precision");
    require(featureCells.at(7) == QStringLiteral("0.250000"), "feature mean csv precision");
    require(featureCells.at(8) == QStringLiteral("0.500000"), "feature rms csv precision");
    require(featureCells.at(11) == QStringLiteral("-0.750000"), "feature min csv precision");
    require(featureCells.at(12) == QStringLiteral("1.250000"), "feature max csv precision");
    require(featureLines.at(1) == QString::number(feature.host_time_us) +
                QStringLiteral(",900,50000,1000,1250,4,0.125000,0.250000,0.500000,1249.000000,1249.000000,-0.750000,1.250000,0,tcp,harmonic,,,,,"),
            "direct feature CSV preserves the full row including trailing empty fields");

    QFile laserFile(sessionDir + QStringLiteral("/sensors/laser_temperature_controller.csv"));
    require(laserFile.open(QIODevice::ReadOnly) &&
            laserFile.readAll().contains(QByteArray(",11,true,19.500000,1,") +
                QByteArray::number(dual.channels[0].sample_time_us) + ",12,true,31.500000,8," +
                QByteArray::number(dual.channels[1].sample_time_us)),
            "Sky records two independent TEC103 identities, internal temperatures and errors");
    QFile ai8File(sessionDir + QStringLiteral("/sensors/system_temperature_controller.csv"));
    require(ai8File.open(QIODevice::ReadOnly | QIODevice::Text), "open system temperature controller csv");
    const QStringList ai8Lines = QString::fromUtf8(ai8File.readAll()).trimmed().split('\n');
    require(ai8Lines.size() == 2, "system temperature controller csv row count");
    require(ai8Lines.at(0) + QLatin1Char('\n') == VaporView::Session::systemTemperatureControllerCsvHeader(),
            "system temperature controller csv header");
    const QStringList ai8Cells = ai8Lines.at(1).split(',');
    require(ai8Cells.size() == 27, "system temperature controller csv column count");
    require(ai8Cells.at(0) == QStringLiteral("1300") &&
                ai8Cells.at(1) == QStringLiteral("true") &&
                ai8Cells.at(10) == QStringLiteral("true") &&
                ai8Cells.at(19) == QStringLiteral("true") &&
                ai8Cells.at(24) == QStringLiteral("true") &&
                ai8Cells.at(25) == QStringLiteral("4660"),
            "system temperature controller status fields");
    require(ai8Cells.at(2) == QStringLiteral("20.000000") &&
                ai8Cells.at(9) == QStringLiteral("27.000000"),
            "system temperature controller measured channels");
    require(ai8Cells.at(11) == QStringLiteral("1") &&
                ai8Cells.at(12) == QStringLiteral("3"),
            "system temperature controller control state codes");
    require(ai8Cells.at(20) == QStringLiteral("1") &&
                ai8Cells.at(23) == QStringLiteral("4"),
            "system temperature controller alarm registers");
    require(ai8Cells.at(26) == QStringLiteral("\"故障 \"\"AI8\"\"\""),
            "system temperature controller CSV preserves UTF-8 and escaping");

    QFile peakIndexFile(sessionDir + QStringLiteral("/raw/waveform_peaks.csv"));
    require(peakIndexFile.open(QIODevice::ReadOnly | QIODevice::Text), "open waveform peaks csv");
    const QStringList peakIndexLines = QString::fromUtf8(peakIndexFile.readAll()).trimmed().split('\n');
    require(peakIndexLines.size() == 2, "tcp wave peak index row count");
    const QStringList peakIndexHeaders = peakIndexLines.at(0).split(',');
    require(peakIndexHeaders.size() == 6, "tcp wave peak index header column count");
    require(peakIndexHeaders.at(0) == QStringLiteral("host_time_us"), "tcp wave peak index timestamp header");
    require(peakIndexHeaders.at(1) == QStringLiteral("peak_value"), "tcp wave peak index value header");
    const QStringList peakIndexCells = peakIndexLines.at(1).split(',');
    require(peakIndexCells.size() == 6, "tcp wave peak index column count");
    require(peakIndexCells.at(0) == QStringLiteral("1000"), "tcp wave peak index timestamp");
    require(peakIndexCells.at(1) == QStringLiteral("4"), "tcp wave peak index peak value");
    require(peakIndexCells.at(2) == QStringLiteral("3"), "tcp wave peak index peak sample");
    require(peakIndexCells.at(3) == QStringLiteral("4"), "tcp wave peak index point count");
    require(peakIndexCells.at(4) == QStringLiteral("0"), "tcp wave peak index search start");
    require(peakIndexCells.at(5) == QStringLiteral("0"), "tcp wave peak index search end");

    QFile metadataFile(sessionDir + QStringLiteral("/session.json"));
    require(metadataFile.open(QIODevice::ReadOnly), "open metadata");
    const QJsonDocument metadata = QJsonDocument::fromJson(metadataFile.readAll());
    require(metadata.isObject(), "metadata object");
    const QJsonObject root = metadata.object();
    require(root.value(QStringLiteral("recording_origin")).toString() == QStringLiteral("sky"),
            "metadata recording origin");
    require(!root.contains(QStringLiteral("mode")), "new sky metadata omits legacy mode");
    require(root.value(QStringLiteral("waveform_export_mode")).toString() == QStringLiteral("per_frame"),
            "per-frame waveform export mode");
    require(root.value(QStringLiteral("waveform_points_per_frame")).toInt() == 4,
            "waveform points per frame");
    const QJsonObject counts = root.value(QStringLiteral("counts")).toObject();
    require(counts.value(QStringLiteral("event_rows")).toString().toULongLong() == 1,
            "event row count");
    require(counts.value(QStringLiteral("error_rows")).toString().toULongLong() == 1,
            "error row count");
    require(counts.value(QStringLiteral("waveform_frames")).toString().toULongLong() == 1,
            "waveform frame count");
    require(counts.value(QStringLiteral("waveform_feature_rows")).toString().toULongLong() == 1,
            "waveform feature row count");
    require(counts.value(QStringLiteral("system_temperature_controller_rows")).toString().toULongLong() == 1,
            "system temperature controller row count");
    const QJsonObject rawFiles = root.value(QStringLiteral("raw_files")).toObject();
    require(rawFiles.value(QStringLiteral("laser_temperature_controller"))
                .toObject().value(QStringLiteral("records")).toString().toULongLong() == 1,
            "laser temperature controller raw record count");
    require(rawFiles.value(QStringLiteral("system_temperature_controller"))
                .toObject().value(QStringLiteral("records")).toString().toULongLong() == 4,
            "system temperature controller raw record count");
    require(root.value(QStringLiteral("waveform_file_count")).toString().toULongLong() == 1,
            "waveform file count");
    require(rawFiles.value(QStringLiteral("waveform")).toObject().value(QStringLiteral("records")).toString().toULongLong() == 1,
            "waveform raw record count");
    const QJsonObject paths = root.value(QStringLiteral("paths")).toObject();
    require(paths.value(QStringLiteral("waveform_peaks_csv")).toString() == QStringLiteral("raw/waveform_peaks.csv"),
            "metadata waveform peaks path");
    require(paths.value(QStringLiteral("system_temperature_controller_csv")).toString() ==
                QStringLiteral("sensors/system_temperature_controller.csv"),
            "metadata system temperature controller path");

    QFile eventFile(sessionDir + QStringLiteral("/logs/event_log.csv"));
    require(eventFile.open(QIODevice::ReadOnly | QIODevice::Text), "open event log");
    const QStringList eventLines = QString::fromUtf8(eventFile.readAll()).trimmed().split('\n');
    require(eventLines.size() == 2, "event log row count");
    require(eventLines.at(0) == QStringLiteral("timestamp_utc,timestamp_us,level,message"),
            "event log header");
    require(eventLines.at(1).contains(QStringLiteral(",123456,Info,session event")),
            "event log content");

    QFile errorFile(sessionDir + QStringLiteral("/logs/error_log.txt"));
    require(errorFile.open(QIODevice::ReadOnly | QIODevice::Text), "open error log");
    require(QString::fromUtf8(errorFile.readAll()).contains(QStringLiteral("session error")),
            "error log content");

    QFile deviceConfigFile(sessionDir + QStringLiteral("/config/device_config.json"));
    require(deviceConfigFile.open(QIODevice::ReadOnly), "open sky device config");
    const QJsonDocument deviceConfigDocument = QJsonDocument::fromJson(deviceConfigFile.readAll());
    require(deviceConfigDocument.isObject(), "sky device config object");
    const QJsonObject deviceConfig = deviceConfigDocument.object();
    const QJsonObject expectedDeviceConfigSchema =
        VaporView::Session::sessionDeviceConfigToJson(VaporView::Session::SessionDeviceConfig{});
    require(deviceConfig.keys() == expectedDeviceConfigSchema.keys(),
            "sky device config uses shared top-level schema");
    require(deviceConfig.value(QStringLiteral("recording_origin")).toString()
                == QStringLiteral("sky"),
            "sky device config origin");
    require(deviceConfig.value(QStringLiteral("epsilon_schema_version")).isDouble(),
            "sky device config epsilon schema version is numeric");
    const QJsonObject deviceTelemetry = deviceConfig.value(QStringLiteral("telemetry")).toObject();
    require(deviceTelemetry.keys()
                == expectedDeviceConfigSchema.value(QStringLiteral("telemetry")).toObject().keys(),
            "sky device config telemetry schema");
    require(deviceTelemetry.value(QStringLiteral("transport")).toString()
                == QStringLiteral("serial") &&
                deviceTelemetry.value(QStringLiteral("endpoint")).toString()
                == QStringLiteral("COM50") &&
                deviceTelemetry.value(QStringLiteral("port")).toString()
                == QStringLiteral("COM50") &&
                deviceTelemetry.value(QStringLiteral("baud")).toString()
                == QStringLiteral("921600"),
            "sky device config telemetry values");
    const QJsonObject deviceSensors = deviceConfig.value(QStringLiteral("sensors")).toObject();
    require(deviceSensors.keys()
                == expectedDeviceConfigSchema.value(QStringLiteral("sensors")).toObject().keys(),
            "sky device config sensor schema");
    for (const QString& sensorKey : deviceSensors.keys())
    {
        const QJsonObject sensor = deviceSensors.value(sensorKey).toObject();
        require(sensor.value(QStringLiteral("port")).isNull() &&
                    sensor.value(QStringLiteral("baud")).isNull() &&
                    sensor.value(QStringLiteral("rate_hz")).isNull(),
                "sky unavailable sensor settings are explicit nulls");
    }
    const QJsonObject waveformConfig = deviceConfig.value(QStringLiteral("waveform")).toObject();
    require(waveformConfig.value(QStringLiteral("host")).isNull() &&
                waveformConfig.value(QStringLiteral("port")).isNull(),
            "sky unavailable waveform endpoint is explicit null");

    QFile rawFile(sessionDir + QStringLiteral("/raw/waveform.dat"));
    require(rawFile.open(QIODevice::ReadOnly), "open waveform raw dat");
    VaporView::SessionRawDat::RawScanOptions scanOptions;
    scanOptions.expectedSourceId = VaporView::SessionRawDat::kSourceWaveform;
    const VaporView::SessionRawDat::RawScanResult rawResult =
        VaporView::SessionRawDat::scan(rawFile, scanOptions);
    require(rawResult.success() && rawResult.records.size() == 1,
            "shared reader scans sky tcp wave raw dat");
    require(rawResult.fileHeader.version == VaporView::SessionRawDat::kCurrentFormatVersion,
            "sky writer uses shared current raw version");
    const VaporView::SessionRawDat::RawRecordIndex& rawRecord = rawResult.records.first();
    require(rawRecord.header.hostTimestampUs == 1000, "tcp wave record timestamp");
    require(rawRecord.header.sourceId == VaporView::SessionRawDat::kSourceWaveform,
            "tcp wave record source id");
    require((rawRecord.header.flags & VaporView::SessionRawDat::kWaveformCombinedPayloadFlag) != 0,
            "tcp wave combined payload flag");
    require(rawFile.seek(static_cast<qint64>(rawRecord.payloadOffset)),
            "seek shared tcp wave payload offset");

    const QByteArray payloadPrefix = rawFile.read(VaporView::SessionRawDat::kWaveformPayloadPrefixSize);
    VaporView::SessionRawDat::WaveformPayloadLayout payloadLayout;
    require(VaporView::SessionRawDat::parseWaveformPayloadLayout(
                payloadPrefix,
                rawRecord.header.payloadSize,
                &payloadLayout),
            "shared tcp wave payload layout parses");
    require(payloadLayout.rawSignalSize == 2 * sizeof(float), "raw signal payload byte count");
    require(payloadLayout.harmonicSize == 4 * sizeof(float), "harmonic payload byte count");
    const QByteArray rawPayload = rawFile.read(2 * static_cast<qint64>(sizeof(float)));
    const QVector<float> decodedRaw = VaporView::decodeTcpFloatPayload(rawPayload, VaporView::TcpFloatEncoding::LittleEndian);
    require(decodedRaw.size() == 2, "decoded raw sample count");
    require(decodedRaw[0] == 10.0f && decodedRaw[1] == 11.0f, "decoded raw samples");
    const QByteArray harmonicPayload = rawFile.read(4 * static_cast<qint64>(sizeof(float)));
    const QVector<float> decoded = VaporView::decodeTcpFloatPayload(harmonicPayload, VaporView::TcpFloatEncoding::LittleEndian);
    require(decoded.size() == 4, "decoded harmonic sample count");
    require(decoded[0] == 1.0f && decoded[1] == 2.0f && decoded[2] == 3.0f && decoded[3] == 4.0f,
            "decoded harmonic samples");

    auto verifyTemperatureRaw = [&](const QString& filename,
                                    quint16 sourceId,
                                    int expectedCount,
                                    quint16 firstRecordType,
                                    const QByteArray& expectedPayload) {
        QFile file(filename);
        require(file.open(QIODevice::ReadOnly), "open temperature raw dat");
        VaporView::SessionRawDat::RawScanOptions options;
        options.expectedSourceId = sourceId;
        const auto result = VaporView::SessionRawDat::scan(file, options);
        require(result.success() && result.records.size() == expectedCount,
                "temperature raw dat record count");
        require(result.records.first().header.recordType == firstRecordType,
                "temperature raw dat record type");
        require(file.seek(static_cast<qint64>(result.records.first().payloadOffset)),
                "seek temperature raw dat payload");
        require(file.read(result.records.first().header.payloadSize) == expectedPayload,
                "temperature raw dat payload is byte-for-byte equal");
    };
    verifyTemperatureRaw(
        sessionDir + QStringLiteral("/raw/laser_temperature_controller.dat"),
        VaporView::SessionRawDat::kSourceLaserTemperatureController,
        1,
        0x0120,
        laserResponse);
    verifyTemperatureRaw(
        sessionDir + QStringLiteral("/raw/system_temperature_controller.dat"),
        VaporView::SessionRawDat::kSourceSystemTemperatureController,
        4,
        VaporView::SessionRawDat::kRecordTypeSystemTemperatureMeasuredValues,
        systemResponse);
    return 0;
}
