#include "SessionWaveformFeatures.h"
#include "SessionCsv.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/SessionPathResolver.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>
#include <cmath>
#include <utility>

namespace VaporView::Ground
{
namespace
{
QString recordId(const QString& sessionKey, quint32 channel, quint64 sequence)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        (sessionKey + '|' + QString::number(channel) + '|' + QString::number(sequence)).toUtf8(),
        QCryptographicHash::Sha256).toHex());
}
struct FeatureColumnIndices
{
    qsizetype hostTime;
    qsizetype epsilonTime;
    qsizetype channel;
    qsizetype peak;
    qsizetype mean;
    qsizetype rms;
    qsizetype minimum;
    qsizetype maximum;
    qsizetype qualityFlags;
    qsizetype originalPoints;
    qsizetype peakIndex;
    qsizetype peakX;
    qsizetype source;
    qsizetype component;
    qsizetype algorithmVersion;
    qsizetype cycleId;
    qsizetype segmentId;
    qsizetype fpgaTick;
    qsizetype sequence;
    qsizetype searchStart;
    qsizetype searchEnd;
};

bool compileColumns(const QStringList& headers, FeatureColumnIndices& columns, QString *error)
{
    if (QSet<QString>(headers.begin(), headers.end()).size() != headers.size()) {
        *error = QStringLiteral("特征 CSV 存在重复字段名"); return false;
    }
    static constexpr std::pair<const char *, qsizetype FeatureColumnIndices::*> required[] = {
        {"host_time_us", &FeatureColumnIndices::hostTime},
        {"epsilon_time_us", &FeatureColumnIndices::epsilonTime},
        {"channel_id", &FeatureColumnIndices::channel},
        {"peak", &FeatureColumnIndices::peak},
        {"mean", &FeatureColumnIndices::mean},
        {"rms", &FeatureColumnIndices::rms},
        {"min_value", &FeatureColumnIndices::minimum},
        {"max_value", &FeatureColumnIndices::maximum},
        {"quality_flags", &FeatureColumnIndices::qualityFlags},
        {"original_point_count", &FeatureColumnIndices::originalPoints},
        {"peak_index", &FeatureColumnIndices::peakIndex},
        {"peak_x", &FeatureColumnIndices::peakX},
        {"source", &FeatureColumnIndices::source},
        {"component", &FeatureColumnIndices::component},
        {"algorithm_version", &FeatureColumnIndices::algorithmVersion},
        {"cycle_id", &FeatureColumnIndices::cycleId},
        {"segment_id", &FeatureColumnIndices::segmentId},
        {"fpga_tick", &FeatureColumnIndices::fpgaTick},
        {"waveform_sequence", &FeatureColumnIndices::sequence},
        {"search_start_index", &FeatureColumnIndices::searchStart},
        {"search_end_index", &FeatureColumnIndices::searchEnd},
    };
    for (const auto& [name, member] : required) {
        const auto index = headers.indexOf(QLatin1String(name));
        if (index < 0) {
            *error = QStringLiteral("特征 CSV 缺少字段：%1").arg(QLatin1String(name)); return false;
        }
        columns.*member = index;
    }
    return true;
}

