#pragma once

#include "FpgaSensorDecoder.h"
#include "FpgaWaveformAssembler.h"
#include <QJsonObject>
#include <QJsonArray>
#include <QString>

namespace VaporView::FpgaRemote
{
// Eight little-endian u32 words, schema 1; these are not sensor TLVs.
QJsonObject decodeManagementEvent(quint8 type, quint16 source, quint16 message,
                                 quint64 tick, const QByteArray& payload);
bool validateControl(const QJsonObject& control, QString *error = nullptr);
QByteArray encodeControl(const QJsonObject& control);
bool parseControl(const QByteArray& payload, QJsonObject& control, QString *error = nullptr);
// Registers use decimal address keys and uint32 numeric values. All 64-bit
// counters/timestamps use decimal strings to avoid JSON precision loss.
QByteArray encodeStatus(const QJsonObject& status);
bool parseStatus(const QByteArray& payload, QJsonObject& status);
QByteArray encodeSensor(const FpgaSensor::Reading& reading, quint64 hostTimestampUs);
bool parseSensor(const QByteArray& payload, FpgaSensor::Reading& reading,
                 quint64 *hostTimestampUs = nullptr);
constexpr int kMaxPreviewPoints = 4096;
FpgaWave::CompletedStream makeWaveformPreview(const FpgaWave::CompletedStream& source, int downsampleRatio);
QJsonArray waveformPreviewPoints(const FpgaWave::CompletedStream& stream);
QByteArray encodeWaveformPreview(const FpgaWave::CompletedStream& stream);
QByteArray thinWaveformPreviewPayload(const QByteArray& payload, int maxPoints,
                                     int minIntervalMs = 0, quint16 *sourceOut = nullptr);
QJsonObject encodeCycleFeatureObject(quint64 hostTimeUs, const FpgaWave::CompletedStream& stream);
QByteArray encodeCycleFeature(quint64 hostTimeUs, const FpgaWave::CompletedStream& stream);
bool parseCycleFeature(const QByteArray&, quint64& hostTimeUs, FpgaWave::CompletedStream&);
bool parseWaveformPreview(const QByteArray& payload, FpgaWave::CompletedStream& stream);
}
