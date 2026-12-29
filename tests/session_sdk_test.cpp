#include <vaporview/SessionSdk.h>
#include <vaporview/SessionSdkC.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtEndian>

#include <cstdio>

using namespace VaporView::SessionSdk;

namespace
{
constexpr quint64 timeUs = 1770000000000123;
constexpr quint64 sequence = 9007199254741001;
constexpr quint32 points = 300000;

#define VERIFY(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); return false; \
} } while (false)

template<class T>
void append(QByteArray& bytes, T value)
{
    const auto offset = bytes.size();
    bytes.resize(offset + sizeof(T));
    qToLittleEndian(value, bytes.data() + offset);
}

QByteArray fileHeader(quint16 source)
{
    QByteArray bytes = "VVRAWDAT";
    append<quint32>(bytes, 2);
    append<quint32>(bytes, 20);
    append(bytes, source);
    append<quint16>(bytes, 0);
    return bytes;
}

void addRecord(QByteArray& bytes, quint16 source, quint16 type, quint64 seq, const QByteArray& payload, quint32 flags = 0)
{
    append<quint32>(bytes, 0x44525756);
    append<quint32>(bytes, 36);
    append(bytes, timeUs);
    append<quint32>(bytes, quint32(payload.size()));
    append(bytes, source);
    append(bytes, type);
    append(bytes, flags);
    append(bytes, seq);
    bytes += payload;
}