bool decode(HarmonicPeakFeature& r, const FeatureColumnIndices& columns, QString *error)
{
    const auto field = [&](qsizetype index) { return SessionCsv::csvValueAt(r.fields, index); };
    bool ok = true;
    const auto number = [&](qsizetype index, quint64 max) {
        bool parsed = false;
        const auto v = field(index).toULongLong(&parsed);
        ok = ok && parsed && v <= max;
        return v;
    };
    r.hostTimeUs = number(columns.hostTime, UINT64_MAX);
    r.waveformSequence = number(columns.sequence, UINT64_MAX);
    r.fpgaTick = number(columns.fpgaTick, UINT64_MAX);
    r.segmentId = number(columns.segmentId, UINT64_MAX);
    r.channel = quint32(number(columns.channel, UINT32_MAX));
    r.cycleId = quint32(number(columns.cycleId, UINT32_MAX));
    r.qualityFlags = quint32(number(columns.qualityFlags, UINT32_MAX));
    r.originalPoints = quint32(number(columns.originalPoints, UINT32_MAX));
    bool indexOk = false;
    r.peakIndex = field(columns.peakIndex).toLongLong(&indexOk);
    const QString peakText = field(columns.peak);
    bool peakOk = false;
    r.peak = peakText.isEmpty() ? std::numeric_limits<double>::quiet_NaN() : peakText.toDouble(&peakOk);
    if (!ok || !indexOk || (!peakText.isEmpty() && (!peakOk || !std::isfinite(r.peak)))) {
        *error = QStringLiteral("特征记录包含无效数值（第 %1 行）").arg(r.csvLine); return false;
    }
    bool positionOk = false, maximumOk = false;
    const QString peakX = field(columns.peakX);
    const auto position = peakX.toLongLong(&positionOk);
    const auto maximum = field(columns.maximum).toDouble(&maximumOk);
    if ((r.peakIndex >= 0 && (!positionOk || position != r.peakIndex)) ||
        (r.peakIndex < 0 && !peakX.isEmpty()) ||
        (peakOk && (!maximumOk || !std::isfinite(maximum) || maximum != r.peak))) {
        *error = QStringLiteral("特征峰值或位置字段不一致（第 %1 行）").arg(r.csvLine); return false;
    }
    const QString component = field(columns.component);
    const QString version = field(columns.algorithmVersion);
    if (field(columns.source) != "fpga" ||
        !((component == "H2/H1" && version == "1") ||
          (component == "H2/mean(H1)" && version == "2")) ||
        field(columns.searchStart) != "0" || field(columns.searchEnd) != "0" ||
        (r.channel != 0x30)) {
        *error = QStringLiteral("只支持 FPGA 谐波归一化算法 v1/v2 的全扫描特征（第 %1 行）").arg(r.csvLine); return false;
    }
    r.id = recordId(r.sessionKey, r.channel, r.waveformSequence);
    return true;
}
}

QString HarmonicPeakFeature::sourceError() const
{
    if (!streamIdentity.isEmpty()) {
        // The native fields already have integer types. Check the same live
        // contract without allocating and reparsing a JSON document per cycle.
        if (id != recordId(streamIdentity, channel, waveformSequence) || !hostTimeUs ||
            (channel != 0x30) || peakIndex < -1 || peakIndex > UINT32_MAX ||
            validPoints > originalPoints ||
            (validPoints && (!std::isfinite(peak) || peakIndex < 0 || quint64(peakIndex) >= originalPoints)) ||
            (!validPoints && (!std::isnan(peak) || !(qualityFlags & 2))))
            return QStringLiteral("实时周期特征的来源、标识或数值无效");
        return {};
    }
    QString error;
    const auto decoded = fromJson(toJson(), &error);
    if (!error.isEmpty()) return error;
    if (decoded.hostTimeUs != hostTimeUs || decoded.waveformSequence != waveformSequence || decoded.fpgaTick != fpgaTick ||
        decoded.segmentId != segmentId || decoded.channel != channel || decoded.cycleId != cycleId ||
        decoded.qualityFlags != qualityFlags || decoded.originalPoints != originalPoints || decoded.peakIndex != peakIndex ||
        !(decoded.peak == peak || (std::isnan(decoded.peak) && std::isnan(peak))))
        return QStringLiteral("峰值输入与原始来源特征字段不一致");
    return {};
}

QString HarmonicPeakFeature::invalidReason() const
{
    using namespace VaporView::Session;
    // InvalidReference marks skipped samples, not an invalid cycle. Match the
    // existing full-cycle peak algorithm: a remaining valid maximum is usable.
    if (qualityFlags & ~quint32(InvalidReference)) return QStringLiteral("周期质量不合格（flags=%1）").arg(qualityFlags);
    if (!hostTimeUs || !originalPoints || peakIndex < 0 || quint64(peakIndex) >= originalPoints || !std::isfinite(peak))
        return QStringLiteral("没有有效的完整周期峰值");
    if (channel != 0x30) return QStringLiteral("不支持的 FPGA 通道");
    return {};
}

