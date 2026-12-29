#include "FpgaDeviceSession.h"
#include "FpgaExtensions.h"
#include "shared/session/HarmonicWaveform.h"

#include <QDateTime>
#include <QScopedValueRollback>
#include <QScopeGuard>

#include <algorithm>
#include <chrono>
#include <limits>

namespace VaporView::Ground::Devices
{
namespace
{
constexpr quint16 kGetCapabilities = 0x0001;
constexpr quint16 kReadRegister = 0x0002;
constexpr quint16 kWriteRegister = 0x0003;
constexpr quint16 kMaskedWrite = 0x0004;
constexpr quint16 kCommitConfig = 0x0005;
constexpr quint16 kStartAcquisition = 0x0006;
constexpr quint16 kStopAcquisition = 0x0007;
constexpr quint16 kSetStreamMask = 0x000A;
constexpr quint16 kSensorAction = 0x000B;
constexpr quint16 kPing = 0x00FE;
constexpr quint8 kResponse = static_cast<quint8>(FpgaVlp1::FrameType::Response);
constexpr quint8 kData = static_cast<quint8>(FpgaVlp1::FrameType::Data);
constexpr int kMotorSafetyTimeoutMs = 500;

void appendU16(QByteArray& bytes, quint16 value)
{
    bytes.append(char(value & 0xFF));
    bytes.append(char((value >> 8) & 0xFF));
}

void appendU32(QByteArray& bytes, quint32 value)
{
    for (int i = 0; i < 4; ++i)
        bytes.append(char((value >> (8 * i)) & 0xFF));
}

void appendU64(QByteArray& bytes, quint64 value)
{
    for (int i = 0; i < 8; ++i)
        bytes.append(char((value >> (8 * i)) & 0xFF));
}

std::vector<std::uint8_t> toBytes(const QByteArray& data)
{
    std::vector<std::uint8_t> result;
    result.reserve(static_cast<std::size_t>(data.size()));
    for (const auto byte : data)
        result.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(byte)));
    return result;
}

}  // namespace

FpgaDeviceSession::FpgaDeviceSession(std::unique_ptr<FpgaUsbTransport> transport,
                                     QObject *parent)
    : QObject(parent)
    , transport_(transport ? std::move(transport) : makeFpgaUsbHardwareTransport())
{
    if (transport_)
        transport_->setParent(this);
    pollTimer_.setParent(this);
    pollTimer_.setInterval(1);
    connect(&pollTimer_, &QTimer::timeout, this, &FpgaDeviceSession::poll);
    connect(transport_.get(), &FpgaUsbTransport::inputReady, this, [this] {
        if (isOpen() && transport_->supportsInputReadyNotification()
            && (!pollTimer_.isActive() || pollTimer_.interval() != 0))
            pollTimer_.start(0);
    });
    qRegisterMetaType<FpgaSensor::Reading>();
    qRegisterMetaType<FpgaCapabilities>();
    qRegisterMetaType<FpgaSessionState>();
    qRegisterMetaType<FpgaWave::CompletedStream>();
}

FpgaDeviceSession::~FpgaDeviceSession()
{
    close();
    if (transport_)
        transport_->setParent(nullptr);
}

bool FpgaDeviceSession::open(const QString& locator, QString *errorMessage)
{
    close();
    if (!transport_)
    {
        const QString message = QStringLiteral("FPGA transport is not configured");
        setState(FpgaSessionState::Error, message);
        if (errorMessage)
            *errorMessage = message;
        return false;
    }

    setState(FpgaSessionState::Opening, QStringLiteral("opening FPGA transport"));
    parser_ = FpgaVlp1::StreamParser();
    waveformAssembler_.clear();
    commandQueue_.clear();
    pendingCommand_.reset();
    motorSafetyCommands_.clear();
    repeatedCommands_.clear();
    capabilities_ = {};
    if (!transport_->open(locator))
    {
        const QString message = transport_->diagnostic().detail.isEmpty()
            ? QStringLiteral("FPGA USB transport open failed")
            : transport_->diagnostic().detail;
        setState(FpgaSessionState::Error, message);
        if (errorMessage)
            *errorMessage = message;
        return false;
    }

    receiveWindows_ = {};
    lastServiceUs_ = lastDataUs_ = -1;
    receiveClock_.start();
    setState(FpgaSessionState::Ready, QStringLiteral("FPGA transport open"));
    const bool eventDriven = transport_->supportsInputReadyNotification();
    pollTimer_.setSingleShot(eventDriven);
    pollTimer_.start(eventDriven ? 0 : 1);
    return true;
}

