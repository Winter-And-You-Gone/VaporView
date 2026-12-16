#include "RtkStreamService.h"

#include <QElapsedTimer>
#include <QSerialPort>
#include <QStringList>
#include <QTimer>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "rtklib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>
#include <string>

extern "C" int strsvrpeek(strsvr_t *svr, uint8_t *buff, int nmax);

bool serialPortNamesReferToSamePort(const QString& first, const QString& second)
{
    auto normalize = [](QString value) {
        value = value.trimmed();
        value.replace(QLatin1Char('/'), QLatin1Char('\\'));
        if (value.startsWith(QStringLiteral("\\\\.\\")) ||
            value.startsWith(QStringLiteral("\\\\?\\")))
        {
            value.remove(0, 4);
        }
        return value;
    };

    const QString normalizedFirst = normalize(first);
    const QString normalizedSecond = normalize(second);
    return !normalizedFirst.isEmpty() &&
        !normalizedSecond.isEmpty() &&
        normalizedFirst.compare(normalizedSecond, Qt::CaseInsensitive) == 0;
}

namespace
{
constexpr int kStreamBufferSize = 32768;
constexpr int kRtcmPeekChunkSize = 4096;
constexpr int kRtcmFirstBytesLimit = 32;

QString sanitizeField(const QString &value)
{
    QString sanitized = value.trimmed();
    sanitized.remove(QLatin1Char('\r'));
    sanitized.remove(QLatin1Char('\n'));
    return sanitized;
}

QString buildNtripPath(const RtkStreamConfig &config)
{
    const QString server = sanitizeField(config.server);
    const QString port = sanitizeField(config.port);
    const QString mountpoint = sanitizeField(config.mountpoint);
    const QString username = sanitizeField(config.username);
    const QString password = config.password;

    if (!username.isEmpty())
    {
        // RTKLIB STR_NTRIPCLI expects a raw NTRIP path, not a URL with scheme.
        return QString("%1:%2@%3:%4/%5")
            .arg(username, password, server, port, mountpoint);
    }

    return QString("%1:%2/%3")
        .arg(server, port, mountpoint);
}

QString buildOutputPath(const RtkStreamConfig &config)
{
    return sanitizeField(config.outputMode == RtkStreamConfig::OutputMode::Serial
                             ? config.outputPort : config.outputPathOverride);
}

QString trimRtklibMessage(const char *message)
{
    if (!message)
    {
        return {};
    }

    QString text = QString::fromLocal8Bit(message).trimmed();
    if (text.endsWith(QLatin1Char(',')))
    {
        text.chop(1);
        text = text.trimmed();
    }
    return text;
}

bool hasValidNmeaPosition(const RtkStreamConfig &config)
{
    return config.sendNmeaGga &&
        std::isfinite(config.nmeaLatitudeDeg) &&
        std::isfinite(config.nmeaLongitudeDeg) &&
        std::isfinite(config.nmeaHeightM) &&
        std::abs(config.nmeaLatitudeDeg) <= 90.0 &&
        std::abs(config.nmeaLongitudeDeg) <= 180.0;
}

QString bytesToHex(const std::vector<uint8_t> &bytes)
{
    QStringList parts;
    parts.reserve(static_cast<int>(bytes.size()));
    for (uint8_t byte : bytes)
    {
        parts.append(QString::number(byte, 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
    return parts.join(QLatin1Char(' '));
}

QString bytesToAsciiPreview(const std::vector<uint8_t> &bytes)
{
    QString preview;
    preview.reserve(static_cast<int>(bytes.size()));
    for (uint8_t byte : bytes)
    {
        if (byte >= 0x20 && byte <= 0x7E)
        {
            preview.append(QChar(static_cast<char>(byte)));
        }
        else if (byte == '\r' || byte == '\n' || byte == '\t')
        {
            preview.append(QLatin1Char(' '));
        }
        else
        {
            preview.append(QLatin1Char('.'));
        }
    }
    return preview.simplified();
}

QString formatMessageTypes(const std::map<int, int> &messageTypeCounts)
{
    QStringList parts;
    int emitted = 0;
    for (const auto &entry : messageTypeCounts)
    {
        parts.append(QStringLiteral("%1x%2").arg(entry.first).arg(entry.second));
        if (++emitted >= 8)
        {
            break;
        }
    }
    return parts.join(QStringLiteral(", "));
}
}

struct RtkStreamService::Impl
{
    strsvr_t server{};
    std::unique_ptr<QIODevice> serial;
    QTimer pump;
    QElapsedTimer progress;
    QElapsedTimer rateTimer;
    qint64 rateBaseline = 0;
    bool allowRelay = false;
    bool relay = false;
    int timeoutMs = 0;
    RtkStreamStats tx;

    void pumpSerial()
    {
        if (!running || !serial || !tx.serialError.isEmpty()) return;
        // RTKLIB keeps at most buffsize bytes. Drain in one locked read and fail
        // closed on saturation rather than forwarding a potentially truncated frame.
        std::array<uint8_t, kStreamBufferSize> data;
        const int n = strsvrpeek(&server, data.data(), int(data.size()));
        if (n == int(data.size()) || tx.serialPendingBytes + n > 65536)
            tx.serialError = QStringLiteral("RTCM buffer full");
        else if (tx.serialPendingBytes && progress.elapsed() >= timeoutMs)
            tx.serialError = QStringLiteral("No serial write progress for %1 ms").arg(timeoutMs);
        else if (n > 0)
        {
            appendDiagnosticBytes(data.data(), n);
            if (!tx.serialPendingBytes) progress.start();
            tx.serialPendingBytes += n;
            const qint64 accepted = serial->write(reinterpret_cast<const char *>(data.data()), n);
            if (accepted != n)
            {
                tx.serialPendingBytes -= n - qMax<qint64>(0, accepted);
                if (tx.serialError.isEmpty())
                    tx.serialError = QStringLiteral("Serial write %1/%2 B: %3").arg(accepted).arg(n).arg(serial->errorString());
            }
        }
        const auto elapsed = rateTimer.elapsed();
        if (elapsed >= 1000)
        {
            tx.outputBps = int((tx.outputBytes - rateBaseline) * 8000 / elapsed);
            rateBaseline = tx.outputBytes;
            rateTimer.restart();
        }
    }

    void attachSerial(std::unique_ptr<QIODevice> device, const RtkStreamConfig& config)
    {
        serial = std::move(device);
        tx.serialPort = config.outputPort;
        timeoutMs = qMax(1000, config.timeoutMs);
        allowRelay = config.relayBack == 1;
        relay = allowRelay && !hasValidNmeaPosition(config);
        rateBaseline = 0;
        rateTimer.start();
        QObject::connect(serial.get(), &QIODevice::bytesWritten, serial.get(), [this](qint64 n) {
            if (n <= 0) return;
            tx.outputBytes += n;
            tx.serialPendingBytes -= n;
            progress.start();
        });
        QObject::connect(serial.get(), &QIODevice::readyRead, serial.get(), [this] {
            auto bytes = serial->readAll();
            if (running && relay && tx.serialError.isEmpty() && !bytes.isEmpty())
                strwrite(server.stream, reinterpret_cast<uint8_t *>(bytes.data()), int(bytes.size()));
        });
    }
    bool running = false;
    std::vector<uint8_t> rtcmParseBuffer;
    std::vector<uint8_t> firstInputBytes;
    std::map<int, int> rtcmMessageTypeCounts;
    std::uint64_t rtcmDiagnosticBytes = 0;
    int rtcm3FrameCount = 0;
    int rtcm3CrcOkCount = 0;
    int rtcm3CrcFailCount = 0;
    int nonRtcmByteCount = 0;

    void resetDiagnostics()
    {
        rtcmParseBuffer.clear();
        firstInputBytes.clear();
        rtcmMessageTypeCounts.clear();
        rtcmDiagnosticBytes = 0;
        rtcm3FrameCount = 0;
        rtcm3CrcOkCount = 0;
        rtcm3CrcFailCount = 0;
        nonRtcmByteCount = 0;
    }

    void appendDiagnosticBytes(const uint8_t *data, int size)
    {
        if (!data || size <= 0)
        {
            return;
        }

        rtcmDiagnosticBytes += static_cast<std::uint64_t>(size);
        for (int i = 0; i < size && static_cast<int>(firstInputBytes.size()) < kRtcmFirstBytesLimit; ++i)
        {
            firstInputBytes.push_back(data[i]);
        }

        rtcmParseBuffer.insert(rtcmParseBuffer.end(), data, data + size);
        parseRtcm3Frames();
    }

    void parseRtcm3Frames()
    {
        while (!rtcmParseBuffer.empty())
        {
            const auto sync = std::find(rtcmParseBuffer.begin(), rtcmParseBuffer.end(), static_cast<uint8_t>(0xD3));
            if (sync == rtcmParseBuffer.end())
            {
                nonRtcmByteCount += static_cast<int>(rtcmParseBuffer.size());
                rtcmParseBuffer.clear();
                return;
            }

            if (sync != rtcmParseBuffer.begin())
            {
                nonRtcmByteCount += static_cast<int>(std::distance(rtcmParseBuffer.begin(), sync));
                rtcmParseBuffer.erase(rtcmParseBuffer.begin(), sync);
            }

            if (rtcmParseBuffer.size() < 3)
            {
                return;
            }

            if ((rtcmParseBuffer[1] & 0xFCU) != 0U)
            {
                ++nonRtcmByteCount;
                rtcmParseBuffer.erase(rtcmParseBuffer.begin());
                continue;
            }

            const int payloadLength = ((rtcmParseBuffer[1] & 0x03) << 8) | rtcmParseBuffer[2];
            const int frameLength = 3 + payloadLength + 3;
            if (static_cast<int>(rtcmParseBuffer.size()) < frameLength)
            {
                return;
            }

            ++rtcm3FrameCount;
            const uint32_t expectedCrc =
                (static_cast<uint32_t>(rtcmParseBuffer[3 + payloadLength]) << 16) |
                (static_cast<uint32_t>(rtcmParseBuffer[4 + payloadLength]) << 8) |
                static_cast<uint32_t>(rtcmParseBuffer[5 + payloadLength]);
            const uint32_t actualCrc = rtk_crc24q(rtcmParseBuffer.data(), 3 + payloadLength);
            if (actualCrc == expectedCrc)
            {
                ++rtcm3CrcOkCount;
            }
            else
            {
                ++rtcm3CrcFailCount;
            }

            if (payloadLength >= 2)
            {
                const int messageType =
                    (static_cast<int>(rtcmParseBuffer[3]) << 4) |
                    (static_cast<int>(rtcmParseBuffer[4]) >> 4);
                ++rtcmMessageTypeCounts[messageType];
            }

            rtcmParseBuffer.erase(rtcmParseBuffer.begin(), rtcmParseBuffer.begin() + frameLength);
        }

        if (rtcmParseBuffer.size() > 2048)
        {
            const int discardCount = static_cast<int>(rtcmParseBuffer.size() - 2048);
            nonRtcmByteCount += discardCount;
            rtcmParseBuffer.erase(rtcmParseBuffer.begin(), rtcmParseBuffer.end() - 2048);
        }
    }

    void collectPeekDiagnostics()
    {
        if (!running || !server.state)
        {
            return;
        }

        std::array<uint8_t, kRtcmPeekChunkSize> buffer = {};
        while (true)
        {
            const int readBytes = strsvrpeek(&server, buffer.data(), static_cast<int>(buffer.size()));
            if (readBytes <= 0)
            {
                break;
            }
            appendDiagnosticBytes(buffer.data(), readBytes);
            if (readBytes < static_cast<int>(buffer.size()))
            {
                break;
            }
        }
    }
};

bool validateRtkStreamConfig(const RtkStreamConfig& config, QString *errorMessage)
{
    if (errorMessage) errorMessage->clear();
    auto bounded = [errorMessage](const QString& value, qsizetype maximum, const char *field) {
        if (value.contains(QChar::Null) || value.toUtf8().size() > maximum)
        {
            if (errorMessage)
                *errorMessage = QStringLiteral("RTK %1 contains a null character or exceeds %2 UTF-8 bytes.")
                    .arg(QString::fromLatin1(field)).arg(maximum);
            return false;
        }
        return true;
    };

    // decodetcppath stores these components in 256-byte C arrays. Reject
    // truncation as well as overflow; a truncated credential is not equivalent.
    if (!bounded(sanitizeField(config.server), 255, "server") ||
        !bounded(sanitizeField(config.port), 255, "port") ||
        !bounded(sanitizeField(config.username), 255, "username") ||
        !bounded(config.password, 255, "password") ||
        !bounded(sanitizeField(config.mountpoint), 255, "mountpoint") ||
        !bounded(buildNtripPath(config), MAXSTRPATH - 1, "input path") ||
        !bounded(buildOutputPath(config), MAXSTRPATH - 1, "output path"))
    {
        return false;
    }
    const QString output = buildOutputPath(config);
    if (config.outputMode == RtkStreamConfig::OutputMode::Serial)
    {
        if (!bounded(output, 123, "serial port")) return false;
        if (!config.outputPathOverride.isEmpty())
        {
            if (errorMessage) *errorMessage = QStringLiteral("Use outputPort and baudrate for serial output.");
            return false;
        }
    }
    else
    {
        // TCP output overrides use the same bounded component parser.
        QString components = output;
        components.replace(QLatin1Char('@'), QLatin1Char(':'));
        components.replace(QLatin1Char('/'), QLatin1Char(':'));
        for (const QString& component : components.split(QLatin1Char(':')))
            if (!bounded(component, 255, "TCP output component")) return false;
    }
    return true;
}

RtkStreamService::RtkStreamService()
    : impl_(std::make_unique<Impl>())
{
    strsvrinit(&impl_->server, 1);
    QObject::connect(&impl_->pump, &QTimer::timeout, &impl_->pump, [this] {
        impl_->pumpSerial();
        if (!impl_->tx.serialError.isEmpty()) stop();
    });
}

RtkStreamService::~RtkStreamService()
{
    stop();
}

void RtkStreamService::updateNmeaPosition(bool valid, double latitudeDeg, double longitudeDeg, double heightM)
{
    if (!impl_->running) return;
    valid = valid && std::isfinite(latitudeDeg) && std::isfinite(longitudeDeg) && std::isfinite(heightM) &&
        latitudeDeg >= -90.0 && latitudeDeg <= 90.0 && longitudeDeg >= -180.0 && longitudeDeg <= 180.0;
    double position[3] = {};
    if (valid)
    {
        const double llh[] = {latitudeDeg * D2R, longitudeDeg * D2R, heightM};
        pos2ecef(llh, position);
    }
    lock(&impl_->server.lock);
    for (int index = 0; index < 3; ++index) impl_->server.nmeapos[index] = position[index];
    impl_->server.nmeacycle = valid ? 1000 : 0;
    impl_->relay = impl_->allowRelay && !valid;
    impl_->server.relayback = (valid || impl_->serial) ? 0 : 1;
    impl_->server.nmeaupdated = tickget();
    impl_->server.nmeamaxage = 3000;
    unlock(&impl_->server.lock);
}

bool RtkStreamService::start(const RtkStreamConfig &config, QString *errorMessage)
{
    return startWithDevice(config, errorMessage, {});
}

bool RtkStreamService::startWithDevice(const RtkStreamConfig& config, QString *errorMessage,
                                       std::unique_ptr<QIODevice> device)
{
    if (!validateRtkStreamConfig(config, errorMessage))
    {
        return false;
    }
    const QString outputPath = buildOutputPath(config);
    if (sanitizeField(config.server).isEmpty() ||
        sanitizeField(config.port).isEmpty() ||
        sanitizeField(config.mountpoint).isEmpty() ||
        outputPath.isEmpty())
    {
        if (errorMessage)
        {
            *errorMessage = QStringLiteral("Missing required RTK stream fields.");
        }
        return false;
    }

    stop();
    impl_->resetDiagnostics();

    const QString ntripPath = buildNtripPath(config);
    impl_->tx = {};
    const bool local = config.outputMode == RtkStreamConfig::OutputMode::Serial;
    if (local && !device)
    {
        auto port = std::make_unique<QSerialPort>();
        port->setPortName(sanitizeField(config.outputPort));
        if (!port->setBaudRate(config.baudrate) || !port->setDataBits(QSerialPort::Data8) ||
            !port->setParity(QSerialPort::NoParity) || !port->setStopBits(QSerialPort::OneStop) ||
            !port->setFlowControl(QSerialPort::NoFlowControl) || !port->open(QIODevice::ReadWrite) ||
            !port->setDataTerminalReady(false) || !port->setRequestToSend(false))
        {
            if (errorMessage) *errorMessage = config.outputPort + QStringLiteral(": ") + port->errorString();
            return false;
        }
        QObject::connect(port.get(), &QSerialPort::errorOccurred, port.get(), [this, p = port.get()](auto error) {
            if (error != QSerialPort::NoError && impl_->running && impl_->tx.serialError.isEmpty())
                impl_->tx.serialError = p->errorString();
        });
        device = std::move(port);
    }
    // Serial mode uses only the RTKLIB input. TCP sinks keep their native output stream.
    impl_->server.nstr = local ? 1 : 2;
    std::string inputPathStorage = ntripPath.toUtf8().toStdString();
    std::string outputPathStorage = outputPath.toUtf8().toStdString();
    std::array<char *, 2> paths = {
        inputPathStorage.data(),
        outputPathStorage.data(),
    };

    char emptyLog0[] = "";
    char emptyLog1[] = "";
    std::array<char *, 2> logs = {emptyLog0, emptyLog1};
    std::array<strconv_t *, 1> nullConverters = {nullptr};
    std::array<char *, 2> nullCommands = {nullptr, nullptr};
    std::array<char *, 2> nullPeriodicCommands = {nullptr, nullptr};
    std::array<int, 2> streamTypes = {STR_NTRIPCLI, STR_TCPCLI};
    std::array<double, 3> nmeaPos = {};
    const bool sendNmeaGga = hasValidNmeaPosition(config);
    if (sendNmeaGga)
    {
        const double llh[] = {
            config.nmeaLatitudeDeg * D2R,
            config.nmeaLongitudeDeg * D2R,
            config.nmeaHeightM,
        };
        pos2ecef(llh, nmeaPos.data());
    }

    std::array<int, 8> options = {
        (std::max)(1000, config.timeoutMs),
        (std::max)(100, config.reconnectMs),
        2000,
        kStreamBufferSize,
        10,
        sendNmeaGga ? (std::max)(1000, config.nmeaGgaCycleMs) : 0,
        30,
        local || sendNmeaGga ? 0 : (std::max)(0, config.relayBack),
    };

    if (!strsvrstart(
            &impl_->server,
            options.data(),
            streamTypes.data(),
            paths.data(),
            logs.data(),
            nullConverters.data(),
            nullCommands.data(),
            nullPeriodicCommands.data(),
            sendNmeaGga ? nmeaPos.data() : nullptr))
    {
        impl_->running = false;
        if (errorMessage)
        {
            const QString message = stats().message;
            *errorMessage = message.isEmpty() ? QStringLiteral("Failed to start embedded RTK stream service.") : message;
        }
        return false;
    }

    impl_->running = true;
    if (local)
    {
        impl_->attachSerial(std::move(device), config);
        impl_->pump.start(20);
    }
    return true;
}

void RtkStreamService::stop()
{
    impl_->running = false;
    if (impl_->serial)
    {
        impl_->pump.stop();
        impl_->serial.reset();
    }
    if (!impl_->server.state) return;

    std::array<char *, 2> nullCommands = {nullptr, nullptr};
    strsvrstop(&impl_->server, nullCommands.data());
}

bool RtkStreamService::isRunning() const
{
    return impl_->running && impl_->server.state != 0;
}

RtkStreamStats RtkStreamService::stats() const
{
    RtkStreamStats result = impl_->tx;
    result.running = isRunning();
    const bool local = !result.serialPort.isEmpty();
    if (!local) impl_->collectPeekDiagnostics();

    std::array<int, 2> stat = {};
    std::array<int, 2> logStat = {};
    std::array<int, 2> bytes = {};
    std::array<int, 2> bps = {};
    std::array<char, MAXSTRMSG * 4> message = {};

    strsvrstat(&impl_->server, stat.data(), logStat.data(), bytes.data(), bps.data(), message.data());

    if (local) stat[1] = !result.serialError.isEmpty() ? -1 : result.running ? 2 : 0;
    static constexpr std::array<char, 5> kStateChars = {'E', '-', 'W', 'C', 'C'};
    QString mask;
    mask.reserve(5);
    for (int i = 0; i < 5; ++i)
    {
        const int code = i < static_cast<int>(stat.size()) ? stat[static_cast<std::size_t>(i)] : 0;
        result.streamStates[static_cast<std::size_t>(i)] = code;
        const int index = std::clamp(code + 1, 0, static_cast<int>(kStateChars.size() - 1));
        mask.append(QChar(kStateChars[static_cast<std::size_t>(index)]));
    }

    result.inputBytes = bytes[0];
    if (!local) result.outputBytes = bytes[1];
    result.inputBps = bps[0];
    if (!local) result.outputBps = bps[1];
    result.rtcmDiagnosticBytes = impl_->rtcmDiagnosticBytes;
    result.rtcm3FrameCount = impl_->rtcm3FrameCount;
    result.rtcm3CrcOkCount = impl_->rtcm3CrcOkCount;
    result.rtcm3CrcFailCount = impl_->rtcm3CrcFailCount;
    result.nonRtcmByteCount = impl_->nonRtcmByteCount;
    result.rtcm3PendingBytes = static_cast<int>(impl_->rtcmParseBuffer.size());
    result.streamStateMask = mask;
    result.firstInputHex = bytesToHex(impl_->firstInputBytes);
    result.firstInputAscii = bytesToAsciiPreview(impl_->firstInputBytes);
    result.rtcmMessageTypes = formatMessageTypes(impl_->rtcmMessageTypeCounts);
    result.message = trimRtklibMessage(message.data());
    if (local)
    {
        result.message += QStringLiteral(" (1) %1").arg(result.serialPort);
        if (!result.serialError.isEmpty()) result.message += QStringLiteral(": ") + result.serialError;
    }
    return result;
}