QJsonObject HarmonicPeakFeature::toJson() const
{
    if (!streamIdentity.isEmpty())
        return {{"kind", "live_harmonic_v1"}, {"stream", streamIdentity}, {"id", id},
            {"host_time_us", QString::number(hostTimeUs)}, {"sequence", QString::number(waveformSequence)},
            {"fpga_tick", QString::number(fpgaTick)}, {"segment", QString::number(segmentId)},
            {"channel", int(channel)}, {"cycle", double(cycleId)}, {"quality", double(qualityFlags)},
            {"points", double(originalPoints)}, {"valid_points", double(validPoints)},
            {"peak_index", double(peakIndex)}, {"peak", std::isfinite(peak) ? QJsonValue(peak) : QJsonValue(QJsonValue::Null)}};
    return {{"id", id}, {"session_key", sessionKey}, {"session", sessionDirectory}, {"csv", csvFilename}, {"line", csvLine},
            {"headers", QJsonArray::fromStringList(headers)}, {"fields", QJsonArray::fromStringList(fields)}};
}
HarmonicPeakFeature HarmonicPeakFeature::fromJson(const QJsonObject& j, QString *error)
{
    HarmonicPeakFeature r;
    if (j["kind"] == "live_harmonic_v1") {
        r.streamIdentity = j["stream"].toString(); r.id = j["id"].toString();
        bool ok = true;
        const auto integer = [&](const char *key) { bool parsed = false; const auto n = j[QLatin1String(key)].toString().toULongLong(&parsed); ok &= parsed; return n; };
        r.hostTimeUs = integer("host_time_us"); r.waveformSequence = integer("sequence");
        r.fpgaTick = integer("fpga_tick"); r.segmentId = integer("segment");
        const auto u32 = [&](const char *key) { const auto v=j[QLatin1String(key)]; const auto n=v.toDouble(-1); ok &= v.isDouble() && n>=0 && n<=UINT32_MAX && std::floor(n)==n; return quint32(ok?n:0); };
        r.channel=u32("channel"); r.cycleId=u32("cycle"); r.qualityFlags=u32("quality");
        r.originalPoints=u32("points"); r.validPoints=u32("valid_points");
        const auto index=j["peak_index"].toDouble(-2);
        ok &= j["peak_index"].isDouble() && index>=-1 && index<=UINT32_MAX && std::floor(index)==index;
        r.peakIndex=ok?qint64(index):-2;
        r.peak=j["peak"].isNull()?std::numeric_limits<double>::quiet_NaN():j["peak"].toDouble(std::numeric_limits<double>::quiet_NaN());
        const auto expected=recordId(r.streamIdentity,r.channel,r.waveformSequence);
        if (!ok || r.streamIdentity.isEmpty() || r.id!=expected || !r.hostTimeUs ||
            (r.channel != 0x30) || !j["peak_index"].isDouble() ||
            j["peak_index"].toDouble()!=r.peakIndex || r.peakIndex < -1 ||
            r.validPoints>r.originalPoints || (r.validPoints && (!std::isfinite(r.peak) || r.peakIndex<0 || quint64(r.peakIndex)>=r.originalPoints)) ||
            (!r.validPoints && (!j["peak"].isNull() || !(r.qualityFlags & 2))))
            *error=QStringLiteral("实时周期特征的来源、标识或数值无效");
        return r;
    }
    r.sessionKey = j["session_key"].toString();
    r.sessionDirectory = j["session"].toString(); r.csvFilename = j["csv"].toString(); r.csvLine = j["line"].toInt();
    if (!j["headers"].isArray() || !j["fields"].isArray()) { *error = QStringLiteral("特征原始字段必须为字符串数组"); return r; }
    for (const auto& v : j["headers"].toArray()) {
        if (!v.isString()) { *error = QStringLiteral("特征字段名必须为字符串"); return r; }
        r.headers.append(v.toString());
    }
    for (const auto& v : j["fields"].toArray()) {
        if (!v.isString()) { *error = QStringLiteral("特征原始字段必须为字符串"); return r; }
        r.fields.append(v.toString());
    }
    if (r.sessionKey.isEmpty() || r.sessionDirectory.isEmpty() || r.csvFilename.isEmpty() || r.csvLine < 2 || r.fields.size() != r.headers.size())
        *error = QStringLiteral("特征来源信息不完整");
    else {
        FeatureColumnIndices columns;
        if (compileColumns(r.headers, columns, error) && decode(r, columns, error) &&
            r.id != j["id"].toString())
            *error = QStringLiteral("特征记录标识不匹配");
    }
    return r;
}