void FpgaDeviceSession::close()
{
    pollTimer_.stop();
    commandQueue_.clear();
    pendingCommand_.reset();
    motorSafetyCommands_.clear();
    repeatedCommands_.clear();
    parser_ = FpgaVlp1::StreamParser();
    flushWaveforms();
    waveformAssembler_.clear();
    if (transport_ && transport_->isOpen())
        transport_->close();
    if (state_ != FpgaSessionState::Closed)
        setState(FpgaSessionState::Closed, QStringLiteral("FPGA transport closed"));
}

bool FpgaDeviceSession::isOpen() const
{
    return transport_ && transport_->isOpen();
}

FpgaSessionState FpgaDeviceSession::state() const
{
    return state_;
}

QString FpgaDeviceSession::stateDetail() const
{
    return stateDetail_;
}

const FpgaCapabilities& FpgaDeviceSession::capabilities() const
{
    return capabilities_;
}

FpgaUsbTransport* FpgaDeviceSession::transport() const
{
    return transport_.get();
}

// Keep the current and previous three seconds. A gap belongs to the second
// where servicing resumes. These are host observations, not USB bus timings.
QVariantMap FpgaDeviceSession::receiveTiming() const
{
    if (!receiveClock_.isValid()) return {};
    const qint64 now = receiveClock_.nsecsElapsed() / 1000;
    const qint64 first = qMax<qint64>(0, now / 1000000 - 3);
    ReceiveWindow total;
    for (const auto& w : receiveWindows_) {
        if (w.second < first) continue;
        total.bytes += w.bytes;
        total.reads += w.reads;
        total.empty += w.empty;
        total.idle = qMax(total.idle, w.idle);
        total.read = qMax(total.read, w.read);
        total.gap = qMax(total.gap, w.gap);
        total.ingest = qMax(total.ingest, w.ingest);
    }
    QVariantMap result{{"window_us", now - first * 1000000}, {"bytes", total.bytes}, {"read_calls", total.reads},
            {"empty_reads", total.empty}, {"max_service_idle_us", total.idle}, {"max_read_us", total.read},
            {"max_data_gap_us", qMax(total.gap, now - qMax<qint64>(lastDataUs_, 0))},
            {"max_ingest_us", total.ingest}};
    const auto bulk = transport_->diagnostic().fields.value("bulk_in_timing").toMap();
    if (bulk.contains("recent_max_finish_gap_us")) result["max_finish_gap_us"] = bulk.value("recent_max_finish_gap_us");
    return result;
}

