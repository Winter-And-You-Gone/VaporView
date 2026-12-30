#include "ground/rtk/RtkStreamService.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

class SerialProbe : public QIODevice
{
public:
    SerialProbe() { open(ReadWrite); }
    QByteArray sent;
    bool shortWrite = false;
    void complete(qint64 bytes) { emit bytesWritten(bytes); }
    void receive(const QByteArray& bytes) { incoming = bytes; emit readyRead(); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return incoming.size() + QIODevice::bytesAvailable(); }
private:
    QByteArray incoming;
    qint64 readData(char *data, qint64 size) override
    {
        const auto bytes = incoming.left(size);
        memcpy(data, bytes.constData(), bytes.size());
        incoming.remove(0, bytes.size());
        return bytes.size();
    }
    qint64 writeData(const char *data, qint64 size) override
    {
        if (shortWrite) --size;
        sent.append(data, size);
        return size;
    }
};

class RtkSerialTestAccess
{
public:
    static bool start(RtkStreamService& service, const RtkStreamConfig& config, SerialProbe *port)
    {
        return service.startWithDevice(config, nullptr, std::unique_ptr<QIODevice>(port));
    }
};

namespace
{
void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    RtkStreamConfig config;
    config.server = QStringLiteral("127.0.0.1");
    config.port = QStringLiteral("2101");
    config.mountpoint = QStringLiteral("MOUNT");
    config.outputPort = QStringLiteral("COM3");
    QString error;
    require(validateRtkStreamConfig(config, &error), "ordinary RTK configuration remains valid");
    config.mountpoint = QString(1100, QLatin1Char('A'));
    RtkStreamService service;
    require(!service.start(config, &error) && !service.isRunning() && !error.isEmpty(),
            "oversized mountpoint is rejected before opening RTK streams");
    for (QString RtkStreamConfig::* field : {&RtkStreamConfig::server, &RtkStreamConfig::port,
             &RtkStreamConfig::username, &RtkStreamConfig::password, &RtkStreamConfig::mountpoint})
    {
        RtkStreamConfig candidate;
        candidate.*field = QString(255, QLatin1Char('A'));
        require(validateRtkStreamConfig(candidate), "255-byte component fits its C buffer");
        candidate.*field += QLatin1Char('A');
        require(!validateRtkStreamConfig(candidate), "256-byte component cannot be truncated");
        candidate.*field = QString(86, QChar(0x4E2D));
        require(!validateRtkStreamConfig(candidate), "component limits count UTF-8 bytes");
        candidate.*field = QString(QChar::Null);
        require(!validateRtkStreamConfig(candidate), "embedded null cannot truncate a C path");
    }
    config.mountpoint = QStringLiteral("MOUNT");
    config.outputPort = QString(124, QLatin1Char('P'));
    require(!validateRtkStreamConfig(config), "serial port name remains bounded");
    config.outputPort = QStringLiteral("COM3");
    config.outputPathOverride = QStringLiteral("COM3:115200:8:n:1:") + QString(64, QLatin1Char('F'));
    require(!validateRtkStreamConfig(config), "serial output requires an explicit device and baud rate");
    config.outputMode = RtkStreamConfig::OutputMode::TcpClient;
    config.outputPathOverride = QString(1024, QLatin1Char('T'));
    require(!service.start(config, &error), "oversized output path is rejected before C API");
    config.outputPathOverride = QStringLiteral("127.0.0.1:2102");
    require(validateRtkStreamConfig(config), "TCP output override remains supported");

    require(serialPortNamesReferToSamePort(QStringLiteral("COM3"), QStringLiteral("com3")),
            "Windows COM names compare case-insensitively");
    require(serialPortNamesReferToSamePort(QStringLiteral("COM12"), QStringLiteral("\\\\.\\COM12")),
            "Win32 device prefix resolves to the same COM port");
    require(!serialPortNamesReferToSamePort(QStringLiteral("COM3"), QStringLiteral("COM4")),
            "different COM ports remain distinct");
    require(!serialPortNamesReferToSamePort(QString(), QStringLiteral("COM3")),
            "an empty port never conflicts");

