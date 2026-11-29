#include "RecordedConcentrations.h"
#include "ConcentrationPackageReader.h"
#include "shared/session/CalibrationRuntime.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace VaporView::Ground::Calibration
{
namespace
{
struct RowValidator {
    QJsonObject runtime;
    QString session;
    // record_id is derived from the Session, channel and 64-bit sequence.
    QSet<quint64> sequences[2];
    bool validate(const QJsonObject& row, QString& error);
};

bool RowValidator::validate(const QJsonObject& row, QString& error)
{
    using namespace VaporView::Session;
    bool parsed = true;
    const auto decimal = [&](const char* key) {
        bool ok = false;
        const auto text = row[QLatin1String(key)].toString();
        const auto value = text.toULongLong(&ok);
        parsed &= ok && text == QString::number(value);
        return value;
    };
    const auto host = decimal("host_time_us");
    const auto sequence = decimal("waveform_sequence");
    decimal("fpga_tick");
    decimal("segment_id");
    for (const auto* key : {"fpga_channel", "cycle_id", "original_points", "valid_points", "quality_flags", "peak_index"}) {
        const auto field = row[QLatin1String(key)];
        const auto value = field.toInteger(-2);
        if (value < (QLatin1String(key) == "peak_index" ? -1 : 0) || value > UINT32_MAX) parsed = false;
    }
    if (!parsed) {
        error = QStringLiteral("Session 浓度整数字段无效");
        return false;
    }

    const auto recordedSession = row["session_id"].toString();
    if (session.isEmpty()) session = recordedSession;
    const int channel = row["fpga_channel"].toInt();
    const int wavelength = channel == 0x31 ? 816 : 1368;
    const auto companion = runtime["companion"].toObject();
    const auto& source = companion["wavelength_nm"].toInt() == wavelength ? companion : runtime;
    const auto parameters = source["channels"].toObject()[QString::number(wavelength)].toObject();
    const auto valid = row["valid"];
    const auto concentration = row["initial_concentration"];
    const auto peak = row["peak"];
    const auto points = row["original_points"].toInteger();
    const auto validPoints = row["valid_points"].toInteger();
    const auto quality = row["quality_flags"].toInteger();
    const auto peakIndex = row["peak_index"].toInteger();
    if (recordedSession.isEmpty() || recordedSession != session || !host || (channel != 0x30 && channel != 0x31) ||
        row["record_id"] != concentrationRecordId(session, channel, sequence) || sequences[channel == 0x31].contains(sequence)) {
        error = QStringLiteral("Session 浓度记录标识无效或重复");
        return false;
    }
    if (row["wavelength_nm"] != wavelength || row["vcal_file_id"] != source["file_id"] ||
        row["vcal_sha256"] != source["file_sha256"] || row["model_parameters"] != parameters ||
        row["unit"].toString() != parameters["unit"].toString() || row["model_version"] != 1 ||
        row["origin"].toString() != source["origin"].toString() ||
        row["temperature_pressure_factor"] != source["temperature_pressure_factor"]) {
        error = QStringLiteral("Session 浓度记录与定标快照不一致");
        return false;
    }
    const bool usablePeak = peak.isDouble() && validPoints > 0 && peakIndex >= 0 && peakIndex < points &&
                            (quality & ~qint64(InvalidReference)) == 0;
    const bool resultMatchesValidity = valid.toBool()
        ? !parameters.isEmpty() && usablePeak && concentration.isDouble() && concentration.toDouble() >= 0
        : concentration.isNull();
    if (!points || validPoints > points || (quality & ~31) || (!peak.isDouble() && !peak.isNull()) ||
        !valid.isBool() || !resultMatchesValidity || row["status"].toString().isEmpty() ||
        row["compensated"] != false || row["compensation_status"].toString().isEmpty() ||
        row["environment_status"].toString().isEmpty()) {
        error = QStringLiteral("Session 浓度结果或质量字段无效");
        return false;
    }

    // Check the recorded fields against their stored checksum without replaying the model.
    auto payload = row;
    const auto digest = payload.take("sha256").toString().toLatin1();
    if (digest != runtimeCalibrationDigest(payload)) {
        error = QStringLiteral("Session 浓度记录摘要不匹配");
        return false;
    }
    sequences[channel == 0x31].insert(sequence);
    return true;
}

bool validateRows(RecordedConcentrations& result)
{
    result.error = VaporView::Session::validateSessionRuntimeSnapshot(result.snapshot);
    if (!result.error.isEmpty()) return false;
    RowValidator validator{result.snapshot["runtime"].toObject()};
    for (const auto& row : result.rows)
        if (!validator.validate(row.toObject(), result.error)) return false;
    return true;
}
}

ConcentrationScan visitSessionConcentrations(const QString& source, const ConcentrationVisitor& visitor,
    quint64 firstUs, quint64 lastUs)
{
    const QFileInfo input(source);
    const auto directory = input.absoluteDir();
    QFile snapshot(directory.filePath("calibration_snapshot.json"));
    if (!snapshot.open(QIODevice::ReadOnly)) return {ConcentrationStatus::IoError, snapshot.errorString()};
    ConcentrationScan result;
    result.snapshot = QJsonDocument::fromJson(snapshot.readAll()).object();
    if (snapshot.error() != QFileDevice::NoError) return {ConcentrationStatus::IoError, snapshot.errorString()};
    const auto error = VaporView::Session::validateSessionRuntimeSnapshot(result.snapshot);
    if (!error.isEmpty()) return {ConcentrationStatus::Corrupt, error};
    QFile rows(input.fileName() == "calibration_snapshot.json"
        ? directory.filePath("calibration_concentrations.jsonl") : source);
    if (!rows.open(QIODevice::ReadOnly)) return {ConcentrationStatus::IoError, rows.errorString()};
    RowValidator validator{result.snapshot["runtime"].toObject()};
    quint64 ordinal = 0;
    while (!rows.atEnd()) {
        const auto line = rows.readLine(65537);
        if (rows.error() != QFileDevice::NoError) return {ConcentrationStatus::IoError, rows.errorString()};
        if (line.trimmed().isEmpty()) continue;
        const auto doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) return {ConcentrationStatus::Corrupt, QStringLiteral("历史 Session 浓度 JSONL 损坏或尾行未写完")};
        const auto row = doc.object();
        if (!validator.validate(row, result.error)) {
            result.status = ConcentrationStatus::Corrupt;
            return result;
        }
        const auto timestamp = row["host_time_us"].toString().toULongLong();
        const auto index = ordinal++;
        if (timestamp < firstUs || timestamp > lastUs) continue;
        if (!visitor(index, row)) {
            result.status = ConcentrationStatus::Cancelled;
            return result;
        }
        ++result.records;
    }
    if (rows.error() != QFileDevice::NoError) return {ConcentrationStatus::IoError, rows.errorString()};
    return result;
}