void FpgaDeviceSession::poll()
{
    if (!isOpen() || polling_)
        return;

    const QScopedValueRollback guard(polling_, true);
    const bool eventDriven = transport_->supportsInputReadyNotification();
    if (eventDriven) pollTimer_.stop();
    const auto timeoutCheck = qScopeGuard([&] {
        if (eventDriven) scheduleCommandTimeoutCheck();
    });

    // Drain consecutive USB completions without a timer delay between packets.
    // Bound each batch so commands and disconnect events still get a turn.
    QElapsedTimer batchTimer;
    batchTimer.start();
    bool drained = false;
    for (int reads = 0; reads < 64 && isOpen(); ++reads)
    {
        QByteArray bytes;
        const qint64 start = receiveClock_.nsecsElapsed() / 1000;
        const qint64 count = transport_->read(bytes, 16 * 1024);
        const qint64 end = receiveClock_.nsecsElapsed() / 1000;
        if (count < 0)
        {
            const auto diagnostic = transport_->diagnostic();
            const QString message = diagnostic.state == FpgaUsbTransportState::Error && !diagnostic.detail.isEmpty()
                ? QStringLiteral("FPGA transport read failed: %1").arg(diagnostic.detail)
                : QStringLiteral("FPGA transport read failed");
            pollTimer_.stop();
            cancelQueuedCommands();
            flushWaveforms();
            transport_->close();
            setState(FpgaSessionState::Error, message);
            emit errorOccurred(message);
            return;
        }

        const auto second = end / 1000000;
        auto& w = receiveWindows_[second % receiveWindows_.size()];
        if (w.second != second) w = ReceiveWindow{second};
        ++w.reads;
        if (lastServiceUs_ >= 0) w.idle = qMax(w.idle, start - lastServiceUs_);
        w.read = qMax(w.read, end - start);
        lastServiceUs_ = end;
        if (bytes.isEmpty())
        {
            ++w.empty;
            drained = true;
            break;
        }
        w.bytes += count;
        w.gap = qMax(w.gap, end - qMax<qint64>(lastDataUs_, 0));
        lastDataUs_ = end;
        ingestReplayBytes(bytes);
        // Includes synchronous dispatch to consumers on the USB worker.
        lastServiceUs_ = receiveClock_.nsecsElapsed() / 1000;
        w.ingest = qMax(w.ingest, lastServiceUs_ - end);
        if (batchTimer.elapsed() >= 4)
            break;
    }

    if (!isOpen())
        return;
    if (!eventDriven)
        pollTimer_.setInterval(drained ? 1 : 0);
    else if (!drained)
        pollTimer_.start(0);

    const auto safetySequences = motorSafetyCommands_.keys();
    for (quint32 sequence : safetySequences) {
        const auto command = motorSafetyCommands_.constFind(sequence);
        if (command != motorSafetyCommands_.cend() && command->timer.elapsed() > kMotorSafetyTimeoutMs) {
            motorSafetyCommands_.remove(sequence);
            emit commandTimedOut(sequence, 12);
        }
    }

    const auto repeatedSequences = repeatedCommands_.keys();
    for (quint32 sequence : repeatedSequences) {
        const auto command = repeatedCommands_.constFind(sequence);
        if (command != repeatedCommands_.cend() && command->timer.elapsed() > commandTimeoutMs_) {
            const auto message = command->command.message;
            repeatedCommands_.remove(sequence);
            emit commandTimedOut(sequence, message);
        }
    }
    dispatchNext();

    if (pendingCommand_ && pendingCommand_->timer.elapsed() > commandTimeoutMs_)
    {
        const auto command = pendingCommand_->command;
        // A cancelled USB IN can lose a response. Only register reads are safe
        // to repeat; never replay a write whose execution is unknown.
        if (command.message == kReadRegister && command.readRetryAllowed && !pendingCommand_->readRetried) {
            pendingCommand_->readRetried = true;
            if (transport_->write(command.bytes) != command.bytes.size()) {
                pendingCommand_.reset();
                const QString message = QStringLiteral("FPGA register read retry failed");
                setState(FpgaSessionState::Error, message);
                emit errorOccurred(message);
                return;
            }
            pendingCommand_->timer.restart();
            emit commandSent(command.bytes);
            return;
        }
        pendingCommand_.reset();
        emit commandTimedOut(command.sequence, command.message);
        dispatchNext();
    }
}

void FpgaDeviceSession::scheduleCommandTimeoutCheck()
{
    if (!isOpen() || !transport_->supportsInputReadyNotification()
        || (pollTimer_.isActive() && pollTimer_.interval() == 0))
        return;

    if (!pendingCommand_ && repeatedCommands_.isEmpty() && motorSafetyCommands_.isEmpty()) {
        pollTimer_.stop();
        return;
    }

    qint64 remainingMs = 100;
    if (pendingCommand_)
        remainingMs = std::min(remainingMs, commandTimeoutMs_ - pendingCommand_->timer.elapsed());
    for (const auto& pending : repeatedCommands_)
        remainingMs = std::min(remainingMs, commandTimeoutMs_ - pending.timer.elapsed());
    for (const auto& pending : motorSafetyCommands_)
        remainingMs = std::min(remainingMs, kMotorSafetyTimeoutMs - pending.timer.elapsed());
    const int interval = int(std::clamp<qint64>(remainingMs + 1, 5, 100));
    if (!pollTimer_.isActive() || pollTimer_.remainingTime() > interval)
        pollTimer_.start(interval);
}

void FpgaDeviceSession::cancelQueuedCommands()
{
    commandQueue_.clear();
    pendingCommand_.reset();
    motorSafetyCommands_.clear();
    repeatedCommands_.clear();
    if (!polling_) scheduleCommandTimeoutCheck();
}

