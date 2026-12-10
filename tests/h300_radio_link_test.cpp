#include "ground/devices/H300RadioLinkMonitor.h"
#include <QCoreApplication>
#include <iostream>
#include <QNetworkDatagram>
#include <QElapsedTimer>
#include <QThread>

#define CHECK(condition) do { if (!(condition)) { qCritical("Failed at line %d: %s", __LINE__, #condition); return 1; } } while (false)

class H300RadioLinkTest {
public:
    static int run() {
        using namespace H300NetAt;
        QByteArray cookie("abcdef"), mac = QByteArray::fromHex("d6a22a5785a8");
        QString address = "d6:a2:2a:57:85:a8";
        CHECK(scan(cookie) == QByteArray::fromHex("010000ffffffffffff") + cookie);
        CHECK(query(cookie, address, "AT+RSSI") == QByteArray::fromHex("030007") + mac + cookie + "AT+RSSI");
        QByteArray packet = QByteArray::fromHex("040020") + cookie + mac + "+CONNECTED";
        QNetworkDatagram incoming(packet);
        incoming.setSender(QHostAddress::AnyIPv4, port);
        auto response = decode(incoming.data(), cookie);
        CHECK(response && response->cmd == 4 && response->mac == address && response->payload == "+CONNECTED");
        CHECK(!decode(packet.left(14), cookie) && !decode(packet, "xxxxxx"));
        CHECK(decode(packet.left(15), cookie)->payload.isEmpty());
        CHECK(role(" +mOdE: apSTA\r\nOK ") == H300RadioRole::ApSta);
        CHECK(role("+MODE:other") == H300RadioRole::Unknown);
        CHECK(connected(" +coNnEcTed\r\nOK") == true && connected("+DISCONNECT") == false);
        CHECK(!connected("+CONNECTED?"));
        CHECK(rssi(" +rSsI: -10\r\nOK ") == -10);
        CHECK(!rssi("+RSSI:-131") && !rssi("+RSSI:1") && !rssi("+RSSI:-10abc"));
        CHECK(bars(true,true,-65)==3 && bars(true,true,-66)==2 && bars(true,true,-78)==2);
        CHECK(bars(true,true,-79)==1 && !bars(false,true,-10) && !bars(true,false,-10));
        CHECK(asymmetric(-60,-75) && !asymmetric(-74,-60));

        H300RadioParameters parameters;
        updateParameters(parameters, "+TX_MCS:8\r\nOK");
        updateParameters(parameters, "+TXPOWER:16bad\r\nOK");
        updateParameters(parameters, "+BSS_BW:8MHz\r\nERROR");
        CHECK(!parameters.mcs && !parameters.bandwidthMHz && !parameters.txPowerDbm);
        updateParameters(parameters, "+TX_MCS:3\r\nOK");
        CHECK(parameters.mcs == 3);
        updateParameters(parameters, "+CHAN_LIST:9080,broken\r\nOK");
        CHECK(parameters.channelsTenthsMHz.isEmpty());
        QUdpSocket fake;
        CHECK(fake.bind(QHostAddress::LocalHost, 0));
        H300RadioLinkMonitor monitor;
        monitor.port_ = fake.localPort();
        monitor.destination_ = QHostAddress::LocalHost;
        QObject::connect(&fake, &QUdpSocket::readyRead, &fake, [&] {
            while (fake.hasPendingDatagrams()) {
                auto datagram = fake.receiveDatagram();
                auto bytes = datagram.data();
                QByteArray answer;
                if (bytes.mid(15) == "AT+MODE?") answer = "+MODE:sta";
                if (bytes.mid(15) == "AT+CONN_STATE") answer = "+CONNECTED";
                if (bytes.mid(15) == "AT+RSSI") answer = "+RSSI:-75";
                if (bytes.mid(15) == "AT+BSS_BW?") answer = "+BSS_BW:8MHz\r\nOK";
                if (bytes.mid(15) == "AT+TXPOWER?") answer = "+TXPOWER:16dbm\r\nOK";
                if (bytes.mid(15) == "AT+TX_MCS?") answer = "+TX_MCS:255\r\nOK";
                if (bytes.mid(15) == "AT+CHAN_LIST?") {
                    for (const QByteArray part : {QByteArray("+CHAN_LIST:"), QByteArray("9080,"), QByteArray("9160,"),
                                                  QByteArray("9240"), QByteArray("\r\nOK")}) {
                        QByteArray reply(1, 4);
                        reply.append(char(0)).append(char(part.size()));
                        fake.writeDatagram(reply + bytes.mid(9,6) + mac + part, QHostAddress::LocalHost, datagram.senderPort());
                    }
                    continue;
                }
                QByteArray reply(1, bytes[0] == 1 ? 2 : 4);
                reply.append(char(0)).append(char(answer.size()));
                fake.writeDatagram(reply + bytes.mid(9,6) + mac + answer, QHostAddress::LocalHost, datagram.senderPort());
            }
        });
        monitor.start(QHostAddress::LocalHost, 0);
        QElapsedTimer timer;
        timer.start();
        while (monitor.snapshot().sta.parameters.channelsTenthsMHz.isEmpty() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        auto sta = monitor.snapshot().sta;
        CHECK(sta.connected && sta.rssiValid && sta.rssiDbm == -75);
        CHECK(sta.parameters.bandwidthMHz == 8 && sta.parameters.txPowerDbm == 16 && sta.parameters.mcs == 255);
        CHECK(sta.parameters.channelsTenthsMHz == QList<int>({9080, 9160, 9240}));
        monitor.queueQueries(monitor.nodes_[address]);
        CHECK(monitor.pending_.size() == 2);
        monitor.expire(sta.lastSeenMs + 6001);
        CHECK(!monitor.snapshot().sta.rssiValid && !monitor.snapshot().sta.connected);
        monitor.expire(sta.lastSeenMs + 20001);
        CHECK(monitor.snapshot().allNodes.isEmpty());
        return 0;
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 1) return H300RadioLinkTest::run();
    if (args.size() != 3 || args[1] != "--live-probe") return 2;
    H300RadioLinkMonitor monitor;
    QElapsedTimer elapsed;
    elapsed.start();
    monitor.setTarget(true, args[2]);
    std::cout << "Bound local IPv4 " << monitor.snapshot().boundLocalIp.toStdString() << std::endl;
    if (!monitor.snapshot().active) return 1;
    qint64 firstRssiMs = -1;
    while (elapsed.elapsed() < 12000) {
        QCoreApplication::processEvents();
        const auto s = monitor.snapshot();
        if (firstRssiMs < 0 && (s.ap.rssiValid || s.sta.rssiValid)) firstRssiMs = elapsed.elapsed();
        if (s.hasAp && s.hasSta && s.ap.connected && s.sta.connected && s.ap.rssiValid && s.sta.rssiValid) {
            std::cout << "AP " << s.ap.mac.toStdString() << " connected " << s.ap.rssiDbm << " dBm\n";
            std::cout << "STA " << s.sta.mac.toStdString() << " connected " << s.sta.rssiDbm << " dBm\n"
                      << "First RSSI " << firstRssiMs << " ms, both nodes " << elapsed.elapsed() << " ms\n";
            return 0;
        }
        QThread::msleep(5);
    }
    std::cerr << "Timed out waiting for linked AP and STA; discovered " << monitor.snapshot().allNodes.size() << std::endl;
    return 1;
}
