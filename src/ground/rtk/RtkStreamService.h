#ifndef VAPORVIEW_RTK_STREAM_SERVICE_H
#define VAPORVIEW_RTK_STREAM_SERVICE_H

#include <QString>

#include <array>
#include <cstdint>
#include <memory>

class QIODevice;

struct RtkStreamConfig
{
    enum class OutputMode
    {
        Serial,
        TcpClient,
    };

    QString server;
    QString port;
    QString username;
    QString password;
    QString mountpoint;
    QString outputPort;
    QString outputPathOverride;
    OutputMode outputMode = OutputMode::Serial;
    int baudrate = 115200;
    int timeoutMs = 5000;
    int reconnectMs = 1000;
    int relayBack = 1;
    bool sendNmeaGga = false;
    int nmeaGgaCycleMs = 1000;
    double nmeaLatitudeDeg = 0.0;
    double nmeaLongitudeDeg = 0.0;
    double nmeaHeightM = 0.0;
};

struct RtkStreamStats
{
    bool running = false;
    int inputBytes = 0;
    qint64 outputBytes = 0;
    QString serialPort;
    QString serialError;
    qint64 serialPendingBytes = 0;
    int inputBps = 0;
    int outputBps = 0;
    std::uint64_t rtcmDiagnosticBytes = 0;
    int rtcm3FrameCount = 0;
    int rtcm3CrcOkCount = 0;
    int rtcm3CrcFailCount = 0;
    int nonRtcmByteCount = 0;
    int rtcm3PendingBytes = 0;
    std::array<int, 5> streamStates = {};
    QString streamStateMask;
    QString firstInputHex;
    QString firstInputAscii;
    QString rtcmMessageTypes;
    QString message;
};

bool serialPortNamesReferToSamePort(const QString& first, const QString& second);
bool validateRtkStreamConfig(const RtkStreamConfig& config, QString *errorMessage = nullptr);

class RtkStreamService
{
public:
    RtkStreamService();
    ~RtkStreamService();

    bool start(const RtkStreamConfig &config, QString *errorMessage = nullptr);
    void updateNmeaPosition(bool valid, double latitudeDeg, double longitudeDeg, double heightM);
    void stop();
    bool isRunning() const;
    RtkStreamStats stats() const;

private:
    friend class RtkSerialTestAccess;
    bool startWithDevice(const RtkStreamConfig& config, QString *errorMessage, std::unique_ptr<QIODevice> device);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

#endif