void FpgaDeviceSession::cancelCommands(const QVector<quint32>& sequences)
{
    for (quint32 sequence : sequences) {
        if (pendingCommand_ && pendingCommand_->command.sequence == sequence)
            pendingCommand_.reset();
        repeatedCommands_.remove(sequence);
        for (qsizetype i = commandQueue_.size(); i > 0; --i)
            if (commandQueue_.at(i - 1).sequence == sequence)
                commandQueue_.removeAt(i - 1);
    }
    dispatchNext();
    if (!polling_) scheduleCommandTimeoutCheck();
}

void FpgaDeviceSession::setRawWaveFrameCapture(bool captureRaw0x1000, bool captureDlia0x1001)
{
    captureRaw0x1000_ = captureRaw0x1000;
    captureDlia0x1001_ = captureDlia0x1001;
}

void FpgaDeviceSession::setEmitFrameReceivedForDataFrames(bool enabled)
{
    emitFrameReceivedForDataFrames_ = enabled;
}

void FpgaDeviceSession::ingestReplayBytes(const QByteArray& bytes)
{
    emit usbBytesReceived(bytes);
    const auto frames = parser_.feed(
        reinterpret_cast<const std::uint8_t *>(bytes.constData()),
        static_cast<std::size_t>(bytes.size()));
    for (const auto& frame : frames)
        processFrame(frame);
}

void FpgaDeviceSession::flushWaveforms(quint16 source)
{
    for (const auto& stream : waveformAssembler_.flush(source))
        emit waveformCompleted(stream);
}

quint32 FpgaDeviceSession::ping(const QByteArray& echo, quint16 source)
{
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kPing, FpgaVlp1::buildPing(sequence, toBytes(echo), source));
}

quint32 FpgaDeviceSession::requestCapabilities(quint16 source)
{
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kGetCapabilities,
                   FpgaVlp1::buildGetCapabilities(sequence, source));
}

quint32 FpgaDeviceSession::readRegisters(quint32 address, quint16 count, quint16 source)
{
    const quint32 sequence = nextSequence_++;
    try
    {
        return enqueue(source, kReadRegister,
                       FpgaVlp1::buildReadReg(sequence, address, count, source));
    }
    catch (const std::exception& exception)
    {
        emit errorOccurred(QString::fromUtf8(exception.what()));
        return 0;
    }
}

quint32 FpgaDeviceSession::writeRegisters(quint32 address, const QVector<quint32>& values,
                                          quint16 flags, quint16 source)
{
    const quint32 sequence = nextSequence_++;
    for(int i=0;i<values.size();++i)
        if(address+4u*i==0x6818 || !FpgaExtensions::allowedWrite(address+4u*i,values[i]))return 0;
    std::vector<std::uint32_t> words;
    words.reserve(static_cast<std::size_t>(values.size()));
    for (const quint32 value : values)
        words.push_back(value);
    try
    {
        return enqueue(source, kWriteRegister,
                       FpgaVlp1::buildWriteReg(sequence, address, words, flags, source));
    }
    catch (const std::exception& exception)
    {
        emit errorOccurred(QString::fromUtf8(exception.what()));
        return 0;
    }
}

QVector<quint32> FpgaDeviceSession::writeRepeatedRegister(quint32 address,
                                                         const QByteArray& bytes,
                                                         quint16 source)
{
    if (address!=0x6818 || FpgaExtensions::retiredSource(source) || !bytes.endsWith('@') || bytes.count('@')!=1 || bytes.toUpper().contains("TC2:") || bytes.size() > 256)
        return {};
    QVector<QueuedCommand> commands;
    for (char byte : bytes) {
        const quint32 sequence = nextSequence_++;
        const auto frame = FpgaVlp1::buildWriteReg(sequence, address,
            {quint32(static_cast<unsigned char>(byte))}, 0, source);
        commands.append({sequence, source, kWriteRegister,
            QByteArray(reinterpret_cast<const char*>(frame.data()), int(frame.size())), false});
    }
    return dispatchRepeated(commands);
}

