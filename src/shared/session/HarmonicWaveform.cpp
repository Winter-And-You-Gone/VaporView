#include "shared/session/HarmonicWaveform.h"
#include "shared/session/UnifiedRawDat.h"
#include "FpgaHarmonics.h"

#include <QStringList>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace VaporView::Session
{
namespace
{
template<class T> void append(QByteArray& bytes, T value)
{
    const auto offset = bytes.size();
    bytes.resize(offset + sizeof(T));
    qToLittleEndian<T>(value, bytes.data() + offset);
}
void appendDouble(QByteArray& bytes, double value)
{
    quint64 bits;
    std::memcpy(&bits, &value, sizeof(bits));
    append(bytes, bits);
}
double sample(const char *bytes, HarmonicSampleType type)
{
    if (type == HarmonicSampleType::Int32) return qFromLittleEndian<qint32>(bytes);
    const auto bits = qFromLittleEndian<quint64>(bytes);
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
QString number(double value)
{
    return std::isfinite(value) ? QString::number(value, 'g', 17) : QString();
}
}

bool parseAdcHeader(QByteArrayView bytes, quint32 size, AdcLayout& a)
{
    if (bytes.size() < kAdcHeaderSize) return false;
    const char *p = bytes.data();
    if (qFromLittleEndian<quint16>(p) != 1) return false;
    a.channel = qFromLittleEndian<quint16>(p+2);
    a.format = qFromLittleEndian<quint16>(p+4); a.bits = qFromLittleEndian<quint16>(p+6);
    a.cycle = qFromLittleEndian<quint32>(p+8); a.rate = qFromLittleEndian<quint32>(p+12);
    a.points = qFromLittleEndian<quint32>(p+16); a.stored = qFromLittleEndian<quint32>(p+20);
    a.tick = qFromLittleEndian<quint64>(p+24); a.segment = qFromLittleEndian<quint64>(p+32);
    a.quality = qFromLittleEndian<quint32>(p+40); a.spans = qFromLittleEndian<quint32>(p+44);
    return (a.channel == 0x20 || a.channel == 0x21) && a.format <= 1 && a.bits && a.bits <= 32 && a.rate &&
        a.points <= (1u << 20) && a.stored && a.stored <= a.points && a.spans && a.spans <= 8192 &&
        size == kAdcHeaderSize + quint64(a.spans)*8 + quint64(a.stored)*4;
}
QByteArray encodeAdc(const FpgaWave::CompletedStream& s, quint64 segment)
{
    if (s.preview || s.message != 0x1000 || s.pointBytes.isEmpty() || s.pointBytes.size()%4 ||
        s.fragmentFirstPoints.size() != s.fragmentPointCounts.size()) return {};
    const quint32 quality = ((!s.complete || s.partial) ? IncompleteCycle : 0) |
        (s.overflow ? Overflow : 0) | (s.continuityError ? ContinuityError : 0);
    QByteArray bytes;
    bytes.reserve(kAdcHeaderSize + 8*s.fragmentPointCounts.size() + s.pointBytes.size());
    append(bytes, quint16(1)); append(bytes, s.source); append(bytes, s.format); append(bytes, s.adcBits);
    append(bytes, s.cycleId); append(bytes, s.rate); append(bytes, s.totalPoints); append(bytes, quint32(s.pointBytes.size()/4));
    append(bytes, s.timestamp); append(bytes, segment); append(bytes, quality); append(bytes, quint32(s.fragmentPointCounts.size()));
    for (qsizetype i = 0; i < s.fragmentPointCounts.size(); ++i) {
        append(bytes, s.fragmentFirstPoints[i]); append(bytes, s.fragmentPointCounts[i]);
    }
    bytes.append(s.pointBytes);
    AdcLayout layout;
    return parseAdcHeader(bytes, quint32(bytes.size()), layout) ? bytes : QByteArray{};
}
bool decodeAdc(QByteArrayView bytes, QVector<double>& samples)
{
    AdcLayout a;
    if (!parseAdcHeader(bytes, quint32(bytes.size()), a)) return false;
    samples.fill(std::numeric_limits<double>::quiet_NaN(), a.points);
    const char *spans = bytes.data() + kAdcHeaderSize;
    const char *words = spans + a.spans*8;
    quint32 used = 0, end = 0;
    for (quint32 i = 0; i < a.spans; ++i) {
        const auto first = qFromLittleEndian<quint32>(spans+i*8);
        const auto count = qFromLittleEndian<quint32>(spans+i*8+4);
        if (!count || first < end || first > a.points || count > a.points-first || count > a.stored-used) return false;
        for (quint32 j = 0; j < count; ++j, ++used)
            samples[first+j] = a.format ? double(qFromLittleEndian<quint32>(words+used*4)) : double(qFromLittleEndian<qint32>(words+used*4));
        end = first + count;
    }
    return used == a.stored;
}

QJsonObject harmonicProcessingMetadata()
{
    return {{"algorithm", "h2_over_cycle_mean_h1"}, {"algorithm_version", 2},
        {"invalid_reference", "nonfinite_or_nonpositive_cycle_reference"}, {"search_start_index", 0},
        {"search_end_index", 0}, {"search_end_semantics", "exclusive_zero_means_frame_end"},
        {"normalized_waveform_stored", false}, {"raw_forwarded_packets_stored", false},
        {"iq_only_magnitudes", "hypot_float64"}, {"fpga_tick_hz", "100000000"},
        {"quality_flags", QJsonObject{{"invalid_reference", 1}, {"no_valid_samples", 2},
            {"incomplete_cycle", 4}, {"overflow", 8}, {"continuity_error", 16}}}};
}

QByteArray encodeHarmonics(const FpgaWave::CompletedStream& s, quint64 segment)
{
    if ((s.source != 0x30 && s.source != 0x31) || s.preview || s.format > 2 ||
        !s.totalPoints || quint64(s.totalPoints) * 16 + kHarmonicHeaderSize > SessionRawDat::kMaxPayloadSize)
        return {};
    quint32 quality = 0;
    if (!s.complete || s.partial || s.dliaPoints.size() != s.totalPoints) quality |= IncompleteCycle;
    if (s.overflow) quality |= Overflow;
    if (s.continuityError) quality |= ContinuityError;
    const quint32 count = quality ? 0 : s.totalPoints;
    const auto type = s.format == 1 ? HarmonicSampleType::Float64 : HarmonicSampleType::Int32;
    QByteArray bytes;
    bytes.reserve(kHarmonicHeaderSize + qsizetype(count) * (type == HarmonicSampleType::Int32 ? 8 : 16));
    append<quint16>(bytes, 1); append<quint16>(bytes, kHarmonicHeaderSize);
    append(bytes, s.source); append(bytes, quint16(type));
    append(bytes, s.cycleId); append(bytes, s.rate); append(bytes, s.totalPoints); append(bytes, count);
    append(bytes, s.timestamp); append(bytes, segment); append(bytes, quality);
    append(bytes, s.format); append<quint16>(bytes, 0);
    for (quint32 i = 0; i < count; ++i) {
        const auto& p = s.dliaPoints[i];
        if ((type == HarmonicSampleType::Int32 && !p.hasHarmonics) ||
            (type == HarmonicSampleType::Float64 && !p.hasIq)) return {};
        if (type == HarmonicSampleType::Int32) { append(bytes, p.h1); append(bytes, p.h2); }
        else { appendDouble(bytes, std::hypot(double(p.i1), double(p.q1)));
               appendDouble(bytes, std::hypot(double(p.i2), double(p.q2))); }
    }
    return bytes;
}

bool parseHarmonicLayout(QByteArrayView bytes, quint32 payloadSize, HarmonicLayout& l)
{
    if (bytes.size() < kHarmonicHeaderSize || payloadSize > SessionRawDat::kMaxPayloadSize ||
        qFromLittleEndian<quint16>(bytes.data()) != 1 ||
        qFromLittleEndian<quint16>(bytes.data() + 2) != kHarmonicHeaderSize ||
        qFromLittleEndian<quint16>(bytes.data() + 46) != 0) return false;
    l.channel = qFromLittleEndian<quint16>(bytes.data() + 4);
    l.sampleType = HarmonicSampleType(qFromLittleEndian<quint16>(bytes.data() + 6));
    l.cycle = qFromLittleEndian<quint32>(bytes.data() + 8);
    l.rate = qFromLittleEndian<quint32>(bytes.data() + 12);
    l.originalPoints = qFromLittleEndian<quint32>(bytes.data() + 16);
    l.storedPoints = qFromLittleEndian<quint32>(bytes.data() + 20);
    l.fpgaTick = qFromLittleEndian<quint64>(bytes.data() + 24);
    l.segment = qFromLittleEndian<quint64>(bytes.data() + 32);
    l.quality = qFromLittleEndian<quint32>(bytes.data() + 40);
    l.inputFormat = qFromLittleEndian<quint16>(bytes.data() + 44);
    const quint32 width = l.sampleType == HarmonicSampleType::Int32 ? 8 : 16;
    const bool invalidCycle = l.quality & (IncompleteCycle | Overflow | ContinuityError);
    return (l.channel == 0x30 || l.channel == 0x31) && l.inputFormat <= 2 &&
        l.sampleType == (l.inputFormat == 1 ? HarmonicSampleType::Float64 : HarmonicSampleType::Int32) &&
        !(l.quality & ~quint32(31)) && l.originalPoints > 0 &&
        quint64(l.originalPoints) * 16 + kHarmonicHeaderSize <= SessionRawDat::kMaxPayloadSize &&
        (invalidCycle ? l.storedPoints == 0 : l.storedPoints == l.originalPoints) &&
        quint64(kHarmonicHeaderSize) + quint64(l.storedPoints) * width == payloadSize;
}

bool harmonicSamplePairs(QByteArrayView payload, QVector<double>& h1, QVector<double>& h2)
{
    HarmonicLayout l;
    if (!parseHarmonicLayout(payload, quint32(payload.size()), l)) return false;
    const int width = l.sampleType == HarmonicSampleType::Int32 ? 4 : 8;
    h1.resize(l.storedPoints);
    h2.resize(l.storedPoints);
    for (quint32 i = 0; i < l.storedPoints; ++i) {
        const char *p = payload.data() + kHarmonicHeaderSize + qsizetype(i) * width * 2;
        h1[i] = sample(p, l.sampleType);
        h2[i] = sample(p + width, l.sampleType);
    }
    return true;
}

QVector<float> harmonicSamples(QByteArrayView payload, int component)
{
    HarmonicLayout l;
    if (!parseHarmonicLayout(payload, quint32(payload.size()), l) ||
        (component != 0 && component != 1 && component != 6)) return {};
    QVector<float> values(l.originalPoints, std::numeric_limits<float>::quiet_NaN());
    const int width = l.sampleType == HarmonicSampleType::Int32 ? 4 : 8;
    FpgaWave::HarmonicReferenceMean reference;
    if (component == 6) for (quint32 i = 0; i < l.storedPoints; ++i)
        reference.add(sample(payload.data() + kHarmonicHeaderSize + qsizetype(i) * width * 2, l.sampleType));
    for (quint32 i = 0; i < l.storedPoints; ++i) {
        const char *p = payload.data() + kHarmonicHeaderSize + qsizetype(i) * width * 2;
        const double h1 = sample(p, l.sampleType), h2 = sample(p + width, l.sampleType);
        values[i] = float(component == 1 ? h1 : component == 0 ? h2 : FpgaWave::normalizedSecondHarmonic(reference.value(), h2));
    }
    return values;
}

QByteArray harmonicFeatureCsv(quint64 host, quint64 sequence, QByteArrayView payload)
{
    HarmonicLayout l;
    if (!parseHarmonicLayout(payload, quint32(payload.size()), l)) return {};
    const int width = l.sampleType == HarmonicSampleType::Int32 ? 4 : 8;
    const auto feature = FpgaWave::normalizedFeature(l.storedPoints, l.quality, [&](quint32 i) {
        const char *p = payload.data() + kHarmonicHeaderSize + qsizetype(i) * width * 2;
        return std::pair<double, double>{sample(p, l.sampleType), sample(p + width, l.sampleType)};
    });
    return harmonicFeatureCsv(host, sequence, l, feature);
}

QByteArray harmonicFeatureCsv(quint64 host, quint64 sequence, const HarmonicLayout& l,
                             const FpgaWave::NormalizedFeature& f)
{
    QStringList row{QString::number(host), "0", QString::number(l.originalPoints), "0", "0",
        QString::number(l.channel), number(f.peak), number(f.mean), number(f.rms), QString::number(f.peakIndex),
        f.peakIndex >= 0 ? QString::number(f.peakIndex) : QString(), number(f.minimum), number(f.peak),
        QString::number(f.quality), "fpga", "H2/mean(H1)", "2", QString::number(l.cycle),
        QString::number(l.segment), QString::number(l.fpgaTick), QString::number(sequence)};
    return (row.join(',') + '\n').toUtf8();
}
} // namespace VaporView::Session