namespace {
using ScanRows = std::function<ConcentrationScan(const ConcentrationVisitor&)>;

ConcentrationScan writePackage(const QString& destination, const ScanRows& scan)
{
    QSaveFile file(destination);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) return {ConcentrationStatus::IoError, file.errorString()};
    // Hash the same compact, key-sorted JSON as runtimeCalibrationDigest, without the sha256 field.
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto writeHashed = [&](QByteArrayView bytes) {
        hash.addData(bytes);
        return file.write(bytes.data(), bytes.size()) == bytes.size();
    };
    if (!writeHashed(R"({"kind":"recorded_water_concentrations","results":[)"))
        return {ConcentrationStatus::IoError, file.errorString()};
    bool first = true;
    auto result = scan([&](quint64, const QJsonObject& row) {
        if (!first && !writeHashed(",")) return false;
        first = false;
        return writeHashed(QJsonDocument(row).toJson(QJsonDocument::Compact));
    });
    if (result.status == ConcentrationStatus::Cancelled) return {ConcentrationStatus::IoError, file.errorString()};
    if (result.status != ConcentrationStatus::Ok) return result;
    if (!writeHashed(R"(],"schema_version":1,"snapshot":)") ||
        !writeHashed(QJsonDocument(result.snapshot).toJson(QJsonDocument::Compact)))
        return {ConcentrationStatus::IoError, file.errorString()};
    hash.addData(QByteArrayView("}"));
    const QByteArray suffix = R"(,"sha256":")" + hash.result().toHex() + "\"}";
    if (file.write(suffix) != suffix.size() || !file.commit()) return {ConcentrationStatus::IoError, file.errorString()};
    return result;
}