    QTcpServer caster;
    QTcpServer destination;
    require(caster.listen(QHostAddress::LocalHost, 0) && destination.listen(QHostAddress::LocalHost, 0),
            "create isolated local NTRIP and output peers");
    config.port = QString::number(caster.serverPort());
    config.outputPathOverride = QStringLiteral("127.0.0.1:%1").arg(destination.serverPort());
    config.sendNmeaGga = true;
    config.nmeaLatitudeDeg = 22.0;
    config.nmeaLongitudeDeg = 114.0;
    config.nmeaHeightM = 10.0;
    require(service.start(config, &error), "start actual RTKLIB relay with local peers");
    auto awaitCondition = [](auto condition, int timeoutMs) {
        QElapsedTimer deadline;
        deadline.start();
        while (!condition() && deadline.elapsed() < timeoutMs) {
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }
        return condition();
    };
    require(awaitCondition([&] { return caster.hasPendingConnections(); }, 3000), "RTK connects to caster");
    QTcpSocket *peer = caster.nextPendingConnection();
    QByteArray received;
    require(awaitCondition([&] { received += peer->readAll(); return received.contains("\r\n\r\n"); }, 3000),
            "NTRIP request arrives");
    peer->write("ICY 200 OK\r\n\r\n");
    received.clear();
    require(awaitCondition([&] { received += peer->readAll(); return received.contains(",2200.0000000,N,11400.0000000,E,"); }, 4000),
            "caster receives initial GGA position");
    service.updateNmeaPosition(true, 23.0, 115.0, 20.0);
    received.clear();
    require(awaitCondition([&] { received += peer->readAll(); return received.contains(",2300.0000000,N,11500.0000000,E,"); }, 2500),
            "running relay uses updated GGA without reconnect");
    service.updateNmeaPosition(false, 0, 0, 0);
    // Drain a GGA already in flight before invalidation, then observe a full cycle.
    QElapsedTimer quiet;
    quiet.start();
    while (quiet.elapsed() < 100) { QCoreApplication::processEvents(); peer->readAll(); QThread::msleep(2); }
    received.clear();
    require(!awaitCondition([&] { received += peer->readAll(); return received.contains("GGA"); }, 1300),
            "invalid position stops generated GGA");
    service.updateNmeaPosition(true, 24.0, 116.0, 30.0);
    received.clear();
    require(awaitCondition([&] { received += peer->readAll(); return received.contains(",2400.0000000,N,11600.0000000,E,"); }, 2500),
            "GGA resumes on the existing caster connection after fix recovery");
    service.stop();
    config.outputMode = RtkStreamConfig::OutputMode::Serial;
    config.outputPathOverride.clear();
    config.outputPort = QStringLiteral("TEST-SERIAL");
    config.sendNmeaGga = false;
    // RTKLIB checks TCP inactivity before recv(). Keep the original caster peer
    // alive through the first 1 s rate sample (1600 ms wait below). This same
    // timeout also drives the serial watchdog, inside the 2500 ms fault budget.
    config.timeoutMs = 2000;
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        config.relayBack = attempt;
        auto *serial = new SerialProbe;
        require(RtkSerialTestAccess::start(service, config, serial), "start local serial route");
        require(!service.stats().outputBytes && service.stats().serialError.isEmpty(), "serial stats reset on restart");
        require(awaitCondition([&] { return caster.hasPendingConnections(); }, 3000), "serial route connects");
        peer = caster.nextPendingConnection();
        received.clear();
        require(awaitCondition([&] { received += peer->readAll(); return received.contains("\r\n\r\n"); }, 3000),
                "serial route sends NTRIP request");
        const QByteArray payload = QByteArray::fromHex("d300030000ff001234").repeated(150);
        peer->write("ICY 200 OK\r\n");
        peer->write(payload);
        require(awaitCondition([&] { return service.isRunning() && serial->sent == payload; }, 2000), "raw binary delivered once without conversion");
        auto stats = service.stats();
        require(stats.outputBytes == 0 && stats.serialPendingBytes == payload.size(), "queued is not completed");
        serial->complete(11);
        stats = service.stats();
        require(stats.outputBytes == 11 && stats.serialPendingBytes == payload.size() - 11, "partial completion");
        serial->complete(payload.size() - 11);
        service.updateNmeaPosition(false, 0, 0, 0);
        serial->receive("$GPGGA,probe\r\n");
        received.clear();
        require(awaitCondition([&] { received += peer->readAll(); return received.contains("$GPGGA,probe"); }, 300) == bool(attempt),
                "only direct mode permits serial relay after fix loss");
        stats = service.stats();
        require(stats.outputBytes == payload.size() && !stats.serialPendingBytes, "all serial completions counted");
        require(awaitCondition([&] { return service.stats().outputBps > 0; }, 1600), "completed writes drive the output rate");
        require(service.stats().rtcmDiagnosticBytes == quint64(payload.size()), "serial pump preserves input diagnostics");
        require(peer->state() == QAbstractSocket::ConnectedState && !caster.hasPendingConnections(),
                "original NTRIP peer remains connected before serial fault injection");
        serial->shortWrite = attempt;
        QElapsedTimer faultTimer;
        faultTimer.start();
        require(peer->write(payload) == payload.size(), "caster queues serial fault payload");
        // stop() destroys the probe on error. Observe retained counters instead.
        const bool reported = awaitCondition([&] { return !service.stats().serialError.isEmpty(); }, 2500);
        stats = service.stats();
        require(stats.rtcmDiagnosticBytes > quint64(payload.size()), "fault payload reached the serial pump");
        require(reported, attempt ? "short write is reported" : "missing completion is reported");
        if (!attempt)
        {
            require(stats.serialPendingBytes == payload.size() && stats.outputBytes == payload.size(),
                    "unacknowledged write remains pending without increasing completed bytes");
            require(faultTimer.elapsed() >= config.timeoutMs, "stall watchdog waits for the new pending write");
        }
        require(!service.isRunning() && service.stats().serialError.contains(attempt ? "Serial write" : "progress"),
                "fault stops forwarding and retains its cause");
        service.stop();
    }
    std::cout << "rtk_serial_topology_test passed\n";
    return 0;
}