QVector<quint32> FpgaDeviceSession::readRepeatedRegister(quint32 address, quint16 count,
                                                        quint16 source)
{
    if (!count || count > 256)
        return {};
    QVector<QueuedCommand> commands;
    for (quint16 i = 0; i < count; ++i) {
        const quint32 sequence = nextSequence_++;
        const auto frame = FpgaVlp1::buildReadReg(sequence, address, 1, source);
        commands.append({sequence, source, kReadRegister,
            QByteArray(reinterpret_cast<const char*>(frame.data()), int(frame.size())), false});
    }
    return dispatchRepeated(commands);
}

QVector<quint32> FpgaDeviceSession::dispatchRepeated(const QVector<QueuedCommand>& commands)
{
    if (!isOpen() || pendingCommand_ || !commandQueue_.isEmpty()
        || !repeatedCommands_.isEmpty())
        return {};
    QVector<quint32> sequences;
    QByteArray transfer;
    for (const auto& command : commands) {
        PendingCommand pending;
        pending.command = command;
        pending.timer.start();
        transfer.append(pending.command.bytes);
        repeatedCommands_.insert(command.sequence, std::move(pending));
        sequences.append(command.sequence);
    }
    if (transport_->write(transfer) != transfer.size()) {
        repeatedCommands_.clear();
        const QString message = QStringLiteral("FPGA UART FIFO burst transfer failed; execution is unknown");
        setState(FpgaSessionState::Error, message);
        emit errorOccurred(message);
        return {};
    }
    emit commandSent(transfer);
    if (transport_->supportsInputReadyNotification()) scheduleCommandTimeoutCheck();
    else QMetaObject::invokeMethod(this, &FpgaDeviceSession::poll, Qt::QueuedConnection);
    return sequences;
}

quint32 FpgaDeviceSession::maskedWrite(quint32 address, quint32 mask, quint32 value,
                                       quint16 source)
{
    if(address==0x6818 || !FpgaExtensions::allowedWrite(address,mask&value))return 0;
    QByteArray payload;
    appendU32(payload, address);
    appendU32(payload, mask);
    appendU32(payload, value);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kMaskedWrite,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kMaskedWrite, toBytes(payload)));
}

quint32 FpgaDeviceSession::commitConfig(quint64 moduleMask, quint16 source)
{
    if(!moduleMask || (moduleMask&~FpgaExtensions::AcquisitionMask))return 0;
    QByteArray payload;
    appendU64(payload, moduleMask);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kCommitConfig,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kCommitConfig, toBytes(payload)));
}

quint32 FpgaDeviceSession::startAcquisition(quint64 sourceMask, quint16 source)
{
    if(!sourceMask || (sourceMask&~FpgaExtensions::AcquisitionMask))return 0;
    QByteArray payload;
    appendU64(payload, sourceMask);
    appendU32(payload, 0);
    appendU32(payload, 0);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kStartAcquisition,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kStartAcquisition, toBytes(payload)));
}

quint32 FpgaDeviceSession::stopAcquisition(quint64 sourceMask, quint16 source)
{
    if(!sourceMask || (sourceMask&~FpgaExtensions::AcquisitionMask))return 0;
    QByteArray payload;
    appendU64(payload, sourceMask);
    appendU32(payload, 0);
    appendU32(payload, 0);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kStopAcquisition,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kStopAcquisition, toBytes(payload)));
}

quint32 FpgaDeviceSession::setStreamMask(quint64 enableMask, quint64 rawEnableMask,
                                         quint16 source)
{
    enableMask &= (quint64(FpgaExtensions::StreamHigh)<<32)|FpgaExtensions::StreamLow;
    rawEnableMask &= 1ULL<<32;
    QByteArray payload;
    appendU64(payload, enableMask);
    appendU64(payload, rawEnableMask);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kSetStreamMask,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kSetStreamMask, toBytes(payload)));
}

quint32 FpgaDeviceSession::managementAction(quint16 message, quint16 source, const QVector<quint32>& words)
{
    if(message==12)return 0; // STOP/disable use the dedicated safety path.
    if(message==6 || message==7) {
        if(words.size()!=4 || words[2] || words[3])return 0;
        const quint64 mask=(quint64(words[1])<<32)|words[0];
        if(!mask || (mask&~FpgaExtensions::AcquisitionMask))return 0;
    }
    if((message==8 || message==9) && (words.size()!=2 || source==0x47 ||
        ((quint64(words[1])<<32)|words[0])!=(1ULL<<(source&63))))return 0;
    if(message<6 || message>13 || message==10 || message==11)return 0;
    QByteArray payload;for(const auto word:words)appendU32(payload,word);
    const quint32 sequence=nextSequence_++;
    return enqueue(source,message,FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command,sequence,source,message,toBytes(payload)));
}