// The digest is over Qt's compact, sorted JSON with sha256 omitted. Recreate
// that byte stream one member and one validated row at a time.
ConcentrationScan scanPackage(const QString& path, const ConcentrationVisitor& visitor,
    QByteArray& digest, bool& legacySnapshot)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {ConcentrationStatus::IoError, file.errorString()};
    ConcentrationPackageReader reader(file);
    QJsonObject envelope;
    const auto corrupt = QStringLiteral("历史浓度导出包损坏或摘要不匹配");
    if (!reader.readEnvelope(envelope)) return {ConcentrationStatus::Corrupt, corrupt};
    legacySnapshot = envelope["kind"] == "water_initial_concentrations";
    if (envelope["kind"] != "recorded_water_concentrations" || envelope["schema_version"] != 1)
        return {ConcentrationStatus::Corrupt, QStringLiteral("历史浓度导出包类型或版本不支持")};
    digest = envelope.take("sha256").toString().toLatin1();
    ConcentrationScan result;
    result.snapshot = envelope["snapshot"].toObject();
    result.error = VaporView::Session::validateSessionRuntimeSnapshot(result.snapshot);
    if (!result.error.isEmpty()) return {ConcentrationStatus::Corrupt, result.error};
    RowValidator validator{result.snapshot["runtime"].toObject()};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView("{"));
    for (auto it = envelope.constBegin(); it != envelope.constEnd(); ++it) {
        if (it != envelope.constBegin()) hash.addData(QByteArrayView(","));
        hash.addData(QJsonValue(it.key()).toJson(QJsonValue::JsonFormat::Compact));
        hash.addData(QByteArrayView(":"));
        if (it.key() != "results") {
            hash.addData(QJsonValue(it.value()).toJson(QJsonValue::JsonFormat::Compact));
            continue;
        }
        hash.addData(QByteArrayView("["));
        const bool complete = reader.readRows([&](const QJsonObject& row) {
            if (!validator.validate(row, result.error)) return false;
            if (result.records) hash.addData(QByteArrayView(","));
            hash.addData(QJsonDocument(row).toJson(QJsonDocument::Compact));
            if (!visitor(result.records, row)) {
                result.status = ConcentrationStatus::Cancelled;
                return false;
            }
            ++result.records;
            return true;
        });
        if (!complete) {
            if (result.status == ConcentrationStatus::Cancelled) return result;
            return {ConcentrationStatus::Corrupt, result.error.isEmpty() ? corrupt : result.error};
        }
        hash.addData(QByteArrayView("]"));
    }
    hash.addData(QByteArrayView("}"));
    if (hash.result().toHex() != digest) return {ConcentrationStatus::Corrupt, corrupt};
    return result;
}
}

ConcentrationScan exportSessionConcentrations(const QString& source, const QString& destination,
    quint64 firstUs, quint64 lastUs)
{
    return writePackage(destination, [&](const ConcentrationVisitor& visitor) {
        return visitSessionConcentrations(source, visitor, firstUs, lastUs);
    });
}

QJsonArray readUnverifiedConcentrationPreview(const QString& filename, qsizetype limit)
{
    if (limit <= 0) return {};
    const QFileInfo input(filename);
    const bool snapshot = input.fileName() == "calibration_snapshot.json";
    QFile file(snapshot ? input.absoluteDir().filePath("calibration_concentrations.jsonl") : filename);
    if (!file.open(QIODevice::ReadOnly)) return {};
    if (!snapshot && !filename.endsWith(".jsonl", Qt::CaseInsensitive))
        return ConcentrationPackageReader(file).readPreview(limit);

    QJsonArray rows;
    while (rows.size() < limit && !file.atEnd()) {
        const auto line = file.readLine(65537);
        if (file.error() != QFileDevice::NoError) return {};
        if (line.trimmed().isEmpty()) continue;
        const auto row = QJsonDocument::fromJson(line).object();
        if (!row.contains("record_id")) return {};
        rows.append(row);
    }
    return rows;
}

