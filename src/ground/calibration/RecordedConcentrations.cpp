#include "RecordedConcentrations.h"
#include "ConcentrationPackageReader.h"
#include "shared/session/CalibrationRuntime.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSaveFile>
#include <QLockFile>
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
        !row["compensated"].isBool() || row["compensation_status"].toString().isEmpty() ||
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

constexpr qint64 blockSize = 64 * 1024;

QByteArray sampleFile(QFile& file, QByteArray* tail = nullptr)
{
    const auto size = file.size();
    if (size < 0) return {};
    const auto length = std::min(size, blockSize);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArray::number(size));
    for (qint64 offset : {qint64(0), (size - length) / 2, size - length}) {
        if (!file.seek(offset)) return {};
        auto bytes = file.read(length);
        if (bytes.size() != length) return {};
        hash.addData(bytes);
        if (tail && offset == size - length) *tail = bytes;
    }
    return hash.result().toHex();
}

bool sampleSessionRows(QFile& file, const QJsonObject& runtime, QString& error)
{
    if (!file.size()) return true;
    RowValidator validator{runtime};
    QSet<qint64> sampled;
    const auto check = [&](qint64 offset, const QByteArray& line) {
        if (sampled.contains(offset)) return true;
        sampled.insert(offset);
        return validator.validate(QJsonDocument::fromJson(line).object(), error);
    };
    error = QStringLiteral("Session 浓度抽查读取失败");
    if (!file.seek(0) || !check(0, file.readLine(blockSize + 1))) return false;
    if (!file.seek(file.size() / 2)) return false;
    file.readLine(blockSize + 1); // start at a complete JSONL row
    if (!file.atEnd()) {
        const auto offset = file.pos();
        if (!check(offset, file.readLine(blockSize + 1))) return false;
    }
    const auto offset = std::max(qint64(0), file.size() - blockSize);
    if (!file.seek(offset)) return false;
    const auto tail = file.read(blockSize);
    auto end = tail.size();
    while (end && (tail[end-1] == '\n' || tail[end-1] == '\r')) --end;
    if (!end) return false;
    const auto start = tail.lastIndexOf('\n', end-1) + 1;
    if (!check(offset + start, tail.mid(start, end - start))) return false;
    error.clear();
    return file.seek(0);
}

ConcentrationScan readSnapshot(const QString& directory)
{
    ConcentrationScan result;
    QFile file(QDir(directory).filePath("calibration_snapshot.json"));
    if (!file.open(QIODevice::ReadOnly)) return {ConcentrationStatus::IoError, file.errorString()};
    result.snapshot = QJsonDocument::fromJson(file.readAll()).object();
    if (file.error() != QFileDevice::NoError) return {ConcentrationStatus::IoError, file.errorString()};
    result.error = VaporView::Session::validateSessionRuntimeSnapshot(result.snapshot);
    if (!result.error.isEmpty()) result.status = ConcentrationStatus::Corrupt;
    return result;
}
}