quint32 FpgaDeviceSession::motorSafetyAction(quint32 action)
{
    if (!isOpen() || (action != 2 && action != 4)) return 0;
    QByteArray payload; appendU32(payload, action); appendU32(payload, 0);
    const quint32 sequence = nextSequence_++;
    const auto wire = FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, 0x47, 12, toBytes(payload));
    PendingCommand pending;
    pending.command = {sequence, 0x47, 12, QByteArray(reinterpret_cast<const char*>(wire.data()), int(wire.size()))};
    pending.timer.start();
    const auto bytes = pending.command.bytes;
    motorSafetyCommands_.insert(sequence, std::move(pending));
    if (transport_->write(bytes) != bytes.size()) {
        motorSafetyCommands_.remove(sequence);
        emit errorOccurred(QStringLiteral("FPGA motor safety command write failed"));
        return 0;
    }
    emit commandSent(bytes);
    if (transport_->supportsInputReadyNotification()) scheduleCommandTimeoutCheck();
    else QMetaObject::invokeMethod(this, &FpgaDeviceSession::poll, Qt::QueuedConnection);
    return sequence;
}

quint32 FpgaDeviceSession::sensorAction(quint32 action, quint32 value, quint16 source)
{
    if(!FpgaExtensions::liveSensor(source))return 0;
    QByteArray payload;
    appendU32(payload, action);
    appendU32(payload, value);
    const quint32 sequence = nextSequence_++;
    return enqueue(source, kSensorAction,
                   FpgaVlp1::buildFrame(FpgaVlp1::FrameType::Command, sequence, source,
                                         kSensorAction, toBytes(payload)));
}

quint32 FpgaDeviceSession::enqueue(quint16 source, quint16 message,
                                   const std::vector<std::uint8_t>& bytes)
{
    if(FpgaExtensions::retiredSource(source) || source==0x47)return 0;
    if (!isOpen())
    {
        emit errorOccurred(QStringLiteral("FPGA command rejected: transport is not open"));
        return 0;
    }
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return 0;
    QueuedCommand command;
    command.sequence = nextSequence_ == 0 ? ++nextSequence_ : nextSequence_;
    // Builders already received their sequence. Recover it from the VLP header.
    if (bytes.size() >= 16)
    {
        command.sequence = quint32(bytes[12]) | (quint32(bytes[13]) << 8)
            | (quint32(bytes[14]) << 16) | (quint32(bytes[15]) << 24);
    }
    command.source = source;
    command.message = message;
    command.bytes = QByteArray(reinterpret_cast<const char *>(bytes.data()),
                               static_cast<int>(bytes.size()));
    if (message == kReadRegister && command.bytes.size() >= 48) {
        const quint32 address = readU32(command.bytes.constData() + 40);
        const quint16 count = quint16(quint8(command.bytes[44]))
            | (quint16(quint8(command.bytes[45])) << 8);
        const quint64 lastAddress = quint64(address) + (count ? quint64(count - 1) * 4 : 0);
        command.readRetryAllowed = !((address <= 0x681c && lastAddress >= 0x681c)
            || (address <= 0x691c && lastAddress >= 0x691c));
    }
    const quint32 sequence = command.sequence;
    commandQueue_.enqueue(std::move(command));
    dispatchNext();
    return sequence;
}

void FpgaDeviceSession::dispatchNext()
{
    if (pendingCommand_ || !repeatedCommands_.isEmpty() || commandQueue_.isEmpty() || !isOpen())
        return;
    QueuedCommand command = commandQueue_.dequeue();
    if (transport_->write(command.bytes) != command.bytes.size())
    {
        const QString message = QStringLiteral("FPGA command write failed");
        emit errorOccurred(message);
        setState(FpgaSessionState::Error, message);
        return;
    }
    PendingCommand pending;
    pending.command = std::move(command);
    pending.timer.start();
    pendingCommand_ = std::move(pending);
    if (transport_->supportsInputReadyNotification()) {
        scheduleCommandTimeoutCheck();
    } else {
        // Let polled transports drain an immediate reply before the idle timer.
        const auto sequence = pendingCommand_->command.sequence;
        QMetaObject::invokeMethod(this, [this, sequence] {
            if (pendingCommand_ && pendingCommand_->command.sequence == sequence)
                poll();
        }, Qt::QueuedConnection);
    }
    emit commandSent(pendingCommand_->command.bytes);
}