RecordedConcentrations readRecordedConcentrations(const QString& filename, qsizetype previewLimit)
{
    RecordedConcentrations r;
    const auto preview = [&](quint64, const QJsonObject& row) {
        if (previewLimit < 0 || r.rows.size() < previewLimit) r.rows.append(row);
        return true;
    };
    const bool session = filename.endsWith(".jsonl", Qt::CaseInsensitive) || QFileInfo(filename).fileName() == "calibration_snapshot.json";
    const auto scan = session ? visitSessionConcentrations(filename, preview)
                              : scanPackage(filename, preview, r.packageDigest, r.legacySnapshot);
    r.success = scan.status == ConcentrationStatus::Ok;
    r.error = scan.error;
    if (!r.success) { r.rows = {}; return r; }
    r.recordCount = scan.records;
    r.snapshot = scan.snapshot;
    if (previewLimit >= 0) {
        if (session) r.sessionSource = filename;
        else r.packageSource = filename;
    }
    return r;
}
bool attachRecordedConcentrationsToSamples(
    const QString& sessionDir, const std::vector<quint64>& sampleRecordTimestampsUs,
    std::vector<VaporView::Geo::TrajectoryRenderSample>& samples, QString& waterUnit,
    QString& warning, quint64 maxDeltaUs, std::uint32_t calibrationEpoch, QString *inSituUnit)
{
    const QString path = QDir(sessionDir).filePath(QStringLiteral("calibration_concentrations.jsonl"));
    if (!QFileInfo::exists(path)) return false;

    struct Reading { quint64 hostTimeUs; double concentration; };
    std::vector<Reading> column, inSitu;
    const auto recorded = visitSessionConcentrations(path, [&](quint64, const QJsonObject& row) {
        const auto concentration = row["initial_concentration"];
        const quint64 hostTimeUs = row["host_time_us"].toString().toULongLong();
        const int wavelength = row["wavelength_nm"].toInt();
        if (!hostTimeUs ||
            (wavelength != 816 && wavelength != 1368)) return true;
        auto& channel = wavelength == 816 ? column : inSitu;
        channel.push_back({hostTimeUs, concentration.toDouble(qQNaN())});
        return true;
    });
    if (recorded.status != ConcentrationStatus::Ok) {
        if (!warning.isEmpty()) warning += QLatin1Char(' ');
        warning += QStringLiteral("无法加载已记录的水汽浓度：%1").arg(recorded.error);
        return false;
    }

    if (column.empty() && inSitu.empty()) return false;
    for (auto* channel : {&column, &inSitu}) {
        std::stable_sort(channel->begin(), channel->end(), [](const Reading& a, const Reading& b) {
            return a.hostTimeUs < b.hostTimeUs;
        });
    }
    const auto attach = [maxDeltaUs](const std::vector<Reading>& channel, quint64 time, double& target) {
        auto nearest = std::lower_bound(channel.begin(), channel.end(), time,
            [](const Reading& reading, quint64 t) { return reading.hostTimeUs < t; });
        if (nearest != channel.begin()) {
            const auto before = std::prev(nearest);
            if (nearest == channel.end() || time - before->hostTimeUs <= nearest->hostTimeUs - time) nearest = before;
        }
        if (nearest == channel.end() || std::max(time,nearest->hostTimeUs)-std::min(time,nearest->hostTimeUs)>maxDeltaUs) return false;
        target = nearest->concentration;
        return std::isfinite(target);
    };
    bool matched = false;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        auto& sample = samples[i];
        quint64 time = i < sampleRecordTimestampsUs.size() ? sampleRecordTimestampsUs[i] : 0;
        if (!time && sample.navigation.recordTimestampUs > 0) time = quint64(sample.navigation.recordTimestampUs);
        if (!time) continue;
        const bool hasColumn = attach(column, time, sample.heat.columnWaterConcentration);
        const bool hasInSitu = attach(inSitu, time, sample.heat.inSituWaterConcentration);
        if (hasColumn || hasInSitu) {
            sample.heat.calibrationEpoch = calibrationEpoch;
            matched = true;
        }
    }
    if (matched) {
        const auto runtime = recorded.snapshot["runtime"].toObject();
        auto channels = runtime["channels"].toObject();
        const auto companion = runtime["companion"].toObject()["channels"].toObject();
        for (auto it=companion.begin(); it!=companion.end(); ++it) channels.insert(it.key(), it.value());
        waterUnit = channels["816"].toObject()["unit"].toString();
        if (inSituUnit) *inSituUnit = channels["1368"].toObject()["unit"].toString();
    }
    return matched;
}

bool exportRecordedConcentrations(const QString& filename,const RecordedConcentrations& source,QString *error)
{
    if (!source.sessionSource.isEmpty()) {
        const auto result = exportSessionConcentrations(source.sessionSource, filename);
        *error = result.error;
        return result.status == ConcentrationStatus::Ok;
    }
    if (!source.packageSource.isEmpty()) {
        const auto result = writePackage(filename, [&](const ConcentrationVisitor& visitor) {
            QByteArray digest;
            bool legacy = false;
            const auto scan = scanPackage(source.packageSource, visitor, digest, legacy);
            if (scan.status == ConcentrationStatus::Ok && digest != source.packageDigest)
                return ConcentrationScan{ConcentrationStatus::Corrupt, QStringLiteral("导入后源文件已更改，请重新打开")};
            return scan;
        });
        *error = result.error;
        return result.status == ConcentrationStatus::Ok;
    }
    auto verified=source;if(!validateRows(verified)){*error=verified.error;return false;}
    QJsonObject j{{"kind","recorded_water_concentrations"},{"schema_version",1},{"snapshot",source.snapshot},{"results",source.rows}};
    j["sha256"]=QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(j));const auto bytes=QJsonDocument(j).toJson(QJsonDocument::Compact);
    QSaveFile file(filename);file.setDirectWriteFallback(false);if(!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit()){*error=file.errorString();return false;}return true;
}
}
