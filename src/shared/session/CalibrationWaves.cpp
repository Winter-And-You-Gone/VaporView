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
QJsonObject CalibrationWaves::samplePage(const QString& filename, int frame, int first, QString component)
{
    auto failure = [](QString message) { return QJsonObject{{"ok",false},{"error",message}}; };
    const QFileInfo info(filename);
    QFile file(filename);
    if (frame < 0 || first < 0 || !info.isFile() || info.isSymLink() || info.isJunction() ||
        !file.open(QIODevice::ReadOnly)) return failure(QStringLiteral("无法读取指定波形"));
    const auto invalid = failure(QStringLiteral("波形记录不完整、损坏或超出范围"));
    constexpr int pageSize = 512;
    quint32 cycle = 0;
    int points = 0;
    bool moreFrames = false;
    QStringList channels;
    QJsonArray samples;
    if (filename.endsWith(".adc.dat")) {
        SessionRawDat::RawScanOptions options;
        options.expectedSourceId = SessionRawDat::kSourceWaveform;
        const auto index = SessionRawDat::scan(file, options);
        if (!index.success() || frame >= index.records.size()) return invalid;
        const auto& r = index.records.at(frame);
        if (r.header.recordType != SessionRawDat::kRecordTypeAdc || !file.seek(r.payloadOffset)) return invalid;
        const auto bytes = file.read(r.header.payloadSize);
        AdcLayout layout;
        QVector<double> values;
        if (!parseAdcHeader(bytes, r.header.payloadSize, layout) || !decodeAdc(bytes, values) ||
            first >= values.size()) return invalid;
        cycle = layout.cycle;
        points = values.size();
        channels << "ADC";
        component = "ADC";
        moreFrames = frame + 1 < index.records.size();
        for (int i = first; i < std::min(points, first + pageSize); ++i)
            samples.append(std::isfinite(values[i]) ? QJsonValue(values[i]) : QJsonValue(QJsonValue::Null));
    } else if (filename.endsWith(".waves")) {
        for (int i = 0; ; ++i) {
            const auto prefix = file.read(4);
            if (prefix.size() != 4) return invalid;
            const auto length = qFromLittleEndian<quint32>(prefix.constData());
            if (!length || length > 1024 * 1024) return invalid;
            const auto meta = QJsonDocument::fromJson(file.read(length)).object();
            const int format = meta["format"].toInt(-1);
            points = meta["points"].toInt();
            const int stored = meta["stored_points"].toInt();
            if (meta["version"] != 1 || format < 0 || format > 2 || stored <= 0 ||
                stored > points || points > (1 << 20)) return invalid;
            const int stride = (format + 1) * 8;
            const auto start = file.pos(), end = start + qint64(stored) * stride;
            if (end > file.size()) return invalid;
            if (i != frame) {
                if (!file.seek(end)) return invalid;
                continue;
            }
            if (first >= points) return invalid;
            if (format != 1) channels << "H2" << "H1";
            if (format != 0) channels << "I1" << "Q1" << "I2" << "Q2";
            if (!channels.contains(component)) component = channels.first();
            QStringList words;
            if (format != 0) words << "I1" << "Q1" << "I2" << "Q2";
            if (format != 1) words << "H1" << "H2";
            const int wordOffset = words.indexOf(component) * 4;
            cycle = meta["cycle"].toInteger();
            moreFrames = end < file.size();
            auto starts = meta["fragment_first"].toArray(), counts = meta["fragment_count"].toArray();
            if (starts.isEmpty() && counts.isEmpty() && stored == points) { starts.append(0); counts.append(points); }
            if (starts.size() != counts.size()) return invalid;
            const int stop = std::min(points, first + pageSize);
            for (int pos = first; pos < stop; ++pos) samples.append(QJsonValue::Null);
            int used = 0, previousEnd = 0;
            for (qsizetype s = 0; s < starts.size(); ++s) {
                const int pos = starts[s].toInt(-1), count = counts[s].toInt(-1);
                if (pos < previousEnd || pos > points || count <= 0 || count > points-pos || count > stored-used) return invalid;
                const int a = std::max(pos,first), b = std::min(pos+count,stop);
                if (a < b) {
                    if (!file.seek(start + qint64(used+a-pos)*stride)) return invalid;
                    const auto bytes = file.read((b-a)*stride);
                    if (bytes.size() != (b-a)*stride) return invalid;
                    for (int p = a; p < b; ++p)
                        samples[p-first] = qFromLittleEndian<qint32>(bytes.constData()+(p-a)*stride+wordOffset);
                }
                used += count;
                previousEnd = pos+count;
            }
            if (used != stored) return invalid;
            break;
        }
    } else return invalid;
    return {{"ok",true},{"frame",frame},{"cycle",qint64(cycle)},{"more_frames",moreFrames},
            {"first",first},{"points",points},{"component",component},{"channels",QJsonArray::fromStringList(channels)},
            {"samples",samples}};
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
    adc_.setFileName(QDir(directory).filePath(run + ".adc.dat"));
    adcSequence_ = 0;
    file_.setFileName(QDir(directory).filePath(run + ".waves"));
    if (!file_.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        error = file_.errorString();
        return false;
    }
    if (!adc_.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        !SessionRawDat::writeFileHeader(adc_, SessionRawDat::kSourceWaveform, &error)) {
        if (error.isEmpty()) error = adc_.errorString();
        close(); return false;
    }
    return true;
}
bool CalibrationWaves::appendAdc(quint64 host, const FpgaWave::CompletedStream& stream, QString& error)
{
    if (!file_.isOpen()) return false;
    SessionRawDat::RawRecordHeader header;
    header.sourceId = SessionRawDat::kSourceWaveform;
    header.recordType = SessionRawDat::kRecordTypeAdc;
    header.hostTimestampUs = host;
    header.sequence = adcSequence_;
    const auto bytes = encodeAdc(stream, 1);
    if (!SessionRawDat::writeRecord(adc_, header, bytes, &error) || !adc_.flush()) {
        if (error.isEmpty()) error = adc_.errorString();
        return false;
    }
    ++adcSequence_;
    return true;
}
QJsonObject CalibrationWaves::append(quint64 host, const FpgaWave::CompletedStream& s, QString& error)
{
    error.clear();
    const int stride = 8 * (1 + s.format);
    if (!file_.isOpen() || s.preview || s.format > 2 || s.dliaPoints.isEmpty() ||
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
    const auto n = qFromLittleEndian<quint32>(frame.constData());
    if (n > size - 4)
        return false;
    const auto j = QJsonDocument::fromJson(frame.mid(4, n)).object();
    const int format = j["format"].toInt(-1);
    if (j["version"] != 1 || j["host_us"].toString() != QString::number(host) || format < 0 || format > 2)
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
