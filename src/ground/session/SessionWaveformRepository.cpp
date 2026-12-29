#include "ground/session/SessionWaveformRepository.h"
#include "shared/WaterCalibrationUnits.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/io/SafeWritePath.h"

#include "ground/session/SessionCsv.h"
#include "ground/session/SessionWaveformFeatures.h"
#include "shared/session/UnifiedRawDat.h"
#include "shared/session/SessionPathResolver.h"
#include "shared/session/HarmonicWaveform.h"
#include "shared/session/FpgaSessionArchive.h"
#include "FpgaHarmonics.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStringConverter>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace
{

QVector<float> fpgaSamples(const VaporView::FpgaWave::CompletedStream& wave, int component = 0)
{
    QVector<float> samples;
    samples.reserve(wave.totalPoints);
    for (qint32 value:wave.signed32Samples) samples.push_back(float(value));
    for (quint32 value:wave.unsigned32Samples) samples.push_back(float(value));
    VaporView::FpgaWave::HarmonicReferenceMean reference;
    if (component == 6) for (const auto& point : wave.dliaPoints)
        reference.add(point.hasHarmonics ? double(point.h1) : std::hypot(double(point.i1), double(point.q1)));
    for (const auto& p:wave.dliaPoints) {
        switch(component) {
        case 0:samples.push_back(float(p.hasHarmonics?double(p.h2):std::hypot(double(p.i2),double(p.q2))));break;
        case 1:samples.push_back(float(p.hasHarmonics?double(p.h1):std::hypot(double(p.i1),double(p.q1))));break;
        case 2:samples.push_back(float(p.i1));break;case 3:samples.push_back(float(p.q1));break;
        case 4:samples.push_back(float(p.i2));break;case 5:samples.push_back(float(p.q2));break;
        case 6:samples.push_back(float(VaporView::FpgaWave::normalizedSecondHarmonic(
            reference.value(),
            p.hasHarmonics ? double(p.h2) : std::hypot(double(p.i2),double(p.q2)))));break;
        }
    }
    return samples;
}

using VaporView::Ground::SessionCsv::csvValueAt;
using VaporView::Ground::SessionCsv::findHeaderIndex;
using VaporView::Ground::SessionCsv::parseCsvLine;

constexpr quint64 kTimestampBytes = sizeof(quint64);
constexpr quint64 kFloatBytes = sizeof(float);
constexpr qsizetype kPeakPayloadChunkBytes = 32 * 1024 * 1024;
std::mutex& peakCacheWriteMutex()
{
    static std::mutex mutex;
    return mutex;
}

struct PeakPayload
{
    quint64 timestampUs = 0;
    QByteArray payload;
    VaporView::TcpFloatEncoding encoding = VaporView::TcpFloatEncoding::LittleEndian;
};

bool isCancelled(const std::shared_ptr<std::atomic_bool>& cancelFlag)
{
    return cancelFlag && cancelFlag->load(std::memory_order_relaxed);
}

std::pair<int, int> peakSearchRange(int sampleCount, int searchStartIndex, int searchEndIndex)
{
    if (sampleCount <= 0)
    {
        return {0, 0};
    }
    const int startIndex = std::clamp(searchStartIndex, 0, sampleCount);
    const int endIndex = searchEndIndex <= 0
        ? sampleCount
        : std::clamp(searchEndIndex, 0, sampleCount);
    return {startIndex, std::max(startIndex, endIndex)};
}

bool readPeakPayload(QFile& file,
                     quint64 samplePayloadOffset,
                     int sampleCount,
                     int searchStartIndex,
                     int searchEndIndex,
                     QByteArray& payload)
{
    payload.clear();
    const auto [startIndex, endIndex] = peakSearchRange(
        sampleCount,
        searchStartIndex,
        searchEndIndex);
    if (startIndex >= endIndex)
    {
        return true;
    }

    const quint64 byteOffset = samplePayloadOffset + static_cast<quint64>(startIndex) * kFloatBytes;
    const quint64 byteCount = static_cast<quint64>(endIndex - startIndex) * kFloatBytes;
    if (byteOffset > static_cast<quint64>(std::numeric_limits<qint64>::max()) ||
        byteCount > static_cast<quint64>(std::numeric_limits<qint64>::max()) ||
        !file.seek(static_cast<qint64>(byteOffset)))
    {
        return false;
    }
    payload = file.read(static_cast<qint64>(byteCount));
    return payload.size() == static_cast<qsizetype>(byteCount);
}

float peakFromPayload(const QByteArray& payload, VaporView::TcpFloatEncoding encoding)
{
    if (payload.isEmpty() || payload.size() % static_cast<qsizetype>(kFloatBytes) != 0)
    {
        return std::numeric_limits<float>::quiet_NaN();
    }

    const VaporView::TcpFloatEncoding effectiveEncoding =
        encoding == VaporView::TcpFloatEncoding::Unknown
            ? VaporView::autoDetectTcpFloatEncoding(payload)
            : encoding;
    bool hasPeak = false;
    float peak = std::numeric_limits<float>::lowest();
    const int sampleCount = static_cast<int>(payload.size() / static_cast<qsizetype>(kFloatBytes));
    for (int index = 0; index < sampleCount; ++index)
    {
        const float value = VaporView::decodeTcpFloatSample(
            payload.constData() + index * static_cast<int>(kFloatBytes),
            effectiveEncoding);
        if (!std::isfinite(value))
        {
            continue;
        }
        hasPeak = true;
        peak = std::max(peak, value);
    }
    return hasPeak ? peak : std::numeric_limits<float>::quiet_NaN();
}

void appendPeakPayloads(const QVector<PeakPayload>& payloads,
                        VaporView::Ground::SessionWaveformPeakSeriesResult& result,
                        const std::shared_ptr<std::atomic_bool>& cancelFlag)
{
    if (payloads.isEmpty() || isCancelled(cancelFlag))
    {
        return;
    }

    QVector<float> peaks(payloads.size());
    const int workerCount = std::clamp(
        std::max(1, QThread::idealThreadCount()),
        1,
        static_cast<int>(payloads.size()));
    const int blockSize = (static_cast<int>(payloads.size()) + workerCount - 1) / workerCount;
    std::vector<std::future<void>> futures;
    futures.reserve(static_cast<size_t>(workerCount));
    for (int worker = 0; worker < workerCount; ++worker)
    {
        const int begin = worker * blockSize;
        const int end = std::min(static_cast<int>(payloads.size()), begin + blockSize);
        if (begin >= end)
        {
            continue;
        }
        futures.emplace_back(std::async(std::launch::async, [&payloads, &peaks, cancelFlag, begin, end]() {
            for (int index = begin; index < end && !isCancelled(cancelFlag); ++index)
            {
                peaks[index] = peakFromPayload(payloads.at(index).payload, payloads.at(index).encoding);
            }
        }));
    }
    for (std::future<void>& future : futures)
    {
        future.get();
    }
    if (isCancelled(cancelFlag))
    {
        return;
    }

    result.timestampsUs.reserve(result.timestampsUs.size() + payloads.size());
    result.peakValues.reserve(result.peakValues.size() + payloads.size());
    for (int index = 0; index < payloads.size(); ++index)
    {
        result.timestampsUs.push_back(payloads.at(index).timestampUs);
        result.peakValues.push_back(peaks.at(index));
    }
}

double sortedPercentile(const QVector<double>& values, double fraction)
{
    const double scaledIndex = std::clamp(fraction, 0.0, 1.0) * (values.size() - 1);
    const int lower = static_cast<int>(std::floor(scaledIndex));
    const int upper = static_cast<int>(std::ceil(scaledIndex));
    if (lower == upper)
    {
        return values.at(lower);
    }
    const double ratio = scaledIndex - lower;
    return values.at(lower) * (1.0 - ratio) + values.at(upper) * ratio;
}

enum class UnifiedRawCatalogStatus
{
    Missing,
    NotUnified,
    Loaded,
    Error
};

struct UnifiedRawCatalogResult
{
    UnifiedRawCatalogStatus status = UnifiedRawCatalogStatus::Missing;
    QString error;
    QString warning;
};

// This sidecar contains only exact frame locations, never reduced waveform data.
constexpr qint64 kMaxWaveformIndexCacheBytes = 64 * 1024 * 1024;
const QByteArray kWaveformIndexMagic = QByteArrayLiteral("VVWIDX01");

QByteArray waveformSourceSignature(QFile& file)
{
    const QFileInfo info(file);
    const qint64 size = file.size();
    if (size < 0 || !file.seek(0)) return {};
    const QByteArray first = file.read(std::min<qint64>(4096, size));
    if (!file.seek(std::max<qint64>(0, size - 4096))) return {};
    const QByteArray last = file.read(std::min<qint64>(4096, size));
    if (first.size() != std::min<qint64>(4096, size) || last.size() != first.size()) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(info.canonicalFilePath().toUtf8());
    hash.addData(QByteArray::number(size));
    hash.addData(QByteArray::number(info.lastModified().toMSecsSinceEpoch()));
    hash.addData(first);
    hash.addData(last);
    return hash.result();
}

bool loadWaveformIndexCache(QFile& source,
                            const QByteArray& signature,
                            VaporView::Ground::SessionWaveformCatalog& catalog)
{
    if (signature.isEmpty()) return false;
    QFile cache(source.fileName() + QStringLiteral(".vvidx"));
    if (!VaporView::isContainedWritePath(catalog.sessionDirectory, cache.fileName()) ||
        !cache.open(QIODevice::ReadOnly) || cache.size() < 76 || cache.size() > kMaxWaveformIndexCacheBytes) return false;
    const QByteArray bytes = cache.readAll();
    if (bytes.size() < 72 || bytes.first(8) != kWaveformIndexMagic || bytes.mid(8, 32) != signature) return false;
    const QByteArray body = bytes.mid(72);
    if (QCryptographicHash::hash(body, QCryptographicHash::Sha256) != bytes.mid(40, 32)) return false;
    QDataStream stream(body);
    stream.setVersion(QDataStream::Qt_6_0);
    quint32 count = 0;
    stream >> count;
    if (stream.status() != QDataStream::Ok ||
        count > static_cast<quint64>(source.size()) / 48 ||
        static_cast<quint64>(count) * 24 != static_cast<quint64>(stream.device()->bytesAvailable())) return false;
    QVector<VaporView::Ground::SessionRawTcpWaveFrame> frames;
    frames.reserve(static_cast<qsizetype>(count));
    quint64 previousEnd = VaporView::SessionRawDat::kFileHeaderSize +
        VaporView::SessionRawDat::kRecordHeaderSize + VaporView::SessionRawDat::kWaveformPayloadPrefixSize;
    const quint64 sourceSize = static_cast<quint64>(source.size());
    for (quint32 index = 0; index < count; ++index)
    {
        VaporView::Ground::SessionRawTcpWaveFrame frame;
        quint32 encoding = 0;
        stream >> frame.harmonicPayloadOffset >> frame.harmonicPayloadSize >> frame.timestampUs >> encoding;
        if (stream.status() != QDataStream::Ok || frame.harmonicPayloadSize == 0 ||
            frame.harmonicPayloadSize > VaporView::SessionRawDat::kMaxPayloadSize ||
            frame.harmonicPayloadSize % kFloatBytes != 0 ||
            frame.harmonicPayloadOffset < previousEnd || frame.harmonicPayloadOffset > sourceSize ||
            frame.harmonicPayloadSize > sourceSize - frame.harmonicPayloadOffset ||
            encoding > static_cast<quint32>(VaporView::TcpFloatEncoding::WordSwappedLittleEndian)) return false;
        previousEnd = frame.harmonicPayloadOffset + frame.harmonicPayloadSize;
        frame.filename = source.fileName();
        frame.floatEncoding = static_cast<VaporView::TcpFloatEncoding>(encoding);
        frames.push_back(std::move(frame));
    }
    catalog.rawTcpFrames = std::move(frames);
    if (catalog.pointsPerFrame <= 0 && !catalog.rawTcpFrames.isEmpty())
        catalog.pointsPerFrame = static_cast<int>(catalog.rawTcpFrames.first().harmonicPayloadSize / kFloatBytes);
    return true;
}

void writeWaveformIndexCache(QFile& source,
                             const QByteArray& signature,
                             const VaporView::Ground::SessionWaveformCatalog& catalog,
                             const QString& warning)
{
    const QString path = source.fileName() + QStringLiteral(".vvidx");
    // Recovery and sequence warnings must be checked again on each open.
    if (signature.isEmpty() || !warning.isEmpty() || !catalog.fpgaChoices.isEmpty() || VaporView::settingsWritesSuspended() ||
        !VaporView::isContainedWritePath(catalog.sessionDirectory, path) ||
        catalog.rawTcpFrames.size() * 24 + 76 > kMaxWaveformIndexCacheBytes ||
        waveformSourceSignature(source) != signature) return;
    QByteArray body;
    QDataStream stream(&body, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << static_cast<quint32>(catalog.rawTcpFrames.size());
    for (const auto& frame : catalog.rawTcpFrames)
        stream << frame.harmonicPayloadOffset << frame.harmonicPayloadSize << frame.timestampUs
               << static_cast<quint32>(frame.floatEncoding);
    if (stream.status() != QDataStream::Ok || body.size() + 72 > kMaxWaveformIndexCacheBytes) return;
    QSaveFile cache(path);
    if (!cache.open(QIODevice::WriteOnly)) return;
    const QByteArray bytes = kWaveformIndexMagic + signature +
        QCryptographicHash::hash(body, QCryptographicHash::Sha256) + body;
    if (cache.write(bytes) == bytes.size()) cache.commit();
}

UnifiedRawCatalogResult loadUnifiedRawCatalog(
    const QString& filename,
    VaporView::Ground::SessionWaveformCatalog& catalog,
    const VaporView::Ground::SessionWaveformRepository::ProgressCallback& progress,
    bool readOnly)
{
    UnifiedRawCatalogResult result;
    if (filename.isEmpty() || !QFileInfo::exists(filename))
    {
        return result;
    }
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
    {
        result.status = UnifiedRawCatalogStatus::Error;
        result.error = QStringLiteral("Failed to open raw TCP wave file: %1").arg(filename);
        return result;
    }

    const QByteArray signature = readOnly ? QByteArray() : waveformSourceSignature(file);
    if (loadWaveformIndexCache(file, signature, catalog))
    {
        result.status = UnifiedRawCatalogStatus::Loaded;
        if (progress) progress(static_cast<quint64>(file.size()), static_cast<quint64>(file.size()));
        return result;
    }
    VaporView::SessionRawDat::RawScanOptions scanOptions;
    scanOptions.expectedSourceId = VaporView::SessionRawDat::kSourceWaveform;
    scanOptions.progress = progress;
    const VaporView::SessionRawDat::RawScanResult scanResult =
        VaporView::SessionRawDat::scan(file, scanOptions);
    if (scanResult.status == VaporView::SessionRawDat::RawReadStatus::NotUnifiedFormat)
    {
        result.status = UnifiedRawCatalogStatus::NotUnified;
        result.error = QStringLiteral("Raw TCP wave file is not unified raw DAT: %1").arg(filename);
        return result;
    }
    if (!scanResult.success())
    {
        result.status = UnifiedRawCatalogStatus::Error;
        result.error = QStringLiteral("%1: %2").arg(scanResult.error, filename);
        return result;
    }
    result.status = UnifiedRawCatalogStatus::Loaded;
    result.warning = scanResult.warning;

    for (const VaporView::SessionRawDat::RawRecordIndex& record : scanResult.records)
    {
        const auto& header = record.header;
        if (header.recordType == VaporView::SessionRawDat::kRecordTypeAdc) {
            VaporView::Session::AdcLayout layout;
            if (!file.seek(qint64(record.payloadOffset)) || !VaporView::Session::parseAdcHeader(
                    file.read(VaporView::Session::kAdcHeaderSize), header.payloadSize, layout)) {
                result.status = UnifiedRawCatalogStatus::Error;
                result.error = QStringLiteral("Invalid ADC waveform header"); return result;
            }
            if (layout.channel != 0x20) continue;
            auto choice = std::find_if(catalog.fpgaChoices.begin(), catalog.fpgaChoices.end(),
                [&](const auto& c) { return c.source == layout.channel; });
            if (choice == catalog.fpgaChoices.end()) {
                catalog.fpgaChoices.push_back({layout.channel, 0, QStringLiteral("ADC%1 / RAW").arg(layout.channel - 0x20), {}, int(layout.points), {}});
                choice = catalog.fpgaChoices.end() - 1;
            }
            choice->timestampsUs.append(header.hostTimestampUs);
            choice->sampleFrames.push_back({filename, record.payloadOffset, header.payloadSize, header.hostTimestampUs,
                VaporView::TcpFloatEncoding::Unknown, false, header.sequence, true});
            continue;
        }
        if (header.recordType == VaporView::SessionRawDat::kRecordTypeHarmonicPair) {
            VaporView::Session::HarmonicLayout layout;
            if (!file.seek(qint64(record.payloadOffset)) ||
                !VaporView::Session::parseHarmonicLayout(file.read(VaporView::Session::kHarmonicHeaderSize), header.payloadSize, layout)) {
                result.status = UnifiedRawCatalogStatus::Error;
                result.error = QStringLiteral("Failed to read harmonic metadata: %1").arg(filename);
                return result;
            }
            if (layout.channel != 0x30) continue;
            for (const int component : {6, 0, 1}) {
                auto choice = std::find_if(catalog.fpgaChoices.begin(), catalog.fpgaChoices.end(),
                    [&](const auto& c) { return c.source == layout.channel && c.component == component; });
                if (choice == catalog.fpgaChoices.end()) {
                    catalog.fpgaChoices.push_back({layout.channel, component,
                        QStringLiteral("DLIA%1 / %2").arg(layout.channel - 0x30).arg(component == 6 ? "H2/mean(H1)" : component == 0 ? "H2" : "H1"),
                        {}, int(layout.originalPoints), {}});
                    choice = catalog.fpgaChoices.end() - 1;
                }
                choice->timestampsUs.append(header.hostTimestampUs);
                choice->sampleFrames.push_back({filename, record.payloadOffset, header.payloadSize,
                    header.hostTimestampUs, VaporView::TcpFloatEncoding::Unknown, true, header.sequence});
            }
            continue;
        }
        if ((header.flags & VaporView::SessionRawDat::kWaveformCombinedPayloadFlag) != 0 &&
            header.payloadSize >= sizeof(quint32) * 2)
        {
            if (record.waveformHarmonicSize > 0 && record.waveformHarmonicSize % kFloatBytes != 0)
            {
                result.status = UnifiedRawCatalogStatus::Error;
                result.error = QStringLiteral("Invalid raw TCP wave harmonic payload size %1 at offset %2: %3")
                                   .arg(record.waveformHarmonicSize)
                                   .arg(record.recordOffset)
                                   .arg(filename);
                return result;
            }
            if (record.waveformHarmonicSize > 0)
            {
                VaporView::Ground::SessionRawTcpWaveFrame frame;
                frame.filename = filename;
                frame.harmonicPayloadOffset = record.payloadOffset + record.waveformHarmonicOffset;
                frame.harmonicPayloadSize = record.waveformHarmonicSize;
                frame.timestampUs = header.hostTimestampUs;
                frame.floatEncoding = scanResult.fileHeader.version == 1u
                    ? VaporView::TcpFloatEncoding::Unknown
                    : VaporView::tcpFloatEncodingFromRawDatFlags(header.flags);
                catalog.rawTcpFrames.push_back(std::move(frame));
                if (catalog.pointsPerFrame <= 0)
                {
                    catalog.pointsPerFrame = static_cast<int>(record.waveformHarmonicSize / kFloatBytes);
                }
            }
        }
    }
    if (!catalog.fpgaChoices.isEmpty() && !catalog.rawTcpFrames.isEmpty()) {
        VaporView::Ground::SessionFpgaWaveformChoice direct;
        direct.label = QStringLiteral("TCP / harmonic"); direct.sampleFrames = catalog.rawTcpFrames;
        direct.pointsPerFrame = catalog.pointsPerFrame;
        for (const auto& frame : direct.sampleFrames) direct.timestampsUs.append(frame.timestampUs);
        catalog.fpgaChoices.push_back(std::move(direct));
    }
    std::stable_sort(catalog.fpgaChoices.begin(), catalog.fpgaChoices.end(), [](const auto& a, const auto& b) {
        return a.source == b.source ? (a.component == 6 ? 0 : a.component + 1) < (b.component == 6 ? 0 : b.component + 1)
                                    : a.source < b.source;
    });
    writeWaveformIndexCache(file, signature, catalog, result.warning);
    return result;
}

bool loadIndexedCatalog(const VaporView::Ground::SessionMetadata& metadata,
                        VaporView::Ground::SessionWaveformCatalog& catalog,
                        QString& error, bool readOnly)
{
    if (metadata.waveformIndexFilename.isEmpty() ||
        !QFileInfo::exists(metadata.waveformIndexFilename))
    {
        return true;
    }
    QFile file(metadata.waveformIndexFilename);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        error = QStringLiteral("Failed to open waveform index: %1")
                    .arg(metadata.waveformIndexFilename);
        return false;
    }

    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    if (stream.atEnd())
    {
        return true;
    }
    const QStringList headers = parseCsvLine(stream.readLine());
    const int hostTimeIndex = findHeaderIndex(headers, {QStringLiteral("host_time_us")});
    const int epsilonTimeIndex = findHeaderIndex(headers, {QStringLiteral("epsilon_time_us")});
    const int pointCountIndex = findHeaderIndex(headers, {QStringLiteral("point_count")});
    const int filenameIndex = findHeaderIndex(headers, {QStringLiteral("filename")});
    if ((hostTimeIndex < 0 && epsilonTimeIndex < 0) || pointCountIndex < 0 || filenameIndex < 0)
    {
        error = QStringLiteral("Invalid waveform index header: %1")
                    .arg(metadata.waveformIndexFilename);
        return false;
    }

    const QDir sessionDir(metadata.sessionDirectory);
    while (!stream.atEnd())
    {
        const QString line = stream.readLine();
        if (line.trimmed().isEmpty())
        {
            continue;
        }
        const QStringList fields = parseCsvLine(line);
        bool timeOk = false;
        bool countOk = false;
        const quint64 timestampUs = csvValueAt(
            fields,
            hostTimeIndex >= 0 ? hostTimeIndex : epsilonTimeIndex).toULongLong(&timeOk);
        const quint32 pointCount = csvValueAt(fields, pointCountIndex).toUInt(&countOk);
        const QString relativeFilename = csvValueAt(fields, filenameIndex).trimmed();
        if (!timeOk || !countOk || pointCount == 0 || relativeFilename.isEmpty())
        {
            if (readOnly) {
                error = QStringLiteral("Invalid waveform index row: %1").arg(metadata.waveformIndexFilename);
                return false;
            }
            continue;
        }

        const QString absolutePath = sessionDir.filePath(relativeFilename);
        const QFileInfo info(absolutePath);
        const quint64 expectedBytes = static_cast<quint64>(pointCount) * kFloatBytes;
        if (!info.isFile() || info.size() < 0 || static_cast<quint64>(info.size()) < expectedBytes ||
            (readOnly && (!VaporView::isContainedWritePath(metadata.sessionDirectory, absolutePath) ||
                          expectedBytes > VaporView::SessionRawDat::kMaxPayloadSize)))
        {
            if (readOnly) {
                error = QStringLiteral("Missing, truncated or invalid indexed waveform: %1").arg(relativeFilename);
                return false;
            }
            continue;
        }
        catalog.indexedFrames.push_back({absolutePath, timestampUs, pointCount});
    }
    if (!catalog.indexedFrames.isEmpty() && catalog.pointsPerFrame <= 0)
    {
        catalog.pointsPerFrame = static_cast<int>(catalog.indexedFrames.first().pointCount);
    }
    return true;
}

void loadLegacyCatalog(const VaporView::Ground::SessionMetadata& metadata,
                       VaporView::Ground::SessionWaveformCatalog& catalog,
                       const VaporView::Ground::SessionWaveformRepository::ProgressCallback& progress)
{
    QDir directory(metadata.waveformDirectory);
    if (!directory.exists() || catalog.pointsPerFrame <= 0)
    {
        return;
    }
    const QStringList files = directory.entryList(
        {QStringLiteral("*.dat")},
        QDir::Files,
        QDir::Name);
    const quint64 frameBytes = kTimestampBytes +
        static_cast<quint64>(catalog.pointsPerFrame) * kFloatBytes;
    for (int fileIndex = 0; fileIndex < files.size(); ++fileIndex)
    {
        const QString absolutePath = directory.filePath(files.at(fileIndex));
        const QFileInfo info(absolutePath);
        if (frameBytes == 0 || info.size() < static_cast<qint64>(frameBytes))
        {
            continue;
        }
        const quint64 frameCount = static_cast<quint64>(info.size()) / frameBytes;
        if (frameCount == 0)
        {
            continue;
        }
        catalog.legacySegments.push_back({absolutePath, catalog.frameCount, frameCount});
        catalog.frameCount += frameCount;
        if (progress && (fileIndex + 1) % 20 == 0)
        {
            progress(static_cast<quint64>(fileIndex + 1), static_cast<quint64>(files.size()));
        }
    }
}

}  // namespace