void FpgaDeviceSession::processFrame(const FpgaVlp1::Frame& frame)
{
    if(frame.header.frameType!=FpgaVlp1::FrameType::Response &&
       (FpgaExtensions::retiredSource(frame.header.source) || frame.header.source==0x47))return;
    // Offline replay enters here with a closed transport. Filter before any capture or presentation signal.
    if (frame.header.frameType == FpgaVlp1::FrameType::Data) {
        const auto source = frame.header.source;
        const auto message = frame.header.message;
        const bool wave = (source == 0x20 && message == 0x1000) || (source == 0x30 && message == 0x1001);
        const bool sensor = FpgaExtensions::liveSensor(source) && message != 0x1000 && message != 0x1001;
        if (!wave && !sensor) return;
    }
    const QByteArray payload(reinterpret_cast<const char *>(frame.payload.data()),
                             static_cast<int>(frame.payload.size()));
    const auto frameType = static_cast<quint8>(frame.header.frameType);
    const auto message = frame.header.message;
    if (frameType != kData || emitFrameReceivedForDataFrames_)
        emit frameReceived(frameType, frame.header.sequence, frame.header.source,
                           message, frame.header.timestamp, frame.header.flags, payload);
    if (frameType != kData || ((message != 0x1000 || captureRaw0x1000_)
                             && (message != 0x1001 || captureDlia0x1001_))) {
        const QByteArray frameBytes(reinterpret_cast<const char *>(frame.bytes.data()),
                                    static_cast<int>(frame.bytes.size()));
        emit rawFrameReceived(frame.header.sequence, frame.header.source, message, frameBytes);
    }

    if (frameType == kData)
    {
        if (frame.header.source == 0x0020 || frame.header.source == 0x0030)
        {
            const auto stream = waveformAssembler_.accept({
                frame.header.source,
                frame.header.message,
                frame.header.flags,
                frame.header.cycleId,
                frame.header.timestamp,
                payload, Session::harmonicReceptionTimeUs()});
            if (stream)
                emit waveformCompleted(*stream);
            for (const auto& expired : waveformAssembler_.takeExpired())
                emit waveformCompleted(expired);
            return;
        }
        const auto reading = FpgaSensor::FpgaSensorDecoder::decode(
            payload, frame.header.source, frame.header.message, frame.header.flags,
            frame.header.timestamp);
        emit sensorReadingReceived(reading);
        const auto now = std::chrono::steady_clock::now();
        if (reading.kind == FpgaSensor::SensorKind::Ptb210 && reading.pressurePa)
        {
            PtbData data;
            data.pressure_hpa = *reading.pressurePa / 100.0;
            data.timestamp = now;
            data.valid = reading.validity.measurement;
            emit ptbDataUpdated(data);
        }
        else if (reading.kind == FpgaSensor::SensorKind::Hc2a &&
                 reading.temperatureC && reading.humidityPct)
        {
            Hc2aData data;
            data.temperature = *reading.temperatureC;
            data.humidity = *reading.humidityPct;
            data.timestamp = now;
            data.valid = reading.validity.measurement;
            emit hc2aDataUpdated(data);
        }
        return;
    }

    const auto safety = motorSafetyCommands_.constFind(frame.header.sequence);
    if (safety != motorSafetyCommands_.cend() && FpgaVlp1::matchesResponse(frame,
            {safety->command.sequence, safety->command.source, safety->command.message})) {
        quint32 status = std::numeric_limits<quint32>::max();
        const bool success = payload.size() == 4 && FpgaVlp1::responseSucceeded(frame, &status);
        const auto sequence = safety->command.sequence;
        motorSafetyCommands_.remove(sequence);
        emit commandCompleted(sequence, 12, success, status, payload);
        return;
    }
    const auto repeated = repeatedCommands_.constFind(frame.header.sequence);
    if (repeated != repeatedCommands_.cend() && FpgaVlp1::matchesResponse(frame,
            {repeated->command.sequence, repeated->command.source, repeated->command.message})) {
        quint32 status = std::numeric_limits<quint32>::max();
        bool success = FpgaVlp1::responseSucceeded(frame, &status);
        const auto command = repeated->command;
        if (success && command.message == kReadRegister) {
            FpgaRegisterReadResult result;
            success = parseRegisterRead(payload, result)
                && result.address == readU32(command.bytes.constData() + 40)
                && result.values.size() == 1;
            if (success)
                emit registerReadCompleted(command.sequence, result.address, result.values);
        }
        if (!success && status == 0)
            status = 12;
        repeatedCommands_.remove(command.sequence);
        emit commandCompleted(command.sequence, command.message, success, status, payload);
        dispatchNext();
        return;
    }
    if (!pendingCommand_)
        return;
    const FpgaVlp1::ResponseMatch expected{
        pendingCommand_->command.sequence,
        pendingCommand_->command.source,
        pendingCommand_->command.message};
    if (!FpgaVlp1::matchesResponse(frame, expected))
        return;

    quint32 status = std::numeric_limits<quint32>::max();
    bool success = FpgaVlp1::responseSucceeded(frame, &status);
    const auto command = pendingCommand_->command;
    if (success && command.message == kGetCapabilities)
    {
        FpgaCapabilities capabilities;
        success = parseCapabilities(payload, capabilities);
        if (success)
        {
            capabilities_ = capabilities;
            emit capabilitiesChanged(capabilities_);
        }
    }
    if (success && command.message == kReadRegister)
    {
        FpgaRegisterReadResult result;
        success = parseRegisterRead(payload, result)
            && command.bytes.size() >= 48
            && result.address == readU32(command.bytes.constData() + 40)
            && result.values.size() == (quint16(quint8(command.bytes[44]))
                | (quint16(quint8(command.bytes[45])) << 8));
        if (success)
            emit registerReadCompleted(command.sequence, result.address, result.values);
    }
    if (success && command.message == kPing)
        success = payload.mid(4) == command.bytes.mid(40, readU32(command.bytes.constData() + 36));
    if (!success && status == 0)
        status = 12; // A CRC-valid response can still violate the command payload contract.
    pendingCommand_.reset();
    emit commandCompleted(command.sequence, command.message, success, status, payload);
    dispatchNext();
}

