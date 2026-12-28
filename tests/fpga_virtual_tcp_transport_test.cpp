#include "FpgaDeviceController.h"
#include "FpgaDeviceSession.h"
#include "FpgaVirtualTcpTransport.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtEndian>

#include <cstdio>
#include <cstdlib>

using namespace VaporView;
using namespace VaporView::Ground::Devices;

namespace
{
void require(bool condition, const char *message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

template<typename Predicate>
void waitFor(Predicate predicate, const char *message)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 2000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(predicate(), message);
}

QByteArray wireFrame(FpgaVlp1::FrameType type, quint32 sequence, quint16 source,
                     quint16 message, const QByteArray &payload)
{
    const auto bytes = FpgaVlp1::buildFrame(type, sequence, source, message,
        {payload.begin(), payload.end()}, true);
    return QByteArray(reinterpret_cast<const char *>(bytes.data()), qsizetype(bytes.size()));
}

void exchange(FpgaDeviceSession &session, QTcpSocket &server)
{
    int pings = 0;
    int events = 0;
    QObject::connect(&session, &FpgaDeviceSession::commandCompleted, &server,
        [&](quint32, quint16 message, bool success, quint32 status, const QByteArray &payload) {
            require(message == 0xfe && success && status == 0 && payload.mid(4) == "hello", "PING reply preserved");
            ++pings;
        });
    QObject::connect(&session, &FpgaDeviceSession::frameReceived, &server,
        [&](quint8, quint32 sequence, quint16 source, quint16, quint64, quint32, const QByteArray &) {
            if (source == 0x44 && (sequence == 90 || sequence == 91)) ++events;
        });
    const auto sequence = session.ping("hello");
    require(sequence != 0, "send PING through session");
    const auto expected = wireFrame(FpgaVlp1::FrameType::Command, sequence, 1, 0xfe, "hello");
    waitFor([&] { return server.bytesAvailable() >= expected.size(); }, "receive client VLP1 wire bytes");
    require(server.readAll() == expected, "wire is exactly VLP1, including existing padding");

    const auto reply = wireFrame(FpgaVlp1::FrameType::Response, sequence, 1, 0xfe, QByteArray(4, 0) + "hello");
    const auto initialBytes = session.transport()->diagnostic().bytesRead;
    require(server.write(reply.left(3)) == 3, "send a split VLP1 magic");
    waitFor([&] { return session.transport()->diagnostic().bytesRead == initialBytes + 3; }, "consume first partial chunk");
    require(pings == 0 && events == 0, "partial frame does not complete a command");
    require(server.write(reply.mid(3, reply.size() - 4)) == reply.size() - 4, "send partial frame padding");
    waitFor([&] { return session.transport()->diagnostic().bytesRead == initialBytes + quint64(reply.size() - 1); }, "consume incomplete padding");
    require(pings == 0, "buffer final padding byte");
    const auto combined = reply.right(1) + wireFrame(FpgaVlp1::FrameType::Event, 90, 0x44, 1, {}) +
        wireFrame(FpgaVlp1::FrameType::Event, 91, 0x44, 2, {});
    require(server.write(combined) == combined.size(), "send reply tail and coalesced frames together");
    waitFor([&] { return pings == 1 && events == 2; }, "reassemble fragmented and adjacent frames");
    require(session.transport()->diagnostic().bytesWritten == quint64(expected.size()), "count bytes queued to TCP");
    QObject::disconnect(&session, nullptr, &server, nullptr);
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    auto defaultTransport = makeFpgaVirtualTcpTransport();
    require(defaultTransport->discoverDevices().value("devices").toArray().first().toObject().value("locator").toString()
        == QStringLiteral("tcp://127.0.0.1:39181"), "default endpoint");
    require(!defaultTransport->open("tcp://192.0.2.1:39181"), "reject non-loopback locator before networking");
    require(!defaultTransport->open("winusb://physical-device"), "reject USB locator");

    QTcpServer server;
    server.setProxy(QNetworkProxy::NoProxy);
    require(server.listen(QHostAddress::LocalHost), "listen on an ephemeral loopback port");
    const auto port = server.serverPort();
    FpgaDeviceController controller({}, nullptr, port);
    const auto device = controller.discoverDevices("winusb").value("devices").toArray().first().toObject();
    const auto locator = device.value("locator").toString();
    require(device.value("backend").toString() == QStringLiteral("virtual-tcp"), "virtual controller discovery ignores hardware backend");
    controller.connectDevice("winusb://physical-device", "winusb");
    require(!controller.connected(), "virtual controller rejects a USB locator");
    FpgaDeviceSession session(makeFpgaVirtualTcpTransport(port));
    require(session.open(locator), "open exact loopback locator");
    require(session.transport()->supportsInputReadyNotification(), "TCP transport supports readiness signals");
    waitFor([&] { return server.hasPendingConnections(); }, "accept local connection");
    auto *peer = server.nextPendingConnection();
    require(peer->peerAddress() == QHostAddress::LocalHost, "IPv4 loopback only");
    auto* pollTimer = session.findChild<QTimer*>();
    waitFor([&] { return pollTimer && !pollTimer->isActive(); }, "idle TCP session stops polling");
    const auto unsolicited = wireFrame(FpgaVlp1::FrameType::Event, 89, 0x44, 1, {});
    require(peer->write(unsolicited) == unsolicited.size(), "send unsolicited event while session sleeps");
    waitFor([&] { return session.transport()->diagnostic().bytesRead == quint64(unsolicited.size()); },
            "socket readiness wakes the idle session");
    require(!pollTimer->isActive(), "drained unsolicited event returns session to sleep");
    exchange(session, *peer);

    QString disconnectError;
    QObject::connect(&session, &FpgaDeviceSession::errorOccurred, &session,
        [&](const QString &message) { disconnectError = message; });
    peer->disconnectFromHost();
    waitFor([&] { return !session.isOpen() && !disconnectError.isEmpty(); }, "surface peer disconnect to common session");
    require(disconnectError.contains("Virtual FPGA TCP connection lost"), "identify TCP disconnect");
    require(session.open(), "reconnect with default locator for configured port");
    waitFor([&] { return server.hasPendingConnections(); }, "accept second connection");
    exchange(session, *server.nextPendingConnection());
    require(!pollTimer->isActive(), "second TCP session is idle before closing");
    int closeNotifications = 0;
    QObject::connect(session.transport(), &FpgaUsbTransport::inputReady, &session, [&] { ++closeNotifications; });
    session.transport()->close();
    require(!pollTimer->isActive() && closeNotifications == 0, "closing TCP does not wake the idle session");
    session.close();
    server.close();
    QString openError;
    require(!session.open(locator, &openError) && openError.contains("Cannot connect to virtual FPGA"),
            "connection failure has virtual diagnostic and no fallback");
}
