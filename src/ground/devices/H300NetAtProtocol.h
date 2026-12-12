#pragma once

#include <QByteArray>
#include <QString>
#include <QList>
#include <optional>

enum class H300RadioRole { Unknown, Ap, Sta, Group, ApSta };

struct H300RadioParameters {
    std::optional<int> bandwidthMHz, txPowerLevel, mcs;
    QList<int> channelsTenthsMHz;
    std::optional<int> ackTimeoutUs;
};

namespace H300NetAt {
std::optional<int> outputPowerDbm(int level);
void updateParameters(H300RadioParameters &parameters, const QByteArray &payload);
constexpr quint16 port = 56789;
struct Response {
    int cmd;
    QString mac;
    QByteArray payload;
};
QByteArray scan(const QByteArray &cookie);
QByteArray query(const QByteArray &cookie, const QString &mac, const QByteArray &command);
std::optional<Response> decode(const QByteArray &packet, const QByteArray &cookie);
H300RadioRole role(const QByteArray &payload);
std::optional<bool> connected(const QByteArray &payload);
std::optional<int> rssi(const QByteArray &payload);
int bars(bool linked, bool valid, int dbm);
bool asymmetric(int ap, int sta);
}
