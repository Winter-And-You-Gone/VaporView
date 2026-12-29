#include "CalibrationWaves.h"
#include "HarmonicWaveform.h"
#include "UnifiedRawDat.h"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <QtEndian>
#include <cmath>

namespace VaporView::Session
{
namespace
{
constexpr qsizetype maxFrame = 128 * 1024 * 1024;
bool validRun(const QString& id)
{
    return !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces) == id;
}
QByteArray digest(QByteArrayView data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}
void appendWord(QByteArray& bytes, qint32 value)
{
    char word[4];
    qToLittleEndian(value, word);
    bytes.append(word, 4);
}
QJsonArray spans(const QVector<quint32>& values)
{
    QJsonArray a;
    for (auto v : values)
        a.append(qint64(v));
    return a;
}
} // namespace
CalibrationWaves::Index CalibrationWaves::scan(const QString& filename)
{
    Index index;
    QFile file(filename);
    const QFileInfo info(file);
    if (!info.isFile() || info.isSymLink() || info.isJunction() || !file.open(QIODevice::ReadOnly)) return {};
    if (filename.endsWith(".adc.dat")) {
        SessionRawDat::RawScanOptions options;
        options.expectedSourceId = SessionRawDat::kSourceWaveform;
        const auto legacy = SessionRawDat::scan(file, options);
        if (!legacy.success()) return {};
        for (const auto& record : legacy.records) {
            AdcLayout layout;
            const qint64 pos = record.payloadOffset;
            if (record.header.recordType != SessionRawDat::kRecordTypeAdc || !file.seek(pos) ||
                !parseAdcHeader(file.read(kAdcHeaderSize), record.header.payloadSize, layout)) return {};
            if (layout.channel != 0x20) continue;
            index.adc.append({filename, pos, pos, pos + record.header.payloadSize, record.header.hostTimestampUs,
                              layout.cycle, layout.channel, -1});
        }
    } else if (filename.endsWith(".waves")) {
        while (!file.atEnd()) {
            const auto offset = file.pos();
            const auto prefix = file.read(4);
            if (prefix.size() != 4) return {};
            const auto length = qFromLittleEndian<quint32>(prefix.constData());
            if (!length || length > 1024 * 1024) return {};
            const auto meta = QJsonDocument::fromJson(file.read(length)).object();
            const auto cycle = meta["cycle"].toInteger(-1);
            if (meta["version"] != 1 || cycle < 0 || cycle > UINT32_MAX) return {};
            const auto points = meta["points"].toInteger();
            const bool adc = meta["kind"] == "adc";
            const int format = meta["format"].toInt(-1);
            const auto stored = meta["stored_points"].toInteger();
            if (points <= 0 || points > (1 << 20) ||
                (!adc && (format < 0 || format > 2 || stored <= 0 || stored > points))) return {};
            const auto size = adc ? meta["payload_bytes"].toInteger() : stored * (format + 1) * 8;
            const int source = meta["source"].toInt();
            if (adc ? source != 0x20 && source != 0x21 : source != 0x30 && source != 0x31) return {};
            const auto start = file.pos();
            if (size <= 0 || size > maxFrame || size > file.size() - start || !file.seek(start + size)) return {};
            if (source != (adc ? 0x20 : 0x30)) continue;
            (adc ? index.adc : index.dlia).append({filename, offset, start, start + size,
                meta["host_us"].toString().toULongLong(), quint32(cycle), meta["source"].toInt(), format});
        }
        const auto legacy = filename.chopped(6) + ".adc.dat";
        if (index.adc.isEmpty() && QFileInfo(legacy).isFile()) index.adc = scan(legacy).adc;
    } else return {};
    for (const auto* records : {&index.adc,&index.dlia}) {
        for (int i = 0; i < records->size(); ++i) {
            const auto& r = records->at(i);
            const auto key = (quint64(r.source) << 32) | r.cycle;
            if (!index.byChannelCycle.contains(key)) index.byChannelCycle.insert(key,i);
        }
    }
    index.valid = true;
    return index;
}

const CalibrationWaves::Frame* CalibrationWaves::Index::lookup(int source, quint32 cycle) const
{
    const auto found = byChannelCycle.constFind((quint64(source) << 32) | cycle);
    if (found == byChannelCycle.cend()) return nullptr;
    const auto& records = source < 0x30 ? adc : dlia;
    return &records.at(found.value());
}