void FpgaDeviceSession::setState(FpgaSessionState state, const QString& detail)
{
    state_ = state;
    stateDetail_ = detail;
    emit stateChanged(state_, stateDetail_);
}

quint32 FpgaDeviceSession::readU32(const char *data)
{
    return quint32(static_cast<unsigned char>(data[0]))
        | (quint32(static_cast<unsigned char>(data[1])) << 8)
        | (quint32(static_cast<unsigned char>(data[2])) << 16)
        | (quint32(static_cast<unsigned char>(data[3])) << 24);
}

bool FpgaDeviceSession::parseCapabilities(const QByteArray& payload,
                                           FpgaCapabilities& result)
{
    if (payload.size() != 28)
        return false;
    result.status = readU32(payload.constData());
    result.capabilities = readU32(payload.constData() + 4);
    result.protocolVersion = readU32(payload.constData() + 8);
    result.timeClockHz = readU32(payload.constData() + 12);
    result.maxBulkPayload = readU32(payload.constData() + 16);
    result.maxCommandFrame = readU32(payload.constData() + 20);
    result.extensions = readU32(payload.constData() + 24);
    result.valid = result.status == 0;
    return true;
}

bool FpgaDeviceSession::parseRegisterRead(const QByteArray& payload,
                                          FpgaRegisterReadResult& result)
{
    if (payload.size() < 12)
        return false;
    const quint32 status = readU32(payload.constData());
    const quint16 count = quint16(static_cast<unsigned char>(payload[8]))
        | (quint16(static_cast<unsigned char>(payload[9])) << 8);
    if (status != 0 || count == 0 || payload.size() != 12 + 4 * count
        || payload[10] != 0 || payload[11] != 0)
        return false;
    result.address = readU32(payload.constData() + 4);
    result.values.clear();
    result.values.reserve(count);
    for (quint16 i = 0; i < count; ++i)
        result.values.push_back(readU32(payload.constData() + 12 + 4 * i));
    return true;
}

}  // namespace VaporView::Ground::Devices
