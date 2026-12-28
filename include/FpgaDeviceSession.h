#pragma once

#include "FpgaSensorDecoder.h"
#include "FpgaUsbTransport.h"
#include "FpgaVlp1.h"
#include "FpgaWaveformAssembler.h"
#include "data_types.h"

#include <QObject>
#include <QElapsedTimer>
#include <QMap>
#include <QQueue>
#include <QTimer>
#include <QVector>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace VaporView::Ground::Devices
{

struct FpgaCapabilities
{
    quint32 status = 0;
    quint32 capabilities = 0;
    quint32 protocolVersion = 0;
    quint32 timeClockHz = 0;
    quint32 maxBulkPayload = 0;
    quint32 maxCommandFrame = 0;
    quint32 extensions = 0;
    bool valid = false;
};

enum class FpgaSessionState
{
    Closed,
    Opening,
    Ready,
    Error,
};

struct FpgaRegisterReadResult
{
    quint32 address = 0;
    QVector<quint32> values;
};

class FpgaDeviceSession final : public QObject
{
    Q_OBJECT

public:
    explicit FpgaDeviceSession(std::unique_ptr<FpgaUsbTransport> transport = {},
                                QObject *parent = nullptr);
    ~FpgaDeviceSession() override;

    FpgaDeviceSession(const FpgaDeviceSession&) = delete;
    FpgaDeviceSession& operator=(const FpgaDeviceSession&) = delete;

    bool open(const QString& locator = QString(), QString *errorMessage = nullptr);
    void close();
    bool isOpen() const;
    FpgaSessionState state() const;
    QString stateDetail() const;
    const FpgaCapabilities& capabilities() const;
    FpgaUsbTransport* transport() const;
    QVariantMap receiveTiming() const;

    // Also available for synchronous drains and deterministic replay tests.
    void poll();
    void setRawWaveFrameCapture(bool captureRaw0x1000, bool captureDlia0x1001);
    void setEmitFrameReceivedForDataFrames(bool enabled);
    void cancelQueuedCommands();
    void cancelCommands(const QVector<quint32>& sequences);
    void ingestReplayBytes(const QByteArray& bytes);
    void flushWaveforms(quint16 source = 0);

    quint32 ping(const QByteArray& echo = {}, quint16 source = 0x0001);
    quint32 requestCapabilities(quint16 source = 0x0001);
    quint32 readRegisters(quint32 address, quint16 count, quint16 source = 0x0001);
    quint32 writeRegisters(quint32 address, const QVector<quint32>& values,
                           quint16 flags = 0, quint16 source = 0x0001);
    // One USB transfer, with a separately matched acknowledgement for every
    // byte written to the same FIFO register. Requires an idle command queue.
    QVector<quint32> writeRepeatedRegister(quint32 address, const QByteArray& bytes,
                                           quint16 source = 0x0001);
    QVector<quint32> readRepeatedRegister(quint32 address, quint16 count,
                                          quint16 source = 0x0001);
    quint32 maskedWrite(quint32 address, quint32 mask, quint32 value,
                        quint16 source = 0x0001);
    quint32 commitConfig(quint64 moduleMask, quint16 source = 0x0001);
    quint32 startAcquisition(quint64 sourceMask = 0x7D, quint16 source = 0x0001);
    quint32 stopAcquisition(quint64 sourceMask = 0x7D, quint16 source = 0x0001);
    quint32 setStreamMask(quint64 enableMask, quint64 rawEnableMask,
                          quint16 source = 0x0001);
    quint32 managementAction(quint16 message, quint16 source, const QVector<quint32>& words);
    // STOP, disable and real owner heartbeats bypass ordinary queued reads.
    // Each write has its own acknowledgement and is never automatically retried.
    quint32 motorSafetyAction(quint32 action);
    quint32 sensorAction(quint32 action, quint32 value, quint16 source = 0x0001);

signals:
    void usbBytesReceived(const QByteArray& bytes);
    void commandSent(const QByteArray& wireBytes);
    void stateChanged(VaporView::Ground::Devices::FpgaSessionState state,
                      const QString& detail);
    void frameReceived(quint8 frameType, quint32 sequence, quint16 source,
                       quint16 message, quint64 timestamp, quint32 flags,
                       const QByteArray& payload);
    void rawFrameReceived(quint32 sequence, quint16 source, quint16 message,
                          const QByteArray& frameBytes);
    void sensorReadingReceived(const VaporView::FpgaSensor::Reading& reading);
    void waveformCompleted(const VaporView::FpgaWave::CompletedStream& stream);
    void ptbDataUpdated(const PtbData& data);
    void hc2aDataUpdated(const Hc2aData& data);
    void lidarDataUpdated(const LidarData& data);
    void capabilitiesChanged(const VaporView::Ground::Devices::FpgaCapabilities& capabilities);
    void registerReadCompleted(quint32 sequence, quint32 address,
                               const QVector<quint32>& values);
    void commandCompleted(quint32 sequence, quint16 message, bool success,
                          quint32 status, const QByteArray& payload);
    void commandTimedOut(quint32 sequence, quint16 message);
    void errorOccurred(const QString& message);

private:
    struct QueuedCommand
    {
        quint32 sequence = 0;
        quint16 source = 0;
        quint16 message = 0;
        QByteArray bytes;
        bool readRetryAllowed = true;
    };

    struct PendingCommand
    {
        QueuedCommand command;
        QElapsedTimer timer;
        bool readRetried = false;
    };

    quint32 enqueue(quint16 source, quint16 message,
                    const std::vector<std::uint8_t>& bytes);
    void dispatchNext();
    void scheduleCommandTimeoutCheck();
    QVector<quint32> dispatchRepeated(const QVector<QueuedCommand>& commands);
    void processFrame(const VaporView::FpgaVlp1::Frame& frame);
    void setState(FpgaSessionState state, const QString& detail);
    static bool parseCapabilities(const QByteArray& payload, FpgaCapabilities& result);
    static bool parseRegisterRead(const QByteArray& payload, FpgaRegisterReadResult& result);
    static quint32 readU32(const char *data);

    std::unique_ptr<FpgaUsbTransport> transport_;
    VaporView::FpgaVlp1::StreamParser parser_;
    VaporView::FpgaWave::Assembler waveformAssembler_;
    QTimer pollTimer_;
    struct ReceiveWindow {
        qint64 second = -1, bytes = 0, reads = 0, empty = 0;
        qint64 idle = 0, read = 0, gap = 0, ingest = 0;
    };
    std::array<ReceiveWindow, 4> receiveWindows_{};
    QElapsedTimer receiveClock_;
    qint64 lastServiceUs_ = -1, lastDataUs_ = -1;
    bool polling_ = false;
    bool captureRaw0x1000_ = true;
    bool captureDlia0x1001_ = true;
    bool emitFrameReceivedForDataFrames_ = true;
    QQueue<QueuedCommand> commandQueue_;
    std::optional<PendingCommand> pendingCommand_;
    QMap<quint32, PendingCommand> motorSafetyCommands_;
    QMap<quint32, PendingCommand> repeatedCommands_;
    FpgaCapabilities capabilities_;
    FpgaSessionState state_ = FpgaSessionState::Closed;
    QString stateDetail_;
    quint32 nextSequence_ = 1;
    int commandTimeoutMs_ = 10000;
};

}  // namespace VaporView::Ground::Devices

Q_DECLARE_METATYPE(VaporView::Ground::Devices::FpgaCapabilities)
Q_DECLARE_METATYPE(VaporView::Ground::Devices::FpgaSessionState)
Q_DECLARE_METATYPE(VaporView::FpgaSensor::Reading)