HarmonicPeakFeaturesResult SessionWaveformFeatures::read(const QString& directory)
{
    const auto context = VaporView::Session::loadSessionPathContext(directory);
    if (!context.manifestError.isEmpty()) return {false, context.manifestError, {}};
    return readFile(VaporView::Session::resolveSessionPath(context,
        VaporView::Session::SessionFileKind::WaveformFeaturesCsv).absolutePath, directory);
}

HarmonicPeakFeaturesResult SessionWaveformFeatures::readFile(const QString& filename, const QString& directory)
{
    HarmonicPeakFeaturesResult result;
    QFile file(filename);
    if (!QFileInfo(directory).isDir() || !file.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("来源 Session 或特征文件不存在/无法读取：%1").arg(filename); return result;
    }
    const auto header = file.readLine();
    const auto context = VaporView::Session::loadSessionPathContext(directory);
    if (!context.manifestError.isEmpty()) { result.error = context.manifestError; return result; }
    if (!header.endsWith('\n') && context.manifest["state"].toString() == "recording") {
        // A newly opened recorder may not have flushed even its header yet.
        result.success = true; return result;
    }
    const auto headers = SessionCsv::parseCsvLine(QString::fromUtf8(header).trimmed(), &result.error);
    if (!result.error.isEmpty()) return result;
    // Validate the header even when the file contains no data yet.
    FeatureColumnIndices columns;
    if (!compileColumns(headers, columns, &result.error)) return result;
    const auto manifest = context.manifest;
    // The standard manifest has no UUID. Its recording identity survives moving
    // or copying a Session, unlike a directory-only key. Legacy files fall back
    // to their canonical path; no missing identity is invented.
    QString sessionKey;
    const QString name = manifest["session_name"].toString();
    const QString start = manifest["start_time_utc"].toString();
    if (!name.isEmpty() && !start.isEmpty())
        sessionKey = name + '|' + start + '|' + manifest["recording_origin"].toString();
    else {
        sessionKey = QFileInfo(directory).canonicalFilePath();
#ifdef Q_OS_WIN
        sessionKey = sessionKey.toLower();
#endif
    }
    const QString normalizedSessionDir = QDir::fromNativeSeparators(QFileInfo(directory).absoluteFilePath());
    const QString absCsvFilename = QFileInfo(filename).absoluteFilePath();
    int line = 1;
    QSet<QString> ids;
    while (!file.atEnd()) {
        const auto bytes = file.readLine(); ++line;
        // A recorder may be in the middle of writing its last row. Retry later.
        if (!bytes.endsWith('\n') && context.manifest["state"].toString() == "recording") break;
        if (bytes.trimmed().isEmpty()) continue;
        HarmonicPeakFeature r;
        r.sessionKey = sessionKey;
        r.sessionDirectory = normalizedSessionDir;
        r.csvFilename = absCsvFilename; r.csvLine = line; r.headers = headers;
        r.fields = SessionCsv::parseCsvLine(QString::fromUtf8(bytes).trimmed(), &result.error);
        if (!result.error.isEmpty() || r.fields.size() != headers.size()) {
            result.error = QStringLiteral("特征 CSV 第 %1 行无效：%2").arg(line).arg(
                result.error.isEmpty() ? QStringLiteral("列数错误") : result.error);
            return result;
        }
        if (SessionCsv::csvValueAt(r.fields, columns.source) != "fpga") continue;
        if (SessionCsv::csvValueAt(r.fields, columns.channel).toUInt() == 0x31) continue;
        const QString component = SessionCsv::csvValueAt(r.fields, columns.component);
        if (component != "H2/H1" && component != "H2/mean(H1)") continue;
        if (!decode(r, columns, &result.error)) {
            if (result.error.isEmpty()) result.error = QStringLiteral("特征列数错误（第 %1 行）").arg(line);
            return result;
        }
        if (ids.contains(r.id)) { result.error = QStringLiteral("特征文件存在重复记录：%1").arg(r.id); return result; }
        ids.insert(r.id); result.records.append(r);
    }
    result.success = true;
    return result;
}
}