QByteArray pairedPayload(quint16 channel, quint32 count, bool incomplete)
{
    QByteArray bytes;
    bytes.reserve(48 + count * 8);
    for (quint16 val : {1, 48, int(channel), 1}) append(bytes, val);
    append<quint32>(bytes, 77);
    append<quint32>(bytes, 100000);
    append(bytes, count);
    append<quint32>(bytes, incomplete ? 0 : count);
    append<quint64>(bytes, 100200300400);
    append<quint64>(bytes, 3);
    append<quint32>(bytes, incomplete ? 4 : 0);
    append<quint32>(bytes, 0);
    if (!incomplete) for (quint32 i = 0; i < count; ++i) {
        append<qint32>(bytes, 16777217 + i);
        append<qint32>(bytes, -100 - qint32(i));
    }
    return bytes;
}

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray jsonBytes(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString sha256(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool verifyConcentrations(const QDir& source, const QDir& output)
{
    const QString fileId = "{61c87c86-948c-47ce-9465-5873791248f9}";
    const QString fileSha(64, 'a');
    QJsonObject p{{"wavelength", 1368}, {"channel", 48}, {"model", "linear"}, {"model_version", 1},
        {"parameter_id", "{c697851b-1736-4ddc-bd4c-3479b4983dd7}"}, {"a", 4}, {"b", 1},
        {"r_min", 0}, {"r_max", 1}, {"c_min", 1}, {"c_max", 5},
        {"r_squared", 1}, {"rmse", 0}, {"sample_count", 2}, {"concentration_count", 2}, {"unit", "ppmv"}};
    auto other = p;
    other["wavelength"] = 816;
    other["channel"] = 49;
    other["parameter_id"] = "{33220d3c-ab58-4eeb-b8c1-a46712e0f840}";
    QJsonObject runtime{{"kind", "water_runtime_parameters"}, {"schema_version", 1},
        {"file_id", fileId}, {"file_sha256", fileSha}, {"peak_algorithm", "h2_over_cycle_mean_h1_v2"},
        {"model", "validation_linear_v1"}, {"compensation", "unconfigured"},
        {"hardware_mapping", QJsonObject{{"816", 49}, {"1368", 48}}},
        {"task_id", "{0d2c0ff1-22ca-49b0-90de-e99524f17bc9}"}, {"task_name", "fixture"},
        {"created_utc", "2026-02-02T12:00:00.000Z"},
        {"channels", QJsonObject{{"816", other}, {"1368", p}}}, {"origin", "sky"}};
    runtime["sha256"] = sha256(jsonBytes(runtime));
    const QJsonObject snapshot{{"kind", "vaporview_session_calibration"}, {"schema_version", 1},
        {"file_id", fileId}, {"file_sha256", fileSha}, {"runtime", runtime}};
    // The archived result deliberately differs from the current model prediction (2).
    QJsonObject row{{"session_id", "fixture"}, {"record_id", sha256("fixture|48|9007199254741001")},
        {"wavelength_nm", 1368}, {"fpga_channel", 48}, {"host_time_us", "1770000000000123"},
        {"fpga_tick", "100200300400"}, {"cycle_id", 77}, {"segment_id", "3"},
        {"waveform_sequence", "9007199254741001"}, {"peak", 0.25}, {"initial_concentration", 2.125},
        {"valid", true}, {"status", QStringLiteral("有效初始浓度；未进行温压补偿")}, {"quality_flags", 1},
        {"original_points", int(points)}, {"valid_points", int(points - 1)}, {"peak_index", 7}, {"compensated", false},
        {"compensation_status", QStringLiteral("未进行温压补偿")}, {"environment_status", "unavailable"},
        {"vcal_file_id", fileId}, {"vcal_sha256", fileSha}, {"model_parameters", p}, {"unit", "ppmv"},
        {"model_version", 1}, {"origin", "sky"}};
    row["sha256"] = sha256(jsonBytes(row));
    VERIFY(write(source.filePath("calibration_snapshot.json"), jsonBytes(snapshot)));
    VERIFY(write(source.filePath("calibration_concentrations.jsonl"), jsonBytes(row) + '\n'));

    VERIFY(write(source.filePath("session.json"),
        R"({"session_format_version":1,"session_name":"fixture","recording_origin":"sky","state":"complete","software_version":"test-version"})"));
    Reader reader;
    VERIFY(reader.open(source.absolutePath()));
    VERIFY(reader.metadata()["session_format_version"] == 1);
    VERIFY(reader.metadata()["session_name"] == "fixture");
    VERIFY(reader.metadata()["software_version"] == "test-version");
    const auto visit = reader.visit(Category::Concentrations, {timeUs, timeUs}, [&](const Record& record) {
        return record.sequence == sequence && record.timestampUs == timeUs && record.fields == row &&
            record.fields["initial_concentration"] == 2.125 && record.fields["unit"] == "ppmv" &&
            record.fields["quality_flags"] == 1 && record.fields["compensated"] == false;
    });
    VERIFY(visit && visit.records == 1);
    const auto result = reader.exportTo(Category::Concentrations, {timeUs, timeUs}, output.absolutePath());
    VERIFY(result && result.records == 1);
    QFile file(output.filePath("concentrations.json"));
    VERIFY(file.open(QIODevice::ReadOnly));
    auto exported = QJsonDocument::fromJson(file.readAll()).object();
    const auto digest = exported.take("sha256").toString();
    VERIFY(!digest.isEmpty() && digest == sha256(jsonBytes(exported)));
    VERIFY(exported["snapshot"].toObject() == snapshot && exported["results"].toArray()[0].toObject() == row);
    file.close();
    VERIFY(file.remove());

    const auto index = file.fileName() + ".quick.json";
    VERIFY(QFileInfo::exists(index));
    VERIFY(reader.exportTo(Category::Concentrations, {}, output.absolutePath()).status == Status::InvalidArgument);
    VERIFY(!file.exists() && QFile::remove(index));

    // A timestamp filter keeps the source ordinal; the quick check samples the tail.
    auto later = row;
    later["host_time_us"] = QString::number(timeUs + 1);
    later["waveform_sequence"] = QString::number(sequence + 1);
    later["record_id"] = sha256("fixture|48|9007199254741002");
    later.remove("sha256");
    later["sha256"] = sha256(jsonBytes(later));
    const auto path = source.filePath("calibration_concentrations.jsonl");
    const auto lines = jsonBytes(row) + '\n' + jsonBytes(later) + '\n';
    VERIFY(write(path, lines));
    const auto subset = reader.visit(Category::Concentrations, {timeUs + 1, timeUs + 1}, [&](const Record& r) {
        return r.ordinal == 1 && r.fields == later;
    });
    VERIFY(subset && subset.records == 1);
    const auto cancelled = reader.visit(Category::Concentrations, {}, [](const Record& r) { return r.ordinal == 0; });
    VERIFY(cancelled.status == Status::Cancelled && cancelled.records == 1);
    for (const Range range : {Range{}, Range{0, 0}}) {
        const auto saved = reader.exportTo(Category::Concentrations, range, output.absolutePath());
        const auto expected = range.lastUs ? QJsonArray{row, later} : QJsonArray{};
        VERIFY(saved && saved.records == quint64(expected.size()) && file.open(QIODevice::ReadOnly));
        auto package = QJsonDocument::fromJson(file.readAll()).object();
        const auto hash = package.take("sha256").toString();
        VERIFY(hash == sha256(jsonBytes(package)) && package["results"].toArray() == expected);
        file.close();
        VERIFY(file.remove() && QFile::remove(index));
    }
    later["sha256"] = QString(64, '0');
    VERIFY(write(path, lines + jsonBytes(later) + '\n'));
    VERIFY(reader.exportTo(Category::Concentrations, {timeUs, timeUs}, output.absolutePath()).status == Status::Corrupt);
    VERIFY(!file.exists());
    return true;
}

bool verifyCAbi(const QDir& source, const QDir& output, const QByteArray& sensors, const QByteArray& waves)
{
    VERIFY(vv_session_abi_version() == VV_SESSION_ABI_VERSION && QByteArray(vv_session_version()) == version().toUtf8());
    const QByteArray path = source.absolutePath().toUtf8();
    vv_session *opened = nullptr;
    char *message = nullptr;
    const auto status = vv_session_open(path.constData(), &opened, &message);
    const std::unique_ptr<char, decltype(&vv_session_free_string)> openMessage(message, vv_session_free_string);
    std::unique_ptr<vv_session, decltype(&vv_session_close)> session(opened, vv_session_close);
    VERIFY(status == VV_SESSION_OK && session && openMessage);

    char *json = nullptr;
    VERIFY(vv_session_metadata(session.get(), &json, &message) == VV_SESSION_OK && !message);
    QByteArray metadata(json);
    vv_session_free_string(json);
    VERIFY(!QJsonDocument::fromJson(metadata).object()["manifest_present"].toBool(true));
    VERIFY(vv_session_categories(session.get(), &json, nullptr) == VV_SESSION_OK);
    QByteArray categoriesJson(json);
    vv_session_free_string(json);
    const auto categories = QJsonDocument::fromJson(categoriesJson).array();
    VERIFY(categories.contains("waveforms") && categories.contains("sensors") && !categories.contains("concentrations"));

    struct Visit {
        uint64_t seen = 0;
        bool matched = true;
        bool cancel = false;
    } visit;
    const vv_session_visitor visitor = [](const vv_session_record *record, void *user) -> int32_t {
        auto& state = *static_cast<Visit *>(user);
        const auto fields = QJsonDocument::fromJson(record->fields_json).object();
        state.matched = state.matched && record->timestamp_us == timeUs && record->ordinal == state.seen &&
                        record->has_sequence == 0 && fields["nav_lat_deg"] == (state.seen == 0 ? "23.2" : "23.3");
        ++state.seen;
        return !state.cancel;
    };
    uint64_t count = 0;
    VERIFY(vv_session_visit(session.get(), "sensors", timeUs, timeUs, visitor, &visit, &count, nullptr) == VV_SESSION_OK);
    VERIFY(visit.matched && visit.seen == 2 && count == 2);
    visit = {0, true, true};
    VERIFY(vv_session_visit(session.get(), "sensors", 0, UINT64_MAX, visitor, &visit, &count, nullptr) == VV_SESSION_CANCELLED);
    VERIFY(visit.matched && visit.seen == 1 && count == 0);
    VERIFY(vv_session_visit(session.get(), "concentrations", 0, UINT64_MAX, visitor, &visit, &count, nullptr) == VV_SESSION_MISSING);
    VERIFY(vv_session_visit(session.get(), "sensors", 3, 2, visitor, &visit, &count, nullptr) == VV_SESSION_INVALID_ARGUMENT);
    VERIFY(vv_session_open("\xc0\xaf", &opened, nullptr) == VV_SESSION_INVALID_ARGUMENT && !opened);

    const auto destination = output.absolutePath().toUtf8();
    VERIFY(vv_session_export(session.get(), "sensors", 0, UINT64_MAX, destination.constData(), &count, nullptr) == VV_SESSION_OK);
    QFile exported(output.filePath("sensors.csv"));
    VERIFY(count == 3 && exported.open(QIODevice::ReadOnly) && exported.readAll() == sensors);

    vv_session_waveform *frame = nullptr;
    VERIFY(vv_session_read_waveform(session.get(), 0, &frame, nullptr) == VV_SESSION_OK);
    std::unique_ptr<vv_session_waveform, decltype(&vv_session_free_waveform)> waveform(frame, vv_session_free_waveform);
    session.reset();
    vv_session_waveform_view view{};
    VERIFY(vv_session_waveform_data(waveform.get(), &view) == VV_SESSION_OK);
    VERIFY(view.record.has_sequence == 1 && view.record.sequence == sequence && view.record.timestamp_us == timeUs);
    VERIFY(view.h1_count == points && view.h2_count == points && view.h1[0] == 16777217 && view.h2[points - 1] == -300099);
    VERIFY(!view.raw && view.raw_count == 0 && !view.harmonic && view.harmonic_count == 0);

    // A TCP frame carries independent float32 RAW and harmonic components. Leave an
    // incomplete record at the end to check the success-with-warning contract.
    QByteArray tcp = fileHeader(5);
    QByteArray payload;
    append<quint32>(payload, 4);
    append<quint32>(payload, 4);
    append<quint32>(payload, 0x3fa00000); // 1.25
    append<quint32>(payload, 0xc0200000); // -2.5
    addRecord(tcp, 5, 1, sequence, payload, 257);
    tcp += tcp.mid(20).chopped(1);
    const auto waveformPath = source.filePath("raw/waveform.dat");
    VERIFY(write(waveformPath, tcp));
    VERIFY(vv_session_open(path.constData(), &opened, nullptr) == VV_SESSION_OK);
    session.reset(opened);
    VERIFY(vv_session_read_waveform(session.get(), 0, &frame, &message) == VV_SESSION_OK);
    waveform.reset(frame);
    const QByteArray warning(message);
    vv_session_free_string(message);
    VERIFY(warning.contains("Truncated final raw DAT record payload"));
    VERIFY(vv_session_waveform_data(waveform.get(), &view) == VV_SESSION_OK);
    VERIFY(view.raw_count == 1 && view.harmonic_count == 1 && view.raw[0] == 1.25f && view.harmonic[0] == -2.5f);
    VERIFY(!view.h1 && view.h1_count == 0 && !view.h2 && view.h2_count == 0);
    session.reset();
    VERIFY(write(waveformPath, waves));
    return true;
}

bool verify()
{
    QTemporaryDir temporary;
    VERIFY(temporary.isValid());
    QDir root(temporary.path());
    const auto sourceName = QStringLiteral("source-\u4f1a\u8bdd");
    VERIFY(root.mkpath(sourceName + "/raw") && root.mkpath(sourceName + "/sensors") && root.mkdir("out"));
    const auto cOutputName = QStringLiteral("out-\u5bfc\u51fa");
    VERIFY(root.mkdir(cOutputName));
    QDir source(root.filePath(sourceName));
    QDir output(root.filePath("out"));
    const QByteArray sensors = "record_timestamp_us,nav_lat_deg,hc2a_temperature_c,hc2a_humidity_rh,ptb_pressure_hpa,sdfm300_distance_m\n"
        "1770000000000123,23.2,27.01,30.04,1001.23,1.3\n"
        "1770000000000123,23.3,27.02,,1001.25,1.4\n"
        "1770000000000124,23.4,27.03,30.06,1001.26,1.5\n";
    // Historical alias, no manifest, no concentrations or optional temperature stream.
    VERIFY(write(source.filePath("sensors/devices.csv"), sensors));
    auto expectedSensors = sensors;
    expectedSensors.replace(",sdfm300_distance_m", "").replace(",1.3\n", "\n").replace(",1.4\n", "\n").replace(",1.5\n", "\n");
    QByteArray waves = fileHeader(5);
    addRecord(waves, 5, 2, sequence, pairedPayload(48, points, false));
    addRecord(waves, 5, 2, sequence + 1, pairedPayload(49, 8, true));
    addRecord(waves, 5, 2, sequence + 2, pairedPayload(48, 8, true));
    VERIFY(write(source.filePath("raw/waveform.dat"), waves));
    QByteArray pressure = fileHeader(2);
    addRecord(pressure, 2, 1, 19, "1001.23");
    VERIFY(write(source.filePath("raw/ptb.dat"), pressure));
    const QByteArray features =
        "host_time_us,epsilon_time_us,original_point_count,search_start_index,search_end_index,channel_id,peak,mean,rms,peak_index,peak_x,min_value,max_value,quality_flags,source,component,algorithm_version,cycle_id,segment_id,fpga_tick,waveform_sequence\n"
        "1770000000000123,0,300000,0,0,48,0.25,0.2,0.3,7,7,0.1,0.25,1,fpga,H2/H1,1,77,3,100200300400,9007199254741001\n";
    auto retiredFeature = features.mid(features.indexOf('\n') + 1);
    retiredFeature.replace(",48,", ",49,");
    VERIFY(write(source.filePath("sensors/waveform_features.csv"), features + retiredFeature));
    VERIFY(verifyCAbi(source, QDir(root.filePath(cOutputName)), expectedSensors, waves));

    Reader reader;
    VERIFY(reader.open(source.absolutePath()));
    VERIFY(reader.metadata()["manifest_present"].toBool() == false);
    VERIFY(reader.categories().contains(Category::Waveforms) && !reader.categories().contains(Category::Concentrations));
    VERIFY(reader.visit(Category::Concentrations, {}, [](const Record&) { return true; }).status == Status::Missing);
    const auto sensorsResult = reader.visit(Category::Sensors, {timeUs, timeUs}, [](const Record& r) {
        return r.timestampUs == timeUs && !r.sequence && !r.fields.contains("sdfm300_distance_m") &&
            r.fields["ptb_pressure_hpa"] == (r.ordinal == 0 ? "1001.23" : "1001.25");
    });
    VERIFY(sensorsResult && sensorsResult.records == 2);
    const auto pressureResult = reader.visit(Category::PressureRaw, {}, [](const Record& r) {
        return r.timestampUs == timeUs && r.sequence == 19 && r.fields["source_id"] == 2 &&
            QByteArray::fromBase64(r.fields["payload_base64"].toString().toLatin1()) == "1001.23";
    });
    VERIFY(pressureResult && pressureResult.records == 1);
    const auto waveResult = reader.visit(Category::Waveforms, {timeUs, timeUs}, [](const Record& r) {
        return r.timestampUs == timeUs && r.sequence == sequence + 2 * r.ordinal &&
            r.fields["channel_id"] == 48;
    });
    VERIFY(waveResult && waveResult.records == 2);
    Waveform frame;
    VERIFY(reader.readWaveform(0, frame));
    VERIFY(frame.h1.size() == points && frame.h2.size() == points);
    VERIFY(frame.h1.first() == 16777217 && frame.h2.last() == -300099);
    VERIFY(reader.readWaveform(1, frame));
    VERIFY(frame.h1.isEmpty() && frame.h2.isEmpty() && frame.record.fields["quality_flags"] == 4);
    VERIFY(reader.readWaveform(2, frame).status == Status::InvalidArgument);

    const auto featureResult = reader.visit(Category::CycleFeatures, {timeUs, timeUs}, [](const Record& r) {
        return r.timestampUs == timeUs && r.sequence == sequence && r.fields["peak"] == "0.25" &&
            r.fields["quality_flags"] == "1" && r.fields["component"] == "H2/H1";
    });
    VERIFY(featureResult && featureResult.records == 1);
    VERIFY(reader.exportTo(Category::CycleFeatures, {}, output.absolutePath()));
    QFile featureExport(output.filePath("cycle_features.csv"));
    VERIFY(featureExport.open(QIODevice::ReadOnly) && featureExport.readAll() == features);
    VERIFY(reader.exportTo(Category::Sensors, {timeUs, timeUs}, output.absolutePath()));
    QFile sensorExport(output.filePath("sensors.csv"));
    VERIFY(sensorExport.open(QIODevice::ReadOnly) && sensorExport.readAll() == expectedSensors.left(expectedSensors.lastIndexOf("1770000000000124")));
    VERIFY(reader.exportTo(Category::Sensors, {}, source.absolutePath()).status == Status::InvalidArgument);
    VERIFY(reader.exportTo(Category::Sensors, {}, output.absolutePath()).status == Status::InvalidArgument);
    auto exportWaves = reader.exportTo(Category::Waveforms, {}, output.absolutePath());
    VERIFY(exportWaves && exportWaves.records == 2);
    QFile waveExport(output.filePath("waveforms.jsonl"));
    VERIFY(waveExport.open(QIODevice::ReadOnly));
    auto first = QJsonDocument::fromJson(waveExport.readLine()).object();
    VERIFY(first["sequence"] == "9007199254741001" && first["timestamp_us"] == "1770000000000123");
    auto block = QJsonDocument::fromJson(waveExport.readLine()).object();
    VERIFY(block["component"] == "h1" && block["samples"].toArray()[0] == 16777217);
    VERIFY(!waveExport.readAll().contains("\"channel_id\":49"));
    const auto old = source.filePath("raw/waveform.dat");
    VERIFY(write(old, waves.chopped(1)));
    VERIFY(reader.open(source.absolutePath()));
    const auto recovered = reader.visit(Category::Waveforms, {}, [](const Record&) { return true; });
    VERIFY(recovered && recovered.records == 1 && !recovered.message.isEmpty());
    // A structurally valid record carrying a bad waveform layout reports corruption.
    QByteArray malformed = fileHeader(5);
    addRecord(malformed, 5, 2, sequence, QByteArray(48, '\0'));
    VERIFY(write(old, malformed));
    VERIFY(reader.open(source.absolutePath()));
    VERIFY(reader.readWaveform(0, frame).status == Status::Corrupt);
    return verifyConcentrations(source, output);
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    return verify() ? 0 : 1;
}