ConcentrationScan visitSessionConcentrations(const QString& source, const ConcentrationVisitor& visitor,
    quint64 firstUs, quint64 lastUs)
{
    const QFileInfo input(source);
    const auto directory = input.absoluteDir();
    auto result = readSnapshot(directory.absolutePath());
    if (result.status != ConcentrationStatus::Ok) return result;
    QFile rows(input.fileName() == "calibration_snapshot.json"
        ? directory.filePath("calibration_concentrations.jsonl") : source);
    if (!rows.open(QIODevice::ReadOnly)) return {ConcentrationStatus::IoError, rows.errorString()};
    if (!sampleSessionRows(rows, result.snapshot["runtime"].toObject(), result.error))
        return {ConcentrationStatus::Corrupt, result.error};
    quint64 ordinal = 0;
    while (!rows.atEnd()) {
        const auto line = rows.readLine(65537);
        if (rows.error() != QFileDevice::NoError) return {ConcentrationStatus::IoError, rows.errorString()};
        if (line.trimmed().isEmpty()) continue;
        const auto doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) return {ConcentrationStatus::Corrupt, QStringLiteral("历史 Session 浓度 JSONL 损坏或尾行未写完")};
        const auto row = doc.object();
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

// v1 stays byte-compatible. The small companion describes the committed package.
QString commitPackage(QSaveFile& file, QJsonObject summary, const QByteArray& expected = {})
{
    const auto indexPath = file.fileName() + ".quick.json";
    QLockFile lock(indexPath + ".lock");
    if (!lock.tryLock()) return QStringLiteral("无法锁定浓度包和抽查清单，请重试");
    if (QFileInfo(indexPath).isSymLink() || QFileInfo(indexPath).isJunction())
        return QStringLiteral("抽查清单目标不能是链接");
    QSaveFile index(indexPath);
    index.setDirectWriteFallback(false);
    if (!index.open(QIODevice::WriteOnly)) return index.errorString();
    if (!file.commit()) return file.errorString();
    QFile saved(file.fileName());
    if (!saved.open(QIODevice::ReadOnly)) return saved.errorString();
    const auto samples = sampleFile(saved);
    if (samples.isEmpty() || (!expected.isEmpty() && expected != samples))
        return QStringLiteral("已写入的浓度包与源文件抽样不一致");
    summary["version"] = 1;
    summary["file_bytes"] = QString::number(saved.size());
    summary["sample_sha256"] = QString::fromLatin1(samples);
    summary["checksum"] = QString::fromLatin1(VaporView::Session::runtimeCalibrationDigest(summary));
    const auto bytes = QJsonDocument(summary).toJson(QJsonDocument::Compact);
    if (index.write(bytes) != bytes.size() || !index.commit())
        return QStringLiteral("浓度包已保存，抽查清单写入失败：%1").arg(index.errorString());
    return {};
}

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
    QString firstUs, lastUs;
    auto result = scan([&](quint64, const QJsonObject& row) {
        if (!first && !writeHashed(",")) return false;
        lastUs = row["host_time_us"].toString();
        if (first) firstUs = lastUs;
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
    if (file.write(suffix) != suffix.size()) return {ConcentrationStatus::IoError, file.errorString()};
    const auto error = commitPackage(file, {{"record_count", QString::number(result.records)},
        {"first_us", firstUs}, {"last_us", lastUs}, {"filename", result.snapshot["filename"]},
        {"task_name", result.snapshot["task_name"]}});
    if (!error.isEmpty()) return {ConcentrationStatus::IoError, error};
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

RecordedConcentrations readRecordedConcentrations(const QString& filename, qsizetype previewLimit)
{
    RecordedConcentrations r;
    const QFileInfo input(filename);
    const bool snapshot = input.fileName() == "calibration_snapshot.json";
    const bool session = snapshot || filename.endsWith(".jsonl", Qt::CaseInsensitive);
    QFile file(snapshot ? input.absoluteDir().filePath("calibration_concentrations.jsonl") : filename);
    if (!file.open(QIODevice::ReadOnly)) { r.error = file.errorString(); return r; }
    QByteArray tail;
    r.sampleDigest = sampleFile(file, &tail);
    if (r.sampleDigest.isEmpty() || !file.seek(0)) { r.error = QStringLiteral("读取浓度文件抽样失败"); return r; }
    const auto limit = previewLimit < 0 ? std::numeric_limits<qsizetype>::max() : std::max(qsizetype(1), previewLimit);
    bool atEnd = false;
    if (session) {
        const auto metadata = readSnapshot(input.absolutePath());
        if (metadata.status != ConcentrationStatus::Ok) { r.error = metadata.error; return r; }
        r.snapshot = metadata.snapshot;
        if (!sampleSessionRows(file, r.snapshot["runtime"].toObject(), r.error)) return r;
        while (r.rows.size() < limit && !file.atEnd()) {
            const auto line = file.readLine(blockSize + 1);
            if (file.error() != QFileDevice::NoError) { r.error = file.errorString(); return r; }
            if (line.trimmed().isEmpty()) continue;
            const auto row = QJsonDocument::fromJson(line);
            if (!row.isObject()) { r.error = QStringLiteral("Session 浓度预览记录损坏"); return r; }
            r.rows.append(row.object());
        }
        atEnd = file.atEnd();
        r.checkDescription = QStringLiteral("Session 浓度记录抽查通过");
        if (previewLimit >= 0) r.sessionSource = file.fileName();
    } else {
        QString kind;
        ConcentrationPackageReader reader(file);
        const bool prefix = reader.readPrefix(limit, r.rows, kind, atEnd, previewLimit < 0 ? &r.snapshot : nullptr);
        r.legacySnapshot = kind == "water_initial_concentrations";
        if (r.legacySnapshot) return r;
        if (!prefix || (!kind.isEmpty() && kind != "recorded_water_concentrations") || !tail.trimmed().endsWith('}') ||
            (kind.isEmpty() && (r.rows.isEmpty() || !r.rows.first().toObject().contains("record_id")))) {
            r.error = QStringLiteral("浓度包格式无效或文件结尾缺失"); return r;
        }
        // Legacy v1 exports carry a stored checksum per row. Check just the displayed endpoints.
        for (qsizetype i : {qsizetype(0), r.rows.size() - 1}) {
            if (r.rows.isEmpty()) break;
            auto row = r.rows.at(i).toObject();
            const auto digest = row.take("sha256").toString().toLatin1();
            if (digest != VaporView::Session::runtimeCalibrationDigest(row)) {
                r.error = QStringLiteral("预览浓度记录抽样摘要不匹配"); return r;
            }
        }
        QFile index(filename + ".quick.json");
        r.checkDescription = QStringLiteral("无抽查清单，已检查预览和文件结尾");
        if (index.exists()) {
            if (!index.open(QIODevice::ReadOnly)) { r.error = index.errorString(); return r; }
            auto summary = QJsonDocument::fromJson(index.read(64 * 1024)).object();
            const auto digest = summary.take("checksum").toString().toLatin1();
            if (!index.atEnd() || digest != VaporView::Session::runtimeCalibrationDigest(summary) || summary["version"] != 1 ||
                summary["file_bytes"] != QString::number(file.size()) || summary["sample_sha256"].toString().toLatin1() != r.sampleDigest) {
                r.error = QStringLiteral("浓度包大小或头、中、尾抽样与清单不符"); return r;
            }
            for (const auto key : {"version", "file_bytes", "sample_sha256"}) summary.remove(key);
            r.quickSummary = summary;
            if (previewLimit >= 0) r.snapshot = {{"filename", summary["filename"]}, {"task_name", summary["task_name"]}};
            r.checkDescription = QStringLiteral("文件大小及头、中、尾抽查通过");
        }
        if (previewLimit >= 0) r.packageSource = filename;
    }
    bool declared = false;
    r.recordCount = r.quickSummary["record_count"].toString().toULongLong(&declared);
    if (declared && (r.recordCount < quint64(r.rows.size()) || (atEnd && r.recordCount != quint64(r.rows.size())))) {
        r.error = QStringLiteral("预览记录数与浓度清单不符"); return r;
    }
    if (!declared) r.recordCount = r.rows.size();
    r.countKnown = declared || atEnd;
    if (!previewLimit) r.rows = {};
    r.success = true;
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
    error->clear();
    if (!source.success) { *error = QStringLiteral("历史浓度数据未成功打开"); return false; }
    if (!source.sessionSource.isEmpty() || !source.packageSource.isEmpty()) {
        const auto path = source.sessionSource.isEmpty() ? source.packageSource : source.sessionSource;
        QFile input(path);
        if (!input.open(QIODevice::ReadOnly)) { *error = input.errorString(); return false; }
        if (sampleFile(input) != source.sampleDigest || !input.seek(0)) {
            *error = QStringLiteral("导入后源文件已更改，请重新打开"); return false;
        }
        if (!source.sessionSource.isEmpty()) {
            const auto result = exportSessionConcentrations(path, filename);
            *error = result.error;
            return result.status == ConcentrationStatus::Ok;
        }
        QSaveFile output(filename);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly)) { *error = output.errorString(); return false; }
        QByteArray buffer(1024 * 1024, Qt::Uninitialized);
        for (;;) {
            const auto n = input.read(buffer.data(), buffer.size());
            if (n < 0) { *error = input.errorString(); return false; }
            if (!n) break;
            if (output.write(buffer.constData(), n) != n) { *error = output.errorString(); return false; }
        }
        if (sampleFile(input) != source.sampleDigest) { *error = QStringLiteral("复制期间源文件已更改"); return false; }
        input.close();
        auto summary = source.quickSummary;
        if (source.countKnown) summary["record_count"] = QString::number(source.recordCount);
        *error = commitPackage(output, summary, source.sampleDigest);
        return error->isEmpty();
    }
    const auto result = writePackage(filename, [&](const ConcentrationVisitor& visitor) {
        ConcentrationScan scan;
        scan.snapshot = source.snapshot;
        scan.error = VaporView::Session::validateSessionRuntimeSnapshot(scan.snapshot);
        if (!scan.error.isEmpty()) return ConcentrationScan{ConcentrationStatus::Corrupt, scan.error};
        RowValidator validator{scan.snapshot["runtime"].toObject()};
        for (const auto& value : source.rows) {
            const auto row = value.toObject();
            if ((!scan.records || scan.records == quint64(source.rows.size()/2) || scan.records + 1 == quint64(source.rows.size())) &&
                !validator.validate(row, scan.error)) return ConcentrationScan{ConcentrationStatus::Corrupt, scan.error};
            if (!visitor(scan.records++, row)) return ConcentrationScan{ConcentrationStatus::Cancelled};
        }
        return scan;
    });
    *error = result.error;
    return result.status == ConcentrationStatus::Ok;
}
}
