#include "H300NetAtProtocol.h"
#include <cstdlib>
#include <QList>

namespace H300NetAt {
namespace {
QByteArray frame(char cmd, const QByteArray &dest, const QByteArray &cookie, const QByteArray &payload)
{
    if (cookie.size() != 6 || dest.size() != 6 || payload.size() > 65535)
        return {};
    QByteArray packet(1, cmd);
    packet.append(char(payload.size() >> 8)).append(char(payload.size() & 255));
    return packet + dest + cookie + payload;
}

QByteArray firstLine(const QByteArray &payload)
{
    return payload.trimmed().split('\n').first().trimmed().toUpper();
}
}

QByteArray scan(const QByteArray &cookie)
{
    return frame(1, QByteArray(6, char(0xff)), cookie, {});
}

QByteArray query(const QByteArray &cookie, const QString &mac, const QByteArray &command)
{
    return frame(3, QByteArray::fromHex(mac.toLatin1()), cookie, command);
}

std::optional<Response> decode(const QByteArray &packet, const QByteArray &cookie)
{
    if (packet.size() < 15 || cookie.size() != 6 || packet.mid(3, 6) != cookie)
        return {};
    const int length = quint8(packet[1]) * 256 + quint8(packet[2]);
    return Response{quint8(packet[0]), QString::fromLatin1(packet.mid(9, 6).toHex(':')),
                    packet.mid(15, length)};
}

H300RadioRole role(const QByteArray &payload)
{
    auto line = firstLine(payload);
    if (!line.startsWith("+MODE:")) return H300RadioRole::Unknown;
    auto value = line.mid(6).trimmed();
    if (value == "AP") return H300RadioRole::Ap;
    if (value == "STA") return H300RadioRole::Sta;
    if (value == "GROUP") return H300RadioRole::Group;
    if (value == "APSTA") return H300RadioRole::ApSta;
    return H300RadioRole::Unknown;
}

std::optional<bool> connected(const QByteArray &payload)
{
    auto line = firstLine(payload);
    if (line == "+CONNECTED") return true;
    if (line == "+DISCONNECT") return false;
    return {};
}

std::optional<int> rssi(const QByteArray &payload)
{
    auto line = firstLine(payload);
    if (!line.startsWith("+RSSI:")) return {};
    bool ok = false;
    int value = line.mid(6).trimmed().toInt(&ok);
    if (ok && value >= -130 && value <= 0) return value;
    return {};
}

std::optional<int> outputPowerDbm(int level)
{
    // H300 module manual v1.5, p. 9, AT+TXPOWER parameter 6 through 16.
    constexpr int output[] = {25, 26, 27, 27, 28, 29, 30, 30, 31, 32, 33};
    if (level < 6 || level > 16) return {};
    return output[level - 6];
}

void updateParameters(H300RadioParameters &parameters, const QByteArray &payload)
{
    const auto lines = payload.trimmed().toUpper().split('\n');
    if (lines.size() < 2 || lines.last().trimmed() != "OK") return;
    const auto header = lines.first().trimmed();
    const int colon = header.indexOf(':');
    if (colon < 0) return;
    const auto key = header.left(colon);
    auto value = header.mid(colon + 1).trimmed();
    if (key == "+CHAN_LIST") {
        for (int i = 1; i + 1 < lines.size(); ++i) value += lines[i].trimmed();
        QList<int> channels;
        for (const auto &token : value.split(',')) {
            bool ok = false;
            int channel = token.trimmed().toInt(&ok);
            if (!ok || channel <= 0) return;
            channels.append(channel);
        }
        parameters.channelsTenthsMHz = channels;
        return;
    }
    if (lines.size() != 2) return;
    if (key == "+BSS_BW" && value.endsWith("MHZ")) value.chop(3);
    else if (key == "+TXPOWER" && value.endsWith("DBM")) value.chop(3);
    else if (key != "+TX_MCS" && key != "+ACKTMO") return;
    bool ok = false;
    const int number = value.trimmed().toInt(&ok);
    if (!ok) return;
    if (key == "+BSS_BW" && (number == 1 || number == 2 || number == 4 || number == 8)) parameters.bandwidthMHz = number;
    else if (key == "+ACKTMO" && number >= 0) parameters.ackTimeoutUs = number;
    else if (key == "+TXPOWER") parameters.txPowerLevel = number;
    else if (key == "+TX_MCS" && ((number >= 0 && number <= 7) || number == 10 || number == 255)) parameters.mcs = number;
}

int bars(bool linked, bool valid, int dbm)
{
    if (!linked || !valid || dbm < -130 || dbm > 0) return 0;
    if (dbm >= -65) return 3;
    return dbm >= -78 ? 2 : 1;
}

bool asymmetric(int ap, int sta)
{
    return std::abs(ap - sta) >= 15;
}
}