bool CalibrationWaves::readAdc(const Frame& frame, QVector<double>& values)
{
    if (frame.source != 0x20) return false;
    QFile file(frame.filename);
    const QFileInfo info(file);
    if (!info.isFile() || info.isSymLink() || info.isJunction()) return false;
    if (!file.open(QIODevice::ReadOnly) || !file.seek(frame.payload)) return false;
    const auto bytes = file.read(frame.end - frame.payload);
    AdcLayout layout;
    return bytes.size() == frame.end - frame.payload && parseAdcHeader(bytes, bytes.size(), layout) &&
        layout.cycle == frame.cycle && layout.channel == frame.source && decodeAdc(bytes, values);
}

QJsonObject CalibrationWaves::samplePage(const QString& filename, int frame, int first, QString component, qint64 targetCycle, int stride)
{
    stride = std::clamp(stride, 1, 1000);
    const QJsonObject invalid{{"ok",false},{"error",QStringLiteral("波形记录不完整、损坏或超出范围")}};
    const auto index = scan(filename);
    if (!index.valid || first < 0 || frame < 0) return invalid;
    if (component == "AUTO" && !index.adc.isEmpty() &&
        (index.dlia.isEmpty() || index.adc.first().cycle <= index.dlia.first().cycle)) component = "ADC";
    const bool adc = filename.endsWith(".adc.dat") || component == "ADC";
    auto navigation = [&](qint64 cycle) {
        qint64 previous = -1, next = -1;
        for (const auto *frames : {&index.adc, &index.dlia}) for (const auto& rec : *frames) {
            if (rec.cycle < cycle) previous = std::max(previous,qint64(rec.cycle));
            if (rec.cycle > cycle && (next < 0 || rec.cycle < next)) next = rec.cycle;
        }
        return QJsonObject{{"has_adc",!index.adc.isEmpty()},{"has_dlia",!index.dlia.isEmpty()},
                           {"previous_cycle",previous},{"next_cycle",next}};
    };
    const auto& records = adc ? index.adc : index.dlia;
    if (targetCycle >= 0) {
        auto match = std::find_if(records.begin(), records.end(), [&](const Frame& r){ return r.cycle == targetCycle; });
        if (match == records.end()) {
            auto missing = navigation(targetCycle);
            missing["ok"] = false;
            missing["not_found"] = true;
            missing["cycle"] = targetCycle;
            missing["error"] = QStringLiteral("该周期无对应波形记录");
            return missing;
        }
        frame = int(match - records.begin());
    }
    if (frame >= records.size()) return invalid;
    const auto& record = records[frame];
    const auto cycle = record.cycle;
    const bool moreFrames = frame + 1 < records.size();
    constexpr int pageSize = 512;
    int points, originalPoints;
    QStringList channels;
    QJsonArray samples;
    if (adc) {
        QVector<double> values;
        if (!readAdc(record, values)) return invalid;
        originalPoints = values.size();
        points = (originalPoints + stride - 1) / stride;
        if (first >= points) return invalid;
        channels << "ADC";
        component = "ADC";
        for (int i = first; i < std::min(points, first + pageSize); ++i)
            samples.append(std::isfinite(values[i * stride]) ? QJsonValue(values[i * stride]) : QJsonValue(QJsonValue::Null));
    } else {
        QFile file(record.filename);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(record.offset + 4)) return invalid;
        const auto meta = QJsonDocument::fromJson(file.read(record.payload-record.offset-4)).object();
        const auto format = record.format, recordSize = (format + 1) * 8;
        originalPoints = meta["points"].toInt();
        points = (originalPoints + stride - 1) / stride;
        const int stored = meta["stored_points"].toInt();
        const auto start = record.payload;
        if (first >= points) return invalid;
        if (format != 1) channels << "H2" << "H1";
        if (format != 0) channels << "I1" << "Q1" << "I2" << "Q2";
        if (!channels.contains(component)) component = channels.first();
        QStringList words;
        if (format != 0) words << "I1" << "Q1" << "I2" << "Q2";
        if (format != 1) words << "H1" << "H2";
        const int wordOffset = words.indexOf(component) * 4;
        auto starts = meta["fragment_first"].toArray(), counts = meta["fragment_count"].toArray();
        if (starts.isEmpty() && counts.isEmpty() && stored == originalPoints) { starts.append(0); counts.append(originalPoints); }
        if (starts.size() != counts.size()) return invalid;
        const int stop = std::min(points, first + pageSize);
        for (int pos = first; pos < stop; ++pos) samples.append(QJsonValue::Null);
        int used = 0, previousEnd = 0;
        for (qsizetype s = 0; s < starts.size(); ++s) {
            const int pos = starts[s].toInt(-1), count = counts[s].toInt(-1);
            if (pos < previousEnd || pos > originalPoints || count <= 0 || count > originalPoints-pos || count > stored-used) return invalid;
            const int a = std::max((pos + stride - 1) / stride,first), b = std::min((pos+count + stride - 1) / stride,stop);
            if (a < b) {
                if (!file.seek(start + qint64(used+a*stride-pos)*recordSize)) return invalid;
                const auto size = ((b-a-1)*stride + 1)*recordSize;
                const auto bytes = file.read(size);
                if (bytes.size() != size) return invalid;
                for (int p = a; p < b; ++p)
                    samples[p-first] = qFromLittleEndian<qint32>(bytes.constData()+(p-a)*stride*recordSize+wordOffset);
            }
            used += count;
            previousEnd = pos+count;
        }
        if (used != stored) return invalid;
    }
    QJsonObject page{{"ok",true},{"frame",frame},{"cycle",qint64(cycle)},{"more_frames",moreFrames},
            {"first",first},{"points",points},{"stride",stride},{"original_points",originalPoints},{"component",component},{"channels",QJsonArray::fromStringList(channels)},
            {"samples",samples}};
    const auto nav = navigation(cycle);
    for (auto it = nav.begin(); it != nav.end(); ++it) page[it.key()] = it.value();
    return page;
}
bool CalibrationWaves::open(const QString& directory, const QString& run, QString& error)
{
    error.clear();
    close();
    run_ = run;
    if (!validRun(run) || !QDir().mkpath(directory)) {
        error = QStringLiteral("无法创建定标原始波形目录");
        return false;
    }
    file_.setFileName(QDir(directory).filePath(run + ".waves"));
    if (!file_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        error = file_.errorString();
        return false;
    }
    return true;
}
bool CalibrationWaves::appendAdc(quint64 host, const FpgaWave::CompletedStream& stream, QString& error)
{
    error.clear();
    const auto bytes = encodeAdc(stream, 1);
    if (!file_.isOpen() || bytes.isEmpty()) {
        error = QStringLiteral("缺少有效 ADC 周期数据");
        return false;
    }
    const QJsonObject meta{{"version",1},{"kind","adc"},{"host_us",QString::number(host)},
        {"source",stream.source},{"cycle",qint64(stream.cycleId)},{"tick",QString::number(stream.timestamp)},
        {"points",qint64(stream.totalPoints)},{"adc_bits",stream.adcBits},{"payload_bytes",bytes.size()}};
    const auto header = QJsonDocument(meta).toJson(QJsonDocument::Compact);
    QByteArray frame;
    appendWord(frame, header.size());
    frame.append(header).append(bytes);
    if (file_.write(frame) != frame.size() || !file_.flush()) {
        error = file_.errorString();
        return false;
    }
    return true;
}
QJsonObject CalibrationWaves::append(quint64 host, const FpgaWave::CompletedStream& s, QString& error)
{
    error.clear();
    const int stride = 8 * (1 + s.format);
    if (!file_.isOpen() || s.source != 0x30 || s.preview || s.format > 2 || s.dliaPoints.isEmpty() ||
        s.dliaPoints.size() > maxFrame / stride) {
        error = QStringLiteral("缺少完整来源的 DLIA 周期数据");
        return {};
    }
    const QJsonObject meta{{"version", 1},
                           {"host_us", QString::number(host)},
                           {"first_host_us", QString::number(s.firstHostTimeUs)},
                           {"source", s.source},
                           {"cycle", qint64(s.cycleId)},
                           {"tick", QString::number(s.timestamp)},
                           {"format", s.format},
                           {"points", qint64(s.totalPoints)},
                           {"stored_points", s.dliaPoints.size()},
                           {"schema", s.schema},
                           {"message", s.message},
                           {"rate", qint64(s.rate)},
                           {"flags", qint64(s.flags)},
                           {"adc_bits", s.adcBits},
                           {"complete", s.complete},
                           {"partial", s.partial},
                           {"overflow", s.overflow},
                           {"continuity_error", s.continuityError},
                           {"fragment_first", spans(s.fragmentFirstPoints)},
                           {"fragment_count", spans(s.fragmentPointCounts)}};
    const auto json = QJsonDocument(meta).toJson(QJsonDocument::Compact);
    QByteArray frame;
    frame.reserve(4 + json.size() + stride * s.dliaPoints.size());
    appendWord(frame, qint32(json.size()));
    frame.append(json);
    if (!s.pointBytes.isEmpty() && s.pointBytes.size() == stride * s.dliaPoints.size())
        frame.append(s.pointBytes);
    else
        for (const auto& p : s.dliaPoints) {
            if (s.format != 0) {
                appendWord(frame, p.i1);
                appendWord(frame, p.q1);
                appendWord(frame, p.i2);
                appendWord(frame, p.q2);
            }
            if (s.format != 1) {
                appendWord(frame, p.h1);
                appendWord(frame, p.h2);
            }
        }
    const qint64 offset = file_.pos();
    if (frame.size() > maxFrame || file_.write(frame) != frame.size() || !file_.flush()) {
        error = QStringLiteral("原始波形写入失败：%1").arg(file_.errorString());
        return {};
    }
    return {{"run", run_},
            {"offset", QString::number(offset)},
            {"size", frame.size()},
            {"sha256", QString::fromLatin1(digest(frame))}};
}
static bool decodeDliaFrame(const QByteArray& frame, quint64 host, FpgaWave::CompletedStream& s, QString& error);

