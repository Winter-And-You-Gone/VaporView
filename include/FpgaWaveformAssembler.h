#pragma once

#include <QByteArray>
#include <QVector>
#include <QMetaType>
#include <QString>
#include <QJsonObject>

#include <cstdint>
#include <map>
#include <optional>
#include <limits>

namespace VaporView::FpgaWave
{

struct NormalizedFeature
{
    double peak = std::numeric_limits<double>::quiet_NaN();
    double minimum = std::numeric_limits<double>::quiet_NaN();
    double mean = std::numeric_limits<double>::quiet_NaN();
    double rms = std::numeric_limits<double>::quiet_NaN();
    qint64 peakIndex = -1;
    quint32 validPoints = 0, quality = 0;
};

struct Fragment
{
    quint16 source = 0;
    quint16 message = 0;
    quint32 flags = 0;
    quint32 cycleId = 0;
    quint64 timestamp = 0;
    QByteArray payload;
    quint64 hostTimeUs = 0;
};

struct CompletedStream
{
    quint16 source = 0;
    quint16 message = 0;
    quint32 flags = 0;
    quint32 cycleId = 0;
    quint64 timestamp = 0;
    quint16 schema = 0;
    quint16 format = 0;
    quint32 rate = 0;
    quint32 totalPoints = 0;
    quint32 bytesPerPoint = 0;
    quint16 adcBits = 0;
    bool complete = false;
    bool partial = false;
    bool overflow = false;
    bool continuityError = false;
    bool preview = false;
    quint32 previewStride = 1;
    int previewIntervalMs = 0;
    bool hasFullCyclePeak = false;
    double fullCyclePeak = 0;
    std::optional<NormalizedFeature> normalizedFeature;
      // Host telemetry sequence; never serialized into the FPGA raw format.
      QString featureStreamId;
      quint64 featureSequence = 0;
    QJsonObject calibrationWave; // Optional source-side archive reference on remote feature telemetry.
    QString waterFileSha, waterStatus;
    double waterIntegral = std::numeric_limits<double>::quiet_NaN();
    quint64 firstHostTimeUs = 0;
    QVector<qint32> signed32Samples;
    QVector<quint32> unsigned32Samples;
    struct DliaPoint {
        qint32 i1 = 0, q1 = 0, i2 = 0, q2 = 0, h1 = 0, h2 = 0;
        bool hasIq = false, hasHarmonics = false;
    };
    QVector<DliaPoint> dliaPoints;
    // Present fragment spans let offline consumers identify gaps without inventing samples.
    QVector<quint32> fragmentFirstPoints;
    QVector<quint32> fragmentPointCounts;
    QByteArray pointBytes;
};

// Expand validated little-endian point records into the corresponding native components.
void decodePointBytes(CompletedStream& stream);

// RAW schema 1/2 and DLIA schema 2, with bounded pending cycles per source.
// Drain takeExpired() after each accept(); flush() before resetting a connection.
class Assembler
{
public:
    explicit Assembler(std::size_t maxPendingGroupsPerSource = 4);
    std::optional<CompletedStream> accept(const Fragment& fragment);
    QVector<CompletedStream> takeExpired();
    QVector<CompletedStream> flush(quint16 source = 0);
    void clear();
    std::size_t pendingStreamCount() const;

private:
    struct Key
    {
        quint16 source = 0;
        quint16 message = 0;
        quint32 cycleId = 0;
        quint64 timestamp = 0;

        bool operator<(const Key& other) const
        {
            if (source != other.source) return source < other.source;
            if (message != other.message) return message < other.message;
            if (cycleId != other.cycleId) return cycleId < other.cycleId;
            return timestamp < other.timestamp;
        }
    };

    struct Pending
    {
        CompletedStream stream;
        quint16 fragmentCount = 0;
        std::map<quint16, QByteArray> fragments;
        std::map<quint16, quint32> firstPoints;
        std::map<quint16, quint32> pointCounts;
        std::map<quint32, quint32> spansByFirst;
        quint64 arrivalOrder = 0;
        quint64 pointByteCount = 0;
    };

    static bool parseHeader(const Fragment& fragment, Pending& pending,
                            quint16& fragmentIndex, quint32& firstPoint,
                            quint32& fragmentPoints, quint32& bytesPerPoint, quint32& headerBytes);
    static CompletedStream finish(const Pending& pending, bool expired = false);
    void expireOldest(quint16 source);
    void rememberCompleted(const Key& key);
    std::map<Key, Pending> pending_;
    std::map<Key, quint64> completed_;
    QVector<CompletedStream> expired_;
    std::size_t maxPendingGroupsPerSource_ = 4;
    quint64 arrivalOrder_ = 0;
};

}  // namespace VaporView::FpgaWave

Q_DECLARE_METATYPE(VaporView::FpgaWave::CompletedStream)