namespace VaporView::Ground
{
QString SessionFpgaWaveformChoice::displayLabel(bool english) const
{
    if (!source) return label; // Direct TCP data has no FPGA optical channel.
    return label + QStringLiteral(" · ") + WaterCalibrationUnits::opticalChannel(source & 1, english);
}


quint64 SessionWaveformCatalog::sessionFrameCount() const
{
    if (fpgaChoices.isEmpty()) return frameCount;
    QMap<quint16, quint64> counts;
    for (const auto &choice : fpgaChoices)
        counts[choice.source] = std::max(counts.value(choice.source), quint64(choice.timestampsUs.size()));
    quint64 total = 0;
    for (const auto count : counts) total += count;
    return total;
}

bool SessionWaveformCatalog::isEmpty() const
{
    return fpgaTimestampsUs.isEmpty() && rawTcpFrames.isEmpty() && indexedFrames.isEmpty() && legacySegments.isEmpty();
}

int SessionWaveformCatalog::sourceFileCount() const
{
    if (!fpgaTimestampsUs.isEmpty()) return 1;
    if (!rawTcpFrames.isEmpty())
    {
        return 1;
    }
    return !indexedFrames.isEmpty() ? indexedFrames.size() : legacySegments.size();
}

QString SessionWaveformCatalog::sourceFilename(quint64 frameIndex) const
{
    if (!fpgaTimestampsUs.isEmpty())
        return frameIndex<quint64(fpgaTimestampsUs.size())?waveformRawFilename:QString();
    if (!rawTcpFrames.isEmpty())
    {
        return frameIndex < static_cast<quint64>(rawTcpFrames.size())
            ? rawTcpFrames.at(static_cast<int>(frameIndex)).filename
            : QString();
    }
    if (!indexedFrames.isEmpty())
    {
        return frameIndex < static_cast<quint64>(indexedFrames.size())
            ? indexedFrames.at(static_cast<int>(frameIndex)).filename
            : QString();
    }
    const auto it = std::find_if(
        legacySegments.cbegin(),
        legacySegments.cend(),
        [frameIndex](const SessionWaveformSegment& segment) {
            return frameIndex >= segment.startFrame &&
                frameIndex < segment.startFrame + segment.frameCount;
        });
    return it == legacySegments.cend() ? QString() : it->filename;
}

SessionWaveformCatalogResult SessionWaveformRepository::loadCatalog(
    const SessionMetadata& metadata,
    const ProgressCallback& progress,
    bool readOnly)
{
    SessionWaveformCatalogResult result;
    result.catalog.sessionDirectory = metadata.sessionDirectory;
    result.catalog.waveformPeaksCsvFilename = metadata.waveformPeaksCsvFilename;
    result.catalog.waveformRawFilename = metadata.waveformRawFilename;
    result.catalog.pointsPerFrame = metadata.waveformPointsPerFrame;

    const auto rawResult = loadUnifiedRawCatalog(metadata.waveformRawFilename, result.catalog, progress, readOnly);
    if (rawResult.status == UnifiedRawCatalogStatus::Error) { result.error = rawResult.error; return result; }
    if (rawResult.status == UnifiedRawCatalogStatus::Loaded &&
        (!result.catalog.rawTcpFrames.isEmpty() || !result.catalog.fpgaChoices.isEmpty())) {
        if (!result.catalog.fpgaChoices.isEmpty()) {
            selectFpgaWaveform(result.catalog, 0);
            // Count the feature index itself: a missing/partial CSV must not inherit waveform counts.
            const auto context = Session::loadSessionPathContext(metadata.sessionDirectory);
            QFile csv(Session::resolveSessionPath(context, Session::SessionFileKind::WaveformFeaturesCsv).absolutePath);
            if (csv.open(QIODevice::ReadOnly)) {
                const auto headers = csv.readLine().trimmed().split(',');
                const auto channel = headers.indexOf("channel_id");
                const auto source = headers.indexOf("source");
                if (channel >= 0 && source >= 0) {
                    std::array<quint64, 2> counts{};
                    while (!csv.atEnd()) {
                        const auto line = csv.readLine();
                        if (!line.endsWith('\n')) break;
                        const auto fields = line.trimmed().split(',');
                        if (fields.size() != headers.size() || fields[source] != "fpga") continue;
                        const int id = fields[channel].toInt();
                        if (id == 0x30) ++counts[0];
                    }
                    if (csv.error() == QFileDevice::NoError) result.catalog.recordedPeaks = counts;
                }
            }
        }
        else result.catalog.frameCount = result.catalog.rawTcpFrames.size();
        result.success = true; result.warning = rawResult.warning; return result;
    }

    const QString fpgaPath=VaporView::Session::FpgaSessionArchive::rawPath(metadata.sessionDirectory);
    if (QFileInfo::exists(fpgaPath)) {
        auto cacheDirectory = std::make_shared<QTemporaryDir>();
        QFile cacheFile(cacheDirectory->filePath(QStringLiteral("fpga_samples.dat")));
        if (!cacheDirectory->isValid() || !cacheFile.open(QIODevice::WriteOnly)) {
            result.error = QStringLiteral("Failed to create FPGA waveform sample cache");
            return result;
        }
        QMap<int,QVector<quint64>> timestamps;
        QMap<int,int> points;
        QMap<int,QVector<SessionRawTcpWaveFrame>> sampleFrames;
        bool cacheWriteFailed = false;
        if (!VaporView::Session::FpgaSessionArchive::waveforms(metadata.sessionDirectory,
            [&](quint64 host,const auto& wave) {
                if (wave.source != 0x20 && wave.source != 0x30) return true;
                const QVector<int> components = wave.source < 0x30 ? QVector<int>{0}
                    : wave.format == 0 ? QVector<int>{6,0,1} : QVector<int>{6,0,1,2,3,4,5};
                for(int component : components) {
                    const int key=wave.source*16+component;
                    const auto samples = fpgaSamples(wave, component);
                    QByteArray payload(samples.size() * sizeof(float), Qt::Uninitialized);
                    for (qsizetype i = 0; i < samples.size(); ++i) {
                        quint32 bits;
                        std::memcpy(&bits, &samples.at(i), sizeof(bits));
                        qToLittleEndian(bits, payload.data() + i * sizeof(float));
                    }
                    const quint64 offset = static_cast<quint64>(cacheFile.pos());
                    if (cacheFile.write(payload) != payload.size()) {
                        cacheWriteFailed = true;
                        return false;
                    }
                    sampleFrames[key].push_back({cacheFile.fileName(), offset,
                        static_cast<quint32>(payload.size()), host, TcpFloatEncoding::LittleEndian});
                    timestamps[key].push_back(host);points[key]=int(wave.totalPoints);
                }
                return true;
            },&result.error)) return result;
        if (cacheWriteFailed || !cacheFile.flush()) {
            result.error = QStringLiteral("Failed to write FPGA waveform sample cache");
            return result;
        }
        cacheFile.close();
        // Preserve a separate timeline for every available source/component.
        for (quint16 source:{0x30,0x20}) {
            const QStringList components{"H2","H1","I1","Q1","I2","Q2","H2/mean(H1)"};
            const QVector<int> order = source < 0x30 ? QVector<int>{0} : QVector<int>{6,0,1,2,3,4,5};
            for(int c : order) {
                const int key=source*16+c;if(timestamps.value(key).isEmpty())continue;
                result.catalog.fpgaChoices.push_back({source,c,
                    (source<0x30?QString("ADC%1 / RAW").arg(source-0x20):QString("DLIA%1 / %2").arg(source-0x30).arg(components[c])),
                    timestamps.take(key),points.value(key),sampleFrames.take(key)});
            }
        }
        if(!result.catalog.fpgaChoices.isEmpty()) {
            result.catalog.fpgaSampleCache = std::move(cacheDirectory);
            selectFpgaWaveform(result.catalog,0);
            result.catalog.waveformRawFilename=fpgaPath;
            result.catalog.frameCount=quint64(result.catalog.fpgaTimestampsUs.size());
            result.success=true;
            if (progress) progress(result.catalog.frameCount,result.catalog.frameCount);
            return result;
        }
    }

    if (rawResult.status == UnifiedRawCatalogStatus::Loaded)
    {
        result.catalog.frameCount = static_cast<quint64>(result.catalog.rawTcpFrames.size());
        result.success = true;
        result.warning = rawResult.warning;
        return result;
    }
    if (rawResult.status == UnifiedRawCatalogStatus::Error)
    {
        result.error = rawResult.error;
        return result;
    }
    result.catalog.rawTcpFrames.clear();

    QString indexError;
    if (loadIndexedCatalog(metadata, result.catalog, indexError, readOnly) &&
        !result.catalog.indexedFrames.isEmpty())
    {
        result.catalog.frameCount = static_cast<quint64>(result.catalog.indexedFrames.size());
        result.success = true;
        return result;
    }
    result.catalog.indexedFrames.clear();

    if (readOnly && !indexError.isEmpty()) {
        result.error = indexError;
        return result;
    }
    loadLegacyCatalog(metadata, result.catalog, progress);
    if (!result.catalog.legacySegments.isEmpty())
    {
        result.success = true;
        return result;
    }

    if (!indexError.isEmpty())
    {
        result.error = indexError;
        return result;
    }
    if (rawResult.status == UnifiedRawCatalogStatus::NotUnified &&
        !QFileInfo::exists(metadata.waveformDirectory))
    {
        result.error = rawResult.error;
        return result;
    }
    result.success = true;
    return result;
}

bool SessionWaveformRepository::selectFpgaWaveform(SessionWaveformCatalog& catalog,int choice)
{
    if(choice<0 || choice>=catalog.fpgaChoices.size())return false;
    const auto& c=catalog.fpgaChoices[choice];
    if (c.source && c.source != 0x20 && c.source != 0x30) return false;
    catalog.fpgaSource=c.source;catalog.fpgaComponent=c.component;
    catalog.fpgaTimestampsUs=c.timestampsUs;catalog.pointsPerFrame=c.pointsPerFrame;catalog.frameCount=c.timestampsUs.size();
    catalog.rawTcpFrames = c.sampleFrames;
    return true;
}

SessionWaveformFrameResult SessionWaveformRepository::readFrame(
    const SessionWaveformCatalog& catalog,
    quint64 frameIndex)
{
    SessionWaveformFrameResult result;
    if (frameIndex >= catalog.frameCount)
    {
        result.error = QStringLiteral("Waveform frame index is out of range");
        return result;
    }

    if (!catalog.rawTcpFrames.isEmpty())
    {
        const SessionRawTcpWaveFrame& frame = catalog.rawTcpFrames.at(static_cast<int>(frameIndex));
        QFile file(frame.filename);
        if (!file.open(QIODevice::ReadOnly) ||
            !file.seek(static_cast<qint64>(frame.harmonicPayloadOffset)))
        {
            result.error = QStringLiteral("Failed to read raw TCP wave file: %1").arg(frame.filename);
            return result;
        }
        const QByteArray payload = file.read(static_cast<qint64>(frame.harmonicPayloadSize));
        if (frame.adc) {
            QVector<double> samples;
            result.success = VaporView::Session::decodeAdc(payload, samples);
            if (!result.success) result.error = QStringLiteral("Invalid ADC waveform");
            result.samples = QVector<float>(samples.cbegin(), samples.cend());
            result.timestampUs = frame.timestampUs; result.sourceFilename = frame.filename;
            return result;
        }
        if (frame.harmonicPair) {
            result.samples = VaporView::Session::harmonicSamples(payload, catalog.fpgaComponent);
            result.timestampUs = frame.timestampUs; result.sourceFilename = frame.filename;
            result.success = payload.size() == frame.harmonicPayloadSize && !result.samples.isEmpty();
            if (!result.success) result.error = QStringLiteral("Incomplete harmonic frame: %1").arg(frame.filename);
            return result;
        }
        if (payload.size() != static_cast<qsizetype>(frame.harmonicPayloadSize) ||
            payload.size() % static_cast<qsizetype>(kFloatBytes) != 0)
        {
            result.error = QStringLiteral("Incomplete raw TCP wave frame: %1").arg(frame.filename);
            return result;
        }
        const TcpFloatEncoding encoding = frame.floatEncoding == TcpFloatEncoding::Unknown
            ? autoDetectTcpFloatEncoding(payload)
            : frame.floatEncoding;
        result.samples = decodeTcpFloatPayload(payload, encoding);
        result.timestampUs = frame.timestampUs;
        result.sourceFilename = catalog.fpgaSource ? catalog.waveformRawFilename : frame.filename;
        result.success = true;
        return result;
    }

    if (!catalog.indexedFrames.isEmpty())
    {
        const SessionIndexedWaveformFrame& frame = catalog.indexedFrames.at(static_cast<int>(frameIndex));
        QFile file(frame.filename);
        if (!file.open(QIODevice::ReadOnly))
        {
            result.error = QStringLiteral("Failed to read indexed waveform file: %1").arg(frame.filename);
            return result;
        }
        const quint64 sampleBytes = static_cast<quint64>(frame.pointCount) * kFloatBytes;
        const QByteArray payload = file.read(static_cast<qint64>(sampleBytes));
        if (payload.size() != static_cast<qsizetype>(sampleBytes))
        {
            result.error = QStringLiteral("Incomplete indexed waveform file: %1").arg(frame.filename);
            return result;
        }
        result.samples = decodeTcpFloatPayload(payload, TcpFloatEncoding::LittleEndian);
        result.timestampUs = frame.timestampUs;
        result.sourceFilename = frame.filename;
        result.success = true;
        return result;
    }

    const auto segmentIt = std::find_if(
        catalog.legacySegments.cbegin(),
        catalog.legacySegments.cend(),
        [frameIndex](const SessionWaveformSegment& segment) {
            return frameIndex >= segment.startFrame &&
                frameIndex < segment.startFrame + segment.frameCount;
        });
    if (segmentIt == catalog.legacySegments.cend() || catalog.pointsPerFrame <= 0)
    {
        result.error = QStringLiteral("Legacy waveform frame is not indexed");
        return result;
    }

    const quint64 frameBytes = kTimestampBytes +
        static_cast<quint64>(catalog.pointsPerFrame) * kFloatBytes;
    const quint64 offset = (frameIndex - segmentIt->startFrame) * frameBytes;
    QFile file(segmentIt->filename);
    if (!file.open(QIODevice::ReadOnly) ||
        offset > static_cast<quint64>(std::numeric_limits<qint64>::max()) ||
        !file.seek(static_cast<qint64>(offset)))
    {
        result.error = QStringLiteral("Failed to read waveform file: %1").arg(segmentIt->filename);
        return result;
    }
    const QByteArray block = file.read(static_cast<qint64>(frameBytes));
    if (block.size() != static_cast<qsizetype>(frameBytes))
    {
        result.error = QStringLiteral("Incomplete waveform frame: %1").arg(segmentIt->filename);
        return result;
    }
    quint64 timestampLe = 0;
    std::memcpy(&timestampLe, block.constData(), sizeof(timestampLe));
    result.timestampUs = qFromLittleEndian(timestampLe);
    result.samples = decodeTcpFloatPayload(
        block.sliced(static_cast<qsizetype>(kTimestampBytes)),
        TcpFloatEncoding::LittleEndian);
    result.sourceFilename = segmentIt->filename;
    result.success = true;
    return result;
}

SessionWaveformPeakSeriesResult SessionWaveformRepository::loadCachedPeakSeries(
    const SessionWaveformCatalog& catalog)
{
    SessionWaveformPeakSeriesResult result;
    if (catalog.fpgaSource) {
        if (catalog.fpgaComponent != 6 || catalog.rawTcpFrames.isEmpty() || !catalog.rawTcpFrames.first().harmonicPair) return result;
        const auto features = SessionWaveformFeatures::read(catalog.sessionDirectory);
        if (!features.success) { result.error = features.error; return result; }
        qsizetype index = 0;
        for (const auto& feature : features.records) {
            if (feature.channel != catalog.fpgaSource) continue;
            if (index >= catalog.rawTcpFrames.size()) return {};
            const auto& frame = catalog.rawTcpFrames[index++];
            if (feature.waveformSequence != frame.waveformSequence || feature.hostTimeUs != frame.timestampUs) return {};
            result.timestampsUs.append(feature.hostTimeUs);
            result.peakValues.append(feature.invalidReason().isEmpty() ? float(feature.peak) : std::numeric_limits<float>::quiet_NaN());
        }
        result.success = index == catalog.rawTcpFrames.size();
        return result;
    }
    if (catalog.waveformPeaksCsvFilename.isEmpty() ||
        !QFileInfo::exists(catalog.waveformPeaksCsvFilename))
    {
        result.error = QStringLiteral("Waveform peak index is unavailable");
        return result;
    }
    QFile file(catalog.waveformPeaksCsvFilename);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        result.error = QStringLiteral("Failed to open waveform peak index: %1")
                           .arg(catalog.waveformPeaksCsvFilename);
        return result;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    if (stream.atEnd())
    {
        result.error = QStringLiteral("Waveform peak index is empty");
        return result;
    }

    const QStringList headers = parseCsvLine(stream.readLine());
    const int hostTimeIndex = findHeaderIndex(
        headers,
        {QStringLiteral("host_time_us"), QStringLiteral("timestamp_us")});
    const int peakValueIndex = findHeaderIndex(
        headers,
        {QStringLiteral("peak_value"), QStringLiteral("peak")});
    const int searchStartIndex = findHeaderIndex(headers, {QStringLiteral("search_start_index")});
    const int searchEndIndex = findHeaderIndex(headers, {QStringLiteral("search_end_index")});
    if (hostTimeIndex < 0 || peakValueIndex < 0)
    {
        result.error = QStringLiteral("Invalid waveform peak index header");
        return result;
    }

    while (!stream.atEnd())
    {
        const QString line = stream.readLine();
        if (line.trimmed().isEmpty())
        {
            continue;
        }
        const QStringList fields = parseCsvLine(line);
        if (searchStartIndex >= 0)
        {
            bool ok = false;
            const int rowStart = csvValueAt(fields, searchStartIndex).toInt(&ok);
            if (ok && rowStart != 0)
            {
                result.error = QStringLiteral("Cached peak search range is incompatible");
                return result;
            }
        }
        if (searchEndIndex >= 0)
        {
            bool ok = false;
            const int rowEnd = csvValueAt(fields, searchEndIndex).toInt(&ok);
            if (ok && rowEnd > 0)
            {
                result.error = QStringLiteral("Cached peak search range is incompatible");
                return result;
            }
        }
        bool timestampOk = false;
        const quint64 timestampUs = csvValueAt(fields, hostTimeIndex).toULongLong(&timestampOk);
        if (!timestampOk)
        {
            continue;
        }
        const QString peakText = csvValueAt(fields, peakValueIndex).trimmed();
        bool peakOk = false;
        const float peak = peakText.toFloat(&peakOk);
        result.timestampsUs.push_back(timestampUs);
        result.peakValues.push_back(peakText.isEmpty() || !peakOk
            ? std::numeric_limits<float>::quiet_NaN()
            : peak);
    }
    if (result.peakValues.isEmpty() ||
        (catalog.frameCount > 0 &&
         static_cast<quint64>(result.peakValues.size()) != catalog.frameCount))
    {
        result.timestampsUs.clear();
        result.peakValues.clear();
        result.error = QStringLiteral("Waveform peak index frame count is incompatible");
        return result;
    }
    result.success = true;
    return result;
}

void SessionWaveformRepository::cancelPeakSeriesTask(
    const std::shared_ptr<std::atomic_bool>& cancelFlag)
{
    if (cancelFlag)
    {
        const std::lock_guard lock(peakCacheWriteMutex());
        cancelFlag->store(true, std::memory_order_release);
    }
}

bool SessionWaveformRepository::writeCachedPeakSeries(
    const SessionWaveformCatalog& catalog,
    const QVector<quint64>& timestampsUs,
    const QVector<float>& peakValues,
    const std::shared_ptr<std::atomic_bool>& cancelFlag)
{
    if(catalog.fpgaSource)return false;
    if (catalog.waveformPeaksCsvFilename.isEmpty() || timestampsUs.isEmpty() ||
        timestampsUs.size() != peakValues.size())
    {
        return false;
    }
    const QString cacheRelative = QDir::fromNativeSeparators(QDir(catalog.sessionDirectory)
        .relativeFilePath(catalog.waveformPeaksCsvFilename));
    if ((cacheRelative != QStringLiteral("raw/waveform_peaks.csv") &&
         cacheRelative != QStringLiteral("raw/tcp_wave_peaks.csv")) ||
        !VaporView::isContainedWritePath(catalog.sessionDirectory, catalog.waveformPeaksCsvFilename))
    {
        return false;
    }
    const std::lock_guard lock(peakCacheWriteMutex());
    if (VaporView::settingsWritesSuspended() ||
        (cancelFlag && cancelFlag->load(std::memory_order_acquire)))
    {
        return false;
    }
    const QFileInfo info(catalog.waveformPeaksCsvFilename);
    if (!QDir().mkpath(info.absolutePath()))
    {
        return false;
    }
    QSaveFile file(catalog.waveformPeaksCsvFilename);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return false;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << "host_time_us,peak_value,peak_index,point_count,search_start_index,search_end_index\n";
    for (int index = 0; index < timestampsUs.size(); ++index)
    {
        stream << timestampsUs.at(index) << ',';
        if (std::isfinite(peakValues.at(index)))
        {
            stream << QString::number(static_cast<double>(peakValues.at(index)), 'g', 9);
        }
        stream << ",-1," << catalog.pointsPerFrame << ",0,0\n";
    }
    stream.flush();
    if (stream.status() != QTextStream::Ok ||
        VaporView::settingsWritesSuspended() ||
        (cancelFlag && cancelFlag->load(std::memory_order_acquire)))
    {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

SessionWaveformPeakSeriesResult SessionWaveformRepository::calculatePeakSeries(
    const SessionWaveformCatalog& catalog,
    int searchStartIndex,
    int searchEndIndex,
    const std::shared_ptr<std::atomic_bool>& cancelFlag,
    const ProgressCallback& progress)
{
    SessionWaveformPeakSeriesResult result;
    result.success = true;
    if (catalog.isEmpty())
    {
        return result;
    }

    QVector<PeakPayload> payloads;
    qsizetype chunkBytes = 0;
    quint64 completed = 0;
    auto flush = [&]() {
        appendPeakPayloads(payloads, result, cancelFlag);
        payloads.clear();
        chunkBytes = 0;
    };
    auto append = [&](PeakPayload payload) {
        chunkBytes += payload.payload.size();
        payloads.push_back(std::move(payload));
        if (chunkBytes >= kPeakPayloadChunkBytes)
        {
            flush();
        }
        ++completed;
        if (progress)
        {
            progress(completed, catalog.frameCount);
        }
    };
    auto fail = [&](const QString& filename) {
        result.success = false;
        result.error = filename;
    };

    if (!catalog.rawTcpFrames.isEmpty())
    {
        QFile file;
        QString openFilename;
        for (const SessionRawTcpWaveFrame& frame : catalog.rawTcpFrames)
        {
            if (isCancelled(cancelFlag))
            {
                break;
            }
            if (openFilename != frame.filename)
            {
                file.close();
                file.setFileName(frame.filename);
                if (!file.open(QIODevice::ReadOnly))
                {
                    fail(frame.filename);
                    break;
                }
                openFilename = frame.filename;
            }
            if (frame.harmonicPair || frame.adc) {
                if (!file.seek(qint64(frame.harmonicPayloadOffset))) { fail(frame.filename); break; }
                const auto payload = file.read(frame.harmonicPayloadSize);
                QVector<float> samples;
                if (frame.adc) {
                    QVector<double> adc;
                    if (!VaporView::Session::decodeAdc(payload, adc)) { fail(frame.filename); break; }
                    samples = QVector<float>(adc.cbegin(), adc.cend());
                } else samples = VaporView::Session::harmonicSamples(payload, catalog.fpgaComponent);
                if (payload.size() != frame.harmonicPayloadSize || samples.isEmpty()) { fail(frame.filename); break; }
                result.timestampsUs.append(frame.timestampUs);
                result.peakValues.append(peakValue(samples, searchStartIndex, searchEndIndex));
                if (progress) progress(++completed, catalog.frameCount);
                continue;
            }
            const int sampleCount = static_cast<int>(std::min<quint64>(
                frame.harmonicPayloadSize / kFloatBytes,
                static_cast<quint64>(std::numeric_limits<int>::max())));
            PeakPayload payload;
            payload.timestampUs = frame.timestampUs;
            payload.encoding = frame.floatEncoding;
            if (!readPeakPayload(
                    file,
                    frame.harmonicPayloadOffset,
                    sampleCount,
                    searchStartIndex,
                    searchEndIndex,
                    payload.payload))
            {
                fail(frame.filename);
                break;
            }
            append(std::move(payload));
        }
    }
    else if (!catalog.indexedFrames.isEmpty())
    {
        for (const SessionIndexedWaveformFrame& frame : catalog.indexedFrames)
        {
            if (isCancelled(cancelFlag))
            {
                break;
            }
            QFile file(frame.filename);
            PeakPayload payload;
            payload.timestampUs = frame.timestampUs;
            if (!file.open(QIODevice::ReadOnly) ||
                !readPeakPayload(
                    file,
                    0,
                    static_cast<int>(frame.pointCount),
                    searchStartIndex,
                    searchEndIndex,
                    payload.payload))
            {
                fail(frame.filename);
                break;
            }
            append(std::move(payload));
        }
    }
    else
    {
        const quint64 frameBytes = kTimestampBytes +
            static_cast<quint64>(catalog.pointsPerFrame) * kFloatBytes;
        for (const SessionWaveformSegment& segment : catalog.legacySegments)
        {
            QFile file(segment.filename);
            if (!file.open(QIODevice::ReadOnly))
            {
                fail(segment.filename);
                break;
            }
            for (quint64 localFrame = 0; localFrame < segment.frameCount; ++localFrame)
            {
                if (isCancelled(cancelFlag))
                {
                    break;
                }
                const quint64 offset = localFrame * frameBytes;
                if (offset > static_cast<quint64>(std::numeric_limits<qint64>::max()) ||
                    !file.seek(static_cast<qint64>(offset)))
                {
                    fail(segment.filename);
                    break;
                }
                quint64 timestampLe = 0;
                if (file.read(reinterpret_cast<char*>(&timestampLe), sizeof(timestampLe)) !=
                    static_cast<qint64>(sizeof(timestampLe)))
                {
                    fail(segment.filename);
                    break;
                }
                PeakPayload payload;
                payload.timestampUs = qFromLittleEndian(timestampLe);
                if (!readPeakPayload(
                        file,
                        offset + kTimestampBytes,
                        catalog.pointsPerFrame,
                        searchStartIndex,
                        searchEndIndex,
                        payload.payload))
                {
                    fail(segment.filename);
                    break;
                }
                append(std::move(payload));
            }
            if (!result.success || isCancelled(cancelFlag))
            {
                break;
            }
        }
    }

    if (result.success && !isCancelled(cancelFlag))
    {
        flush();
    }
    if (isCancelled(cancelFlag))
    {
        result.success = false;
        result.cancelled = true;
        result.timestampsUs.clear();
        result.peakValues.clear();
    }
    return result;
}

QVector<float> SessionWaveformRepository::applyPeakFilter(
    const QVector<float>& rawValues,
    const SessionPeakFilterSettings& settings)
{
    double lowerBound = -std::numeric_limits<double>::infinity();
    double upperBound = std::numeric_limits<double>::infinity();
    if (settings.mode == SessionPeakFilterMode::IqrOutlier)
    {
        QVector<double> finiteValues;
        finiteValues.reserve(rawValues.size());
        for (float value : rawValues)
        {
            if (std::isfinite(value))
            {
                finiteValues.push_back(value);
            }
        }
        if (finiteValues.size() >= 4)
        {
            std::sort(finiteValues.begin(), finiteValues.end());
            const double q1 = sortedPercentile(finiteValues, 0.25);
            const double q3 = sortedPercentile(finiteValues, 0.75);
            const double padding = std::max(1e-6, (q3 - q1) * 1.5);
            lowerBound = q1 - padding;
            upperBound = q3 + padding;
        }
    }
    const double rangeMin = std::min(settings.minValue, settings.maxValue);
    const double rangeMax = std::max(settings.minValue, settings.maxValue);

    QVector<float> filtered;
    filtered.reserve(rawValues.size());
    for (float rawValue : rawValues)
    {
        bool keep = std::isfinite(rawValue);
        if (keep)
        {
            switch (settings.mode)
            {
            case SessionPeakFilterMode::IqrOutlier:
                keep = rawValue >= lowerBound && rawValue <= upperBound;
                break;
            case SessionPeakFilterMode::KeepRange:
                keep = rawValue >= rangeMin && rawValue <= rangeMax;
                break;
            case SessionPeakFilterMode::ExcludeRange:
                keep = !(rawValue >= rangeMin && rawValue <= rangeMax);
                break;
            case SessionPeakFilterMode::None:
                break;
            }
        }
        filtered.push_back(keep ? rawValue : std::numeric_limits<float>::quiet_NaN());
    }
    return filtered;
}

float SessionWaveformRepository::peakValue(
    const QVector<float>& samples,
    int searchStartIndex,
    int searchEndIndex)
{
    const auto [startIndex, endIndex] = peakSearchRange(
        samples.size(),
        searchStartIndex,
        searchEndIndex);
    bool hasPeak = false;
    float peak = std::numeric_limits<float>::lowest();
    for (int index = startIndex; index < endIndex; ++index)
    {
        if (!std::isfinite(samples.at(index)))
        {
            continue;
        }
        hasPeak = true;
        peak = std::max(peak, samples.at(index));
    }
    return hasPeak ? peak : std::numeric_limits<float>::quiet_NaN();
}

bool SessionWaveformRepository::isFullFramePeakSearch(int searchStartIndex, int searchEndIndex)
{
    return searchStartIndex == 0 && searchEndIndex <= 0;
}

}  // namespace VaporView::Ground
