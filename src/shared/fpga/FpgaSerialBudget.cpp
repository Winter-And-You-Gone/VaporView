#include "FpgaSerialBudget.h"
#include "FpgaTelemetry.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <limits>

namespace VaporView {
void FpgaSerialBudget::reset(int baud, qint64 nowMs)
{
    capacity_=qMax<qint64>(0,qint64(baud)/40); // baud / 10 bits * 25%.
    tokens_=double(capacity_); lastMs_=nowMs; sensorSentMs_.clear();
}
qint64 FpgaSerialBudget::maximumPendingBytes(int baud)
{ return qMax<qint64>(16*1024,qint64(qMax(0,baud))/5); }
bool FpgaSerialBudget::queueFits(int baud,qint64 pending,qint64 incoming)
{
    const auto maximum=maximumPendingBytes(baud);
    return pending>=0 && incoming>=0 && incoming<=maximum && pending<=maximum-incoming;
}
bool FpgaSerialBudget::accept(qint64 bytes,qint64 nowMs,int sensorSource)
{
    if(nowMs<lastMs_) { tokens_=0;lastMs_=nowMs;sensorSentMs_.clear(); }
    tokens_=std::min(double(capacity_),tokens_+double(nowMs-lastMs_)*double(capacity_)/1000.0);lastMs_=nowMs;
    if(bytes<=0 || bytes>maximumFrameBytes() || double(bytes)>tokens_) return false;
    if(sensorSource>=0 && sensorSentMs_.contains(sensorSource) && nowMs-sensorSentMs_.value(sensorSource)<1000) return false;
    tokens_-=double(bytes);
    if(sensorSource>=0) sensorSentMs_.insert(sensorSource,nowMs);
    return true;
}
QByteArray FpgaSerialBudget::previewPayload(const QByteArray& payload) const
{
    const auto document=QJsonDocument::fromJson(payload);
    if(!document.isObject()) return {};
    const auto original=document.object();
    const double originalStride=original.value("stride").toDouble();
    if(originalStride<1 || originalStride>4294967295.0) return {};
    const auto packed = original.value("points_le");
    if (packed.isString()) {
        const int width = original.value("bytes_per_point").toInt();
        if (width != 4 && width != 8 && width != 16 && width != 24) return {};
        if (payload.size() + 21 <= maximumFrameBytes()) return payload;
        const auto words = QByteArray::fromBase64(packed.toString().toLatin1());
        const auto count = words.size() / width;
        if (!count || count > FpgaRemote::kMaxPreviewPoints || words.size() % width) return {};
        auto output = original;
        output["points_le"] = QStringLiteral("");
        // Reserve enough header space even if the composed stride gains digits.
        output["stride"] = double(std::numeric_limits<quint32>::max());
        const qint64 room = maximumFrameBytes() - 21 - QJsonDocument(output).toJson(QJsonDocument::Compact).size();
        const qint64 limit = (room / 4 * 3) / width;
        if (limit < qMin<qint64>(8, count)) return {};
        const qint64 step = (count + limit - 1) / limit;
        const quint64 stride = quint64(originalStride) * step;
        if (stride > std::numeric_limits<quint32>::max()) return {};
        QByteArray reduced;
        reduced.reserve(((count + step - 1) / step) * width);
        for (qsizetype i = 0; i < count; i += step) reduced.append(words.constData() + i * width, width);
        output["stride"] = double(stride);
        output["points_le"] = QString::fromLatin1(reduced.toBase64());
        return QJsonDocument(output).toJson(QJsonDocument::Compact);
    }
    const auto points=original.value("points").toArray();
    if(!original.value("points").isArray() || points.size()>FpgaRemote::kMaxPreviewPoints) return {};
    if(payload.size()+21<=maximumFrameBytes()) return payload;
    for(const int limit:{64,32,16,8}) {
        const int step=qMax(1,(int(points.size())+limit-1)/limit);
        const quint64 stride=quint64(originalStride)*quint64(step);
        if(stride>std::numeric_limits<quint32>::max()) continue;
        auto output=original;QJsonArray reduced;
        for(qsizetype i=0;i<points.size();i+=step) reduced.append(points[i]);
        output.insert("points",reduced);output.insert("stride",double(stride));
        const auto bytes=QJsonDocument(output).toJson(QJsonDocument::Compact);
        if(bytes.size()+21<=maximumFrameBytes()) return bytes;
    }
    return {}; // Even eight points cannot fit: skip the complete frame.
}
}
