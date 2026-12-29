#include "shared/session/Tec103Session.h"
#include "ground/session/GroundRecordingService.h"
#include "ground/session/SessionCalibrationPolicy.h"
#include "FailingRecordingStorage.h"
#include "shared/session/SessionDeviceConfig.h"
#include "shared/session/SessionPackageLayout.h"
#include "shared/session/SessionSensorCsv.h"
#include "shared/session/UnifiedRawDat.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtEndian>

#include <chrono>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
#include <utility>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

QByteArray littleEndianFloat(float value)
{
    quint32 bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    bits = qToLittleEndian(bits);
    return QByteArray(reinterpret_cast<const char *>(&bits), sizeof(bits));
}

class BlockingSensorStorage final : public VaporView::RecordingStorage
{
public:
    qint64 write(QFile& file, const char *data, qint64 size) override
    {
        if (blockNextWrite.exchange(false)) {
            entered.set_value();
            release.wait();
        }
        return RecordingStorage::write(file, data, size);
    }

    std::atomic_bool blockNextWrite{false};
    std::promise<void> entered;
    std::shared_future<void> release;
};

void testLowRateStopAndStatus()
{
    using namespace std::chrono_literals;
    using namespace VaporView::Ground::Session;
    QTemporaryDir directory;
    std::promise<void> releaseWrite;
    std::promise<void> firstRow;
    std::atomic_bool firstSample{true};
    std::atomic_bool firstRowReported{false};
    const auto callerThread = std::this_thread::get_id();
    auto storage = std::make_shared<BlockingSensorStorage>();
    auto entered = storage->entered.get_future();
    storage->release = releaseWrite.get_future().share();
    GroundRecordingService recorder(storage);
    GroundRecordingOptions options;
    options.baseDirectory = directory.path();
    options.exportRateHz = 1;
    recorder.setSensorSnapshotProvider([&] {
        if (firstSample.exchange(false)) storage->blockNextWrite.store(true);
        return GroundSensorSnapshot{};
    });
    recorder.setStatusCallback([&] {
        if (std::this_thread::get_id() != callerThread && recorder.status().sensorRows == 1 &&
            !firstRowReported.exchange(true)) firstRow.set_value();
    });
    require(recorder.start(options), "start 1 Hz recording");
    require(entered.wait_for(2s) == std::future_status::ready, "sensor writer reaches the blocked storage write");
    auto reader = std::async(std::launch::async, [&] { return std::pair{recorder.isSessionOpen(), recorder.status()}; });
    const bool queryCompletedDuringWrite = reader.wait_for(350ms) == std::future_status::ready;
    releaseWrite.set_value();
    const auto [open, live] = reader.get();
    require(queryCompletedDuringWrite, "status and open flag remain available during blocked storage writes");
    require(open && live.sessionOpen && live.active && !live.paused && !live.sessionName.isEmpty() &&
            !live.sessionDirectory.isEmpty() && live.sensorRows == 0, "live snapshot is consistent during the first sensor write");
    require(firstRow.get_future().wait_for(2s) == std::future_status::ready, "status callback observes the first completed row");
    std::this_thread::sleep_for(100ms);

    const auto start = std::chrono::steady_clock::now();
    const auto summary = recorder.stop();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "1 Hz recording stop took " << std::chrono::duration<double, std::milli>(elapsed).count() << " ms\n";
    require(elapsed < 350ms, "stopping a 1 Hz session wakes the idle sensor thread");
    const auto stopped = recorder.status();
    require(summary.hadOpenSession && !summary.writeFailed && !recorder.isSessionOpen() &&
            !stopped.sessionOpen && !stopped.active && !stopped.paused && stopped.sessionName == live.sessionName &&
            stopped.sessionDirectory == summary.sessionDirectory && stopped.sessionDirectory == live.sessionDirectory &&
            stopped.sensorRows == summary.sensorRows && stopped.sensorRows == 1 && stopped.recordingElapsedMs >= live.recordingElapsedMs,
            "stopped snapshot preserves the final session metadata and counters");
    require(recorder.status().recordingElapsedMs == stopped.recordingElapsedMs, "closed session elapsed time stays frozen");
    recorder.setStatusCallback({});
    recorder.setSensorSnapshotProvider({});
}