bool CalibrationWaves::readDlia(const Frame& record, FpgaWave::CompletedStream& s)
{
    if (record.source != 0x30) return false;
    QFile file(record.filename);
    const QFileInfo info(file);
    if (!info.isFile() || info.isSymLink() || info.isJunction()) return false;
    if (!file.open(QIODevice::ReadOnly) || !file.seek(record.offset)) return false;
    const auto frame = file.read(record.end - record.offset);
    QString error;
    return frame.size() == record.end - record.offset && decodeDliaFrame(frame, record.host, s, error);
}

bool CalibrationWaves::read(const QString& directory, const QJsonObject& ref, quint64 host,
                            FpgaWave::CompletedStream& s, QString& error)
{
    error = QStringLiteral("定标原始波形缺失、损坏或与周期不匹配");
    const QString run = ref["run"].toString();
    bool ok = false;
    const qint64 offset = ref["offset"].toString().toLongLong(&ok);
    const auto size = ref["size"].toInteger();
    if (!validRun(run) || !ok || offset < 0 || size < 5 || size > maxFrame)
        return false;
    const QFileInfo info(QDir(directory).filePath(run + ".waves"));
    if (!info.isFile() || info.isSymLink() || info.isJunction()) return false;
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly) || !file.seek(offset))
        return false;
    const auto frame = file.read(size);
    if (frame.size() != size || digest(frame) != ref["sha256"].toString().toLatin1())
        return false;
    return decodeDliaFrame(frame, host, s, error);
}
static bool decodeDliaFrame(const QByteArray& frame, quint64 host, FpgaWave::CompletedStream& s, QString& error)
{
    const auto size = frame.size();
    if (size < 5 || size > maxFrame) return false;
    const auto n = qFromLittleEndian<quint32>(frame.constData());
    if (n > size - 4)
        return false;
    const auto j = QJsonDocument::fromJson(frame.mid(4, n)).object();
    const int format = j["format"].toInt(-1);
    if (j["source"] != 0x30 || j["version"] != 1 || j["host_us"].toString() != QString::number(host) || format < 0 || format > 2)
        return false;
    const int stride = 8 * (format + 1);
    if ((size - 4 - n) % stride || j["stored_points"].toInteger(-1) != (size - 4 - n) / stride)
        return false;
    s = {};
    s.format = format;
    s.bytesPerPoint = stride;
    s.source = j["source"].toInt();
    s.cycleId = j["cycle"].toInteger();
    s.timestamp = j["tick"].toString().toULongLong();
    s.firstHostTimeUs = j["first_host_us"].toString().toULongLong();
    s.totalPoints = j["points"].toInteger();
    s.rate = j["rate"].toInteger();
    s.flags = j["flags"].toInteger();
    s.schema = j["schema"].toInt();
    s.message = j["message"].toInt();
    s.adcBits = j["adc_bits"].toInt();
    s.complete = j["complete"].toBool();
    s.partial = j["partial"].toBool();
    s.overflow = j["overflow"].toBool();
    s.continuityError = j["continuity_error"].toBool();
    for (const auto& v : j["fragment_first"].toArray())
        s.fragmentFirstPoints.append(v.toInteger());
    for (const auto& v : j["fragment_count"].toArray())
        s.fragmentPointCounts.append(v.toInteger());
    s.dliaPoints.reserve((size - 4 - n) / stride);
    for (qsizetype i = 4 + n; i < size; i += stride) {
        const char* data = frame.constData() + i;
        FpgaWave::CompletedStream::DliaPoint p;
        auto word = [&] {
            auto v = qFromLittleEndian<qint32>(data);
            data += 4;
            return v;
        };
        if (format != 0) {
            p.hasIq = true;
            p.i1 = word();
            p.q1 = word();
            p.i2 = word();
            p.q2 = word();
        }
        if (format != 1) {
            p.hasHarmonics = true;
            p.h1 = word();
            p.h2 = word();
        }
        s.dliaPoints.append(p);
    }
    error.clear();
    return true;
}
} // namespace VaporView::Session
