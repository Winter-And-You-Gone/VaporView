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
    HarmonicLayout l;
    FpgaWave::NormalizedFeature f;
    bool parsed=true;
    const auto decimal=[&](const char *key){bool ok=false;auto v=row[QLatin1String(key)].toString().toULongLong(&ok);parsed&=ok;return v;};
    const auto host=decimal("host_time_us"),seq=decimal("waveform_sequence");l.fpgaTick=decimal("fpga_tick");l.segment=decimal("segment_id");
    for(const auto *key:{"fpga_channel","cycle_id","original_points","valid_points","quality_flags","peak_index"}) {
        const auto v=row[QLatin1String(key)];const double n=v.toDouble(-2);
        if(!v.isDouble() || !std::isfinite(n) || std::floor(n)!=n || n<(QLatin1String(key)=="peak_index"?-1:0) || n>4294967295.0)parsed=false;
    }
    if(!parsed){error=QStringLiteral("Session 浓度整数字段无效");return false;}
    l.channel=quint32(row["fpga_channel"].toInt());l.cycle=quint32(row["cycle_id"].toDouble());l.originalPoints=quint32(row["original_points"].toDouble());
    f.validPoints=quint32(row["valid_points"].toDouble());f.quality=quint32(row["quality_flags"].toDouble());f.peakIndex=qint64(row["peak_index"].toDouble());
    f.peak=row["peak"].isDouble()?row["peak"].toDouble():std::numeric_limits<double>::quiet_NaN();
    const auto recordedSession=row["session_id"].toString();if(session.isEmpty())session=recordedSession;
    if(!parsed || !host || !l.originalPoints || (l.channel!=0x30 && l.channel!=0x31) || f.validPoints>l.originalPoints || (f.quality&~quint32(31)) ||
       recordedSession.isEmpty() || recordedSession!=session || sequences[l.channel == 0x31].contains(seq) ||
       calculateRuntimeConcentration(runtime,session,host,seq,l,f)!=row) {
        error=QStringLiteral("Session 浓度记录损坏、重复或与原参数/质量规则不一致");return false;
    }
    sequences[l.channel == 0x31].insert(seq);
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
        if (!row["valid"].toBool()) return true;
        const auto concentration = row["initial_concentration"];
        const quint64 hostTimeUs = row["host_time_us"].toString().toULongLong();
        const int wavelength = row["wavelength_nm"].toInt();
        if (!hostTimeUs || !concentration.isDouble() || !std::isfinite(concentration.toDouble()) ||
            (wavelength != 816 && wavelength != 1368)) return true;
        auto& channel = wavelength == 816 ? column : inSitu;
        channel.push_back({hostTimeUs, concentration.toDouble()});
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
        const auto after = std::upper_bound(channel.begin(), channel.end(), time,
            [](quint64 t, const Reading& reading) { return t < reading.hostTimeUs; });
        if (after == channel.begin()) return false;
        const auto& latest = *std::prev(after);
        if (time - latest.hostTimeUs > maxDeltaUs) return false;
        target = latest.concentration;
        return true;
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
        const auto channels = recorded.snapshot["runtime"].toObject()["channels"].toObject();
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