void testConcurrentStatusTransitions()
{
    using namespace std::chrono_literals;
    using namespace VaporView::Ground::Session;
    QTemporaryDir directory;
    std::promise<void> releaseWrite;
    auto storage = std::make_shared<BlockingSensorStorage>();
    auto entered = storage->entered.get_future();
    storage->release = releaseWrite.get_future().share();
    GroundRecordingService recorder(storage);
    GroundRecordingOptions options;
    options.baseDirectory = directory.path();
    options.exportRateHz = 1;
    std::atomic_bool firstSample{true};
    recorder.setSensorSnapshotProvider([&] {
        if (firstSample.exchange(false)) storage->blockNextWrite.store(true);
        return GroundSensorSnapshot{};
    });

    const auto consistent = [](const GroundRecordingStatus& status) {
        return !(status.active && status.paused) &&
               (!status.sessionOpen || status.writeFailed || status.active != status.paused);
    };
    std::atomic_bool finishReading{false};
    std::atomic_bool sawInconsistent{false};
    std::thread reader([&] {
        while (!finishReading.load()) {
            if (!consistent(recorder.status())) sawInconsistent.store(true);
            std::this_thread::yield();
        }
    });

    require(recorder.start(options), "start session while another thread reads status");
    require(entered.wait_for(2s) == std::future_status::ready, "first sensor write is held during pause");
    auto pauseResult = std::async(std::launch::async, [&] { return recorder.pause(); });
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (recorder.isActive() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const auto draining = recorder.status();
    releaseWrite.set_value();
    require(pauseResult.get(), "pause succeeds after draining the pending write");
    const auto paused = recorder.status();
    require(recorder.start(options), "resume while another thread reads status");
    const auto resumed = recorder.status();
    const auto summary = recorder.stop();
    const auto stopped = recorder.status();
    finishReading.store(true);
    reader.join();

    require(draining.sessionOpen && draining.paused && !draining.active && draining.recordingElapsedMs == paused.recordingElapsedMs,
            "pause freezes elapsed time and publishes a paused snapshot before the blocked write drains");
    require(consistent(paused) && resumed.active && !resumed.paused && resumed.recordingElapsedMs >= paused.recordingElapsedMs &&
            summary.hadOpenSession && !summary.writeFailed && !stopped.sessionOpen && consistent(stopped) && !sawInconsistent.load(),
            "concurrent snapshots remain consistent across start, pause, resume and stop");
}

VaporView::Session::RecordingSelection noneSelected()
{
    auto json = VaporView::Session::RecordingSelection{}.toJson();
    for (const auto& key : json.keys()) json[key] = false;
    return VaporView::Session::RecordingSelection::fromJson(json);
}

QByteArray readFile(const QDir& directory, const QString& name)
{
    QFile file(directory.filePath(name));
    require(file.open(QIODevice::ReadOnly), "open selected recording output");
    return file.readAll().replace("\r\n", "\n");
}

VaporView::FpgaWave::CompletedStream harmonic(quint16 channel, quint32 cycle)
{
    VaporView::FpgaWave::CompletedStream stream;
    stream.source = channel;
    stream.cycleId = cycle;
    stream.rate = 10000;
    stream.complete = true;
    stream.totalPoints = 2;
    stream.dliaPoints.resize(2);
    for (auto& point : stream.dliaPoints) {
        point.hasHarmonics = true;
        point.h1 = 2;
        point.h2 = 6;
    }
    return stream;
}

class RecordingPolicy final : public VaporView::Ground::Session::SessionCalibrationPolicy
{
public:
    int prepared = 0, bound = 0, finished = 0;
    bool prepare(QJsonObject& snapshot, QString*) override { ++prepared; snapshot.insert("fixture", true); return true; }
    bool bindSession(const QString&, QString*) override { ++bound; return true; }
    void finish() override { ++finished; }
    QJsonObject concentration(quint64, quint64 sequence, const VaporView::Session::HarmonicLayout& layout,
                              const VaporView::FpgaWave::NormalizedFeature& feature) override
    {
        return {{"waveform_sequence", QString::number(sequence)}, {"channel", layout.channel}, {"peak", feature.peak}};
    }
};

void testDerivedOnly()
{
    using namespace VaporView::Ground::Session;
    for (bool concentrationOnly : {false, true}) {
        QTemporaryDir root;
        GroundRecordingService recorder;
        auto policy = std::make_shared<RecordingPolicy>();
        recorder.setCalibrationPolicy(policy);
        GroundRecordingOptions options;
        options.baseDirectory = root.path();
        options.fpgaConfiguration = {{"private_setting", 42}};
        options.selection = noneSelected();
        options.selection.features1 = options.selection.tcpPeaks = !concentrationOnly;
        options.selection.concentration = concentrationOnly;
        require(recorder.start(options), "start derived-only recording");
        require(recorder.recordFpgaSnapshot(1, {{"event", "boundary"}}), "hidden snapshot still starts a segment");
        require(recorder.recordFpgaHarmonics(2, harmonic(0x30, 1)) &&
                recorder.recordFpgaHarmonics(3, harmonic(0x31, 1)), "admit selected derived outputs");
        require(recorder.recordTcpWaveFrame(4, "unused", littleEndianFloat(2) + littleEndianFloat(7),
                                            VaporView::TcpFloatEncoding::LittleEndian), "TCP peak without waveform");
        require(recorder.pause() && recorder.start({}), "resume retains original selection");
        require(recorder.recordFpgaHarmonics(5, harmonic(0x31, 99)), "derive after resume");
        const auto summary = recorder.stop();
        const QDir dir(summary.sessionDirectory);
        require(!summary.writeFailed && summary.waveformFrames == 0 && recorder.status().rawWaveformRecords == 0 &&
                readFile(dir, "raw/waveform.dat").size() == VaporView::SessionRawDat::kFileHeaderSize,
                "derived outputs create no DAT records");
        require(policy->prepared == 1 && policy->bound == 1 && policy->finished == 1 &&
                readFile(dir, "calibration_snapshot.json").contains("fixture"), "calibration lifecycle independent of results");
        const auto metadata = QJsonDocument::fromJson(readFile(dir, "session.json")).object();
        const auto processing = metadata["waveform_processing"].toObject();
        const auto config = QJsonDocument::fromJson(readFile(dir, "config/device_config.json")).object();
        require(processing["recording_selection"].toObject() == options.selection.toJson() &&
                !config["waveform_processing"].toObject().contains("recording_selection") &&
                !config.contains("fpga") && !readFile(dir, "logs/event_log.csv").contains("fpga.snapshot"),
                "selection archived without FPGA snapshots");
        require(processing["continuity"].toObject()["dlia1"].toObject()["missing_cycles"] == "0",
                "no false cycle loss across hidden pause/resume boundaries");
        const auto features = readFile(dir, "sensors/waveform_features.csv").trimmed().split('\n');
        const auto peaks = readFile(dir, "raw/waveform_peaks.csv");
        const auto results = readFile(dir, "calibration_concentrations.jsonl");
        const quint64 base = quint64(1) << 63;
        if (concentrationOnly) {
            const auto lines = results.trimmed().split('\n');
            require(features.size() == 1 && peaks.count('\n') == 1 && lines.size() == 3 &&
                    processing["concentration_rows"] == "3", "only concentrations from both channels");
            for (int i = 0; i < 3; ++i) {
                const auto row = QJsonDocument::fromJson(lines[i]).object();
                require(row["waveform_sequence"].toString() == QString::number(base + i) && row["peak"].toDouble() == 3,
                        "concentration-only sequence is decimal and unique across resume");
            }
        } else {
            require(results.isEmpty() && peaks.contains("4,7,1,2,0,0") && processing["tcp_peak_rows"] == "1",
                    "TCP peak only and empty concentration companion");
            require(features.size() == 3 && metadata["counts"].toObject()["waveform_feature_rows"] == "2" &&
                    features[1].split(',').value(5) == "49" && features[1].split(',').value(18) == "2" &&
                    features[2].split(',').value(18) == "4" && features[1].endsWith(QByteArray::number(base)) &&
                    features[2].endsWith(QByteArray::number(base + 1)), "selected channel and segment/sequence accounting");
        }
    }
}

void testWaveformsOnly()
{
    using namespace VaporView;
    using namespace VaporView::Ground::Session;
    QTemporaryDir root;
    GroundRecordingService recorder;
    GroundRecordingOptions options;
    options.baseDirectory = root.path();
    options.selection = noneSelected();
    options.selection.adc1 = options.selection.harmonics0 = options.selection.tcpWave = true;
    require(recorder.start(options), "start waveform-only recording");
    for (int i = 0; i < 2; ++i) {
        FpgaWave::CompletedStream adc;
        adc.source = 0x20 + i;
        adc.message = 0x1000;
        adc.adcBits = 32;
        adc.rate = 10000;
        adc.complete = true;
        adc.totalPoints = 1;
        adc.pointBytes = QByteArray(4, 'a');
        adc.fragmentFirstPoints = {0};
        adc.fragmentPointCounts = {1};
        require(recorder.recordFpgaAdc(10 + i * 2, adc) && recorder.recordFpgaHarmonics(11 + i * 2, harmonic(0x30 + i, 1)),
                "filtered lanes are not failures");
    }
    require(recorder.recordTcpWaveFrame(14, {}, littleEndianFloat(7), TcpFloatEncoding::LittleEndian), "TCP wave only");
    const auto summary = recorder.stop();
    const QDir dir(summary.sessionDirectory);
    QFile file(dir.filePath("raw/waveform.dat"));
    require(file.open(QIODevice::ReadOnly), "open selected DAT");
    const auto scan = SessionRawDat::scan(file);
    require(!summary.writeFailed && summary.waveformFrames == 3 && scan.success() && scan.records.size() == 3 &&
            scan.records[0].header.hostTimestampUs == 11 && scan.records[1].header.hostTimestampUs == 12 &&
            scan.records[2].header.sequence == 2 && scan.records[2].header.hostTimestampUs == 14,
            "only H1/H2 channel 0, ADC channel 1 and TCP have contiguous raw sequences");
    require(readFile(dir, "raw/waveform_peaks.csv").count('\n') == 1 &&
            readFile(dir, "sensors/waveform_features.csv").count('\n') == 1, "no peaks in waveform-only recording");
}

void testSelectedDevicesAndLogs()
{
    using namespace VaporView::Ground::Session;
    QTemporaryDir root;
    GroundRecordingOptions options;
    options.baseDirectory = root.path();
    options.selection = noneSelected();
    options.selection.rawPtb = options.selection.fpgaSnapshots = true;
    GroundRecordingService recorder;
    require(recorder.start(options), "start selected devices");
    require(recorder.recordRawPtbResponse(1, "ptb", 3) && recorder.recordRawHc2aResponse(2, "hidden", 6) &&
            recorder.recordRawSystemTemperatureControllerResponse(3, 0, nullptr, 1) &&
            recorder.recordTemperatureControllerStatus(4, {}) && recorder.recordNavigationStatus({}) &&
            recorder.recordEpsilonObservationEpoch({}), "disabled inputs bypass validation and queues");
    require(recorder.recordFpgaSnapshot(5, {{"event", "selected_snapshot"}}) && recorder.appendEvent("info", "hidden") &&
            recorder.appendLogRecord("info", "hidden", false).skipped && recorder.appendLogRecord("error", "retained", true).errorWritten,
            "errors and snapshots independent of logs");
    const auto summary = recorder.stop();
    const QDir dir(summary.sessionDirectory);
    const auto events = readFile(dir, "logs/event_log.csv");
    require(!summary.writeFailed && summary.sensorRows == 0 && events.contains("selected_snapshot") && !events.contains("hidden") &&
            readFile(dir, "logs/error_log.txt").contains("retained"), "only selected events plus mandatory errors");
    require(readFile(dir, "raw/pressure.dat").contains("ptb") &&
            readFile(dir, "raw/temperature_humidity.dat").size() == VaporView::SessionRawDat::kFileHeaderSize &&
            readFile(dir, "sensors/laser_temperature_controller.csv").count('\n') == 1 &&
            readFile(dir, "sensors/sensor_summary.csv").count('\n') == 1 && !dir.exists("ppk/rover/observations.bin"),
            "no filtered device or observation rows");
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    testDerivedOnly();
    testWaveformsOnly();
    testSelectedDevicesAndLogs();
    testLowRateStopAndStatus();
    testConcurrentStatusTransitions();
    {
        QTemporaryDir directory;
        QTemporaryDir nextDirectory;
        VaporView::Ground::Session::GroundRecordingService recorder;
        VaporView::Ground::Session::GroundRecordingOptions options;
        options.baseDirectory = directory.path();
        VaporView::TemperatureControllerData temperature;
        temperature.valid = true;
        temperature.error_code = 2;
        temperature.channels[0].target_temperature_c = 27.3;
        temperature.channels[0].measured_temperature_c = 53.40894;
        temperature.channels[0].output_percent = 18;
        temperature.channels[0].output_enabled = true;
        temperature.channels[0].max_output_percent = 18;
        temperature.channels[0].kp = 200;
        temperature.channels[0].ki = 100;
        temperature.channels[1].target_temperature_c = 26;
        temperature.channels[1].measured_temperature_c = 22.65118;
        temperature.channels[1].output_percent = 0;
        require(!recorder.recordTemperatureControllerStatus(2'000'000, temperature),
                "inactive recording rejects semantic temperature status");
        require(recorder.start(options), "start semantic temperature recording");
        const QString session = recorder.status().sessionDirectory;
        bool accepted = false;
        std::thread producer([&] {
            accepted = recorder.recordTemperatureControllerStatus(2'000'001, temperature);
        });
        producer.join();
        require(accepted, "worker thread can queue semantic temperature status");
        require(recorder.pause(), "pause drains semantic temperature records");
        require(!recorder.recordTemperatureControllerStatus(2'000'002, temperature),
                "paused recording rejects semantic temperature status");
        require(recorder.start(options), "resume semantic temperature recording");
        temperature.direct = true;
        temperature.endpoints[0] = {true, 21.25, 2};
        temperature.endpoints[1] = {true, 33.75, 17};
        temperature.channels[0].sample_time_us = 100;
        temperature.channels[1].sample_time_us = 200;
        require(recorder.recordTemperatureControllerStatus(2'000'003, temperature),
                "resumed recording accepts semantic temperature status");
        require(!recorder.stop().writeFailed, "semantic temperature recording stops without errors");
        require(!recorder.recordTemperatureControllerStatus(2'000'004, temperature),
                "stopped recording rejects semantic temperature status");

        QFile csv(QDir(session).filePath(QStringLiteral("sensors/laser_temperature_controller.csv")));
        require(csv.open(QIODevice::ReadOnly), "open semantic temperature csv");
        QByteArray contents = csv.readAll();
        contents.replace("\r\n", "\n");
        const auto lines = contents.split('\n');
        require(lines.size() == 4 && lines.last().isEmpty(),
                "only two active semantic temperature rows are recorded");
        require(lines[0] + '\n' == VaporView::Session::laserTemperatureControllerCsvHeader().toUtf8(),
                "ground semantic temperature header exactly matches shared Sky header");
        const auto first = lines[1].split(',');
        const auto second = lines[2].split(',');
        using VaporView::Session::tec103RawRecordType;
        require(tec103RawRecordType(false, 3) == 3 && tec103RawRecordType(true, 3) == 0x3003 &&
                tec103RawRecordType(true, 7) == 0x3007 && tec103RawRecordType(true, 0x1002) == 0x2002,
                "RAW common registers preserve source independently of channel registers");
        require(lines[2].endsWith(",11,true,21.250000,2,100,12,true,33.750000,17,200"),
                "both TEC103 identities, temperatures, errors and sample times are recorded");
        require(first.size() == 34 && second.size() == 34 &&
                    first[0] == "2000001" && second[0] == "2000003" && first[1] == "true" && first[3] == "2",
                "semantic temperature host timestamps, validity and error are preserved");
        require(first[4] == "27.300000" && first[5] == "53.408940" && first[6] == "18.000000" &&
                    first[8] == "true" && first[11] == "200" && first[12] == "100" &&
                    first[14] == "26.000000" && first[15] == "22.651180" &&
                    first[16] == "0.000000" && first[18] == "false",
                "both physical temperature units retain their own target and measured columns");
        require(first[2].isEmpty() && first[7].isEmpty() && first[17].isEmpty() && !contents.contains("nan"),
                "unknown internal temperature and output currents are empty CSV fields");
        csv.close();

        QFile manifest(QDir(session).filePath(QStringLiteral("session.json")));
        require(manifest.open(QIODevice::ReadOnly), "open semantic temperature manifest");
        const auto metadata = QJsonDocument::fromJson(manifest.readAll()).object();
        require(metadata.value("counts").toObject().value("laser_temperature_controller_rows").toString() == "2",
                "manifest counts successfully written semantic temperature rows");
        require(metadata.value("raw_files").toObject().value("laser_temperature_controller").toObject()
                    .value("records").toString() == "0",
                "semantic status does not increment raw temperature record count");
        QFile raw(QDir(session).filePath(QStringLiteral("raw/laser_temperature_controller.dat")));
        require(raw.open(QIODevice::ReadOnly), "open unmodified temperature raw file");
        VaporView::SessionRawDat::RawScanOptions scanOptions;
        scanOptions.expectedSourceId = VaporView::SessionRawDat::kSourceLaserTemperatureController;
        const auto scan = VaporView::SessionRawDat::scan(raw, scanOptions);
        require(scan.success() && scan.records.isEmpty(), "semantic temperature status never fabricates raw DAT records");

        options.baseDirectory = nextDirectory.path();
        require(recorder.start(options), "start fresh temperature count session");
        const QString nextSession = recorder.status().sessionDirectory;
        recorder.stop();
        QFile nextManifest(QDir(nextSession).filePath(QStringLiteral("session.json")));
        require(nextManifest.open(QIODevice::ReadOnly), "open fresh temperature count manifest");
        require(QJsonDocument::fromJson(nextManifest.readAll()).object().value("counts").toObject()
                    .value("laser_temperature_controller_rows").toString() == "0",
                "new session resets semantic temperature row count");
    }
    {
        QTemporaryDir directory;
        auto storage = std::make_shared<FailingRecordingStorage>();
        VaporView::Ground::Session::GroundRecordingService recorder(storage);
        VaporView::Ground::Session::GroundRecordingOptions options;
        options.baseDirectory = directory.path();
        require(recorder.start(options), "start semantic temperature write failure fixture");
        const QString session = recorder.status().sessionDirectory;
        storage->setFailWriteFile(QDir(session).filePath(QStringLiteral("sensors/laser_temperature_controller.csv")));
        storage->failWrites.store(true);
        require(recorder.recordTemperatureControllerStatus(3'000'001, VaporView::TemperatureControllerData{}),
                "queue semantic temperature status before injected short write");
        require(recorder.stop().writeFailed && storage->shortWriteObserved.load(),
                "short semantic temperature CSV write marks session failed");
        QFile manifest(QDir(session).filePath(QStringLiteral("session.json")));
        require(manifest.open(QIODevice::ReadOnly), "open semantic temperature failure manifest");
        const auto metadata = QJsonDocument::fromJson(manifest.readAll()).object();
        require(metadata.value("state").toString() == "incomplete" &&
                    metadata.value("counts").toObject().value("laser_temperature_controller_rows").toString() == "0",
                "failed semantic temperature row is not counted as successfully recorded");
    }
    {
        QTemporaryDir firstDirectory;
        QTemporaryDir secondDirectory;
        auto storage = std::make_shared<FailingRecordingStorage>();
        VaporView::Ground::Session::GroundRecordingService recorder(storage);
        std::atomic_bool warningQueued{false};
        QString deliveredSession;
        recorder.setWarningCallback([&](VaporView::Ground::Session::GroundRecordingWarning warning,
                                        quint64, const QString& session) {
            if (warning != VaporView::Ground::Session::GroundRecordingWarning::DataWriteFailed) return;
            QMetaObject::invokeMethod(&application, [&deliveredSession, session] {
                deliveredSession = session;
            }, Qt::QueuedConnection);
            warningQueued.store(true);
        });
        VaporView::Ground::Session::GroundRecordingOptions options;
        options.baseDirectory = firstDirectory.path();
        require(recorder.start(options), "start first warning session");
        const QString firstSession = recorder.status().sessionDirectory;
        storage->failWrites.store(true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!warningQueued.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        require(warningQueued.load(), "write failure queues a warning from recording worker");
        recorder.stop();
        storage->failWrites.store(false);
        options.baseDirectory = secondDirectory.path();
        require(recorder.start(options), "start second warning session before delivery");
        const QString secondSession = recorder.status().sessionDirectory;
        require(secondSession != firstSession, "second session has distinct identity");
        QCoreApplication::processEvents();
        require(deliveredSession == firstSession, "delayed write warning retains originating session");
        const auto stale = recorder.appendLogRecord(QStringLiteral("error"), QStringLiteral("old-session-warning"),
                                                    true, deliveredSession);
        require(stale.skipped, "old session record is not written to the new session");
        const auto current = recorder.appendLogRecord(QStringLiteral("error"), QStringLiteral("current-session-error"),
                                                      true, secondSession);
        require(!current.skipped && current.eventWritten && current.errorWritten, "matching record writes both sinks");
        const auto background = recorder.appendLogRecord(QStringLiteral("info"), QStringLiteral("unrelated-background"), false);
        require(!background.skipped && background.eventWritten, "unassociated logs retain existing sink behavior");
        recorder.stop();
        QFile eventFile(QDir(secondSession).filePath(QStringLiteral("logs/event_log.csv")));
        require(eventFile.open(QIODevice::ReadOnly), "open second session event log");
        const QByteArray events = eventFile.readAll();
        require(!events.contains("old-session-warning") && events.contains("current-session-error") &&
                events.contains("unrelated-background"), "session event log contains only eligible records");
        QFile errorFile(QDir(secondSession).filePath(QStringLiteral("logs/error_log.txt")));
        require(errorFile.open(QIODevice::ReadOnly), "open second session error log");
        const QByteArray errors = errorFile.readAll();
        require(!errors.contains("old-session-warning") && errors.contains("current-session-error"),
                "session error log excludes prior session record");
    }
    {
        QTemporaryDir faultDirectory;
        auto storage = std::make_shared<FailingRecordingStorage>();
        VaporView::Ground::Session::GroundRecordingService recorder(storage);
        QString warningSession;
        recorder.setWarningCallback([&](VaporView::Ground::Session::GroundRecordingWarning warning,
                                         quint64, const QString& session) {
            if (warning == VaporView::Ground::Session::GroundRecordingWarning::DataWriteFailed)
                warningSession = session;
        });
        VaporView::Ground::Session::GroundRecordingOptions options;
        options.baseDirectory = faultDirectory.path();
        require(recorder.start(options), "start stop-flush warning session");
        const QString session = recorder.status().sessionDirectory;
        require(recorder.pause(), "pause workers before injecting close flush failure");
        storage->failFlush.store(true);
        const auto summary = recorder.stop();
        require(summary.writeFailed && warningSession == session,
                "stop flush warning keeps stopped session identity");
    }
    for (bool failAtFlush : {false, true})
    {
        QTemporaryDir faultDirectory;
        auto storage = std::make_shared<FailingRecordingStorage>();
        VaporView::Ground::Session::GroundRecordingService faultRecorder(storage);
        VaporView::Ground::Session::GroundRecordingOptions faultOptions;
        faultOptions.baseDirectory = faultDirectory.path();
        if (!failAtFlush)
        {
            storage->failWrites.store(true);
            require(!faultRecorder.start(faultOptions) && !faultRecorder.isActive(),
                    "short header write rejects recording startup");
            storage->failWrites.store(false);
        }
        require(faultRecorder.start(faultOptions), "start storage fault fixture");
        const auto faultStatus = faultRecorder.status();
        require(VaporView::Ground::Session::recordingSessionIdForLog(
                    faultStatus, QStringLiteral("session_write_failed")) == faultStatus.sessionDirectory,
                "write failure keeps the active session identity");
        const QString manifestPath = QDir(faultRecorder.status().sessionDirectory).filePath(QStringLiteral("session.json"));
        storage->failWrites.store(!failAtFlush);
        storage->failFlush.store(failAtFlush);
        if (!failAtFlush)
        {
            const QByteArray raw("raw-record");
            require(faultRecorder.recordRawEpsilonFrame(1234, 1, 1, raw.constData(), raw.size()),
                    "accept raw before injected storage failure");
        }
        const auto failedStop = faultRecorder.stop();
        require(failedStop.writeFailed, "stop exposes write or flush failure");
        require(VaporView::Ground::Session::recordingSessionIdForLog(
                    faultRecorder.status(), QStringLiteral("session_recording_stopped"), failedStop.sessionDirectory)
                    == faultStatus.sessionDirectory, "failed stop retains the stopped session identity");
        QFile manifest(manifestPath);
        require(manifest.open(QIODevice::ReadOnly), "open incomplete manifest");
        require(QJsonDocument::fromJson(manifest.readAll()).object().value(QStringLiteral("state")) ==
                    QJsonValue(QStringLiteral("incomplete")), "storage failure cannot produce complete session");
    }
    QTemporaryDir temporaryDirectory;
    require(temporaryDirectory.isValid(), "temporary directory");

    VaporView::Ground::Session::GroundRecordingService recorder;
    recorder.setSensorSnapshotProvider([]() {
        VaporView::Ground::Session::GroundSensorSnapshot snapshot;
        snapshot.hasEpsilon = true;
        snapshot.epsilon.valid = true;
        snapshot.epsilon.timestamp = std::chrono::steady_clock::now();
        snapshot.epsilon.latitude_deg = 30.25;
        snapshot.epsilon.longitude_deg = 120.15;
        snapshot.epsilon.height_m = 42.5;
        snapshot.epsilon.gnss_fix_text = "RTK_FIXED";
        snapshot.hasPtb = true;
        snapshot.ptb.valid = true;
        snapshot.ptb.timestamp = std::chrono::steady_clock::now();
        snapshot.ptb.pressure_hpa = 1012.3;
        return snapshot;
    });

    VaporView::Ground::Session::GroundRecordingOptions options;
    options.baseDirectory = temporaryDirectory.path();
    options.exportRateHz = 50;
    options.deviceConfig.waveformHost = QStringLiteral("192.0.2.5");
    options.deviceConfig.waveformPort = 9000;
    options.deviceConfig.epsilon.port = QStringLiteral("COM7");
    options.deviceConfig.epsilon.baud = QStringLiteral("460800");

    VaporView::Ground::Session::GroundRecordingStartError startError{};
    QString errorMessage;
    require(recorder.start(options, &startError, &errorMessage), "start recording");
    require(startError == VaporView::Ground::Session::GroundRecordingStartError::None,
            "start error state");
    require(recorder.isSessionOpen(), "session open after start");
    const QString activeSessionId = recorder.status().sessionDirectory;
    require(!activeSessionId.isEmpty() && VaporView::Ground::Session::recordingSessionIdForLog(
                recorder.status(), QStringLiteral("session_recording_started")) == activeSessionId,
            "start logs use the actual session identity");
    QFile initialManifest(QDir(recorder.status().sessionDirectory).filePath(QStringLiteral("session.json")));
    require(initialManifest.open(QIODevice::ReadOnly), "read original session origin");
    const QJsonValue originalStartTime = QJsonDocument::fromJson(initialManifest.readAll()).object()
        .value(QStringLiteral("start_time_us"));
    initialManifest.close();
    require(recorder.isActive(), "recorder active after start");

    const QByteArray rawFrame("\x01\x02\x03", 3);
    const QByteArray laserResponse = QByteArray::fromHex("01030411223344");
    const QByteArray systemResponse = QByteArray::fromHex("0103080001000200030004");
    require(recorder.recordRawEpsilonFrame(1'000'000, 0x20, 4,
                                           rawFrame.constData(),
                                           static_cast<size_t>(rawFrame.size())),
            "record raw epsilon frame");
    require(recorder.recordRawLaserTemperatureControllerResponse(
                1'000'050,
                0x0120,
                laserResponse.constData(),
                static_cast<size_t>(laserResponse.size())),
            "record raw laser temperature response");
    for (quint16 recordType = 1; recordType <= 4; ++recordType)
    {
        require(recorder.recordRawSystemTemperatureControllerResponse(
                    1'000'100 + recordType,
                    recordType,
                    systemResponse.constData(),
                    static_cast<size_t>(systemResponse.size())),
                "record raw system temperature response");
    }
    require(recorder.recordTcpWaveFrame(1'000'100,
                                        littleEndianFloat(1.5f),
                                        littleEndianFloat(3.25f),
                                        VaporView::TcpFloatEncoding::LittleEndian),
            "queue raw TCP wave frame");

    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    require(recorder.pause(), "pause recording");
    require(recorder.isSessionOpen(), "session remains open while paused");
    require(recorder.isPaused(), "paused state");
    const auto pausedStatus = recorder.status();
    require(VaporView::Ground::Session::recordingSessionIdForLog(
                pausedStatus, QStringLiteral("session_recording_paused")) == activeSessionId,
            "pause preserves session identity");
    require(pausedStatus.recordingElapsedMs > 0, "paused recording preserves elapsed time");
    require(!recorder.recordRawLaserTemperatureControllerResponse(
                1'000'200,
                0x0121,
                laserResponse.constData(),
                static_cast<size_t>(laserResponse.size())),
            "paused recording rejects raw laser temperature response");
    require(recorder.status().rawLaserTemperatureControllerRecords ==
                pausedStatus.rawLaserTemperatureControllerRecords,
            "paused recording does not increase laser raw count");
    require(recorder.start(options, &startError, &errorMessage), "resume recording");
    require(VaporView::Ground::Session::recordingSessionIdForLog(
                recorder.status(), QStringLiteral("session_recording_resumed")) == activeSessionId,
            "resume preserves session identity");
    require(recorder.recordRawLaserTemperatureControllerResponse(
                1'000'250,
                0x0121,
                laserResponse.constData(),
                static_cast<size_t>(laserResponse.size())),
            "resumed recording accepts raw laser temperature response");
    std::this_thread::sleep_for(std::chrono::milliseconds(35));

    const auto beforeStop = recorder.status();
    require(beforeStop.recordingElapsedMs >= pausedStatus.recordingElapsedMs,
            "resumed recording keeps elapsed time monotonic");
    require(beforeStop.sensorRows >= 2, "sensor rows written");
    require(beforeStop.rawNavigationRecords == 1, "raw epsilon count");
    require(beforeStop.rawWaveformRecords == 1, "raw TCP wave count");
    require(beforeStop.rawLaserTemperatureControllerRecords == 2,
            "raw laser temperature count");
    require(beforeStop.rawSystemTemperatureControllerRecords == 4,
            "raw system temperature count");
    const QString sessionDirectory = beforeStop.sessionDirectory;

    const auto summary = recorder.stop();
    require(summary.hadOpenSession, "stop reports open session");
    require(!recorder.isSessionOpen(), "session closed after stop");
    require(VaporView::Ground::Session::recordingSessionIdForLog(
                recorder.status(), QStringLiteral("session_recording_stopped"), summary.sessionDirectory) == activeSessionId,
            "stop log preserves session identity");
    require(VaporView::Ground::Session::recordingSessionIdForLog(
                recorder.status(), QStringLiteral("session_write_failed")).isEmpty(),
            "later unrelated operation cannot inherit stopped session identity");
    require(summary.sensorRows >= 2, "stop summary rows");

    QFile devicesFile(QDir(sessionDirectory).filePath(QStringLiteral("sensors/sensor_summary.csv")));
    require(devicesFile.open(QIODevice::ReadOnly), "open sensor_summary.csv");
    const QByteArray devicesCsv = devicesFile.readAll();
    require(devicesCsv.contains("record_timestamp_us"), "sensor summary header");
    require(devicesCsv.contains("30.250000000"), "sensor summary sample");
    QByteArray devicesWithoutBom = devicesCsv;
    const QByteArray utf8Bom = QByteArray::fromHex("efbbbf");
    if (devicesWithoutBom.startsWith(utf8Bom))
    {
        devicesWithoutBom.remove(0, utf8Bom.size());
    }
    const qsizetype headerEnd = devicesWithoutBom.indexOf('\n');
    QByteArray actualDevicesHeader = devicesWithoutBom.left(headerEnd);
    if (actualDevicesHeader.endsWith('\r'))
    {
        actualDevicesHeader.chop(1);
    }
    QByteArray expectedDevicesHeader = VaporView::SessionSensorCsv::header().toUtf8();
    expectedDevicesHeader.chop(1);
    require(headerEnd > 0 && actualDevicesHeader == expectedDevicesHeader,
            "ground sensor summary uses shared header exactly");

    QFile metadataFile(QDir(sessionDirectory).filePath(QStringLiteral("session.json")));
    require(metadataFile.open(QIODevice::ReadOnly), "open session metadata");
    const QJsonDocument metadata = QJsonDocument::fromJson(metadataFile.readAll());
    require(metadata.isObject(), "session metadata object");
    const QJsonObject root = metadata.object();
    require(root.value(QStringLiteral("start_time_us")) == originalStartTime,
            "pause resume preserves original absolute session start");
    require(root.value(QStringLiteral("recording_origin")).toString() == QStringLiteral("ground"),
            "metadata recording origin");
    require(!root.contains(QStringLiteral("mode")), "new ground metadata omits legacy mode");
    require(!root.value(QStringLiteral("end_time_utc")).toString().isEmpty(),
            "session end timestamp");
    require(root.value(QStringLiteral("waveform_points_per_frame")).toInt() == 1,
            "ground waveform point count comes from the harmonic payload");
    const QJsonObject counts = root.value(QStringLiteral("counts")).toObject();
    require(counts.value(QStringLiteral("sensor_rows")).toString().toULongLong() >= 2,
            "metadata sensor row count");
    require(root.value(QStringLiteral("raw_files")).toObject()
                 .value(QStringLiteral("navigation")).toObject()
                .value(QStringLiteral("records")).toString() == QStringLiteral("1"),
            "metadata raw epsilon count");
    const QJsonObject paths = root.value(QStringLiteral("paths")).toObject();
    require(paths.value(QStringLiteral("sensor_summary_csv")).toString() == QStringLiteral("sensors/sensor_summary.csv"),
            "metadata sensor summary path");
    require(paths.value(QStringLiteral("laser_temperature_controller_csv")).toString()
                == QStringLiteral("sensors/laser_temperature_controller.csv"),
            "metadata laser temperature controller path");
    require(paths.value(QStringLiteral("system_temperature_controller_csv")).toString()
                == QStringLiteral("sensors/system_temperature_controller.csv"),
            "metadata system temperature controller path");
    require(paths.value(QStringLiteral("waveform_features_csv")).toString()
                == QStringLiteral("sensors/waveform_features.csv"),
            "metadata waveform features path");
    require(QFile::exists(QDir(sessionDirectory).filePath(QStringLiteral("sensors/laser_temperature_controller.csv"))),
            "laser temperature controller csv exists");
    require(QFile::exists(QDir(sessionDirectory).filePath(QStringLiteral("sensors/system_temperature_controller.csv"))),
            "system temperature controller csv exists");
    require(QFile::exists(QDir(sessionDirectory).filePath(QStringLiteral("sensors/waveform_features.csv"))),
            "waveform features csv exists");
    require(QFile::exists(QDir(sessionDirectory).filePath(QStringLiteral("raw/laser_temperature_controller.dat"))),
            "laser temperature controller raw file exists");
    require(QFile::exists(QDir(sessionDirectory).filePath(QStringLiteral("raw/system_temperature_controller.dat"))),
            "system temperature controller raw file exists");

    QFile deviceConfigFile(QDir(sessionDirectory).filePath(QStringLiteral("config/device_config.json")));
    require(deviceConfigFile.open(QIODevice::ReadOnly), "open ground device config");
    const QJsonDocument deviceConfigDocument = QJsonDocument::fromJson(deviceConfigFile.readAll());
    require(deviceConfigDocument.isObject(), "ground device config object");
    const QJsonObject deviceConfig = deviceConfigDocument.object();
    const QJsonObject expectedDeviceConfigSchema =
        VaporView::Session::sessionDeviceConfigToJson(VaporView::Session::SessionDeviceConfig{});
    require(deviceConfig.keys() == expectedDeviceConfigSchema.keys(),
            "ground device config uses shared top-level schema");
    require(deviceConfig.value(QStringLiteral("recording_origin")).toString()
                == QStringLiteral("ground"),
            "ground device config origin");
    require(deviceConfig.value(QStringLiteral("epsilon_schema_version")).isDouble(),
            "ground device config epsilon schema version is numeric");
    const QJsonObject deviceTelemetry = deviceConfig.value(QStringLiteral("telemetry")).toObject();
    require(deviceTelemetry.keys()
                == expectedDeviceConfigSchema.value(QStringLiteral("telemetry")).toObject().keys(),
            "ground device config telemetry schema");
    require(deviceTelemetry.value(QStringLiteral("transport")).toString()
                == QStringLiteral("tcp_wave") &&
                deviceTelemetry.value(QStringLiteral("endpoint")).toString()
                == QStringLiteral("192.0.2.5") &&
                deviceTelemetry.value(QStringLiteral("port")).toString()
                == QStringLiteral("9000") &&
                deviceTelemetry.value(QStringLiteral("baud")).isNull(),
            "ground device config telemetry values");
    const QJsonObject deviceSensors = deviceConfig.value(QStringLiteral("sensors")).toObject();
    require(deviceSensors.keys()
                == expectedDeviceConfigSchema.value(QStringLiteral("sensors")).toObject().keys(),
            "ground device config sensor schema");
    require(deviceSensors.value(QStringLiteral("epsilon")).toObject()
                .value(QStringLiteral("port")).toString() == QStringLiteral("COM7"),
            "ground device config epsilon port");
    require(deviceSensors.value(QStringLiteral("laser_temperature_controller")).toObject()
                .value(QStringLiteral("port")).isNull(),
            "ground device config missing laser temperature port is null");
    require(deviceSensors.value(QStringLiteral("system_temperature_controller")).toObject()
                .value(QStringLiteral("port")).isNull(),
            "ground device config missing system temperature port is null");

    QFile rawFile(QDir(sessionDirectory).filePath(QStringLiteral("raw/navigation.dat")));
    require(rawFile.open(QIODevice::ReadOnly), "open navigation raw file");
    VaporView::SessionRawDat::RawScanOptions scanOptions;
    scanOptions.expectedSourceId = VaporView::SessionRawDat::kSourceNavigation;
    const VaporView::SessionRawDat::RawScanResult rawResult =
        VaporView::SessionRawDat::scan(rawFile, scanOptions);
    require(rawResult.success() && rawResult.records.size() == 1,
            "shared reader scans ground navigation raw DAT");
    require(rawResult.fileHeader.version == VaporView::SessionRawDat::kCurrentFormatVersion,
            "ground writer uses shared current raw version");

    QFile waveformFile(QDir(sessionDirectory).filePath(QStringLiteral("raw/waveform.dat")));
    require(waveformFile.open(QIODevice::ReadOnly), "open waveform raw file");
    VaporView::SessionRawDat::RawScanOptions waveformScanOptions;
    waveformScanOptions.expectedSourceId = VaporView::SessionRawDat::kSourceWaveform;
    const auto waveformRawResult = VaporView::SessionRawDat::scan(waveformFile, waveformScanOptions);
    require(waveformRawResult.success() && waveformRawResult.records.size() == 1,
            "shared reader scans ground waveform raw DAT");
    const auto& waveformRecord = waveformRawResult.records.first();
    require(waveformRecord.header.sourceId == VaporView::SessionRawDat::kSourceWaveform,
            "ground waveform source id");
    require(waveformRecord.header.recordType == VaporView::SessionRawDat::kRecordTypeWaveformPayload,
            "ground waveform record type");
    require((waveformRecord.header.flags & VaporView::SessionRawDat::kWaveformCombinedPayloadFlag) != 0,
            "ground waveform combined flag");
    require(waveformFile.seek(static_cast<qint64>(waveformRecord.payloadOffset)),
            "seek ground waveform payload");
    QByteArray expectedWaveformPayload;
    require(VaporView::SessionRawDat::encodeWaveformPayload(
                littleEndianFloat(1.5f),
                littleEndianFloat(3.25f),
                &expectedWaveformPayload),
            "encode expected ground waveform payload");
    require(waveformFile.read(waveformRecord.header.payloadSize) == expectedWaveformPayload,
            "ground waveform payload remains byte-for-byte equal");

    auto readRawPayload = [](const QString& filename,
                             quint16 sourceId,
                             quint16 expectedRecordType,
                             int expectedRecords) {
        QFile file(filename);
        require(file.open(QIODevice::ReadOnly), "open temperature raw file");
        VaporView::SessionRawDat::RawScanOptions options;
        options.expectedSourceId = sourceId;
        const auto result = VaporView::SessionRawDat::scan(file, options);
        require(result.success() && result.records.size() == expectedRecords,
                "temperature raw record count");
        for (const auto& record : result.records)
        {
            require(record.header.sourceId == sourceId &&
                        record.header.recordType >= expectedRecordType,
                    "temperature raw source and record type");
        }
        require(file.seek(static_cast<qint64>(result.records.first().payloadOffset)),
                "seek temperature raw payload");
        return file.read(result.records.first().header.payloadSize);
    };
    require(readRawPayload(
                QDir(sessionDirectory).filePath(QStringLiteral("raw/laser_temperature_controller.dat")),
                VaporView::SessionRawDat::kSourceLaserTemperatureController,
                0x0120,
                2) == laserResponse,
            "laser temperature raw payload remains byte-for-byte equal");
    require(readRawPayload(
                QDir(sessionDirectory).filePath(QStringLiteral("raw/system_temperature_controller.dat")),
                VaporView::SessionRawDat::kSourceSystemTemperatureController,
                1,
                4) == systemResponse,
            "system temperature raw payload remains byte-for-byte equal");

    require(root.value(QStringLiteral("raw_files")).toObject()
                 .value(QStringLiteral("laser_temperature_controller")).toObject()
                 .value(QStringLiteral("records")).toString() == QStringLiteral("2"),
            "metadata laser temperature raw count");
    require(root.value(QStringLiteral("raw_files")).toObject()
                 .value(QStringLiteral("system_temperature_controller")).toObject()
                 .value(QStringLiteral("records")).toString() == QStringLiteral("4"),
            "metadata system temperature raw count");

    {
        // Hold a worker in its final sample. Closing admission must not make
        // a direct FPGA callback wait for that worker (or for file I/O).
        using namespace std::chrono_literals;
        using namespace VaporView::Ground::Session;
        QTemporaryDir directory;
        GroundRecordingService draining;
        GroundRecordingOptions opts;
        opts.baseDirectory = directory.path();
        std::promise<void> sampling, release;
        auto gate = release.get_future().share();
        draining.setSensorSnapshotProvider([&] {
            sampling.set_value();
            gate.wait();
            return GroundSensorSnapshot{};
        });
        require(draining.start(opts), "start blocked sensor sample");
        require(sampling.get_future().wait_for(2s) == std::future_status::ready, "sensor worker entered");
        require(draining.recordFpgaSnapshot(123, {{"event", "before_stop"}}), "accept snapshot before stop");
        auto stop = std::async(std::launch::async, [&] { return draining.stop(); });
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (draining.isActive() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        auto callback = std::async(std::launch::async, [&] { return draining.recordFpgaSnapshot(124, {}); });
        const auto result = callback.wait_for(1s);
        release.set_value();
        const auto summary = stop.get();
        require(result == std::future_status::ready && !callback.get(), "FPGA callback rejected without waiting for drain");
        QFile events(QDir(summary.sessionDirectory).filePath("logs/event_log.csv"));
        require(!summary.writeFailed && events.open(QIODevice::ReadOnly) && events.readAll().contains("before_stop"),
                "accepted FPGA snapshot drained before close");
    }

    QTemporaryDir concurrentDirectory;
    require(concurrentDirectory.isValid(), "concurrent recording temporary directory");
    VaporView::Ground::Session::GroundRecordingService concurrentRecorder;
    VaporView::Ground::Session::GroundRecordingOptions concurrentOptions = options;
    concurrentOptions.baseDirectory = concurrentDirectory.path();
    require(concurrentRecorder.start(concurrentOptions, &startError, &errorMessage),
            "start concurrent raw recording");

    std::atomic<bool> keepWriting{true};
    std::thread rawWriter([&]() {
        quint64 timestampUs = 2'000'000;
        while (keepWriting.load(std::memory_order_relaxed))
        {
            concurrentRecorder.recordRawEpsilonFrame(
                timestampUs++,
                0x40,
                0,
                rawFrame.constData(),
                static_cast<size_t>(rawFrame.size()));
            std::this_thread::yield();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto concurrentSummary = concurrentRecorder.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    keepWriting.store(false, std::memory_order_relaxed);
    rawWriter.join();
    require(concurrentSummary.hadOpenSession, "concurrent stop reports open session");
    require(!concurrentRecorder.recordRawEpsilonFrame(
                3'000'000,
                0x40,
                0,
                rawFrame.constData(),
                static_cast<size_t>(rawFrame.size())),
            "raw writes are rejected after concurrent stop");

    std::cout << "ground_recording_service_test passed\n";
    return 0;
}
