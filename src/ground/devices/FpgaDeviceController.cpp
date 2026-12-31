#include "FpgaDeviceController.h"
#include "Ai8DisplayChannels.h"
#include "shared/WaterCalibrationUnits.h"
#include "FpgaHarmonics.h"
#include "FpgaUsbSimulator.h"
#include "FpgaVirtualTcpTransport.h"
#include "FpgaTelemetry.h"
#include "FpgaAdvancedParameters.h"
#include "FpgaExtensions.h"
#include "FpgaDliaSos.h"
#include "FpgaRates.h"
#include "FpgaParameterStorage.h"
#include "FpgaUartExchange.h"
#include "Tec103GpioProtocol.h"
#include "ppk/ObservationStore.h"
#include "shared/session/FpgaSessionArchive.h"

#include <QDateTime>
#include <QFileInfo>
#include <QDir>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QEventLoop>
#include <QPointer>
#include <QStringList>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace VaporView::Ground::Devices
{
namespace {
// The SPI busy bit toggles during normal waveform writes.
constexpr quint32 kDacReadyMask = 0x86, kDacReady = 0x02;
bool dualSerial(const QMap<quint32,quint32>& regs)
{
    return regs.value(0x3000)==FpgaRates::dacId(0,6) && regs.value(0x3100)==FpgaRates::dacId(1,6);
}
bool independentAdc(const QMap<quint32,quint32>& regs)
{
    return dualSerial(regs) && regs.value(0x4000)==0x00200102 && regs.value(0x4100)==0x00210102;
}
bool dualFast(const QMap<quint32,quint32>& regs)
{
    // Earlier fast builds retained ADC 1.1 IDs. Require a matching pair of known high-rate DAC IDs.
    if(dualSerial(regs))return true;
    return regs.value(0x3000)==FpgaRates::dacId(0,5) && regs.value(0x3100)==FpgaRates::dacId(1,5);
}
constexpr quint32 kRangeGuard=0x656c, kRangeError=0x6570, kRangeRetries=0x6574;
constexpr quint32 kStarts=0x6578, kStops=0x657c;
constexpr quint32 kRunning=2, kValid=4, kRanging=32, kIdle=64;
constexpr quint32 kStoppedMask=kIdle|kRanging|kValid|kRunning;
// One protection STOP can race the baseline, followed by up to ten attempts.
constexpr quint32 kMaxStopDelta=11;
QString rangeDiagnostic(const QMap<quint32,quint32>& regs)
{
    static const QStringList errors={QStringLiteral("无"),QStringLiteral("停止发送失败"),QStringLiteral("停止后仍有数据"),
        QStringLiteral("停止后接收异常"),QStringLiteral("启动发送失败"),QStringLiteral("启动后无新帧"),
        QStringLiteral("帧格式或校验错误"),QStringLiteral("测距通信中断"),QStringLiteral("主机会话中断")};
    const auto error=regs.value(kRangeError);
    return QStringLiteral("状态 0x%1，最近错误 %2（%3），STOP 重试 %4，START/STOP %5/%6")
        .arg(regs.value(kRangeGuard),0,16).arg(error).arg(errors.value(error,QStringLiteral("未知"))).arg(regs.value(kRangeRetries))
        .arg(regs.value(kStarts)).arg(regs.value(kStops));
}
constexpr qint64 kDropWarningCooldownMs = 60000;
constexpr quint32 kBases[] = {0x2000,0x2100,0x3000,0x3100,0x4000,0x4100,0x5000,0x5100,
                              0x6000,0x6100,0x6200,0x6300,0x6400,0x6500,0x6600};
QString hex(quint32 value) { return QStringLiteral("0x%1").arg(value, 8, 16, QLatin1Char('0')); }
struct DropCounter { quint32 address; const char *label; };
constexpr DropCounter dropCounters[] = {
    {0x6830,"LC0 接收缓冲区溢出 %1 字节"}, {0x6930,"LC1 接收缓冲区溢出 %1 字节"},
    {0x4024,"ADC0 丢弃 %1 个采样点"}, {0x4124,"ADC1 丢弃 %1 个采样点"},
    {0x5048,"DLIA0 周期容量丢弃计数 +%1"}, {0x5148,"DLIA1 周期容量丢弃计数 +%1"},
    {0x663c,"AI8 丢弃计数 +%1"},
    {0x7048,"FPGA gate 丢弃汇总 +%1"}, {0x704c,"FPGA forced-clear +%1"},
    {0x7050,"packetizer 格式错误 +%1"},
    {0x7054,"RAW0 组帧丢弃 %1 个采样点"}, {0x7058,"RAW1 组帧丢弃 %1 个采样点"},
    {0x705c,"设备 FIFO 丢弃合计（含 AI8）+%1"},
    {0x7064,"P0 错误队列丢弃 +%1"}, {0x7068,"P1 同步队列丢弃 +%1"}, {0x706c,"P2 状态队列丢弃 +%1"},
    {0x7078,"RAW0 整周期丢弃 +%1"}, {0x707c,"RAW1 整周期丢弃 +%1"},
    // Breakdown of 705c, not additional producer losses.
    {0x70c0,"其中 PTB FIFO +%1"}, {0x70c4,"其中 HC2A/HMP FIFO +%1"},
    {0x70c8,"其中 EPSILON/BT982 FIFO +%1"}, {0x70cc,"其中 BMP390 FIFO +%1"},
    {0x70d0,"其中 SHT45 FIFO +%1"}, {0x70d4,"其中 SDFM300 FIFO +%1"},
    {0x70d8,"其中 AI8 FIFO +%1"}, {0x70dc,"其中 RD105 FIFO +%1"}
};
qint64 startupWarningGraceMs(quint16 source,const QMap<quint32,quint32>& registers)
{
    // PTB performs FORM0/RESET and a two-second settling wait before polling.
    return source==0x40?2000+qMax<qint64>(3000,registers.value(0x6018)):3000;
}
}

quint64 FpgaDeviceController::nowUs() { return quint64(QDateTime::currentMSecsSinceEpoch()) * 1000; }

FpgaDeviceController::FpgaDeviceController(std::unique_ptr<FpgaUsbTransport> transport, QObject *parent,
                                           quint16 virtualTcpPort)
    : QObject(parent), virtualTcpPort_(virtualTcpPort), injected_(bool(transport) && !virtualTcpPort)
{
    observations_=Ppk::RawSatelliteAssembler([this](const std::string& event,const std::string& reason,quint8 receiver,quint64 utc,int received,int expected) {
        if(event=="epsilon_raw_satellite_epoch_completed")return;
        LogRecord record;record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.fpga");record.level=LogLevel::Warning;
        record.message=QStringLiteral("EPSILON 原始观测：%1，接收 %2/%3 包。").arg(QString::fromStdString(reason)).arg(received).arg(expected);
        record.fields={{"event","fpga_firmware_event"},{"observation_event",QString::fromStdString(event)},{"receiver",receiver},{"utc_ns",QString::number(utc)}};
        LogService::addCallLocation(record, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
        emit logRecordGenerated(record);
    });
    qRegisterMetaType<FpgaControlConfig>();
    qRegisterMetaType<FpgaSensor::AdaptedMeasurements>();
    qRegisterMetaType<LogRecord>();
    qRegisterMetaType<TemperatureControllerData>();
    presentationTimer_.setParent(this); statusTimer_.setParent(this);watchdogTimer_.setParent(this);
    tec103Timer_.setParent(this);tec103Timer_.setInterval(1000);
    dropTimer_.setParent(this);dropTimer_.setSingleShot(true);
    dropTimer_.setTimerType(Qt::PreciseTimer);
    connect(&dropTimer_,&QTimer::timeout,this,&FpgaDeviceController::flushDropSummary);
    connect(&tec103Timer_,&QTimer::timeout,this,&FpgaDeviceController::pollTec103);
    presentationTimer_.setInterval(50);
    statusTimer_.setInterval(2000);
    connect(&watchdogTimer_,&QTimer::timeout,this,[this] {
        if(ready_ && connected())session_->writeRegisters(0x0044,{1});
    });
    connect(&presentationTimer_, &QTimer::timeout, this, &FpgaDeviceController::flushPresentation);
    connect(&statusTimer_, &QTimer::timeout, this, [this] {
        if (backgroundRefresh_) return;
        backgroundStatusDue_ = true;
        tryRefreshBackgroundStatus();
    });
    if (injected_) installSession(std::move(transport));
}

FpgaDeviceController::~FpgaDeviceController()
{
    blockSignals(true);
    pendingConnections_.clear(); disconnectDevice();
    for (auto& thread : tec103WorkerThreads_) thread.requestInterruption();
    for (auto& thread : tec103WorkerThreads_) { thread.quit(); thread.wait(); }
}

QJsonObject FpgaDeviceController::discoverDevices(const QString& backend) const
{
    if (virtualTcpPort_) return makeFpgaVirtualTcpTransport(virtualTcpPort_)->discoverDevices();
    if (injected_) return session_->transport()->discoverDevices();
    if ((backend.isEmpty() ? configuration_.backend : backend) == QStringLiteral("simulator"))
        return makeFpgaUsbSimulator()->discoverDevices();
    return discoverFpgaUsbDevices();
}

void FpgaDeviceController::installSession(std::unique_ptr<FpgaUsbTransport> transport)
{
    delete session_;
    session_ = new FpgaDeviceSession(std::move(transport), this);
    session_->setEmitFrameReceivedForDataFrames(false);
    session_->setRawWaveFrameCapture(configuration_.recordRaw, configuration_.recordDlia);
    connect(session_, &FpgaDeviceSession::registerReadCompleted, this,
        [this,syncBase=quint32(0),syncLog=QElapsedTimer{}](quint32, quint32 address, const QVector<quint32>& values) mutable {
            if (address==0x701c && !values.isEmpty() && !registers_.contains(0x701c) && !replaying_)
                firstProducerTotal_=values[0];
            const bool firstMonitor = !registers_.contains(0x7070);
            const quint32 previousSync = registers_.value(0x7070);
            for (const auto& counter : dropCounters) {
                if (counter.address < address || counter.address >= address + 4*values.size()) continue;
                const auto previous=registers_.constFind(counter.address);
                const auto value=values[(counter.address-address)/4];
                if (previous!=registers_.cend() && value>*previous && !replaying_) {
                    sourceDropDeltas_[counter.address]+=value-*previous;
                    noteDrop();
                }
            }
            // Compare against the previous poll before replacing its counters.
            if (!replaying_ && (address==0x5010 || address==0x5110) && values.size()==18)
                logDliaReadback(address==0x5110 ? 1 : 0, values);
            const auto previousGuard=registers_.value(kRangeGuard);
            const auto previousError=registers_.value(kRangeError);
            for (int i=0; i<values.size(); ++i) registers_[address + quint32(4*i)] = values[i];
            if (address==kRangeGuard && values.size()==5 && statusRefresh_ && !replaying_
                && ((previousGuard&kRunning && !(values[0]&kRunning)) || (values[1] && values[1]!=previousError)))
                report(QStringLiteral("SDFM300 测距状态变化：")+rangeDiagnostic(registers_));
            if(address==0x7064 && values.size()==38 && registers_.value(0x7060)==0x00010001) {
                // A different drop during the multiword read invalidates only the frozen window.
                const bool stable=registers_.value(0x7080)==registers_.value(0x70f8);
                QJsonObject upload;
                for(quint32 a=address;a<=0x70f8;a+=4) {
                    if(!stable && a>=0x7080 && a<=0x70bc) registers_.remove(a);
                    else upload[hex(a)]=double(registers_.value(a));
                }
                // 7070 counts notifications suppressed before P1, never producer drops.
                // Keep its reporting window independent of the real loss warning cooldown.
                const auto suppressed=registers_.value(0x7070);
                if (firstMonitor || suppressed<previousSync) {
                    syncBase=suppressed;
                    syncLog.invalidate();
                } else if (!replaying_ && suppressed>syncBase && (!syncLog.isValid() || syncLog.elapsed()>=kDropWarningCooldownMs)) {
                    LogRecord info;
                    info.source="Ground";info.category="device.fpga";info.level=LogLevel::Info;
                    info.message=QStringLiteral("FPGA 同步通知限流 +%1（非生产端丢弃），请检查 SYNC_IN 信号及 PPS 接线。")
                        .arg(suppressed-syncBase);
                    QVariantMap timeCache;
                    for (quint32 a : {0x1020u,0x102cu,0x1030u,0x1034u,0x1044u,0x1048u,0x104cu,0x1064u})
                        if (registers_.contains(a)) timeCache.insert(hex(a),registers_.value(a));
                    info.fields={{"event","fpga_sync_throttled"},{"ui_visibility","details"},
                        {"suppressed_delta",suppressed-syncBase},{"suppressed_total",suppressed},{"time_cache",timeCache}};
                    syncBase=suppressed;
                    syncLog.start();
                    LogService::addCallLocation(info,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
                    emit logRecordGenerated(info);
                }
                if (firstMonitor && !replaying_) {
                    LogRecord baseline;
                    baseline.source="Ground";baseline.category="device.fpga";baseline.level=LogLevel::Info;
                    baseline.message=QStringLiteral("FPGA 首读累计基线（非本次新增）：管理队列 P0/P1/P2 %1/%2/%3，设备 FIFO %4，RAW 整周期 %5/%6。")
                        .arg(registers_.value(0x7064)).arg(registers_.value(0x7068)).arg(registers_.value(0x706c))
                        .arg(registers_.value(0x705c)).arg(registers_.value(0x7078)).arg(registers_.value(0x707c));
                    baseline.fields={{"event","fpga_drop_baseline"},{"ui_visibility","details"},
                        {"upload_monitor_cache",upload.toVariantMap()},{"device_fifo_total",registers_.value(0x705c)},
                        {"stream_drop_total",registers_.value(0x701c)}};
                    LogService::addCallLocation(baseline,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
                    emit logRecordGenerated(baseline);
                }
                if(!replaying_)emit snapshot(nowUs(),{{"event","upload_monitor"},{"registers",upload},
                    {"snapshot_valid",stable && registers_.value(0x7080)!=0}});
            }
            if (registers_.contains(0x661c)) adapter_.setAi8Channel(int(registers_.value(0x661c)));
            adapter_.setAi8ScanTiming(registers_.value(0x662c), registers_.value(0x6660), registers_.value(0x6664));
            if (!(registers_.value(0x6604) & 1)) ai8Pause_ = {};
        });
    connect(session_, &FpgaDeviceSession::commandCompleted, this,
        [this](quint32 seq, quint16, bool success, quint32 status, const QByteArray& payload) {
            completed(seq, success, status, payload.size()==4);
        });
    connect(session_, &FpgaDeviceSession::commandTimedOut, this,
        [this](quint32 seq, quint16 message) {
            if (motorSafetySequences_.remove(seq)) {
                motorOwnerEnabled_ = false;
                report(QStringLiteral("DM422 安全命令超时，结果未知；停止心跳，未重发，请检查电机状态。"));
                return;
            }
            if (seq == pendingSequence_) {
                fail(QStringLiteral("命令超时，执行结果未知；请刷新读回状态，写操作未自动重发。"));
                return;
            }
            // The UART helper owns and reports its own byte-transfer sequences.
            if (uartExchange_) return;
            LogRecord record;
            record.level = LogLevel::Warning; record.source = QStringLiteral("Ground");
            record.category = QStringLiteral("device.fpga");
            record.message = QStringLiteral("FPGA 队列中的另一条命令超时。");
            record.fields = {{QStringLiteral("event"), QStringLiteral("fpga_unrelated_command_timeout")},
                {QStringLiteral("command_sequence"), seq}, {QStringLiteral("command_message"), message}};
            LogService::addCallLocation(record, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
            emit logRecordGenerated(record);
            const bool foreground = busy_ && !backgroundRefresh_;
            fail(foreground
                ? QStringLiteral("队列中另一条命令超时，当前操作已中止；请刷新读回状态，写操作未自动重发。")
                : QStringLiteral("队列中另一条命令超时；请刷新读回状态，写操作未自动重发。"), foreground);
        });
    connect(session_, &FpgaDeviceSession::errorOccurred, this, [this](const QString& message) {
        if (!session_->isOpen()) {
            ready_ = false;
            wmsApplied_ = false;
            resetEpsilonTiming();
            autoAnchor_=false;
            stopTec103();
            emit transportConnectionChanged(false);
        }
        fail(message);
    });
    connect(session_, &FpgaDeviceSession::frameReceived, this,
        [this](quint8 type,quint32 sequence,quint16 source,quint16 msg,quint64 tick,quint32,const QByteArray& payload) {
            // The final register read of a successful drain is on the same FPGA
            // clock as the RAW scan tags. Ignore unrelated or late replies.
            if (!replaying_ && !drainingSources_.isEmpty() && type == 2 && source == 1 && msg == 2
                && pendingSequence_ && sequence == pendingSequence_ && payload.size() >= 4
                && qFromLittleEndian<quint32>(payload.constData()) == 0)
                drainReplyTick_ = tick;
            if(!replaying_ && !connectionStartTick_ && type==2 && source==1 && msg==0xfe
                && current_ && current_->kind==Kind::Ping && sequence==pendingSequence_
                && payload.size()>=4 && qFromLittleEndian<quint32>(payload.constData())==0) {
                // The reply was generated during this handshake, unlike queued
                // events. Subtract the entire host elapsed time conservatively so
                // a new fault during connection is not mistaken for old backlog.
                const quint64 elapsedTicks=quint64(connectionClock_.nsecsElapsed()/10);
                connectionStartTick_=tick>elapsedTicks?tick-elapsedTicks:0;
                const auto pending=std::exchange(pendingManagement_,{});
                for(const auto& queued:pending)publishManagementEvent(queued);
            }
            const auto event=FpgaRemote::decodeManagementEvent(type,source,msg,tick,payload);
            if(event.isEmpty())return;
            if(!replaying_ && !connectionStartTick_) {pendingManagement_.append(event);return;}
            publishManagementEvent(event);
        });
    connect(session_, &FpgaDeviceSession::sensorReadingReceived, this, &FpgaDeviceController::acceptReading);
    connect(session_, &FpgaDeviceSession::waveformCompleted, this,
        [this](const FpgaWave::CompletedStream& stream) {
            if (recoveringConnection_) return;
            auto completed = stream;
            if (stream.source == 0x30 || stream.source == 0x31) {
                if (!replaying_) {
                    auto& last = dliaDiagnostics_[stream.source-0x30];
                    last.cycle = stream.cycleId;
                    last.tick = stream.timestamp;
                    last.flags = stream.flags;
                    last.complete = stream.complete;
                    last.partial = stream.partial;
                }
                completed.normalizedFeature = FpgaWave::normalizedCycleFeature(stream);
                completed.hasFullCyclePeak = true;
                completed.fullCyclePeak = completed.normalizedFeature->peak;
                if (!replaying_) emit harmonicCycleReady(nowUs(), completed);
            }
            if (!replaying_ && (stream.source == 0x20 || stream.source == 0x21)) emit adcCycleReady(nowUs(), completed);
            latestWaves_[stream.source] = std::move(completed);
            inspectWaveCycle(stream);
        });
    connect(session_, &FpgaDeviceSession::rawFrameReceived, this,
        [this](quint32, quint16 source, quint16 msg, const QByteArray& bytes) {
            if (replaying_) return;
            const bool wave = msg==0x1000 || msg==0x1001;
            if (!wave || (msg==0x1000 && configuration_.recordRaw) ||
                (msg==0x1001 && configuration_.recordDlia))
                emit rawFrame(nowUs(), bytes);
        });
    connect(session_, &FpgaDeviceSession::usbBytesReceived, this,
        [this](const QByteArray& bytes) { if (!replaying_) emit rawUsbBytes(nowUs(), bytes); });
    connect(session_, &FpgaDeviceSession::commandSent, this,
        [this](const QByteArray& bytes) { if (!replaying_) emit rawCommand(nowUs(), bytes); });
}

void FpgaDeviceController::inspectWaveCycle(const FpgaWave::CompletedStream& stream)
{
    const auto source = stream.source;
    const auto cycle = stream.cycleId;
    const bool dlia = source == 0x30 || source == 0x31;
    const int channel = source & 1;
    quint32 skipped = 0;
    // A RAW bank may be released on a later scan, even without a DLIA stop
    // tail. Exclude old scans from continuity only, never from fault reporting.
    bool oldAdcBank = false;
    if (!replaying_ && !dlia) {
        auto& stop = adcStop_[channel];
        // Fall back to the exact same-lane tail only without usable ticks.
        oldAdcBank = stop.tick && stream.timestamp ? stream.timestamp < stop.tick : stop.tailCycle == cycle;
        stop.tailCycle.reset();
    }
    if (!replaying_ && !oldAdcBank) {
        auto last = lastWaveCycle_.find(source);
        if (last == lastWaveCycle_.end()) {
            lastWaveCycle_.insert(source, cycle);
        } else {
            // A delayed expired group must not move the watermark backwards. Unsigned
            // subtraction also keeps ffffffff -> 0 contiguous across counter wrap.
            const quint32 delta = cycle - last.value();
            if (delta && delta < 0x80000000u) {
                skipped = delta - 1;
                last.value() = cycle;
            }
        }
    }
    if (stream.complete && !skipped) return;

    // Only downgrade an explicitly short, otherwise intact firmware tail. A missing
    // fragment (including a host flush), overflow or jump is never a normal stop.
    const bool draining = drainingSources_.contains(source);
    const bool tail = draining && !reportedTails_.contains(source) && (stream.flags & 0x20u)
        && stream.partial && !stream.overflow && !stream.continuityError && !skipped;
    if (tail) reportedTails_.insert(source, cycle);

    // The assembler returns spans sorted by first point. Don't count overlaps twice.
    quint32 received = 0, end = 0;
    for (qsizetype i = 0; i < stream.fragmentFirstPoints.size(); ++i) {
        const auto start = stream.fragmentFirstPoints[i];
        const auto next = start + stream.fragmentPointCounts[i];
        if (next > end) received += next - qMax(end, start);
        end = qMax(end, next);
    }
    const auto missing = stream.totalPoints - qMin(received, stream.totalPoints);
    const auto offset = channel * 0x100;
    const auto scan = registers_.value(0x2010 + offset);
    const auto factor = dlia ? registers_.value(0x5050 + offset) : 1u;
    const auto configured = registers_.value(0x401c + offset);
    // The FPGA reports the emitted length, not necessarily a full scan. Keep a
    // nominal length distinct from the exact coverage of this transfer.
    const quint64 rate = quint64(stream.rate) * 1000;
    const quint64 nominal = configured && factor ? configured / factor
        : scan && rate % scan == 0 ? rate / scan : 0;
    QStringList reasons;
    if (tail) reasons << QStringLiteral("正常停采尾周期");
    if (skipped) reasons << QStringLiteral("周期号跳变，跨过 %1 个周期号").arg(skipped);
    if (stream.overflow) reasons << QStringLiteral("FPGA 溢出");
    if (!tail && (stream.flags & 0x20u)) reasons << QStringLiteral("FPGA 标记部分周期");
    if (missing) reasons << QStringLiteral("分片覆盖不全");
    if (stream.continuityError) reasons << QStringLiteral("分片连续性异常");
    LogRecord record;
    record.source = QStringLiteral("Ground");
    record.category = QStringLiteral("device.fpga");
    record.level = tail ? LogLevel::Info : LogLevel::Warning;
    record.message = QStringLiteral("%1 nm %2 source %3 cycle %4：%5；实收 %6 / 帧声明 %7 点，帧内缺 %8 点")
        .arg(channel ? 816 : 1368).arg(dlia ? QStringLiteral("H1/H2") : QStringLiteral("ADC"))
        .arg(hex(source)).arg(cycle).arg(reasons.join(QStringLiteral("、")))
        .arg(received).arg(stream.totalPoints).arg(missing);
    if (nominal) record.message += QStringLiteral("；整周期预计 %1 点，较预计少 %2 点")
        .arg(nominal).arg(nominal > received ? nominal - received : 0);
    record.message += QStringLiteral("；flags=%1").arg(hex(stream.flags));
    if (!stream.complete) record.message += QStringLiteral("；周期不完整，本周期特征无效。");
    record.fields = {{"event", "fpga_wave_cycle"}, {"source_id", source}, {"cycle_id", cycle},
        {"tick", QString::number(stream.timestamp)}, {"flags", stream.flags}, {"complete", stream.complete},
        {"stop_tail", tail}, {"draining", draining}, {"overflow", stream.overflow},
        {"partial", stream.partial}, {"continuity_error", stream.continuityError}, {"skipped_ids", skipped},
        {"declared_points", stream.totalPoints}, {"received_points", received}, {"missing_points", missing},
        {"received_fragments", stream.fragmentFirstPoints.size()}, {"reasons", reasons},
        {"ui_visibility", tail ? "details" : "attention"}};
    if (nominal) {
        record.fields["expected_points"] = nominal;
        record.fields["shortfall_points"] = nominal > received ? nominal - received : 0;
    }
    if (!tail && !replaying_) record.fields["receive_timing"] = session_->receiveTiming();
    LogService::addCallLocation(record, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::publishManagementEvent(const QJsonObject& event)
{
    const auto tick=event.value("tick").toString().toULongLong();
    if(!replaying_ && (!connectionStartTick_ || tick<*connectionStartTick_))return;
    const auto msg=quint16(event.value("message").toInt());
    const auto source=quint16(event.value("source").toInt());
    const auto key=QString::number(msg,16)+(msg==0x1401||msg==0x1402?QStringLiteral(":")+QString::number(source,16)+QStringLiteral(":")+QString::number(event.value("words").toArray()[0].toInt(),16):QString());
    if (msg==0x1400 && !replaying_) {
        if (lastHeartbeatTick_ && tick<=*lastHeartbeatTick_) return;
        lastHeartbeatTick_=tick;
    }
    const auto old=management_.value(key).toObject().value("words").toArray();
    const auto words=event.value("words").toArray();
    // Acknowledged ASCII configuration suspends FDILink. Defer only its
    // isolated timeout; keep the raw event and never hide mixed fault bits.
    const bool expectedPause = !replaying_ && epsilonPause_.isValid() && msg==0x1402
        && source==0x42 && words[0].toInt()==0x62 && words[2].toInt()==1
        && lastEpsilonFrame_.isValid() && lastEpsilonFrame_.elapsed()>=2000;
    if (expectedPause) deferredEpsilonTimeout_=event;
    else {management_[key]=event;emit managementUpdated(management_);}
    if (msg==0x1400 && words.size()==7 && old.size()!=7 && firstProducerTotal_ && !replaying_
        && registers_.value(0x7000)==0x00500102 && words[5].toInteger()>=*firstProducerTotal_) {
        producerDropDelta_+=words[5].toInteger()-*firstProducerTotal_;
        firstProducerTotal_.reset();
        if (producerDropDelta_) noteDrop();
    }
    if(msg==0x1400 && old.size()==7 && words.size()==7) {
        // A module reset can decrease the aggregate. Start a fresh baseline on decreases.
        eventDropDelta_+=qMax<qint64>(0,words[4].toInteger()-old[4].toInteger());
        const auto previous=old[5].toInteger();
        const auto total=words[5].toInteger();
        // A queued heartbeat can trail the first live STREAM read. Never
        // charge the already-observed backlog again when heartbeat catches up.
        const auto floor=firstProducerTotal_.value_or(0);
        producerDropDelta_+=qMax<qint64>(0,total-qMax<qint64>(previous,floor));
        if (total>=floor || total<previous) firstProducerTotal_.reset();
        if (eventDropDelta_ || producerDropDelta_) noteDrop();
    }
    if(!expectedPause && (msg==0x1402 || msg==0x1300)) {
        if(!replaying_ && msg==0x1402 && startupWarningDeadlines_.contains(source))
            startupWarnings_[source]=event;
        else logManagementEvent(event);
    }
    if(!replaying_) {
        QJsonObject item{{"event","firmware_event"},{"data",event}};
        if(msg==0x1400 && session_) {
            item["receive_timing"]=QJsonObject::fromVariantMap(session_->receiveTiming());
            const auto timing=session_->transport()->diagnostic().fields.value("bulk_in_timing").toMap();
            if(!timing.isEmpty())item["bulk_in_timing"]=QJsonObject::fromVariantMap(timing);
        }
        emit snapshot(nowUs(),item);
    }
}

void FpgaDeviceController::logDliaReadback(int channel, const QVector<quint32>& values)
{
    auto& pending = dliaDiagnostics_[channel].pendingTick;
    if (pending.isEmpty()) return;
    const quint32 base = 0x5000 + channel * 0x100;
    QVariantMap totals, deltas;
    const auto counter = [&](quint32 offset, const char* name) {
        const quint32 value = values[(offset-0x10)/4];
        totals[name] = value;
        const auto previous = registers_.constFind(base+offset);
        if (previous==registers_.cend() || value < *previous)
            return QStringLiteral("累计 %1（无可比基线）").arg(value);
        deltas[name] = value - *previous;
        return QStringLiteral("+%1（累计 %2）").arg(value - *previous).arg(value);
    };
    LogRecord record;
    record.source="Ground"; record.category="device.fpga"; record.level=LogLevel::Info;
    record.message=QStringLiteral("DLIA%1 告警回读：本轮输入饱和 %2，混频饱和 %3，滤波饱和 %4，周期容量丢弃 %5。")
        .arg(channel).arg(counter(0x2c,"input_sat"),counter(0x30,"mixer_sat"),
                          counter(0x34,"filter_sat"),counter(0x48,"frame_drops"));
    record.fields={{"event","fpga_dlia_readback"},{"channel",channel},{"error_tick",std::exchange(pending,QString{})},
                   {"totals",totals},{"deltas",deltas},{"frame_level",values[(0x3c-0x10)/4]},
                   {"output_points",values[(0x38-0x10)/4]},{"ui_visibility","attention"}};
    LogService::addCallLocation(record,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::finishDropBaseline()
{
    if (replaying_) return;
    if (firstProducerTotal_ && registers_.contains(0x701c)) {
        const auto end=registers_.value(0x701c);
        if (end>*firstProducerTotal_) producerDropDelta_+=end-*firstProducerTotal_;
        firstProducerTotal_=end;
    }
    QVariantMap sources;
    for (auto i=sourceDropDeltas_.cbegin();i!=sourceDropDeltas_.cend();++i)
        if (i.value()) sources.insert(hex(i.key()),i.value());
    LogRecord record;
    record.level=LogLevel::Info;
    record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.fpga");
    record.message=QStringLiteral("FPGA 连接基线：生产累计 %1；连接期间管理 +%2、生产 +%3，运行期另计。")
        .arg(registers_.value(0x701c)).arg(eventDropDelta_).arg(producerDropDelta_);
    record.fields={{"event","fpga_connection_drop_baseline"},{"stream_drop_total",registers_.value(0x701c)},
        {"transition_management",eventDropDelta_},{"transition_producer",producerDropDelta_},{"source_deltas",sources}};
    emit logRecordGenerated(record);
    dropTimer_.stop();sourceDropDeltas_.clear();dropReceiveTiming_.clear();
    eventDropDelta_=producerDropDelta_=0;
}

void FpgaDeviceController::noteDrop()
{
    if (recoveringConnection_ || dropTimer_.isActive()) return;
    // Freeze at first detection, not five seconds later when the link may have recovered.
    if (session_ && !replaying_ && dropReceiveTiming_.isEmpty()) {
        dropReceiveTiming_ = session_->receiveTiming();
        dropReceiveTiming_["captured_utc_ms"] = QDateTime::currentMSecsSinceEpoch();
    }
    dropTimer_.start(5000);
}

void FpgaDeviceController::flushDropSummary()
{
    dropTimer_.stop();
    if (!eventDropDelta_ && !producerDropDelta_ && sourceDropDeltas_.isEmpty()
        && !suppressedEventDropDelta_ && !suppressedProducerDropDelta_ && suppressedSourceDropDeltas_.isEmpty()) return;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (dropWarningLastLogMs_ > 0 && nowMs - dropWarningLastLogMs_ < kDropWarningCooldownMs) {
        suppressedEventDropDelta_ += eventDropDelta_;
        suppressedProducerDropDelta_ += producerDropDelta_;
        for (auto it = sourceDropDeltas_.cbegin(); it != sourceDropDeltas_.cend(); ++it)
            suppressedSourceDropDeltas_[it.key()] += it.value();
        ++suppressedDropIntervals_;
        eventDropDelta_ = producerDropDelta_ = 0;
        sourceDropDeltas_.clear();
        if (ready_) dropTimer_.start(int(kDropWarningCooldownMs - qMax<qint64>(0,nowMs - dropWarningLastLogMs_)));
        return;
    }

    const auto event=management_.value("1400").toObject();
    const auto words=event.value("words").toArray();
    const quint64 eventDelta = eventDropDelta_ + suppressedEventDropDelta_;
    const quint64 producerDelta = producerDropDelta_ + suppressedProducerDropDelta_;
    QStringList parts;
    QVariantMap sources;
    for (const auto& counter : dropCounters) {
        const auto delta=sourceDropDeltas_.value(counter.address) + suppressedSourceDropDeltas_.value(counter.address);
        if (!delta) continue;
        parts.append(QString::fromUtf8(counter.label).arg(delta));
        sources.insert(hex(counter.address),delta);
    }
    if (words.size()==7)
        parts.append(QStringLiteral("管理事件新增 %1，累计 %2；生产端合计新增 %3，累计 %4")
            .arg(eventDelta).arg(words[4].toInteger()).arg(producerDelta).arg(words[5].toInteger()));
    if (suppressedDropIntervals_ > 0)
        parts.append(QStringLiteral("期间合并抑制 %1 次重复告警").arg(suppressedDropIntervals_));
    if (!dropReceiveTiming_.isEmpty()) {
        const auto ms = [this](const char* key) { return QString::number(dropReceiveTiming_.value(key).toDouble()/1000, 'f', 2); };
        parts.append(QStringLiteral("首次检测前主机最大间隔/耗时(ms)：收数 %1，调度 %2，读取 %3，解析分发 %4")
            .arg(ms("max_data_gap_us"), ms("max_service_idle_us"), ms("max_read_us"), ms("max_ingest_us")));
        if (dropReceiveTiming_.contains("buffer_peak_bytes"))
            parts.last() += QStringLiteral("，USB 缓冲当前/峰值 %1/%2 字节，累计满缓冲等待 %3 次")
                .arg(dropReceiveTiming_.value("buffered_bytes").toString(), dropReceiveTiming_.value("buffer_peak_bytes").toString(),
                     dropReceiveTiming_.value("buffer_full_waits").toString());
        if (dropReceiveTiming_.contains("max_finish_gap_us"))
            parts.last() += QStringLiteral("，请求回收 %1").arg(ms("max_finish_gap_us"));
    }
    LogRecord record;
    record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.fpga");record.level=LogLevel::Warning;
    record.message=QStringLiteral("FPGA 丢弃计数汇总：%1。").arg(parts.join(QStringLiteral("；")));
    record.fields={{"event","fpga_firmware_event"},{"message_id",0x1400},{"source_id",1},{"tick",event.value("tick").toString()},
        {"payload",event.toVariantMap()},{"ui_visibility","attention"},{"source_deltas",sources},
        {"event_delta",eventDelta},{"producer_delta",producerDelta},
        {"suppressed_intervals",suppressedDropIntervals_},{"suppressed_event_delta",suppressedEventDropDelta_},
        {"suppressed_producer_delta",suppressedProducerDropDelta_}};
    if (!dropReceiveTiming_.isEmpty()) record.fields.insert("receive_timing", std::exchange(dropReceiveTiming_, {}));
    if(registers_.value(0x7060)==0x00010001) {
        QVariantMap monitor;
        for(auto i=registers_.lowerBound(0x7064);i!=registers_.cend() && i.key()<=0x70f8;++i)
            monitor.insert(hex(i.key()),i.value());
        record.fields.insert("upload_monitor_cache",monitor);
    }
    if(session_) {
        const auto timing=session_->transport()->diagnostic().fields.value("bulk_in_timing").toMap();
        if(!timing.isEmpty())record.fields.insert("bulk_in_timing",timing);
    }
    eventDropDelta_=producerDropDelta_=0;sourceDropDeltas_.clear();
    suppressedEventDropDelta_=suppressedProducerDropDelta_=0;suppressedSourceDropDeltas_.clear();suppressedDropIntervals_=0;
    dropWarningLastLogMs_ = nowMs;
    LogService::addCallLocation(record,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
    emit logRecordGenerated(record);
}
void FpgaDeviceController::logManagementEvent(const QJsonObject& event, bool afterStartup, const char *file, const char *function, int line)
{
    const auto msg=quint16(event.value("message").toInt());
    const auto source=quint16(event.value("source").toInt());
    const auto words=event.value("words").toArray();
    LogRecord record;record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.fpga");
    record.level=msg==0x1300?LogLevel::Info:LogLevel::Warning;
    record.message=msg==0x1402?QStringLiteral("FPGA 模块 %1 新错误 %2，累计 %3。")
        .arg(hex(quint32(words[0].toDouble())),hex(quint32(words[2].toDouble())),hex(quint32(words[1].toDouble())))
        :QStringLiteral("FPGA 电机运动 %1 结束：位置 %2，剩余 %3，错误 %4。")
        .arg(words[0].toDouble()).arg(qint32(quint32(words[1].toDouble()))).arg(words[2].toDouble()).arg(hex(quint32(words[3].toDouble())));
    record.fields={{"event","fpga_firmware_event"},{"message_id",msg},{"source_id",source},{"tick",event.value("tick").toString()},{"payload",event.toVariantMap()},{"ui_visibility","attention"}};
    const auto module = words[0].toInt();
    if (!replaying_ && msg==0x1402 && module==0x70 && session_)
        record.fields["receive_timing"] = session_->receiveTiming();
    if (!replaying_ && msg==0x1402 && (module==0x50 || module==0x51)) {
        const int channel = module - 0x50;
        auto& last = dliaDiagnostics_[channel];
        last.pendingTick = event.value("tick").toString();
        record.message += QStringLiteral(" DLIA%1：").arg(channel);
        if (words[2].toInt() & 0x80) record.message += QStringLiteral("输入饱和或样本/参考相位无效；");
        record.message += QStringLiteral("等待下一次状态回读核对计数。");
        if (last.tick) {
            record.fields["last_dlia_cycle"] = QVariantMap{{"id",last.cycle},{"tick",QString::number(last.tick)},
                {"flags",last.flags},{"complete",last.complete},{"partial",last.partial}};
        }
    }
    const auto ai8=source==0x46?latestReadings_.value(source).ai8:std::optional<FpgaSensor::Ai8Sample>{};
    const quint32 ai8New = source==0x46 && msg==0x1402 && module==0x66 && words.size()==7
        ? quint32(words[2].toDouble()) : 0u;
    if (ai8New & 3u) {
        QStringList issues;
        if (ai8New & 1u) issues << QStringLiteral("通信超时");
        if (ai8New & 2u) issues << QStringLiteral("通信或应答异常（含 CRC、帧格式等）");
        record.message = QStringLiteral("AI-8 %1。事件未指明故障通道。新增位 %2，累计位 %3。")
            .arg(issues.join(QStringLiteral("、")),hex(ai8New),hex(quint32(words[1].toDouble())));
        record.fields["ai8_timeout"] = bool(ai8New & 1u);
        record.fields["ai8_response_error"] = bool(ai8New & 2u);
    }
    if(ai8 && ai8->snapshotValid && !(ai8New & 3u)) {
        const QString channelState=ai8->inputError?QStringLiteral("本路输入错误/超量程"):
            ai8->systemFault?QStringLiteral("仪表系统故障"):
            ai8->alarm?QStringLiteral("本路阈值/状态报警，测量值仍可用"):QStringLiteral("本路测量正常");
        record.message+=QStringLiteral(" 当前 CH%1 快照：%2；%3；alarm=%4，host=%5。")
            .arg(ai8->channel).arg(channelState,ai8->globalAlarm?QStringLiteral("仪表有全局报警"):QStringLiteral("无全局报警"),hex(ai8->alarm),hex(ai8->host));
        record.fields.insert(QStringLiteral("ai8_channel"),ai8->channel);
        record.fields.insert(QStringLiteral("ai8_alarm"),ai8->alarm);
        record.fields.insert(QStringLiteral("ai8_host"),ai8->host);
        record.fields.insert(QStringLiteral("ai8_input_error"),ai8->inputError);
        record.fields.insert(QStringLiteral("ai8_system_fault"),ai8->systemFault);
        record.fields.insert(QStringLiteral("ai8_global_alarm"),ai8->globalAlarm);
    }
    const auto& scan = latestReadings_.value(source);
    const bool channelAlarmOnly = source==0x46 && msg==0x1402 && words.size()==7
        && quint32(words[2].toDouble())==0x40 && scan.ai8Live && scan.ai8Live->valid
        && QDateTime::currentMSecsSinceEpoch()-lastReadingMs_.value(source)<=5000;
    if (channelAlarmOnly) {
        record.level=LogLevel::Info;
        record.fields["ui_visibility"]="details";
    }
    if(afterStartup) {
        const qint64 grace=startupWarningGraceMs(source,registers_);
        const QString seconds=QString::number(grace/1000.0,'g',6);
        const bool globalOnly=!(ai8New & 3u) && ai8 && ai8->measurementValid && ai8->globalAlarm && !ai8->alarm && !ai8->systemFault;
        record.message=(globalOnly
            ?QStringLiteral("启动等待 %1 秒后，当前通道测量正常，仪表仍有全局报警；启动期间记录：")
            :QStringLiteral("启动等待 %1 秒后仍异常；启动期间记录：")).arg(seconds)+record.message;
        record.fields.insert(QStringLiteral("startup_grace_ms"),grace);
        const auto context = startupWarningLogContexts_.constFind(source);
        if (context != startupWarningLogContexts_.cend()) {
            record.correlation_id = context->correlationId;
            record.session_id = context->sessionId;
            record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
        }
    }
    LogService::addCallLocation(record, file, function, line);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::connectDevice(const QString& locator, const QString& requestedBackend, ConnectMode mode, std::optional<int> tec103StartupPorts)
{
    disconnectDevice();
    const auto backend = virtualTcpPort_ ? QString::fromLatin1(FpgaVirtualTcpBackend) : requestedBackend;
    if (virtualTcpPort_) {
        installSession(makeFpgaVirtualTcpTransport(virtualTcpPort_));
    } else if (!injected_ && (!session_ || installedBackend_ != backend)) {
        installSession(makeFpgaUsbHardwareTransport(backend));
        installedBackend_ = backend;
    }
    QString error;
    localHardware_=!handoffPath_.isEmpty() && !virtualTcpPort_ && backend!="simulator";
    connectionClock_.start();
    if (!session_->open(locator, &error)) { fail(error); return; }
    emit transportConnectionChanged(true);
    adapter_.reset();observations_.flush();
    recoveringConnection_=true;
    emit snapshot(nowUs(), {{"event","connected"},{"backend",backend},{"locator",locator},
        {"usb", QJsonObject::fromVariantMap(session_->transport()->diagnostic().fields)}});
    begin(QStringLiteral("核验协议和模块版本"));
    steps_.push_back({Kind::Ping}); steps_.push_back({Kind::Capabilities});
    readAll(); steps_.push_back({Kind::CheckVersions});
    if(localHardware_) {
        read(0x54);steps_.back().label=QStringLiteral("optional_api");
    }
    read(0x65fc);steps_.back().label=QStringLiteral("optional_api");
    read(kRangeGuard,5);steps_.back().label=QStringLiteral("optional_api");
    callback([this,mode,tec103StartupPorts] {
        if (registers_.value(0x65fc)!=0x53444601) {
            registers_.remove(kRangeGuard);
            report(QStringLiteral("当前 FPGA 不支持 SDFM300 启停，仅控制接收；断开后测距仪可能仍在工作。"),LogLevel::Warning);
        } else if (registers_.contains(kRangeGuard) || !(registers_.value(0x6504)&1)) appendLidarCommand(false);
        // Snapshot only after the handshake STOP has revoked any stale RX authorization.
        if (localHardware_ && QFile::exists(handoffPath_)) {
            callback([this] {
                QFile file(handoffPath_);
                bool ok=false;
                const auto cookie=file.open(QIODevice::ReadOnly)?file.read(32).toULongLong(&ok,16):0;
                file.close();
                const bool candidate=file.remove() && ok && (cookie>>8) && (cookie&255)
                    && registers_.value(0x54)==0x52534d01;
                if (!candidate) {
                    report(QStringLiteral("无法核验本地采集恢复标记，未启动采集，请手动开启。"));
                    return;
                }
                // Run the handoff last. Normal recovery resets the ADC, writes
                // stream masks and can stop PPS WMS; none is safe here.
                if (!transferAcquisition(true,cookie)) {
                    report(QStringLiteral("板卡、复位、配置或开关核验未通过，未确认恢复采集，请检查读回状态。"));
                } else report(QStringLiteral("本地重连：原 ADC、DLIA、RAW 开关已逐路恢复并读回确认。"),LogLevel::Info);
                readAll();
            });
        } else if (mode == ConnectMode::RecoverEnabledModules)
            callback([this,tec103StartupPorts]{recoverConnection(tec103StartupPorts);});
    });
    advance();
}

QString FpgaDeviceController::disconnectDevice()
{
    return disconnectForShutdown({});
}

QString FpgaDeviceController::disconnectForShutdown(const QString& logSource, bool localExit)
{
    ai8Pause_ = {};
    stopTec103();
    if(uartExchange_) {delete uartExchange_;uartExchange_=nullptr;}
    const auto pendingSources = pendingConnections_.keys();
    for (quint16 source : pendingSources)
        reportConnection(source, QStringLiteral("cancelled"), QStringLiteral("DISCONNECTED"),
            QStringLiteral("设备断开，未完成的连接已取消。"));
    if(!extensionRequest_.isEmpty()) {
        logEpsilonAttempt(QStringLiteral("disconnected"));
        const auto ticket=extensionRequest_.value("ticket");extensionRequest_={};emit extensionCompleted({{"ticket",ticket},{"ok",false},{"detail",QStringLiteral("FPGA 已断开，未完成事务的执行结果未知。")}});
    }
    ++operationGeneration_;
    connectionStartTick_.reset();pendingManagement_.clear();connectionClock_.invalidate();
    resetEpsilonTiming();
    autoAnchor_=false;
    startupWarningDeadlines_.clear();startupWarnings_.clear();startupWarningLogContexts_.clear();
    observations_.flush();
    presentationTimer_.stop(); statusTimer_.stop();watchdogTimer_.stop();
    backgroundStatusDue_ = false;
    motorOwnerEnabled_=false;motorSafetySequences_.clear();
    steps_.clear();current_.reset();pendingSequence_=0;
    if (session_) session_->cancelQueuedCommands();
    if (session_ && session_->isOpen() && registers_.value(0x6700)==0x00470200)
        session_->motorSafetyAction(4);
    QString stopError=shutdownSerialDevices(logSource);
    if(localExit && localHardware_ && ready_ && !replaying_ && !recoveringConnection_) {
        const bool stopped=transferAcquisition(false);
        const bool saved=stopped && QFile::exists(handoffPath_);
        const auto message=!stopped ? QStringLiteral("退出时 ADC、DLIA、RAW 停止或恢复标记未确认，请检查设备。")
            :saved ? QStringLiteral("本地退出：ADC、DLIA、RAW 已停，已保存同板本次上电的开关。")
            :QStringLiteral("本地退出：ADC、DLIA、RAW 已停，无恢复标记（已关闭或固件不支持），需要时请手动启动。");
        if (!stopped) stopError+=message;
        const auto level=stopped?LogLevel::Info:LogLevel::Warning;
        if (!LogService::withCurrentInstance([&](LogService& service) {
            service.publish(level,logSource,QStringLiteral("device.fpga"),message,
                {{"event","acquisition_shutdown"},{"confirmed",stopped},{"saved",saved}});
        })) report(message,level);
    }
    localHardware_=false;
    recordingOwnsRaw_=false;rawBeforeRecording_=0;
    lastHeartbeatTick_.reset();firstProducerTotal_.reset();
    // Do not leave a suppressed incident waiting on a timer after disconnect.
    dropWarningLastLogMs_ = 0;
    flushDropSummary();
    dropReceiveTiming_.clear();
    dliaDiagnostics_ = {};
    dropWarningLastLogMs_ = 0;
    suppressedEventDropDelta_ = suppressedProducerDropDelta_ = 0;
    suppressedSourceDropDeltas_.clear();
    suppressedDropIntervals_ = 0;
    lastAi8ReplyMs_ = 0;
    pendingConnections_.clear(); operationConnections_.clear(); pendingConnectionLogContexts_.clear();
    rawOperation_.reset();
    if (session_) session_->close();
    flushPresentation();
    emit transportConnectionChanged(false);
    steps_.clear(); current_.reset(); pendingSequence_ = 0;
    drainingSources_.clear(); reportedTails_.clear(); lastWaveCycle_.clear();
    drainReplyTick_ = 0; adcStop_ = {};
    ready_ = busy_ = replaying_ = backgroundRefresh_ = recoveringConnection_ = connectionRecoveryFailed_ = false;
    wmsApplied_ = false;
    registers_.clear();management_={};emit managementUpdated(management_); adapter_.reset(); latestReadings_.clear(); latestWaves_.clear(); lastReadingMs_.clear();
    extensionRequest_={};extensionResult_={};tec103PollExchange_=false;emit capabilitiesUpdated(0);
    dirtyReadings_.clear(); expiredReadings_.clear();
    emit snapshot(nowUs(), {{"event","disconnected"}});
    emit hardwareValuesChanged(registers_);
    emit connectionChanged(false,false,QStringLiteral("USB 未连接"));
    return stopError;
}

bool FpgaDeviceController::begin(const QString& label, bool background, BusyNotification notify)
{
    if ((busy_ && !backgroundRefresh_) || !session_ || !session_->isOpen()) { report(QStringLiteral("当前无法执行：") + label); return false; }
    // A foreground operation replaces the remaining background steps. The session
    // still serializes it behind any command already on the wire.
    busy_=true; backgroundRefresh_=background; statusRefresh_=false; operation_=label;
    ++operationGeneration_;
    steps_.clear(); current_.reset(); pendingSequence_=0;pendingSensorParameters_={};
    extensionRequest_={};extensionResult_={};tec103PollExchange_=false;
    operationConnections_.clear();
    if (!background && notify != BusyNotification::Silent) {
        detail_=label;
        emit connectionChanged(ready_,true,label,notify == BusyNotification::RtcmForwarding);
    }
    return true;
}

void FpgaDeviceController::read(quint32 address, quint16 count)
{ Step s; s.kind=Kind::Read; s.address=address; s.count=count; steps_.push_back(s); }
void FpgaDeviceController::write(quint32 address, quint32 value)
{ Step s; s.kind=Kind::Write; s.address=address; s.values={value}; steps_.push_back(s); }
void FpgaDeviceController::verify(quint32 address, quint32 value)
{ Step s; s.kind=Kind::Wait; s.address=address; s.mask=0xffffffff; s.expected=value; steps_.push_back(s); }
void FpgaDeviceController::waitFor(quint32 address, quint32 mask, quint32 expected)
{ Step s; s.kind=Kind::Wait; s.address=address; s.mask=mask; s.expected=expected; steps_.push_back(s); }
void FpgaDeviceController::commit(quint16 source, quint32 base)
{ Step s; s.kind=Kind::Commit; s.source=source; steps_.push_back(s); waitFor(base+8, 4, 0); read(base+8,2); }

void FpgaDeviceController::readAll()
{
    read(0,5);
    read(0x0020,9); // Ends at 0040; 0044 is write-only watchdog feeding.
    read(0x0048,3);
    read(0x0110,3);
    read(0x1000,17);
    read(0x6110,20); read(0x6710,15); read(0x6700,4);
    // LC identification/status only; RX_DATA at +1c has destructive pop semantics.
    read(0x6800,6);read(0x6820,8);read(0x6900,6);read(0x6920,8);
    read(0x7000,4); read(0x7014); read(0x701c,6); read(0x7038,4);
    read(0x8000,4); read(0x8010,12);
    for (quint32 base : kBases) read(base,4);
    for (quint32 base : {0x2000u,0x2100u}) { read(base+0x10,15); }
    for (quint32 base : {0x3000u,0x3100u}) { read(base+0x10,14); }
    for (quint32 base : {0x4000u,0x4100u}) { read(base+0x10,12); }
    for (quint32 base : {0x5000u,0x5100u}) { read(base+0x10,18); }
    for(const auto& spec:FpgaRemote::sensorParameters())if(spec.source!=0x4a || (extensions()&FpgaExtensions::Rd105))read(spec.address);
    read(0x0040);read(0x7010);read(0x7018);read(0x7034);
    read(0x6010,3); // PTB baud, serial format and polling interval.
    read(0x6210);   // EPSILON baud.
    read(0x6314);   // BMP polling interval.
    read(0x6414);   // SHT polling interval.
    read(0x6510);   // SDFM300 baud.
    if (registers_.contains(kRangeGuard)) read(kRangeGuard,5);
    read(0x6610,22);
    callback([this]{readExtensions();});
    // Latch at the end of the poll, close to a potential UTC commit.
    readPpsSnapshot();
}

bool FpgaDeviceController::enableUpload()
{
    // A disabled USB transmitter cannot reliably acknowledge its own recovery.
    // Preserve the evidence and require the board's USB path to be restored.
    if (!registers_.contains(0x8004) || !(registers_.value(0x8004)&1)) {
        ready_=false;
        fail(QStringLiteral("USB 上传通路未启用；无法安全确认恢复，未自动写入或重试。请恢复下位机 USB 通路后重新连接。"));
        return false;
    }
    for (quint32 address : {0x002cu,0x0030u}) { write(address,0xffffffffu); verify(address,0xffffffffu); }
    for (quint32 address : {0x7004u,0x8004u}) { write(address,1); verify(address,1); }
    return true;
}

bool FpgaDeviceController::versionsMatch(QString *detail) const
{
    const bool independent=independentAdc(registers_);
    const QMap<quint32,quint32> expected{{0x4000,independent?0x00200102u:0x00200101u},
        {0x4100,independent?0x00210102u:0x00210101u},
        {0x4018,0x00011800},{0x4118,0x00011800},{0x5000,0x00300101},{0x5100,0x00310101},
        {0x6600,0x00460200},
        {0x6500,0x00450200},{0x6100,0x00410106},{0x614c,0x48434432},{0x1000,0x00020200},{0x6700,0x00470200}};
    const auto cap = session_->capabilities();
    if (!registers_.contains(0x8004) || !(registers_.value(0x8004)&1)) {
        if(detail)*detail=QStringLiteral("USB 上传通路未启用，保留只读诊断并禁止写操作；不能盲目写入恢复。请恢复下位机通路后重新连接。");
        return false;
    }
    if (!cap.valid || cap.protocolVersion!=0x100 || cap.timeClockHz!=100000000 || cap.maxBulkPayload!=8192) {
        if (detail) *detail=QStringLiteral("VLP1 能力或时钟不匹配，保留读取并禁用写操作。"); return false;
    }
    for (auto i=expected.cbegin(); i!=expected.cend(); ++i) if (!registers_.contains(i.key()) || registers_.value(i.key())!=i.value()) {
        if (detail) *detail=QStringLiteral("模块版本不匹配：%1 实际 %2，期望 %3；已禁用写操作。")
            .arg(hex(i.key()),hex(registers_.value(i.key())),hex(i.value())); return false;
    }
    for(quint32 base:{0x5000u,0x5100u}) {
        const auto profile=registers_.value(base+0x24);
        const bool custom=profile>=0x80000002u && profile<=0x80000008u;
        if(profile!=0x00040101 && profile!=0x00040102 && !(profile==FpgaRates::FastProfile && dualFast(registers_))
           && !(profile==FpgaRates::IndependentProfile && independent) && !(custom && registers_.value(base+0xf0)==FpgaDliaSos::Api)) {
            if(detail)*detail=QStringLiteral("DLIA 滤波器版本无法识别：%1。").arg(hex(profile));return false;
        }
    }
    return true;
}

void FpgaDeviceController::advance()
{
    if (!busy_ || current_) return;
    if (steps_.empty()) {
        const bool polling=std::exchange(tec103PollExchange_,false);
        const bool wasBackground=backgroundRefresh_;
        const bool statusRefresh=std::exchange(statusRefresh_,false);
        if (!drainingSources_.isEmpty()) finishWaveDrain();
        if(recoveringConnection_) {
            finishDropBaseline();
            recoveringConnection_=false;
            snapshotConfiguration();
            presentationTimer_.start();statusTimer_.start();
        }
        finishAi8BusPause();
        busy_=false;
        if (!polling) emit hardwareValuesChanged(registers_);
        if (rawOperation_) {
            reportRawResult(*rawOperation_,true,QStringLiteral("寄存器读回确认。"));
            rawOperation_.reset();
        }
        if (!backgroundRefresh_ && !polling) emit connectionChanged(ready_,false,operation_+QStringLiteral("完成"));
        backgroundRefresh_=false;
        if(!extensionRequest_.isEmpty()) {
            extensionResult_["ok"]=true;
            if (epsilonAttemptTimer_.isValid()) trackEpsilonConfiguration();
            logEpsilonAttempt(QStringLiteral("completed"));
            extensionRequest_={};emit extensionCompleted(extensionResult_);
        }
        if(!polling) {
            QJsonObject event{{"event","operation_completed"},{"status_refresh",statusRefresh},{"operation",operation_},
                {"configuration",configuration_.toJson()},{"result",extensionResult_}};
            if (statusRefresh && wasBackground && !utcClock_.isEmpty()) event["utc_clock"]=utcClock_;
            emit snapshot(nowUs(),event);
        }
        if(wasBackground && ready_ && tec103Enabled_ && std::exchange(tec103PollDeferred_,false))
            QTimer::singleShot(0,this,&FpgaDeviceController::pollTec103);
        return;
    }
    current_=steps_.front(); steps_.pop_front();
    if(current_->kind==Kind::Callback) {
        auto action=std::move(current_->callback);current_.reset();action();advance();return;
    }
    const auto& s=*current_;
    if(s.kind==Kind::UartExchange) {
        auto *exchange=new FpgaUartExchange(session_,this);uartExchange_=exchange;
        connect(exchange,&FpgaUartExchange::finished,this,[this,exchange](const QJsonObject& result) {
            if(uartExchange_!=exchange)return;
            uartExchange_=nullptr;exchange->deleteLater();
            for(auto i=result.begin();i!=result.end();++i)extensionResult_[i.key()]=i.value();
            const auto tx=QByteArray::fromBase64(extensionRequest_.value("data").toString().toLatin1());
            const int channel=extensionRequest_.value("channel").toInt();
            if(channel>=1 && channel<=2 && !tx.contains("=?@") && tx!="INQUIRE=1@" && tx!="DATADEMAND=1@")
                tec103Identified_[size_t(channel-1)]=false;
            if (channel >= 1 && channel <= 2) {
                // The other UART can publish the combined snapshot before this port's
                // post-write poll completes. Trust the independent ENABLE read, not the ACK.
                if (!tec103PollExchange_ && tx == "TC1:ENABLE=?@" && result.value("ok").toBool()) {
                    Tec103GpioProtocol::Values values;
                    const auto reply = QByteArray::fromBase64(result.value("data").toString().toLatin1(),
                                                              QByteArray::AbortOnBase64DecodingErrors);
                    const auto enabled = Tec103GpioProtocol::parseValues(reply, values)
                        ? values.value("TC1:ENABLE", -1) : -1;
                    if (enabled == 0 || enabled == 1) {
                        const auto port = size_t(channel - 1);
                        tec103PortData_[port].channels[port].output_enabled = enabled != 0;
                        tec103Data_.channels[port].output_enabled = enabled != 0;
                    }
                }
                auto& fault = uartFaults_[channel - 1];
                if (result.value("ok").toBool())
                    fault.lateReplyPossible = false;
                else if (result.value("unverified").toBool())
                    fault.lateReplyPossible = true;
            }
            current_.reset();pendingSequence_=0;
            if(!result.value("ok").toBool()) {
                // A device-level UART timeout must not revoke the independent
                // motor owner's heartbeat lease on a healthy USB connection.
                const bool transportReady=ready_ && session_->isOpen() && session_->state()==FpgaSessionState::Ready;
                fail(result.value("detail").toString(),true,transportReady);return;
            }
            advance();
        });
        const int port = extensionRequest_.value("channel").toInt() - 1;
        const bool recover = tec103PollExchange_ && port >= 0 && port < 2 && uartFaults_[port].lateReplyPossible;
        exchange->start(extensionRequest_, recover);return;
    }
    if (s.kind==Kind::ConfirmConnection) {
        confirmConnection(s.source); current_.reset(); advance(); return;
    }
    if (s.kind==Kind::PrepareSensorConfig) {
        const auto source=s.source; const auto values=s.values;
        current_.reset(); prepareSensorConfiguration(source,values[0],values[1],values[2]!=0); advance(); return;
    }
    if (s.kind==Kind::Delay) {
        const auto generation=operationGeneration_;
        QTimer::singleShot(int(s.expected),this,[this,generation] {
            if (generation==operationGeneration_ && current_ && current_->kind==Kind::Delay) {current_.reset();advance();}
        }); return;
    }
    if(s.kind==Kind::FinishSensorConfig) {
        if(s.source==0x46)configuration_.ai8.pollIntervalMs=registers_.value(0x662c);
        for(auto it=pendingSensorParameters_.begin();it!=pendingSensorParameters_.end();++it)configuration_.sensorParameters[s.source][it.key()]=it.value();
        emit sensorConfigurationApplied(s.source,registers_,pendingSensorParameters_);
        snapshotConfiguration();
        current_.reset();advance();return;
    }
    if (s.kind==Kind::CheckVersions) {
        if(connectionRecoveryFailed_) {fail(QStringLiteral("连接恢复未完成，请排查后重新连接。"));return;}
        QString reason; ready_=versionsMatch(&reason);
        if (!ready_) { fail(reason); return; }
        current_.reset(); advance(); return;
    }
    if (s.kind==Kind::FinishRawStop) {
        finishWaveDrain();
        report(QStringLiteral("RAW 已停止上传；实时波形显示已清空，ADC/DLIA 采集状态未改变。"),LogLevel::Info);
        current_.reset();advance();return;
    }
    if(s.kind==Kind::FinishWatchdog) {
        if(s.expected)watchdogTimer_.start(1000);else watchdogTimer_.stop();
        current_.reset();advance();return;
    }
    if (s.kind==Kind::CheckTemperature) {
        const quint32 commandStatus=registers_.value(0x664c);
        const quint32 requestedReadback=registers_.value(0x6654);
        if (registers_.value(0x6648)!=temperatureBaseline_+1u ||
            (commandStatus&0x1ffff)!=0x10000 ||
            qint16(requestedReadback&0xffff)!=temperatureTarget_ ||
            qint16(requestedReadback>>16)!=temperatureTarget_) {
            fail(QStringLiteral("AI8 ACK 已收到，但设温确认计数、状态或读回值未匹配。")); return;
        }
        current_.reset(); advance(); return;
    }
    switch (s.kind) {
    case Kind::Management: pendingSequence_=session_->managementAction(quint16(s.address),s.source,s.values); break;
    case Kind::Read: case Kind::Wait:
        if (s.kind==Kind::Wait) waitTimer_.start();
        pendingSequence_=session_->readRegisters(s.address,s.count); break;
    case Kind::Write:
        if (s.label==QStringLiteral("sensor_parameter")) registers_.remove(s.address);
        if (s.address==0x1078 && backgroundRefresh_ && s.values.first()==1) autoAnchor_=true;
        pendingSequence_=session_->writeRegisters(s.address,s.values); break;
    case Kind::Commit: pendingSequence_=session_->commitConfig(quint64(1)<<(s.source&63),s.source); break;
    case Kind::Ping: pendingSequence_=session_->ping(QByteArrayLiteral("VaporView")); break;
    case Kind::Capabilities: pendingSequence_=session_->requestCapabilities(); break;
    case Kind::Sensor:
        if (s.address==1) {
            if (s.source == 0x46) lastAi8ReplyMs_ = 0;
            if (s.source == 0x42) resetEpsilonTiming();
            latestReadings_.remove(s.source); lastReadingMs_.remove(s.source);
            if (!s.expected && !operationConnections_.contains(s.source)) {
                if (pendingConnections_.contains(s.source))
                    reportConnection(s.source, QStringLiteral("cancelled"), QStringLiteral("SENSOR_DISABLED"),
                        QStringLiteral("收到禁用请求，未完成的连接已取消。"));
                pendingConnections_.remove(s.source);
                pendingConnectionLogContexts_.remove(s.source);
                startupWarningDeadlines_.remove(s.source);startupWarnings_.remove(s.source);startupWarningLogContexts_.remove(s.source);
            }
        }
        pendingSequence_=session_->sensorAction(s.address,s.expected,s.source); break;
    case Kind::Delay: case Kind::PrepareSensorConfig: case Kind::FinishSensorConfig: case Kind::CheckVersions: case Kind::FinishRawStop: case Kind::CheckTemperature: case Kind::ConfirmConnection: case Kind::FinishWatchdog: case Kind::Callback: case Kind::UartExchange: break;
    }
    if (!pendingSequence_) fail(QStringLiteral("命令未发送。"));
}

void FpgaDeviceController::completed(quint32 seq, bool success, quint32 status, bool statusOnlyResponse)
{
    if(motorSafetySequences_.remove(seq)) {
        if(!success) {
            motorOwnerEnabled_=false;
            report(QStringLiteral("DM422 安全命令被拒绝：VLP status=%1；已停止心跳。").arg(status));
        }
        return;
    }
    if (!current_ || seq!=pendingSequence_) return;
    // A new edge between the latch and COMMIT rejects the old sequence. Read
    // the queued snapshot, never retry that write or abort unrelated heartbeats.
    if (!success && statusOnlyResponse && status==7 && backgroundRefresh_ &&
        current_->kind==Kind::Write && current_->address==0x1078 && current_->values.first()==1) {
        autoAnchor_=false;
        utcPairing_={};
        current_.reset();pendingSequence_=0;
        QTimer::singleShot(0,this,&FpgaDeviceController::advance);return;
    }
    // An optional extension address is absent on old firmware. Only a genuine
    // BAD_ADDRESS response is optional; timeouts/transport failures still fail.
    if (!success && statusOnlyResponse && status==5 && current_->label=="optional_api") {
        registers_.remove(current_->address);
        current_.reset();pendingSequence_=0;
        QTimer::singleShot(0,this,&FpgaDeviceController::advance);return;
    }
    if (!success && current_->kind==Kind::Write && current_->address==0x6560 && registers_.contains(kRangeGuard)) {
        // Read back a rejection, never replay a START (including BUSY during boot protection).
        current_.reset(); pendingSequence_=0; steps_.clear();
        read(0x6504);read(kRangeGuard,5);
        callback([this,status] {
            emit hardwareValuesChanged(registers_);
            fail(QStringLiteral("SDFM300 启停未确认，VLP status=%1，未重发；").arg(status)+rangeDiagnostic(registers_));
        });
        QTimer::singleShot(0,this,&FpgaDeviceController::advance);return;
    }
    if (!success) {
        // MOTOR_CTRL replies contain only status, not the failing microstep.
        // NOT_READY rejects MOVE without accepting a new motion; partial or
        // malformed replies must retain the default uncertain-failure handling.
        const bool rejectedMove=statusOnlyResponse && status==11 && current_->kind==Kind::Management
            && current_->address==12 && current_->source==0x47 && current_->values.value(0)==1;
        fail(rejectedMove
            ? QStringLiteral("DM422 MOVE（action=1）被拒绝：VLP status=11（NOT_READY）；未自动重试或使能。请读回 busy、使能、心跳和故障状态；如有故障，需显式停用后重新启用。")
            : QStringLiteral("%1失败：VLP status=%2；请查看模块状态和错误。").arg(operation_).arg(status),
            true,rejectedMove && motorOwnerEnabled_);
        return;
    }
    if (current_->kind==Kind::Wait &&
        (!registers_.contains(current_->address) || (registers_.value(current_->address)&current_->mask)!=current_->expected)) {
        if (current_->address==kRangeGuard) {
            const auto guard=registers_.value(kRangeGuard);
            const bool starting=current_->expected==kRunning;
            if ((guard>>8 & 7)==7 || (starting && !(guard&kRanging)) || waitTimer_.elapsed()>=(starting?1800:6000)) {
                emit hardwareValuesChanged(registers_);
                fail(QStringLiteral("SDFM300 未进入%1，未重发指令；").arg(starting?QStringLiteral("运行状态"):QStringLiteral("停止待机"))+rangeDiagnostic(registers_));
                return;
            }
        }
        const int timeout=extensionRequest_.value("op")=="epsilon_mailbox"?15000:10000;
        if (waitTimer_.elapsed()>=timeout) { fail(QStringLiteral("读回等待超时，执行结果未知；未重发写命令：")+hex(current_->address)); return; }
        QTimer::singleShot(extensionRequest_.value("op")=="instrument"?15:50,this,[this,generation=operationGeneration_] {
            if (generation==operationGeneration_ && current_ && current_->kind==Kind::Wait && busy_)
                pendingSequence_=session_->readRegisters(current_->address,current_->count);
        }); return;
    }
    if (current_->kind==Kind::Write && (current_->address==0x5004 || current_->address==0x5104)
        && (current_->values.value(0) & 2)) {
        const auto base = current_->address - 4;
        dliaDiagnostics_[base==0x5100 ? 1 : 0] = {};
        for (quint32 offset : {0x2cu,0x30u,0x34u,0x48u}) registers_.remove(base+offset);
    }
    if (current_->label==QStringLiteral("temperature_baseline"))
        temperatureBaseline_=registers_.value(0x6648);
    current_.reset(); pendingSequence_=0;
    QTimer::singleShot(0,this,&FpgaDeviceController::advance);
}

void FpgaDeviceController::fail(const QString& detail, bool operationScoped, bool preserveMotorOwner)
{
    const bool polling=std::exchange(tec103PollExchange_,false);
    const bool statusRefresh=std::exchange(statusRefresh_,false);
    if(uartExchange_) {
        extensionResult_["unverified"]=true;
        auto *exchange=std::exchange(uartExchange_,nullptr);exchange->deleteLater();
    }
    if(!preserveMotorOwner) {motorOwnerEnabled_=false;motorSafetySequences_.clear();}
    if (rawOperation_) {
        reportRawResult(*rawOperation_,false,detail);
        rawOperation_.reset();
    }
    const auto affected=operationConnections_;
    for (quint16 source:affected) {
        if (pendingConnections_.contains(source)) reportConnection(source,QStringLiteral("failed"),QStringLiteral("TRANSACTION_FAILED"),detail);
        pendingConnections_.remove(source);
        pendingConnectionLogContexts_.remove(source);
        startupWarningDeadlines_.remove(source);startupWarnings_.remove(source);startupWarningLogContexts_.remove(source);
    }
    operationConnections_.clear();
    if(recoveringConnection_) {ready_=false;recoveringConnection_=false;connectionRecoveryFailed_=true;}
    finishAi8BusPause();
    steps_.clear(); current_.reset(); pendingSequence_=0; busy_=false; backgroundRefresh_=false;
    drainingSources_.clear(); reportedTails_.clear(); drainReplyTick_ = 0;
    // A confirmed MOVE rejection must not cancel the live owner's in-flight
    // heartbeat or lose its independent acknowledgement/timeout tracking.
    if (session_ && !preserveMotorOwner) session_->cancelQueuedCommands();
    detail_=detail;
    bool logFailure = true;
    const auto diagnostics = extensionResult_.value("uart_diagnostics").toObject();
    const int port = diagnostics.value("channel").toInt() - 1;
    if (extensionRequest_.value("op") == "uart_exchange" && port >= 0 && port < 2) {
        emit snapshot(nowUs(), {{"event","uart_failure"},{"detail",detail},{"uart_diagnostics",diagnostics}});
        if (polling) {
            auto& fault = uartFaults_[port];
            if (fault.lastError == detail && fault.lastReport.isValid() && fault.lastReport.elapsed() < 30000) {
                ++fault.suppressed;
                logFailure = false;
            } else {
                extensionResult_["suppressed"] = std::exchange(fault.suppressed, 0);
                fault.lastError = detail;
                fault.lastReport.start();
            }
        }
    }
    // The AI-8 page worker decides the result after bounded read retries.
    // Keep the individual transport attempts for diagnosis, not as failed pages.
    const bool readAttempt = extensionRequest_.value("op")=="instrument" &&
        (extensionResult_.value("retryable_read").toBool() || extensionResult_.value("retryable_verify").toBool());
    if (logFailure)
        report(detail, readAttempt ? LogLevel::Info : LogLevel::Error, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, operationScoped);
    if (!polling || !ready_) emit operationFailed(ready_);
    if(!extensionRequest_.isEmpty()) {
        if (epsilonPause_.isValid() && epsilonAttemptTimer_.isValid() &&
            QByteArray::fromBase64(extensionRequest_.value("data").toString().toLatin1())=="#fdeconfig\r\n")
            finishEpsilonPause(false);
        logEpsilonAttempt(QStringLiteral("failed"));
        extensionRequest_={};extensionResult_["ok"]=false;extensionResult_["detail"]=detail;
        emit extensionCompleted(extensionResult_);
    }
    if (!polling || !ready_) emit hardwareValuesChanged(registers_);
    if(!polling || !ready_)emit connectionChanged(ready_,false,detail);
    if(!polling)emit snapshot(nowUs(),{{"event","operation_failed"},{"status_refresh",statusRefresh},{"detail",detail},{"interrupted_by_motor_stop",interruptingForMotorStop_}});
}

void FpgaDeviceController::report(const QString& detail, LogLevel level, const char *file, const char *function, int line, bool operationScoped)
{
    LogRecord record;
    record.level=level; record.source=QStringLiteral("Ground"); record.category=QStringLiteral("device.fpga");
    record.message=detail;
    record.fields={{QStringLiteral("event"),QStringLiteral("fpga_operation_diagnostic")},
        {QStringLiteral("operation"),operationScoped?operation_:QString()},{QStringLiteral("ready"),ready_},{QStringLiteral("busy"),busy_}};
    const bool verifyAttempt = extensionResult_.value("retryable_verify").toBool();
    if (level==LogLevel::Info && extensionRequest_.value("op")=="instrument" &&
        (verifyAttempt || extensionResult_.value("retryable_read").toBool())) {
        record.fields.insert(QStringLiteral("event"),QStringLiteral("ai8_register_read_attempt"));
        record.fields["write_verify"] = verifyAttempt;
        record.fields["ui_visibility"] = QStringLiteral("details");
        record.fields["address"] = extensionRequest_.value("address").toInt();
        record.fields["transport_error"] = (extensionResult_.value("status").toInt() >> 4) & 15;
    }
    if (level >= LogLevel::Error && extensionRequest_.value("op") == "uart_exchange" && extensionResult_.contains("uart_diagnostics")) {
        record.fields["uart_diagnostics"] = extensionResult_.value("uart_diagnostics");
        record.fields["suppressed"] = extensionResult_.value("suppressed").toInt();
        record.message = QStringLiteral("LC%1 %2").arg(extensionResult_.value("channel").toInt() - 1).arg(detail);
    }
    if (level>=LogLevel::Error) record.fields.insert(QStringLiteral("error_code"),QStringLiteral("FPGA_OPERATION_FAILED"));
    if (operationScoped) {
        record.correlation_id = operationCorrelationId_;
        record.session_id = operationSessionId_;
        if (!operationCorrelationId_.isEmpty())
            record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    }
    LogService::addCallLocation(record, file, function, line);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::reportRawResult(bool enabled, bool succeeded, const QString& detail, const char *file, const char *function, int line)
{
    LogRecord record;
    record.source=QStringLiteral("Ground"); record.category=QStringLiteral("device.fpga");
    record.level=succeeded?LogLevel::Info:LogLevel::Warning;
    record.message=QStringLiteral("原始信号：")+(enabled?QStringLiteral("开始采集"):QStringLiteral("停止采集"))+
        (succeeded?QStringLiteral("成功，"):QStringLiteral("失败，"))+detail;
    record.fields={{QStringLiteral("event"),QStringLiteral("fpga_raw_acquisition_result")},
        {QStringLiteral("enabled"),enabled},{QStringLiteral("result"),succeeded?QStringLiteral("succeeded"):QStringLiteral("failed")},
        {QStringLiteral("reason"),detail},{QStringLiteral("ui_visibility"),QStringLiteral("attention")}};
    record.correlation_id = operationCorrelationId_;
    record.session_id = operationSessionId_;
    if (!operationCorrelationId_.isEmpty())
        record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    LogService::addCallLocation(record, file, function, line);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::trackConnection(quint16 source)
{
    if (source == 0x46) lastAi8ReplyMs_ = 0;
    if (pendingConnections_.contains(source))
        reportConnection(source, QStringLiteral("cancelled"), QStringLiteral("SUPERSEDED"),
            QStringLiteral("新的连接请求替代了未完成的连接。"));
    pendingConnections_[source]=0; operationConnections_.insert(source);
    if (operationCorrelationId_.isEmpty()) pendingConnectionLogContexts_.remove(source);
    else pendingConnectionLogContexts_.insert(source, {operationCorrelationId_, operationSessionId_});
    if(FpgaExtensions::sensor(source) && source!=0x4a) {
        startupWarningDeadlines_[source]=-1;
        startupWarnings_.remove(source);
        if (operationCorrelationId_.isEmpty()) startupWarningLogContexts_.remove(source);
        else startupWarningLogContexts_.insert(source, {operationCorrelationId_, operationSessionId_});
    }
}

void FpgaDeviceController::reportConnection(quint16 source, const QString& result, const QString& reasonCode, const QString& detail, const char *file, const char *function, int line)
{
    const QMap<quint16,QString> names{{0,QStringLiteral("ADC / DLIA")},{0x40,QStringLiteral("PTB210")},
        {0x41,QStringLiteral("HC2A")},{0x42,QStringLiteral("EPSILON")},{0x43,QStringLiteral("BMP390")},{0x44,QStringLiteral("SHT45")},
        {0x48,QStringLiteral("原位 TEC103")},{0x49,QStringLiteral("遥测 TEC103")},{0x45,QStringLiteral("SDFM300")},{0x46,QStringLiteral("AI-8288D92J0")},{0x4a,QStringLiteral("TEC103 GPIO 双温控")}};
    LogRecord record; record.source=QStringLiteral("Ground"); record.category=QStringLiteral("device.fpga");
    record.level=(result==QStringLiteral("failed") || result==QStringLiteral("warning"))?LogLevel::Warning:LogLevel::Info;
    record.message=names.value(source)+QStringLiteral(" 经 FPGA ")+
        (result==QStringLiteral("succeeded")?QStringLiteral("连接成功："):result==QStringLiteral("failed")?
         QStringLiteral("连接失败："):result==QStringLiteral("cancelled")?QStringLiteral("连接已取消："):
         QStringLiteral("通道已启用："))+detail;
    record.fields={{QStringLiteral("event"),QStringLiteral("fpga_device_connection_result")},
        {QStringLiteral("device"),names.value(source)},{QStringLiteral("fpga_source"),source},
        {QStringLiteral("result"),result},{QStringLiteral("reason_code"),reasonCode},
        {QStringLiteral("reason"),detail},{QStringLiteral("ui_visibility"),QStringLiteral("attention")}};
    if(reasonCode==QStringLiteral("STARTUP_UNHEALTHY"))
        record.fields.insert(QStringLiteral("startup_grace_ms"),startupWarningGraceMs(source,registers_));
    if(source) {
        const quint32 base=0x6000+(source-0x40)*0x100;
        record.fields.insert(QStringLiteral("module_status"),registers_.value(base+8));
        record.fields.insert(QStringLiteral("module_error"),registers_.value(base+12));
        const auto ai8=source==0x46?latestReadings_.value(source).ai8:std::optional<FpgaSensor::Ai8Sample>{};
        if(ai8 && ai8->snapshotValid) {
            record.fields.insert(QStringLiteral("ai8_channel"),ai8->channel);
            record.fields.insert(QStringLiteral("ai8_alarm"),ai8->alarm);
            record.fields.insert(QStringLiteral("ai8_host"),ai8->host);
            record.fields.insert(QStringLiteral("ai8_input_error"),ai8->inputError);
            record.fields.insert(QStringLiteral("ai8_system_fault"),ai8->systemFault);
            record.fields.insert(QStringLiteral("ai8_global_alarm"),ai8->globalAlarm);
        }
    }
    const auto context = pendingConnectionLogContexts_.constFind(source);
    if (context != pendingConnectionLogContexts_.cend()) {
        record.correlation_id = context->correlationId;
        record.session_id = context->sessionId;
        record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    } else if (reasonCode == QStringLiteral("STARTUP_UNHEALTHY")) {
        const auto startup = startupWarningLogContexts_.constFind(source);
        if (startup != startupWarningLogContexts_.cend()) {
            record.correlation_id = startup->correlationId;
            record.session_id = startup->sessionId;
            record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
        }
    }
    LogService::addCallLocation(record, file, function, line);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::confirmConnection(quint16 source)
{
    if(!pendingConnections_.contains(source))return;
    if(!source) {
        reportConnection(source,QStringLiteral("succeeded"),QStringLiteral("CONTROL_READBACK"),
            QStringLiteral("采集 CONTROL 读回确认；波形上传由 RAW 开关独立控制。"));
        pendingConnections_.remove(source); operationConnections_.remove(source); pendingConnectionLogContexts_.remove(source); return;
    }
    const quint32 pollAddress=source==0x40?0x6018:source==0x41?0x611c:source==0x43?0x6314:source==0x44?0x6414:source==0x46?0x662c:source==0x4a?0x6a2c:0;
    const qint64 timeout=qMax<qint64>(8000,3*qint64(pollAddress?registers_.value(pollAddress):0)+5000);
    pendingConnections_[source]=QDateTime::currentMSecsSinceEpoch()+timeout;
    startupWarningDeadlines_[source]=connectionClock_.elapsed()+startupWarningGraceMs(source,registers_);
    reportConnection(source,QStringLiteral("waiting"),QStringLiteral("CHANNEL_ENABLED"),source == 0x46
        ? QStringLiteral("读回确认，正在等待 AI-8 通信应答。") : QStringLiteral("读回确认，等待设备有效数据。"));
}

void FpgaDeviceController::checkConnectionResults()
{
    const auto pending=pendingConnections_;
    const auto now=QDateTime::currentMSecsSinceEpoch();
    for(auto i=pending.cbegin();i!=pending.cend();++i) {
        if(i.key()>=0x48 && i.key()<=0x4a)continue; // GPIO identity/measurement worker owns this result.
        if(!i.value())continue;
        const auto measurements=latestReadings_.value(i.key());
        const auto& reading=measurements.reading;
        if (i.key() == 0x46) {
            if (lastAi8ReplyMs_ != 0) {
                reportConnection(i.key(), QStringLiteral("succeeded"), QStringLiteral("AI8_REPLY"),
                    QStringLiteral("已收到 AI-8 通信应答。"));
            } else {
                if (i.value() > 0 && now >= i.value()) {
                    reportConnection(i.key(), QStringLiteral("warning"), QStringLiteral("AI8_WAITING_FOR_REPLY"),
                        QStringLiteral("尚未收到 AI-8 有效应答，正在继续轮询，收到应答后将自动连接。"));
                    pendingConnections_[i.key()] = -1;
                }
                continue;
            }
        } else if ((i.key()!=0x45 || !registers_.contains(kRangeGuard)
                    || (registers_.value(kRangeGuard)&(kRunning|kValid))==(kRunning|kValid))
            && reading.validity.structure && reading.validity.crc && reading.validity.deviceOnline
            && (reading.validity.measurement || reading.kind==FpgaSensor::SensorKind::Bt982)
            && now-lastReadingMs_.value(i.key())<=5000) {
            reportConnection(i.key(),QStringLiteral("succeeded"),QStringLiteral("VALID_SAMPLE"),QStringLiteral("已收到设备有效数据。"));
        } else if(now>=i.value()) {
            reportConnection(i.key(),QStringLiteral("failed"),QStringLiteral("NO_VALID_SAMPLE"),
                    QStringLiteral("等待有效数据超时；通道已启用，请检查设备供电、接线及通信参数。"));
        } else continue;
        pendingConnections_.remove(i.key()); operationConnections_.remove(i.key()); pendingConnectionLogContexts_.remove(i.key());
    }
}

void FpgaDeviceController::resetEpsilonTiming()
{
    if (epsilonPause_.isValid()) emit epsilonConfigurationPaused(false);
    epsilonPause_.invalidate();
    epsilonStreamWatch_.invalidate();
    lastEpsilonFrame_.invalidate();
    awaitingEpsilonFrames_=false;
    deferredEpsilonTimeout_={};
    resetUtcClock();
}

void FpgaDeviceController::trackEpsilonConfiguration()
{
    const auto command=QByteArray::fromBase64(extensionRequest_.value("data").toString().toLatin1()).trimmed();
    const auto reply=QByteArray::fromBase64(extensionResult_.value("data").toString().toLatin1()).trimmed();
    const bool ack=(reply=="*#OK" || reply.endsWith("\xfd*#OK") || reply.endsWith("\n*#OK"))
        && !reply.contains("*#ERROR");
    if (command=="#fconfig" && ack) {
        utcSample_=rawUtcSample_={};utcPairing_={};
        // Never turn a pre-existing offline sensor into an expected pause.
        if (lastEpsilonFrame_.isValid() && lastEpsilonFrame_.elapsed()<=2000 && (registers_.value(0x6204)&1)) {
            epsilonPause_.start();
            emit epsilonConfigurationPaused(true);
            awaitingEpsilonFrames_=false;
        }
    } else if (epsilonPause_.isValid()) {
        epsilonPause_.restart(); // per-command deadline, not the length of the parameter list
        if (command=="#fdeconfig") {
            if (extensionResult_.value("navigation_resumed").toBool()) finishEpsilonPause(true);
            else if (ack) awaitingEpsilonFrames_=true;
            else finishEpsilonPause(false);
        }
    }
}

void FpgaDeviceController::finishEpsilonPause(bool recovered)
{
    epsilonPause_.invalidate();
    awaitingEpsilonFrames_=false;
    emit epsilonConfigurationPaused(false);
    const auto timeout=std::exchange(deferredEpsilonTimeout_,{});
    if (!recovered) {
        epsilonStreamWatch_.invalidate();
        if (!timeout.isEmpty()) {
            // Already recorded as a raw firmware event on receipt.
            management_[QStringLiteral("1402:42:62")]=timeout;
            emit managementUpdated(management_);
            logManagementEvent(timeout);
        }
        else report(QStringLiteral("EPSILON 配置后未确认导航数据恢复，请检查设备连接。"));
    } else if (!timeout.isEmpty() || epsilonStreamWatch_.isValid()) {
        epsilonStreamWatch_.start();
    }
}

void FpgaDeviceController::checkStartupWarnings()
{
    if(replaying_ || recoveringConnection_ || !connectionClock_.isValid())return;
    const auto deadlines=startupWarningDeadlines_;
    for(auto i=deadlines.cbegin();i!=deadlines.cend();++i) {
        if(i.value()<0 || connectionClock_.elapsed()<i.value())continue;
        const auto source=i.key();
        if (source==0x42 && epsilonPause_.isValid() && !startupWarnings_.contains(source)) continue;
        startupWarningDeadlines_.remove(source);
        const auto event=startupWarnings_.take(source);
        const auto sample=latestReadings_.value(source);
        const auto& validity=sample.reading.validity;
        // A latched error does not prove the current measurement is bad. SDFM300
        // emits no distance frame for invalid returns, so require a recent one.
        const bool fresh=lastReadingMs_.contains(source)
            && QDateTime::currentMSecsSinceEpoch()-lastReadingMs_.value(source)<=(source==0x45?1000:5000);
        const bool healthy=fresh && validity.structure && validity.crc && validity.deviceOnline && validity.measurement
            && (!sample.ai8 || (sample.ai8Live && sample.ai8Live->valid))
            && sample.reading.hc2aDeviceError.value_or(0)==0;
        const auto words=event.value("words").toArray();
        const quint32 errors=words.size()==7?quint32(words[1].toDouble()):0;
        const quint32 base=0x6000+(source-0x40)*0x100;
        const bool hardwareFault=(errors & registers_.value(base+12) & 0x30)!=0;
        const bool newerSample=event.isEmpty() || sample.reading.timestamp>=event.value("tick").toString().toULongLong();
        if(!(healthy && newerSample && !hardwareFault)) {
            if(!event.isEmpty())logManagementEvent(event,true);
            else if (source == 0x46) {
                if (!lastAi8ReplyMs_)
                    reportConnection(source, QStringLiteral("warning"), QStringLiteral("STARTUP_UNHEALTHY"),
                        QStringLiteral("尚未收到 AI-8 有效应答，正在继续轮询。"));
            } else reportConnection(source,QStringLiteral("warning"),QStringLiteral("STARTUP_UNHEALTHY"),
                QStringLiteral("启动等待 %1 秒后仍未获得有效测量或设备仍在报警，请检查设备状态。")
                    .arg(QString::number(startupWarningGraceMs(source,registers_)/1000.0,'g',6)));
        }
        startupWarningLogContexts_.remove(source);
    }
}

void FpgaDeviceController::setConfiguration(const FpgaControlConfig& config)
{
    configuration_ = config;
    if (session_) session_->setRawWaveFrameCapture(config.recordRaw, config.recordDlia);
}
void FpgaDeviceController::snapshotConfiguration()
{
    QJsonObject actual;
    for (auto i=registers_.cbegin(); i!=registers_.cend(); ++i) actual[hex(i.key())]=double(i.value());
    emit snapshot(nowUs(),{{"event","config"},{"configuration",configuration_.toJson()},
        {"hardware_registers",actual},{"ready",ready_},{"usb_connected",session_ && session_->isOpen()},
        {"usb",session_?QJsonObject::fromVariantMap(session_->transport()->diagnostic().fields):QJsonObject{}}});
}

void FpgaDeviceController::tryRefreshBackgroundStatus()
{
    if (!backgroundStatusDue_ || !ready_ || busy_ || tec103PollPending_[0] || tec103PollPending_[1]) return;
    startStatusRefresh(true);
}

void FpgaDeviceController::refresh()
{
    startStatusRefresh(false);
}

void FpgaDeviceController::readPpsSnapshot()
{
    // 1044 latches the period, sequence, tick, UTC and status as one unit.
    read(0x1044);read(0x1048,9);
}

void FpgaDeviceController::revokeUtcAnchor()
{
    utcPairing_={};
    if (!autoAnchor_) return; // Do not clear a pre-existing third-party anchor.
    write(0x1078,2);
    readPpsSnapshot();
    callback([this] {
        if (registers_.value(0x1060)&2) {
            report(QStringLiteral("PPS 的 UTC 锚点撤销未确认，请检查时间源。"),LogLevel::Warning);
        } else autoAnchor_=false;
    });
}

void FpgaDeviceController::resetUtcClock()
{
    utcReference_={};utcPairing_={};utcSample_=rawUtcSample_={};
    clockTick_=satelliteTick_=0;
    tickProgress_.invalidate();
    if (!utcClock_.isEmpty()) {
        utcClock_={};
        emit utcPairingProgress(0,0,utcClock_);
    }
}

void FpgaDeviceController::publishUtcClock(const QString& reason,qint64 residual)
{
    const auto& base=utcReference_;
    QString state=QStringLiteral("waiting");
    utcClock_={{"tick",QString::number(clockTick_)},{"reason",reason}};
    if (base.hz) {
        const qint64 age=base.elapsedUs(clockTick_);
        const qint64 drift=FpgaUtc::driftUs(age);
        if (drift>FpgaUtc::MaxDriftUs) state=QStringLiteral("expired");
        else {
            state=reason.isEmpty() ? QStringLiteral("locked") :
                (utcPairing_.matches ? QStringLiteral("reacquiring") : QStringLiteral("holdover"));
            utcClock_["base_tick"]=QString::number(base.tick);
            utcClock_["base_utc_us"]=QString::number(base.us);
            utcClock_["hz"]=base.hz;
            utcClock_["utc_us"]=QString::number(base.us+age);
            utcClock_["age_ms"]=age/1000;
            utcClock_["drift_us"]=drift;
        }
    }
    utcClock_["state"]=state;
    emit utcPairingProgress(utcPairing_.matches,residual,utcClock_);
}

void FpgaDeviceController::updateUtcAnchor()
{
    const auto reg64=[this](quint32 a) {
        return (quint64(registers_.value(a+4))<<32)|registers_.value(a);
    };
    const quint32 status=registers_.value(0x1060), period=registers_.value(0x1048);
    const quint32 seq=registers_.value(0x104c), rejected=registers_.value(0x1064);
    const quint64 tick=reg64(0x1050), now=reg64(0x1010);
    const bool anchored=status&2;
    if (autoAnchor_ && !anchored) {autoAnchor_=false;utcPairing_={};}
    if (!anchored && utcPairing_.matches==3) utcPairing_={}; // a previously observed external anchor vanished
    const auto lose=[this](const QString& why,qint64 residual=0) {
        revokeUtcAnchor(); // only our own hardware anchor, never the last verified software reference
        publishUtcClock(why,residual);
    };
    if (now<clockTick_ || (now==clockTick_ && tickProgress_.isValid() && tickProgress_.hasExpired(3000))) {
        resetUtcClock();autoAnchor_=false;
        clockTick_=now;
        publishUtcClock("counter");return;
    }
    if (now!=clockTick_) tickProgress_.start();
    clockTick_=now;
    if (!(registers_.value(0x1004)&1) || !(registers_.value(0x6204)&1) ||
        registers_.value(FpgaRemote::NavigationSelector)!=0 || registers_.value(0x1068)!=FpgaUtc::NominalHz) {
        utcReference_={};lose("disabled");return;
    }
    if ((status&5)!=5 || !connectionStartTick_ || tick<*connectionStartTick_ ||
        !tick || now<tick || now-tick>150000000) {lose("pulse");return;}
    if (!utcReference_.acceptsRate(period)) {lose("frequency");return;}
    const auto distance=[tick](quint64 frame) {return frame>tick ? frame-tick : tick-frame;};
    // Prefer INS UTC; raw GNSS fixes can have additional receiver latency.
    const auto fresh=[&](const UtcSample& s) {
        return s.tick && s.received.isValid() && !s.received.hasExpired(1500) && distance(s.tick)<=period;
    };
    const auto& sample=fresh(utcSample_) ? utcSample_ : rawUtcSample_;
    if (!(status&8) || epsilonPause_.isValid() || !fresh(sample)) {lose("serial");return;}
    // No 3D requirement. When satellite telemetry isn't streamed, require at
    // least a 2D fix; time_valid/UTC initialized alone survive antenna loss.
    const bool satellitesFresh=satelliteTick_ && distance(satelliteTick_)<=2*FpgaUtc::NominalHz;
    if (satellitesFresh ? !satelliteCount_ : (sample.fix<2 || sample.fix>9)) {lose("gnss");return;}

    // Extrapolate from the packet's FPGA first-byte timestamp, NOT PC arrival time.
    const qint64 offset=qint64((distance(sample.tick)*1000000 + period/2)/period);
    const qint64 estimate=qint64(sample.us)+(sample.tick>tick ? -offset : offset);
    const qint64 seconds=(estimate+500000)/1000000;
    const qint64 residual=estimate-seconds*1000000;
    const auto& prev=utcPairing_;
    const quint32 delta=seq-prev.sequence;
    const bool sameEdge=prev.matches && !delta && tick==prev.tick;
    const bool advanced=prev.matches && delta && delta<=6 && tick>prev.tick;
    const double measured=advanced ? double(tick-prev.tick)/delta : period;
    if (!utcReference_.acceptsRate(measured)) {lose("frequency");return;}
    const bool consistent=prev.matches && rejected==prev.rejected &&
        seconds==qint64(prev.seconds)+delta && std::abs(residual-prev.residualUs)<=20000 &&
        (sameEdge || (advanced && sample.tick>prev.sampleTick));
    const qint64 epoch=seconds*1000000;
    if (seconds<946684800 || seconds>0xffffffffLL || std::abs(residual)>100000 ||
        (anchored && (reg64(0x1058)!=quint64(epoch) || (autoAnchor_ && !consistent)))) {
        lose("phase",residual);return;
    }
    if (utcReference_.hz) {
        if (tick<utcReference_.tick) {lose("jump",residual);return;}
        const auto age=utcReference_.elapsedUs(tick);
        // A restarted PPS must agree with the independent prediction before
        // it can discipline the clock again. Never step to a different second.
        if (std::abs(epoch-qint64(utcReference_.us)-age)>qMin(FpgaUtc::MaxDriftUs,2000+FpgaUtc::driftUs(age))) {
            lose("jump",residual);return;
        }
    }
    const int matches=consistent ? qMin(3,prev.matches+int(!sameEdge)) : 1;
    // Average the initial intervals, then smooth only trusted frequency observations.
    const double hz=!consistent ? period : sameEdge ? prev.hz :
        prev.hz+(measured-prev.hz)/(prev.matches<3 ? matches : 16);
    utcPairing_={tick,sample.tick,seq,quint32(seconds),rejected,residual,matches,hz};
    if (matches<3) {publishUtcClock("pairing",residual);return;}
    const auto lock=[this,tick,epoch,hz,residual] {
        utcReference_={tick,quint64(epoch),hz};
        publishUtcClock({},residual);
    };
    // Existing anchors are read-only, and also need three independent matches.
    if (anchored) {lock();return;}
    write(0x1070,quint32(seconds));write(0x1074,seq);write(0x1078,1);
    readPpsSnapshot();
    callback([this,reg64,seq,seconds,lock,lose] {
        const quint32 elapsed=registers_.value(0x104c)-seq;
        if (!autoAnchor_ || (registers_.value(0x1060)&15)!=15 || elapsed>1 ||
            reg64(0x1058)!=quint64(seconds+elapsed)*1000000) {
            if (!(registers_.value(0x1060)&2)) autoAnchor_=false;
            lose("verify");return;
        }
        lock();
    });
}

void FpgaDeviceController::startStatusRefresh(bool background)
{
    if (!begin(QStringLiteral("读取实际状态"), background)) return;
    if (background) backgroundStatusDue_ = false;
    statusRefresh_ = true;
    readAll(); steps_.push_back({Kind::CheckVersions});
    // Explicit reads, handshakes and replay remain read-only.
    if (background && !replaying_) callback([this] {
        // Refresh the free counter after latching PPS (1010 latches the high word).
        // The earlier TIME read is also needed by the stream diagnostics.
        if (registers_.value(0x1004)&1) read(0x1010,2);
        callback([this] { updateUtcAnchor(); });
    });
    advance();
}

void FpgaDeviceController::finishWaveDrain()
{
    for (const auto source : std::as_const(drainingSources_))
        session_->flushWaveforms(source);
    for (const auto source : std::as_const(drainingSources_)) {
        const bool hadCycles = lastWaveCycle_.remove(source) != 0;
        if (source != 0x20 && source != 0x21) continue;
        const int channel = source & 1;
        auto& stop = adcStop_[channel];
        // Start drains again while ADC is already off. Keep the real stop
        // boundary: WMS may have begun the first new scan before this read.
        const bool adcEnabled = registers_.value(0x4004 + channel * 0x100) & 1;
        const auto tail = reportedTails_.constFind(0x30 + channel);
        if (drainReplyTick_ && (!stop.tick || hadCycles || adcEnabled || tail != reportedTails_.cend()))
            stop.tick = drainReplyTick_;
        if (tail != reportedTails_.cend()) stop.tailCycle = *tail;
    }
    drainReplyTick_ = 0;
    drainingSources_.clear();
    reportedTails_.clear();
    flushPresentation();
}

void FpgaDeviceController::stopAndDrain()
{
    callback([this] { drainingSources_ = {0x20, 0x21, 0x30, 0x31}; });
    // PPS must finish its DAC idle transaction and DLIA tail before stopping ADC.
    for(quint32 base:{0x2000u,0x2100u})if(registers_.value(base+0x84)==FpgaDliaSos::PpsApi && registers_.value(base+0x4c)==1) {
        write(base+4,0);verify(base+4,0);waitFor(base+0x54,2,0);
    }
    for (quint32 b : {0x4000u,0x4100u}) write(b+4,0);
    for (quint32 b : {0x4000u,0x4100u}) { waitFor(b+8,0xd,0); waitFor(b+0x20,0xffffffff,0); }
    for (quint32 b : {0x5000u,0x5100u}) write(b+4,0);
    for (quint32 b : {0x5000u,0x5100u}) { waitFor(b+8,5,0); waitFor(b+0x3c,0xffffffff,0); }
    // Finish the old stream before reset/restart, never flush a new live cycle.
    callback([this] { finishWaveDrain(); });
}

void FpgaDeviceController::resetAcquisition()
{
    write(0x4004,2); waitFor(0x4008,0x92,0x12);
    write(0x4104,2);
    for (quint32 b:{0x5000u,0x5100u}) write(b+4,2);
    // Soft reset preserves shadow settings. Commit those actual settings,
    // rather than replacing the user's parameters with host defaults.
    commit(0x20,0x4000);
    commit(0x21,0x4100);
    for (quint32 b:{0x4000u,0x4100u}) waitFor(b+8,0x96,0x12);
    for (quint32 b:{0x5000u,0x5100u}) {
        commit(quint16(0x30+(b-0x5000)/0x100),b);
        verify(b+0xc,0);
    }
}

void FpgaDeviceController::recoverConnection(std::optional<int> tec103StartupPorts)
{
    // Use device state, never host defaults. This recovery runs once after the
    // version check, not on the periodic readback path.
    const auto saved=registers_;
    operation_=QStringLiteral("连接后恢复采集与传感器");
    emit connectionChanged(false,true,operation_);
    snapshotConfiguration();
    for(quint16 source:{0x40,0x41,0x42,0x43,0x44,0x45,0x46})
        if(saved.value(0x6004+(source-0x40)*0x100)&1)trackConnection(source);
    for(quint32 control:{0x4004u,0x4104u,0x5004u,0x5104u})
        if(saved.value(control)&1) {trackConnection(0);break;}
    if(!enableUpload())return;
    for (int i=0;tec103StartupPorts && i<2;++i) {
        const quint32 base=0x6800+i*0x100;
        if (saved.value(base)==(0x00480100u+(i<<16)) && (saved.value(base+4)&1)) {
            write(base+4,0);verify(base+4,0);waitFor(base+8,9,0);
        }
    }
    stopAndDrain();resetAcquisition();
    for(quint32 b:{0x6000u,0x6100u,0x6200u,0x6300u,0x6400u,0x6500u,0x6600u}) {
        if(saved.value(b+4)&1) {
            Step stop;stop.kind=Kind::Sensor;stop.address=1;stop.source=quint16(0x40+(b-0x6000)/0x100);stop.expected=0;
            steps_.push_back(stop);verify(b+4,0);
            // PTB reports BUSY even in ST_DISABLED. SDFM300 only gates reception.
            const quint32 stoppedMask=b==0x6500?13:(b==0x6300||b==0x6400)?9:1;
            waitFor(b+8,stoppedMask,0);
        }
        if(saved.value(b+0xc)) {
            report(QStringLiteral("连接恢复：模块 %1 清除已记录的历史错误 %2。").arg(hex(b),hex(saved.value(b+0xc))),LogLevel::Info);
            write(b+0xc,saved.value(b+0xc));read(b+0xc);
        }
        if(saved.value(b+4)&1) {
            Step start;start.kind=Kind::Sensor;start.address=1;start.source=quint16(0x40+(b-0x6000)/0x100);start.expected=1;
            steps_.push_back(start);verify(b+4,1);
            if(b==0x6500) {waitFor(b+8,13,1);appendLidarCommand(true);}
            Step confirmed;confirmed.kind=Kind::ConfirmConnection;confirmed.source=start.source;steps_.push_back(confirmed);
        }
    }
    for(quint32 b:{0x4000u,0x4100u}) {write(b+0x3c,saved.value(b+0x3c));verify(b+0x3c,saved.value(b+0x3c));}
    for(quint32 b:{0x5000u,0x5100u,0x4000u,0x4100u}) {
        write(b+4,saved.value(b+4));verify(b+4,saved.value(b+4));
    }
    readAll();steps_.push_back({Kind::CheckVersions});
    if(pendingConnections_.contains(0)) {Step confirmed;confirmed.kind=Kind::ConfirmConnection;confirmed.source=0;steps_.push_back(confirmed);}
    if (tec103StartupPorts.value_or(0)>0)
        queueTec103Configuration(true,tec103StartupPorts==3?0x4a:tec103StartupPorts==2?0x49:0x48);
}

void FpgaDeviceController::applyConfiguration(const FpgaControlConfig& config, const QString& section)
{
    if (busy_ && !backgroundRefresh_) { report(QStringLiteral("配置操作被拒绝：已有事务正在执行。")); return; }
    if (!ready_) { report(QStringLiteral("请先连接并通过模块版本核验。")); return; }
    const bool wms=section=="all" || section=="wms";
    const bool dlia=section=="all" || section=="dlia";
    // Older clients use "acquisition" to submit ADC and AI8 together.
    const bool combined=section=="all" || section=="acquisition";
    const bool acquisition=combined || section=="adc";
    const bool ai8=combined || section=="ai8";
    if (!wms && !dlia && !acquisition && !ai8) { fail(QStringLiteral("未知参数分区。")); return; }
    if (wms && !validateWms(config)) return;
    const bool fastFirmware=dualFast(registers_);
    if(acquisition && (config.adcRateHz<1000 || config.adcRateHz>(fastFirmware?FpgaRates::AdcMaxRequest:1000000u))) {
        fail(QStringLiteral("当前双 AD4630 固件不支持该采样率；超过 1 MHz 需要双 DAC 1.5 或 1.6 高速固件。"));return;
    }
    const quint32 adcRate=acquisition?FpgaRates::adcActual(config.adcRateHz,independentAdc(registers_)):registers_.value(0x4014);
    const bool rateChanged=acquisition && adcRate!=registers_.value(0x4014);
    if(acquisition && adcRate>1000000 && (config.adcExpectedPoints[0] || config.adcExpectedPoints[1])) {
        fail(QStringLiteral("高速 ADC 周期点数可能交替变化，请将双路周期点数设为 0 后再提交。"));return;
    }
    if(rateChanged && fastFirmware && ((registers_.value(0x2004)|registers_.value(0x2104))&1)) {
        fail(QStringLiteral("请先停止双路扫描，再修改 ADC 采样率。"));return;
    }
    // ADC-only changes must re-commit both live DLIA shadows, not unrelated UI drafts.
    const bool rebind=rateChanged && fastFirmware;
    if(acquisition || dlia || wms)for(int ch=0;ch<2;++ch) {
        const quint32 base=0x5000+ch*0x100;
        const auto output=dlia?config.dlia[ch].outputRateHz:registers_.value(base+0x1c);
        if(!output && (dlia || rebind || (extensions()&FpgaExtensions::DliaNative))) {
            if(!(extensions()&FpgaExtensions::DliaNative)) {
                fail(QStringLiteral("当前固件不支持 ADC 1:1 原生解调，请升级双 AD4630 固件或使用正的抽取输出率。"));return;
            }
            const auto fragment=dlia?config.dlia[ch].fragmentPoints:registers_.value(base+0x40);
            const auto scan=wms?config.wms[ch].scanMilliHz:registers_.value(0x2010+ch*0x100);
            if(fragment<FpgaRates::NativeMinFragment || fragment>256) {
                fail(QStringLiteral("DLIA%1 原生输出需要每片 128–256 点。").arg(ch));return;
            }
            if(!adcRate || quint64(adcRate)*1000>quint64(scan)*FpgaRates::NativeCycleCapacity) {
                fail(QStringLiteral("DLIA%1 原生输出每周期最多 20480 点，请核对 ADC 实际采样率和扫描频率。").arg(ch));return;
            }
        }
        if(!acquisition && !dlia)continue;
        if(output && ((dlia || rebind) ? output : registers_.value(base+0x4c))>adcRate/8) {
            fail(QStringLiteral("DLIA 抽取输出率不能超过 ADC 实际采样率的 1/8。"));return;
        }
        if(registers_.value(base+0x24)&0x80000000u) {
            if(adcRate!=registers_.value(base+0xe8)) {
                fail(QStringLiteral("自定义 SOS 与 ADC 实际采样率绑定；请先显式切回内置滤波，再修改采样率并重新设计 SOS。"));return;
            }
            continue;
        }
        if(!dlia && !rebind)continue;
        const auto cutoff=dlia?config.dlia[ch].cutoffHz:registers_.value(base+0x58,1000);
        if(!FpgaExtensions::cutoff(cutoff) || (cutoff!=1000 && !(extensions()&FpgaExtensions::DliaCutoff))
            || !FpgaRates::builtinSupported(adcRate,cutoff)) {
            fail(QStringLiteral("ADC 实际率 %1 Hz 不支持当前内置低通档位；中间高速率需要匹配的自定义 SOS。").arg(adcRate));return;
        }
    }
    if (ai8 && (config.ai8.slaveAddress<1 || config.ai8.slaveAddress>80 || config.ai8.channel<1 || config.ai8.channel>8
        || config.ai8.pollIntervalMs<1 || config.ai8.pollIntervalMs>3600000
        || config.ai8.timeoutMs<1 || config.ai8.timeoutMs>65535 || config.ai8.retryLimit>3)) {
        fail(QStringLiteral("AI8 地址、通道、轮询、超时或重试参数超出协议范围。")); return;
    }
    for (int ch=0; ch<2; ++ch) {
        const auto& d=config.dlia[ch]; const auto& f=config.frontend[ch];
        if ((dlia && (!d.referenceMilliHz || d.mode>7 || !(d.mode&2) || d.fragmentPoints<1 || d.fragmentPoints>256))
            || (acquisition && (!std::isfinite(f.voltsPerCode) || f.voltsPerCode<=0 || (f.polarity!=1 && f.polarity!=-1)))) {
            fail(QStringLiteral("%1 的波形、DAC、解调或前端标定参数不合法。").arg(VaporView::WaterCalibrationUnits::opticalChannel(ch))); return;
        }
    }
    if(acquisition && (config.adcCnvTicks<2 || config.adcCnvTicks>20 || config.adcBusyTimeoutTicks<40 || config.adcBusyTimeoutTicks>1000000)) {
        fail(QStringLiteral("ADC CNV 脉宽或 BUSY 超时超出范围。"));return;
    }
    const bool ai8Changed=ai8 && (registers_.value(0x6614)!=config.ai8.slaveAddress ||
        registers_.value(0x661c)!=config.ai8.channel || registers_.value(0x662c)!=config.ai8.pollIntervalMs
        || registers_.value(0x6660)!=config.ai8.timeoutMs || registers_.value(0x6664)!=config.ai8.retryLimit
        || ((extensions()&FpgaExtensions::Ai8Scan) && registers_.value(0x6668)!=1));
    if (ai8Changed && (registers_.value(0x6604)&1)) {
        fail(QStringLiteral("AI8 地址、通道或轮询配置只能在禁用时修改；请先禁用 AI8。")); return;
    }
    if (!begin(QStringLiteral("提交并核对配置"))) return;
    if (section!="ai8") stopAndDrain();
    if (wms) queueWmsConfiguration(config);
    if (ai8Changed) {
        write(0x6610,19200); write(0x6618,0);
        write(0x6614,config.ai8.slaveAddress); verify(0x6614,config.ai8.slaveAddress);
        write(0x661c,config.ai8.channel); verify(0x661c,config.ai8.channel);
        write(0x662c,config.ai8.pollIntervalMs); verify(0x662c,config.ai8.pollIntervalMs);
        write(0x6660,config.ai8.timeoutMs); verify(0x6660,config.ai8.timeoutMs);
        write(0x6664,config.ai8.retryLimit); verify(0x6664,config.ai8.retryLimit);
        if(extensions()&FpgaExtensions::Ai8Scan) {write(0x6668,1);verify(0x6668,1);}
    }
    if (acquisition) {
        write(0x4010,config.adcRateHz); verify(0x4010,config.adcRateHz);
        for(int ch=0;ch<2;++ch) {const quint32 a=0x401c+ch*0x100;write(a,config.adcExpectedPoints[ch]);verify(a,config.adcExpectedPoints[ch]);}
        write(0x4030,config.adcCnvTicks);verify(0x4030,config.adcCnvTicks);
        write(0x4034,config.adcBusyTimeoutTicks);verify(0x4034,config.adcBusyTimeoutTicks);
        commit(0x20,0x4000);
        // ADC1 shares the clock, but has its own EXPECTED_PER_CYCLE shadow.
        commit(0x21,0x4100);
        verify(0x4014,adcRate); verify(0x4114,adcRate);
    }
    if (dlia || rebind) for (int ch=0; ch<2; ++ch) {
        const auto &d=config.dlia[ch]; const quint32 b=0x5000+quint32(ch)*0x100;
        const bool builtin=!(registers_.value(b+0x24)&0x80000000u);
        if(dlia) {
            const quint32 vals[]={d.referenceMilliHz,d.phase1,d.phase2,d.outputRateHz,d.mode};
            for (quint32 i=0;i<5;++i) { write(b+0x10+i*4,vals[i]); verify(b+0x10+i*4,vals[i]); }
            write(b+0x40,d.fragmentPoints);verify(b+0x40,d.fragmentPoints);
            if(builtin && (extensions()&FpgaExtensions::DliaCutoff)) {write(b+0x58,d.cutoffHz);verify(b+0x58,d.cutoffHz);}
        }
        commit(quint16(0x30+ch),b);
        const auto output=dlia?d.outputRateHz:registers_.value(b+0x1c);
        const auto factor=output?FpgaRates::ceilDiv(adcRate,output):1u;
        verify(b+0x50,factor);verify(b+0x4c,adcRate/factor);
        if(fastFirmware) {
            verify(b+0xfc,adcRate);
            verify(b+0xe8,builtin && adcRate<=1000000?1000000:adcRate);
            if(builtin)verify(b+0x24,FpgaRates::builtinProfile(adcRate));
        }
        if(dlia && builtin && (extensions()&FpgaExtensions::DliaCutoff))verify(b+0x5c,d.cutoffHz);
    }
    callback([this, config, section, acquisition, dlia, ai8] {
        if (section == "all") {
            const auto normalizedDacs = configuration_.dac;
            setConfiguration(config);
            configuration_.dac = normalizedDacs;
        } else {
            if (acquisition) {
                configuration_.adcRateHz = config.adcRateHz;
                configuration_.adcCnvTicks = config.adcCnvTicks;
                configuration_.adcBusyTimeoutTicks = config.adcBusyTimeoutTicks;
                configuration_.adcExpectedPoints = config.adcExpectedPoints;
                configuration_.frontend = config.frontend;
            }
            if (dlia) configuration_.dlia = config.dlia;
            if (ai8) configuration_.ai8 = config.ai8;
        }
    });
    const quint32 groups=(acquisition ? FpgaParameterStorage::Adc : 0u) | (wms ? FpgaParameterStorage::Wms : 0u)
        | (dlia ? FpgaParameterStorage::Dlia0|FpgaParameterStorage::Dlia1 : 0u) | (ai8 ? FpgaParameterStorage::sensor(0x46) : 0u);
    persistParameters(FpgaParameterStorage::saveLast(groups));
    readAll(); advance();
}

bool FpgaDeviceController::validateWms(const FpgaControlConfig& config)
{
    for (int ch = 0; ch < 2; ++ch) {
        const auto& w = config.wms[ch];
        const auto& dac = config.dac[ch];
        const auto id=registers_.value(0x3000+ch*0x100);
        const auto minor=dualSerial(registers_)?6u:id==FpgaRates::dacId(ch,5)?5u:id==FpgaRates::dacId(ch,4)?4u:3u;
        const auto maximum=FpgaRates::capacity(dac.spiClockHz,minor);
        if(!maximum || w.updateRateHz>maximum) {
            fail(QStringLiteral("DAC%1 不支持该 SPI 或更新率（当前请求组合上限 %2 Hz）。1 MHz 更新需双路 DAC 1.6，SPI 请求 24600000 Hz。").arg(ch).arg(maximum),true,true);return false;
        }
        if((dac.spiClockHz>FpgaRates::SpiDefault || registers_.value(0x3024+ch*0x100)>FpgaRates::SpiDefault)
            && ((registers_.value(0x2004)|registers_.value(0x2104)|registers_.value(0x3004)|registers_.value(0x3104))&1)) {
            fail(QStringLiteral("高速 SPI 切换会重新初始化 DAC，请先停止双路扫描并关闭双路 DAC。"),true,true);return false;
        }
        if (!w.scanMilliHz || !w.sineMilliHz || !w.updateRateHz || w.phaseMode > 2
            || (dac.deviceCtrl > 0x3ff || dac.clearCode > 0xfffff
                || dac.minCode > dac.maxCode || dac.maxCode > 0xfffff)) {
            fail(QStringLiteral("%1 的波形或 DAC 参数不合法。").arg(VaporView::WaterCalibrationUnits::opticalChannel(ch)), true, true);
            return false;
        }
    }
    return true;
}

void FpgaDeviceController::queueWmsConfiguration(FpgaControlConfig config)
{
    wmsApplied_ = false;
    for (int ch=0; ch<2; ++ch) {
        const auto &dac=config.dac[ch]; const quint32 db=0x3000+quint32(ch)*0x100;
        const QMap<quint32,quint32> dacWords{{0x10,dac.deviceCtrl},{0x14,dac.clearCode},
            {0x18,dac.minCode},{0x1c,dac.maxCode},{0x24,dac.spiClockHz},{0x34,dac.gain},{0x38,quint32(dac.offset)}};
        for (auto i=dacWords.cbegin();i!=dacWords.cend();++i) { write(db+i.key(),i.value()); verify(db+i.key(),i.value()); }
        const bool highSpeed=dac.spiClockHz>FpgaRates::SpiDefault || registers_.value(db+0x24)>FpgaRates::SpiDefault;
        const auto &w=config.wms[ch]; const quint32 b=0x2000+quint32(ch)*0x100;
        const auto minor=dualSerial(registers_)?6u:5u;
        if(highSpeed) {
            // DAC IDs are not COMMIT_CONFIG sources. Use disabled register commits
            // to verify capacity before the coordinated WMS/DAC transaction.
            waitFor(b+8,0x0d,0);waitFor(db+8,0x8f,kDacReady);
            write(db+4,4);waitFor(db+8,0x8f,kDacReady);
            verify(db+0x40,FpgaRates::capacity(dac.spiClockHz,minor));
        }
        const quint32 vals[]={w.scanMilliHz,quint32(w.scanAmplitude),quint32(w.bias),w.sineMilliHz,
            quint32(w.sineAmplitude),w.phase,w.updateRateHz};
        for (quint32 i=0;i<7;++i) { write(b+0x10+i*4,vals[i]); verify(b+0x10+i*4,vals[i]); }
        write(b+0x40,w.phaseMode); verify(b+0x40,w.phaseMode);
        commit(quint16(0x10+ch),b); // Commit both modules through the WMS source.
        waitFor(db+8,kDacReadyMask,kDacReady);
        const auto ticks=FpgaRates::ceilDiv(FpgaRates::Clock,w.updateRateHz);
        const auto actual=FpgaRates::Clock/ticks;
        verify(b+0x2c,actual);
        if(registers_.value(db)==FpgaRates::dacId(ch,minor)) {
            verify(b+0x48,ticks);verify(db+0x3c,FpgaRates::spiActual(dac.spiClockHz,actual,minor));
        }
    }
    callback([this, config] {
        configuration_.wms = config.wms;
        configuration_.dac = config.dac;
        wmsApplied_ = true;
    });
}

void FpgaDeviceController::setAcquisition(bool enable, bool enableDacs, std::optional<FpgaControlConfig> config)
{
    if (!ready_ || !begin(enable?QStringLiteral("启动采集"):QStringLiteral("停止并排空采集"))) return;
    if (enable) {
        const auto desired = config.value_or(configuration_);
        if (!enableUpload()) return;
        queueAcquisitionStart(enableDacs, desired);
    } else {
        if (pendingConnections_.contains(0))
            reportConnection(0, QStringLiteral("cancelled"), QStringLiteral("ACQUISITION_STOPPED"),
                QStringLiteral("收到停止采集请求，未完成的连接已取消。"));
        pendingConnections_.remove(0);
        pendingConnectionLogContexts_.remove(0);
        stopAndDrain();
        write(0x403c,0); write(0x413c,0); write(0x0050,0);
        readAll();
    }
    advance();
}

void FpgaDeviceController::queueAcquisitionStart(bool enableDacs, const FpgaControlConfig& config)
{
    const bool deviceWmsReady = registers_.value(FpgaParameterStorage::ApiAddress)==FpgaParameterStorage::Api
        && registers_.value(0x202c)!=0 && registers_.value(0x212c)!=0;
    const bool apply=enableDacs && !wmsApplied_ && !deviceWmsReady;
    if(apply && !validateWms(config))return;
    trackConnection(0);
    // DLIA stop latches cycle_partial; enable alone cannot clear it. Reset
    // only after both ADC producers and DLIA consumers have drained. ADC0
    // reset also reinitializes the shared PHY, so both lanes must be idle.
    stopAndDrain();
    if (apply) {
        queueWmsConfiguration(config);
        persistParameters(FpgaParameterStorage::saveLast(FpgaParameterStorage::Wms));
        callback([this] { extensionResult_["wms_applied"] = true; });
    }
    if (enableDacs)
        for (const quint32 base : {0x3000u, 0x3100u}) waitFor(base+8, kDacReadyMask, kDacReady);
    resetAcquisition();
    // WMS supplies cycle labels even with independent DLIA references.
    write(0x0004,registers_.value(4)|1u);
    if (enableDacs) {
        for (const quint32 base : {0x3000u, 0x3100u}) {
            read(base + 4);
            callback([this, base] {
                if (registers_.value(base + 4) & 1) return;
                Step enable;
                enable.kind = Kind::Write;
                enable.address = base + 4;
                enable.values = {1};
                steps_.push_front(enable);
            });
            waitFor(base + 8, kDacReadyMask | 1u, kDacReady | 1u);
        }
    }
    for (quint32 b:{0x2000u,0x2100u}) { write(b+4,1); verify(b+4,1); }
    for (quint32 b:{0x5000u,0x5100u}) { write(b+4,1); waitFor(b+8,7,3); }
    for (quint32 b:{0x4000u,0x4100u}) { write(b+4,1); waitFor(b+8,5,1); }
    readAll();
    Step confirmed; confirmed.kind=Kind::ConfirmConnection; confirmed.source=0; steps_.push_back(confirmed);
}

void FpgaDeviceController::setWaveform(int channel, bool enable)
{
    if (channel<0 || channel>1 || !ready_ || !begin(QStringLiteral("独立控制 WMS"))) return;
    const quint32 b=0x2000+quint32(channel)*0x100;
    if (enable) write(4,registers_.value(4)|1u);
    write(b+4,enable?1:0); verify(b+4,enable?1:0); read(b+8,2); advance();
}

void FpgaDeviceController::setDac(int channel, bool enable)
{
    if (channel<0 || channel>1 || !ready_ || !begin(QStringLiteral("独立控制 DAC"))) return;
    const quint32 b=0x3000+quint32(channel)*0x100;
    if (enable) write(4,registers_.value(4)|1u);
    write(b+4,enable?1:0); verify(b+4,enable?1:0); read(b+8,2); advance();
}

void FpgaDeviceController::setSensorEnabled(quint16 source, bool enable)
{
    if(source>=0x48 && source<=0x4a) {configureTec103(enable,source);return;}
    if (!ready_ || !FpgaExtensions::sensor(source) || !begin(QStringLiteral("设置传感器状态"))) return;
    if(enable)trackConnection(source);
    if (source==0x43 && enable && (registers_.value(0x6304)&1)) {
        fail(QStringLiteral("修改 BMP 地址前请先禁用 BMP390。"));return;
    }
    if (!appendSensorEnable(source,enable)) return;
    if (!enable) readAll();
    advance();
}

void FpgaDeviceController::stopTec103()
{
    ++tec103Generation_;tec103PollDeferred_=false;tec103Timer_.stop();tec103Enabled_=false;tec103PollPending_.fill(false);
    tec103PortEnabled_.fill(false);tec103PortConnected_.fill(false);tec103PortIdentifying_.fill(false);
    tec103Identified_.fill(false);tec103Online_.fill(false);tec103Valid_.fill(false);tec103IdentifyFailures_.fill(0);
    uartFaults_ = {};
    tec103Data_=TemperatureControllerData{};tec103PortData_={};
    tec103Data_.device_address=tec103Data_.rs485_baud_index=-1;
    tec103Data_.controller_mode=tec103Data_.overtemp_output_mode=-1;
    const bool wasConnected=tec103Connected_ || !tec103Detail_.isEmpty();tec103Connected_=false;tec103Detail_.clear();
    publishTec103Ports();
    if(wasConnected)emit temperatureConnectionChanged(false,QStringLiteral("TEC103 GPIO 通信已断开。"));
    emit temperatureDataUpdated(tec103Data_);
}

void FpgaDeviceController::publishTec103Ports()
{
    QJsonObject ports;
    for (int i = 0; i < 2; ++i) {
        ports[QString::number(i+1)] = QJsonObject{{"connected",tec103PortConnected_[i]},
            {"identifying",tec103PortIdentifying_[i]}, {"valid",tec103Valid_[i]}, {"error",int(tec103PortData_[i].error_code)}};
    }
    emit temperaturePortsChanged(ports);
}

void FpgaDeviceController::configureTec103(bool enable, quint16 source)
{
    const QString device = source == 0x48 ? QStringLiteral("原位 TEC103") : source == 0x49 ? QStringLiteral("遥测 TEC103") : QStringLiteral("双 TEC103");
    if(!ready_ || !begin((enable ? QStringLiteral("连接") : QStringLiteral("断开")) + device)) return;
    queueTec103Configuration(enable,source);
    advance();
}

void FpgaDeviceController::queueTec103Configuration(bool enable, quint16 source)
{
    const QVector<quint32> ports = source == 0x4a ? QVector<quint32>{0x6800,0x6900}
        : QVector<quint32>{source == 0x48 ? 0x6800u : 0x6900u};
    if(enable)trackConnection(source);
    for(quint32 base:ports) {read(base,6);read(base+0x20,2);}
    callback([this,enable,ports,source] {
        for (auto base : ports) if(registers_.value(base)!=(base==0x6800 ? 0x00480100u : 0x00490100u)) {
            fail(QStringLiteral("TEC103 所需的 LC0/LC1 GPIO UART 桥版本不匹配。"));return;
        }
        if(enable)for(quint32 base:ports) {
            if((registers_.value(base+8)&8) || registers_.value(base+0x20)) {
                fail(QStringLiteral("GPIO UART 仍在收发，连接已停止，请等待当前事务完成。"));return;
            }
        }
        for(quint32 base:ports) {
            if (enable) tec103BridgeOwned_[(base-0x6800)/0x100]=true;
            if (enable && registers_.value(base+0x24)) {
                report(QStringLiteral("LC%1 重新连接：空闲接收队列残留 %2 字节，将在停用 UART 时清除并重新识别设备。")
                    .arg(base==0x6800 ? 0 : 1).arg(registers_.value(base+0x24)), LogLevel::Warning);
            }
            write(base+4,0);verify(base+4,0);waitFor(base+8,9,0);
            if(enable) {
                verify(base+0x24,0);
                write(base+0x10,38400);verify(base+0x10,38400);
                write(base+0x14,0x108);verify(base+0x14,0x108);
            }
        }
        if(enable) {write(4,registers_.value(4)|1u);verify(4,registers_.value(4)|1u);}
        for(quint32 base:ports) {
            if(enable) {write(base+4,1);verify(base+4,1);waitFor(base+8,1,1);}
            read(base,6);read(base+0x20,8);
        }
        callback([this,enable,ports,source] {
            for (auto base : ports) {
                const int i = base == 0x6800 ? 0 : 1;
                tec103BridgeOwned_[i]=enable;
                emit tec103PortRequested(i,enable);
                ++tec103Revision_[i];
                uartFaults_[i] = {};
                tec103PortEnabled_[i] = tec103PortIdentifying_[i] = enable;
                tec103PortConnected_[i] = tec103Identified_[i] = tec103Online_[i] = tec103Valid_[i] = false;
                tec103IdentifyFailures_[i] = 0;
                tec103PortData_[i] = {};
                tec103Data_.endpoints[i] = {};
                tec103Data_.channels[i] = TemperatureControllerChannelData{};
                tec103Data_.channels[i].measured_temperature_c = std::numeric_limits<double>::quiet_NaN();
            }
            tec103Enabled_ = tec103PortEnabled_[0] || tec103PortEnabled_[1];
            tec103Connected_ = tec103PortConnected_[0] || tec103PortConnected_[1];
            tec103Data_.valid = tec103Valid_[0] || tec103Valid_[1];
            tec103Data_.error_code = tec103PortData_[0].error_code | tec103PortData_[1].error_code;
            tec103Detail_ = enable ? QStringLiteral("正在识别 TEC103") : QStringLiteral("指定 TEC103 已断开");
            publishTec103Ports();
            emit temperatureConnectionChanged(tec103Connected_,tec103Detail_,!tec103Connected_ && enable);
            emit temperatureDataUpdated(tec103Data_);
            if (tec103Enabled_) {
                tec103Timer_.start();QTimer::singleShot(0,this,&FpgaDeviceController::pollTec103);
            } else tec103Timer_.stop();
            if (enable) reportConnection(source,QStringLiteral("waiting"),QStringLiteral("GPIO_UART_ENABLED"),tec103Detail_);
            else {pendingConnections_.remove(source);operationConnections_.remove(source);pendingConnectionLogContexts_.remove(source);}
        });
    });
}

void FpgaDeviceController::appendLidarCommand(bool start)
{
    if (registers_.value(0x65fc)!=0x53444601) return;
    const bool guarded=registers_.contains(kRangeGuard);
    const quint32 counter=guarded?(start?kStarts:kStops):0x6568;
    if (guarded && start) {
        waitFor(kRangeGuard,kStoppedMask,kIdle);steps_.back().count=5;
    }
    waitFor(0x6564,1,0);
    read(counter);
    const auto baseline=std::make_shared<quint32>();
    callback([this,baseline,counter,start] {
        *baseline=registers_.value(counter);
        if(start) {latestReadings_.remove(0x45);lastReadingMs_.remove(0x45);dirtyReadings_.remove(0x45);}
    });
    write(0x6560,start?2:0);
    if (guarded) {
        // Gate immediately after STOP; even a failed quiet check must leave reception off.
        if (!start) {write(0x6504,0);verify(0x6504,0);}
        // A first valid frame proves activity, even without a usable distance.
        waitFor(kRangeGuard,start?kRunning:(kStoppedMask|1),start?kRunning:kIdle);steps_.back().count=5;
    } else {
        waitFor(0x6564,7,start?6:2);
        read(counter);
    }
    callback([this,baseline,counter,guarded,start] {
        const quint32 delta=registers_.value(counter)-*baseline;
        if ((guarded && !start) ? (delta==0 || delta>kMaxStopDelta) : delta!=1)
            fail(QStringLiteral("SDFM300 启停指令发送计数不匹配，测距状态未知。")+(guarded?rangeDiagnostic(registers_):QString()));
        else if (guarded && !start)
            report(QStringLiteral("SDFM300 已关闭接收，FPGA 停止待机；")+rangeDiagnostic(registers_),LogLevel::Info);
    });
}

// Run only in the USB worker, between operations or after cancelling the
// command queue. Pump transport replies, never the Qt event loop.
bool FpgaDeviceController::transferAcquisition(bool restore, quint64 cookie)
{
    if (!connected()) return false;
    QElapsedTimer timer;timer.start();
    const auto awaitReply=[&](quint32 seq) {
        if (!seq) return false;
        bool done=false,ok=false;
        const auto observer=connect(session_,&FpgaDeviceSession::commandCompleted,this,
            [&](quint32 id,quint16,bool success,quint32,const QByteArray&) {
                if (id==seq) {done=true;ok=success;}
            });
        while (!done && connected() && timer.elapsed()<2500) {
            session_->poll();
            if (!done) session_->transport()->waitForInput(1);
        }
        QObject::disconnect(observer);
        if (!done) session_->cancelCommands({seq});
        return done && ok;
    };
    const auto get=[&](quint32 a) {return connected() && timer.elapsed()<2500 && awaitReply(session_->readRegisters(a,1));};
    const auto put=[&](quint32 a,quint32 v) {
        return connected() && timer.elapsed()<2500 && awaitReply(session_->writeRegisters(a,{v}))
            && get(a) && registers_.value(a)==v;
    };
    const auto idle=[&](quint32 a,quint32 mask) {
        while (get(a)) if (!(registers_.value(a)&mask)) return true;
        return false;
    };
    // The low byte stores the per-channel switches; all 64 bits must match
    // the board. Firmware invalidates the cookie on any configuration write.
    constexpr quint32 controls[]={0x4004,0x4104,0x5004,0x5104,0x403c,0x413c,0x50};
    quint32 switches=0;
    bool snapshotOk=true;
    for(int i=0;i<7;++i) {
        if (!get(controls[i])) {snapshotOk=false;continue;}
        switches|=(registers_.value(controls[i])&(i==6?3u:1u))<<i;
    }
    const auto rawOther=registers_.value(0x50)&~3u;
    const auto stop=[&] {
        drainingSources_ = {0x20, 0x21, 0x30, 0x31};
        bool ok=true;
        for (auto a:{0x403cu,0x413cu,0x50u,0x4004u,0x4104u}) ok=put(a,a==0x50?rawOther:0) && ok;
        for (auto b:{0x4000u,0x4100u}) ok=idle(b+8,13) && idle(b+0x20,~0u) && ok;
        for (auto a:{0x5004u,0x5104u}) ok=put(a,0) && ok;
        for (auto b:{0x5000u,0x5100u}) ok=idle(b+8,5) && idle(b+0x3c,~0u) && ok;
        const bool drained = ok && idle(0x7020,~0u) && idle(0x7024,~0u);
        finishWaveDrain();
        return drained;
    };
    if (!restore) {
        QFile::remove(handoffPath_);
        if (!stop() || !snapshotOk) return false;
        if (recordingOwnsRaw_) switches=(switches&15)|rawBeforeRecording_;
        if (!switches || registers_.value(0x54)!=0x52534d01 || (busy_ && !backgroundRefresh_)) return true;
        cookie=(QRandomGenerator::system()->generate64()&~quint64(255))|switches;
        if (!put(0x58,quint32(cookie)) || !put(0x5c,quint32(cookie>>32))) return false;
        QSaveFile file(handoffPath_);
        const auto bytes=QByteArray::number(cookie,16);
        return QDir().mkpath(QFileInfo(handoffPath_).absolutePath()) && file.open(QIODevice::WriteOnly)
            && file.write(bytes)==bytes.size() && file.commit();
    }
    if (!snapshotOk || switches || !(registers_.value(4)&1) || !(registers_.value(0x7004)&1)
        || !(registers_.value(0x8004)&1) || !get(0x58) || !get(0x5c)
        || registers_.value(0x58)!=quint32(cookie) || registers_.value(0x5c)!=quint32(cookie>>32)
        || !put(0x58,0) || !put(0x5c,0)) return false;
    // Drop the stopped partial cycle without resetting or committing any
    // filter settings. CONTROL.clear_fifo is a self-clearing pulse.
    for (int i:{2,3}) {
        if (!(cookie&(1u<<i))) continue;
        const auto a=controls[i];
        if (!idle(a+4,5) || !idle(a+0x38,~0u) || !awaitReply(session_->writeRegisters(a,{8}))
            || !get(a) || (registers_.value(a)&1)) return false;
    }
    for (int i:{6,4,5,2,3,0,1}) {
        const auto value=quint32(cookie>>i)&(i==6?3u:1u);
        if (value && !put(controls[i],i==6?rawOther|value:value)) {
            timer.restart();
            if (!stop()) report(QStringLiteral("恢复失败且未确认采集已停止，请立即检查板卡。"),LogLevel::Error);
            return false;
        }
    }
    return true;
}

QString FpgaDeviceController::shutdownSerialDevices(const QString& logSource)
{
    // The worker's event loop stops immediately after disconnect returns. Pump
    // only USB replies here, without admitting a new operation during shutdown.
    if (!connected() || replaying_) return {};
    QString stopError;
    const auto sendAndWait=[this](auto operation) {
        QElapsedTimer deadline;deadline.start();
        quint32 pending=0;
        bool done=false,ok=false;
        const auto observer=connect(session_,&FpgaDeviceSession::commandCompleted,this,
            [&](quint32 seq,quint16,bool success,quint32,const QByteArray&) {
                if(seq==pending) {done=true;ok=success;}
            });
        const auto awaitReply=[&](quint32 sequence) {
            pending=sequence;done=false;ok=false;
            while (pending && !done && connected() && deadline.elapsed()<1500) {
                session_->poll();
                if (!done) session_->transport()->waitForInput(1);
            }
            if (!done && pending) session_->cancelCommands({pending});
            return done && ok;
        };
        const bool success=operation(awaitReply);
        QObject::disconnect(observer);
        return success;
    };
    if (registers_.value(0x6500)==0x00450200 && registers_.value(0x65fc)==0x53444601) {
        const bool guarded=registers_.contains(kRangeGuard);
        const bool stopped=sendAndWait([this,guarded](auto awaitReply) {
            const auto idleTx=[&] {
                do {
                    if (!awaitReply(session_->readRegisters(0x6564,1))) return false;
                } while (registers_.value(0x6564)&1);
                return true;
            };
            const quint32 counter=guarded?kStops:0x6568;
            const bool haveBaseline=idleTx() && awaitReply(session_->readRegisters(counter,1));
            const auto before=registers_.value(counter);
            const bool sent=connected() && awaitReply(session_->writeRegisters(0x6560,{0})) && idleTx()
                && (registers_.value(0x6564)&7)==2;
            // Never short-circuit the receive gate on missing TX confirmation.
            if (!connected() || !awaitReply(session_->writeRegisters(0x6504,{0}))
                || !awaitReply(session_->readRegisters(0x6504,1)) || (registers_.value(0x6504)&1)) return false;
            if (!guarded) return sent && haveBaseline && awaitReply(session_->readRegisters(counter,1))
                && registers_.value(counter)==before+1u;
            for (;;) {
                if (!awaitReply(session_->readRegisters(kRangeGuard,5))) return false;
                const auto guard=registers_.value(kRangeGuard);
                if ((guard&(kStoppedMask|1))==kIdle) break;
                if (((guard>>8)&7)==7) return false;
                QThread::msleep(10);
            }
            const quint32 delta=registers_.value(counter)-before;
            return sent && haveBaseline && delta>=1 && delta<=kMaxStopDelta;
        });
        const auto detail=guarded?rangeDiagnostic(registers_):QStringLiteral("旧版固件，仅核验指令发送和接收关闭");
        if (!stopped) stopError=QStringLiteral("断开时未确认 SDFM300 停测，测距状态未知。最近读回：")+detail;
        const auto message=stopped?QStringLiteral("断开时 SDFM300 STOP 已发送、接收已关闭；")+detail:stopError;
        const auto level=stopped?LogLevel::Info:LogLevel::Warning;
        // During process exit the owner's event loop may no longer drain queued logs.
        if (logSource.isEmpty() || !LogService::withCurrentInstance([&](LogService& service) {
            service.publish(level,logSource,QStringLiteral("device.fpga"),message,{{"event","sdfm300_shutdown"},{"confirmed",stopped}});
        })) report(message,level);
    }
    for (int i=0;i<2;++i) {
        if (!std::exchange(tec103BridgeOwned_[i],false) || !connected()) continue;
        const quint32 address=0x6804+i*0x100;
        if (!sendAndWait([this,address](auto awaitReply) {
            return awaitReply(session_->writeRegisters(address,{0})) && connected()
                && awaitReply(session_->readRegisters(address,1)) && registers_.value(address)==0;
        })) report(QStringLiteral("断开时未能确认 LC%1 串口桥已关闭。").arg(i));
    }
    return stopError;
}

void FpgaDeviceController::closeUnidentifiedPort(int port, quint64 generation, quint64 revision)
{
    if (generation!=tec103Generation_ || revision!=tec103Revision_[port] || !ready_) return;
    if (busy_) {
        QTimer::singleShot(30,this,[this,port,generation,revision]{closeUnidentifiedPort(port,generation,revision);});
        return;
    }
    if (!begin(QStringLiteral("关闭识别失败的 LC%1 串口桥").arg(port))) return;
    const quint32 base=0x6800+port*0x100;
    write(base+4,0);verify(base+4,0);waitFor(base+8,9,0);
    callback([this,port]{tec103BridgeOwned_[port]=false;});
    advance();
}

void FpgaDeviceController::submitTec103Exchange(QJsonObject request,
    std::function<void(const QJsonObject&)> reply,quint64 generation,quint64 revision,qint64 deadline)
{
    const int port = request.value("channel").toInt()-1;
    if(generation!=tec103Generation_ || revision!=tec103Revision_[port] || !tec103PortEnabled_[port] || !ready_) {
        reply({{"ok",false},{"detail",QStringLiteral("TEC103 读取已取消或连接已断开。")}});return;
    }
    if(busy_) {
        if(QDateTime::currentMSecsSinceEpoch()>=deadline) {
            reply({{"ok",false},{"detail",QStringLiteral("等待 FPGA 空闲超时；未发送 TEC103 查询。")}});return;
        }
        QTimer::singleShot(10,this,[this,request,reply=std::move(reply),generation,revision,deadline]() mutable {
            submitTec103Exchange(request,std::move(reply),generation,revision,deadline);
        });return;
    }
    const auto ticket=QString::number((quint64(1)<<63)+ ++tec103Ticket_);request["ticket"]=ticket;
    auto observer=std::make_shared<QMetaObject::Connection>();
    *observer=connect(this,&FpgaDeviceController::extensionCompleted,this,
        [ticket,observer,reply=std::move(reply)](const QJsonObject& result) {
            if(result.value("ticket").toString()!=ticket)return;
            QObject::disconnect(*observer);reply(result);
        });
    executeExtension(request,true);
}

void FpgaDeviceController::pollTec103()
{
    if (!tec103Enabled_ || !ready_) return;
    if (backgroundRefresh_ || backgroundStatusDue_) tec103PollDeferred_ = true;
    if (busy_) return;
    // Let in-flight TEC103 polls finish, then service the overdue register snapshot
    // before starting another poll. Otherwise the timers can repeatedly collide.
    if (backgroundStatusDue_) {
        tryRefreshBackgroundStatus();
        return;
    }
    for (int i=0; i<2; ++i)
        if (tec103PortEnabled_[i] && !tec103PollPending_[i]) pollTec103Port(i);
}

void FpgaDeviceController::pollTec103Port(int i)
{
    auto& tec103Worker_ = tec103Workers_[i];
    auto& tec103WorkerThread_ = tec103WorkerThreads_[i];
    if(!tec103Worker_) {
        tec103Worker_=new QObject;tec103Worker_->moveToThread(&tec103WorkerThread_);
        connect(&tec103WorkerThread_,&QThread::finished,tec103Worker_,&QObject::deleteLater);
        tec103WorkerThread_.start();
    }
    tec103PollPending_[i]=true;
    const auto generation=tec103Generation_;const auto identified=tec103Identified_[i];const auto revision=tec103Revision_[i];
    QPointer<FpgaDeviceController> owner(this);
    const Tec103GpioProtocol::Call call=[owner,generation,revision](const QJsonObject& request) {
        if(!owner || QThread::currentThread()->isInterruptionRequested())
            return QJsonObject{{"ok",false},{"detail",QStringLiteral("TEC103 读取已停止。")}};
        QEventLoop loop;QTimer timeout;timeout.setSingleShot(true);QTimer interrupted;
        auto result=std::make_shared<QJsonObject>(QJsonObject{{"ok",false},{"detail",QStringLiteral("TEC103 原生查询等待超时。")}});
        QPointer<QEventLoop> receiver(&loop);
        connect(&timeout,&QTimer::timeout,&loop,&QEventLoop::quit);
        connect(&interrupted,&QTimer::timeout,&loop,[&loop] {
            if(QThread::currentThread()->isInterruptionRequested())loop.quit();
        });interrupted.start(50);
        QMetaObject::invokeMethod(owner,[owner,generation,revision,request,receiver,result] {
            if(!owner || !receiver)return;
            owner->submitTec103Exchange(request,[receiver,result](const QJsonObject& response) {
                if(receiver)QMetaObject::invokeMethod(receiver,[receiver,result,response] {
                    if(receiver) {*result=response;receiver->quit();}
                },Qt::QueuedConnection);
            },generation,revision,QDateTime::currentMSecsSinceEpoch()+10000);
        },Qt::QueuedConnection);
        timeout.start(16000);loop.exec();return *result;
    };
    const auto previous = tec103PortData_[i];
    const auto now = std::chrono::steady_clock::now();
    const bool refreshStatus = !identified || !tec103Online_[i] || tec103Timer_.interval() >= 1000
        || now >= tec103NextStatus_[i];
    if (refreshStatus) tec103NextStatus_[i] = now + std::chrono::seconds(1);
    QMetaObject::invokeMethod(tec103Worker_,[owner,generation,identified,revision,i,call,previous,refreshStatus] {
            const auto onIdentity = [owner,generation,revision,i] {
                if (owner) QMetaObject::invokeMethod(owner,[owner,generation,revision,i] {
                    if (!owner || generation!=owner->tec103Generation_ || revision!=owner->tec103Revision_[i]) return;
                    owner->tec103PortConnected_[i]=true;owner->tec103PortIdentifying_[i]=false;
                    owner->tec103IdentifyFailures_[size_t(i)]=0;
                    owner->publishTec103Ports();
                    if (!owner->tec103Connected_) {
                        owner->tec103Connected_=true;
                        owner->tec103Detail_=QStringLiteral("TEC103 身份已确认，等待有效测量数据。");
                        emit owner->temperatureConnectionChanged(true,owner->tec103Detail_);
                    }
                },Qt::QueuedConnection);
            };
        const auto result = identified ? Tec103GpioProtocol::poll(call, i+1, previous, refreshStatus)
                                       : Tec103GpioProtocol::read(call, i+1, true, onIdentity);
        if(owner)QMetaObject::invokeMethod(owner,[owner,generation,identified,revision,i,result] {
            if(!owner || generation!=owner->tec103Generation_)return;
            owner->tec103PollPending_[i]=false;
            if (revision!=owner->tec103Revision_[i]) return;
            QStringList errors;
            owner->tec103PortIdentifying_[i]=false;
            const auto& incoming=result.data.channels[size_t(i)];
            auto& channel=owner->tec103Data_.channels[size_t(i)];
            owner->tec103Online_[size_t(i)]=result.success;
            owner->tec103Valid_[size_t(i)]=result.success && result.channelValid[size_t(i)];
            bool autoStopped = false;
            if(result.success) {
                owner->uartFaults_[i] = {};
                owner->tec103IdentifyFailures_[size_t(i)]=0;
                if(!result.channelValid[size_t(i)] && !result.message.isEmpty())
                    errors.append(QStringLiteral("LC%1：%2").arg(i).arg(result.message));
                if(!identified) {
                    owner->tec103Identified_[size_t(i)]=true;
                    owner->tec103NextStatus_[i] = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                    LogRecord record;record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.temperature.identity");record.level=LogLevel::Info;
                    record.message=QStringLiteral("LC%1 已识别 TEC103，原始固件号 4370，逻辑通道 %2 对应实体内部 TC1。").arg(i).arg(i+1);
                    record.fields={{"event","tec103_gpio_identified"},{"logical_channel",i+1},{"uart_bridge",QStringLiteral("LC%1").arg(i)},
                        {"model",103},{"firmware_raw",4370},{"instrument_channel",1},{"baud",38400}};
                    LogService::addCallLocation(record,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
                    emit owner->logRecordGenerated(record);
                }
                channel = incoming;
                owner->tec103PortData_[i] = result.data;
            } else {
                channel.measured_temperature_c=channel.output_percent=channel.sensor_resistance_ohm=std::numeric_limits<double>::quiet_NaN();
                errors.append(QStringLiteral("LC%1：%2").arg(i).arg(result.message));
                if(!owner->tec103Identified_[size_t(i)] && owner->tec103PortEnabled_[size_t(i)]
                    && !result.message.contains(QStringLiteral("未发送 TEC103 查询"))) {
                    if(++owner->tec103IdentifyFailures_[size_t(i)] >= kTec103MaxUnidentifiedFailures) {
                        autoStopped = true;
                        ++owner->tec103Revision_[size_t(i)];
                        owner->tec103PortEnabled_[size_t(i)] = false;
                        owner->tec103PortConnected_[size_t(i)] = false;
                        owner->tec103PortIdentifying_[size_t(i)] = false;
                        owner->tec103Online_[size_t(i)] = false;
                        owner->tec103Valid_[size_t(i)] = false;
                        owner->tec103IdentifyFailures_[size_t(i)] = 0;
                        owner->tec103Enabled_ = owner->tec103PortEnabled_[0] || owner->tec103PortEnabled_[1];
                        if(!owner->tec103Enabled_) owner->tec103Timer_.stop();
                        emit owner->tec103PortRequested(i,false);
                        owner->closeUnidentifiedPort(i,generation,owner->tec103Revision_[i]);
                        LogRecord record;record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.temperature.identity");record.level=LogLevel::Warning;
                        record.message=QStringLiteral("LC%1 连续 %2 次未收到 TEC103 应答，已自动停止轮询。").arg(i).arg(kTec103MaxUnidentifiedFailures);
                        record.fields={{"event","tec103_gpio_poll_stopped"},{"logical_channel",i+1},{"uart_bridge",QStringLiteral("LC%1").arg(i)},
                            {"consecutive_failures",kTec103MaxUnidentifiedFailures},{"reason",result.message}};
                        LogService::addCallLocation(record,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
                        emit owner->logRecordGenerated(record);
                    }
                }
            }
            const bool bothOnline=owner->tec103Online_[0] && owner->tec103Online_[1];
            const bool connected=owner->tec103Connected_ || owner->tec103Online_[0] || owner->tec103Online_[1];
            const auto portSummary=[owner,autoStopped,i](int portIndex) {
                if (owner->tec103Online_[size_t(portIndex)]) return QStringLiteral("已连接 TEC103");
                if (autoStopped && portIndex == i) return QStringLiteral("未连接或无应答（连续 %1 次失败，已停止轮询）").arg(kTec103MaxUnidentifiedFailures);
                return QStringLiteral("通信无有效应答，输出状态未知");
            };
            const auto detail=bothOnline?QStringLiteral("双 TEC103 已连接（LC0/LC1，38400/8N1，各内部 TC1）。"):
                QStringLiteral("LC0：%1；LC1：%2。%3")
                    .arg(portSummary(0), portSummary(1), errors.join(QStringLiteral("；")));
            if(owner->tec103Connected_!=connected || owner->tec103Detail_!=detail) {
                owner->tec103Connected_=connected;owner->tec103Detail_=detail;
                emit owner->temperatureConnectionChanged(connected,detail);
            }
            owner->tec103Data_.valid=owner->tec103Valid_[0] || owner->tec103Valid_[1];
            if (owner->tec103Valid_[i])
                owner->tec103Data_.updateTec103Endpoint(i, result.data);
            else
                owner->tec103Data_.endpoints[i] = {};
            // The public format has one set of global fields. Do not present
            // the second instrument's state as a shared physical value.
            owner->tec103Data_.internal_temperature_c=std::numeric_limits<double>::quiet_NaN();
            owner->tec103Data_.error_code=owner->tec103PortData_[0].error_code|owner->tec103PortData_[1].error_code;
            const auto common=[owner,bothOnline](auto member) {
                return bothOnline && owner->tec103PortData_[0].*member==owner->tec103PortData_[1].*member
                    ?owner->tec103PortData_[0].*member:-1;
            };
            owner->tec103Data_.device_address=common(&TemperatureControllerData::device_address);
            owner->tec103Data_.rs485_baud_index=-1;
            owner->tec103Data_.controller_mode=common(&TemperatureControllerData::controller_mode);
            owner->tec103Data_.overtemp_output_mode=common(&TemperatureControllerData::overtemp_output_mode);
            owner->tec103Data_.timestamp=std::chrono::steady_clock::now();
            owner->tec103Data_.error_message=errors.join(QStringLiteral("；")).toStdString();
            channel.sample_time_us = owner->tec103Valid_[size_t(i)] ? nowUs() : 0;
            emit owner->temperatureDataUpdated(owner->tec103Data_);
            owner->publishTec103Ports();
            const quint16 src=0x48+i;
            if(owner->pendingConnections_.contains(src)) {
                const bool ok=owner->tec103PortConnected_[i];
                owner->reportConnection(src,ok?"succeeded":"failed",ok?"TEC103_IDENTIFIED":"TEC103_QUERY_FAILED",result.message);
                owner->pendingConnections_.remove(src);owner->operationConnections_.remove(src);owner->pendingConnectionLogContexts_.remove(src);
            }
            if(!owner->tec103PortIdentifying_[1-i] && owner->pendingConnections_.contains(0x4a)) {
                owner->reportConnection(0x4a,connected?QStringLiteral("succeeded"):QStringLiteral("failed"),
                    bothOnline?QStringLiteral("TEC103_IDENTIFIED"):connected?QStringLiteral("TEC103_PARTIAL_CONNECTION"):QStringLiteral("TEC103_QUERY_FAILED"),detail);
                owner->pendingConnections_.remove(0x4a);owner->operationConnections_.remove(0x4a);owner->pendingConnectionLogContexts_.remove(0x4a);
            }
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}

bool FpgaDeviceController::appendSensorEnable(quint16 source, bool enable)
{
    if (enable && !enableUpload()) return false;
    // Apply the polling mode before START, including home/SkyCore connections
    // that do not submit the acquisition configuration. Legacy firmware has no
    // scan register and continues to report its selected channel.
    if (source==0x46 && enable && (extensions()&FpgaExtensions::Ai8Scan)
        && !(registers_.value(0x6604)&1) && registers_.value(0x6668)!=1) {
        write(0x6668,1);
        verify(0x6668,1);
    }
    if (source==0x40 && enable && registers_.value(0x600c)) {
        // PTB firmware marks every new pressure sample invalid while any old
        // error is latched. Preserve evidence before acknowledging those bits;
        // new communication failures remain visible and invalidate new data.
        const quint32 errors=registers_.value(0x600c);
        snapshotConfiguration();
        report(QStringLiteral("重新启用 PTB210：清除已记录的历史锁存错误 %1，后续按新数据有效位判断。").arg(hex(errors)),LogLevel::Info);
        write(0x600c,errors);read(0x600c);
    }
    if (source==0x43 && enable) {
        const auto address=quint32(pendingSensorParameters_.value("address").toDouble(configuration_.sensorParameters.value(source).value("address").toDouble(0x77)));
        write(0x6310,address); verify(0x6310,address);
    }
    if (source == 0x46) ai8Pause_ = {};
    adapter_.resetRate(source);
    if (latestReadings_.contains(source)) latestReadings_[source].sampleRateHz=0.0;
    if (source==0x45 && !enable) {
        appendLidarCommand(false);
        if (registers_.contains(kRangeGuard) && registers_.value(0x65fc)==0x53444601) return true;
    }
    Step s; s.kind=Kind::Sensor; s.address=1; s.source=source; s.expected=enable?1:0; steps_.push_back(s);
    verify(0x6004+(source-0x40)*0x100,enable?1:0);
    if(enable) {
        if (source==0x45) appendLidarCommand(true);
        // Release the command queue after this channel's readback. First-sample
        // confirmation runs independently for every enabled source.
        read(0x6008+(source-0x40)*0x100,2);
        Step confirmed;confirmed.kind=Kind::ConfirmConnection;confirmed.source=source;steps_.push_back(confirmed);
    }
    return true;
}

void FpgaDeviceController::connectSensor(const QJsonObject& request)
{
    if (busy_ && !backgroundRefresh_) {report(QStringLiteral("连接被拒绝：已有事务正在执行。"));return;}
    if (request.value("op")!="sensor" || !request.value("enabled").toBool() || !FpgaRemote::validateControl(request)) {
        fail(QStringLiteral("传感器连接参数或范围无效。"));return;
    }
    const auto source=quint16(request.value("source").toInt());
    if(source>=0x48 && source<=0x4a) {configureTec103(true,source);return;}
    if (!request.contains("baud") && !request.contains("poll_ms") && !request.contains("parameters") && configuration_.sensorParameters.value(source).isEmpty()) {
        if (source == 0x43 && (registers_.value(0x6304) & 1)) {
            // An already running BMP390 only publishes its factory coefficients at startup.
            // Preserve the active address and configuration while requesting a fresh calibration frame.
            if (!ready_ || !begin(QStringLiteral("重新获取 BMP390 校准系数"))) return;
            trackConnection(source);
            Step stop; stop.kind=Kind::Sensor; stop.address=1; stop.source=source; stop.expected=0;
            steps_.push_back(stop); verify(0x6304,0); waitFor(0x6308,9,0);
            Step start=stop; start.expected=1;
            steps_.push_back(start); verify(0x6304,1);
            Step confirm; confirm.kind=Kind::ConfirmConnection; confirm.source=source;
            read(0x6308,2); steps_.push_back(confirm); advance(); return;
        }
        setSensorEnabled(source,true);return;
    }
    auto settings=request;settings["op"]="sensor_config";settings.remove("enabled");
    if(!settings.contains("parameters") && !configuration_.sensorParameters.value(source).isEmpty())settings["parameters"]=configuration_.sensorParameters.value(source);
    startSensorConfiguration(settings,true);
}

void FpgaDeviceController::configureSensor(const QJsonObject& request)
{
    startSensorConfiguration(request,false);
}

void FpgaDeviceController::startSensorConfiguration(const QJsonObject& request, bool connectAfter)
{
    if (busy_ && !backgroundRefresh_) {report(QStringLiteral("参数提交被拒绝：已有事务正在执行。"));return;}
    if (request.value("op").toString()!=QStringLiteral("sensor_config") || !FpgaRemote::validateControl(request)) {
        fail(QStringLiteral("传感器参数或范围无效。"));return;
    }
    if(request.value("source").toInt()==0x4a) {configureTec103(false,0x4a);return;}
    if (!ready_ || !begin(QStringLiteral("配置传感器参数并读回"))) return;
    const auto source=quint16(request.value("source").toInt());
    pendingSensorParameters_=request.value("parameters").toObject();
    if(connectAfter)trackConnection(source);
    const quint32 base=0x6000+(source-0x40)*0x100;
    // Decide from a fresh hardware read, including state-dependent constraints.
    read(base+4,3);
    if(source==0x40)read(0x6010,4);
    if(source==0x42 && registers_.value(0x6200)==FpgaRemote::NavigationSelectorApi)
        read(FpgaRemote::NavigationSelector);
    if(source==0x44)read(0x6414,3);
    if(source==0x45)read(0x6510);
    Step prepare;prepare.kind=Kind::PrepareSensorConfig;prepare.source=source;
    prepare.values={quint32(request.value("baud").toInt()),quint32(request.value("poll_ms").toInt()),connectAfter?1u:0u};
    steps_.push_back(prepare);advance();
}

void FpgaDeviceController::prepareSensorConfiguration(quint16 source, quint32 baud, quint32 pollMs, bool connectAfter)
{
    const quint32 base=0x6000+(source-0x40)*0x100;
    const bool enabled=registers_.value(base+4)&1;
    if(source==0x41 && (registers_.value(0x6100)!=0x00410106 || registers_.value(0x614c)!=0x48434432)) {
        fail(QStringLiteral("HC2A 型号/诊断版本不匹配；未写入设备参数。"));return;
    }
    const auto device = pendingSensorParameters_.value("navigationDevice");
    const bool canSelect = registers_.value(0x6200)==FpgaRemote::NavigationSelectorApi;
    if(source==0x42 && device.toInt()==1 && !canSelect) {
        fail(QStringLiteral("当前 FPGA 固件不支持 BT982-K2，请更新固件。"));return;
    }
    if(source==0x40 && pollMs && quint32(pendingSensorParameters_.value("mode").toDouble(registers_.value(0x601c)))!=0) {
        fail(QStringLiteral("PTB 连续输出模式不使用轮询间隔；未修改参数。"));return;
    }
    const auto heater=quint32(pendingSensorParameters_.value("heater").toDouble(registers_.value(0x641c)));
    if(source==0x44 && heater && (pollMs?pollMs:registers_.value(0x6414))<(heater&1?12000u:1300u)) {
        fail(QStringLiteral("SHT45 当前加热模式要求更长的轮询间隔；未修改参数。"));return;
    }
    snapshotConfiguration();
    const auto sensor=[&](bool on) {
        Step s;s.kind=Kind::Sensor;s.source=source;s.address=1;s.expected=on?1:0;steps_.push_back(s);
        verify(base+4,on?1:0);
    };
    if(enabled)sensor(false);
    // PTB BUSY remains set even in ST_DISABLED. Allow its current UART byte
    // and optional continuous-output stop CR to finish at the old baud.
    if(source==0x40) {Step delay;delay.kind=Kind::Delay;delay.expected=50;steps_.push_back(delay);}
    else waitFor(base+8,source==0x45?13u:source==0x42?1u:9u,0);
    const auto parameter=[&](quint32 address,quint32 value) {
        Step s;s.kind=Kind::Write;s.address=address;s.values={value};s.label=QStringLiteral("sensor_parameter");steps_.push_back(s);
        verify(address,value);
    };
    if(source==0x42 && canSelect && !device.isUndefined()) {
        const auto selected=quint32(device.toInt());
        if(registers_.value(FpgaRemote::NavigationSelector)!=selected) {
            parameter(FpgaRemote::NavigationSelector,selected);
            verify(0x6210,selected?115200u:921600u);
            baud=0; // A baud draft from the previous receiver must not override the new default.
        }
    }
    if(baud)parameter(base+0x10,baud);
    if(source==0x41)parameter(0x6118,0); // HC2A uses fixed 8N1.
    if(pollMs)parameter(base+(source==0x40?0x18:source==0x41?0x1c:(source==0x46 || source==0x4a)?0x2c:0x14),pollMs);
    for(const auto& spec:FpgaRemote::sensorParameters())if(spec.source==source && pendingSensorParameters_.contains(spec.key))parameter(spec.address,quint32(pendingSensorParameters_.value(spec.key).toDouble()));
    // BMP390 loads its shadow registers on enable. A COMMIT while disabled waits indefinitely for pending to clear.
    if(source==0x45)waitFor(base+8,13,0);
    if(const auto group=FpgaParameterStorage::sensor(source))persistParameters(FpgaParameterStorage::saveLast(group));
    if(connectAfter) {
        if(!appendSensorEnable(source,true))return;
    } else if(enabled) {
        sensor(true);
        if(source==0x45)waitFor(base+8,13,1);
    }
    if (source == 0x46) ai8Pause_ = {};
    adapter_.resetRate(source);
    if(latestReadings_.contains(source))latestReadings_[source].sampleRateHz=0;
    if (!connectAfter) readAll();
    Step finish;finish.kind=Kind::FinishSensorConfig;finish.source=source;steps_.push_back(finish);
}

void FpgaDeviceController::deferExtensionOperation(const QJsonObject& request,quint64 generation,qint64 deadline)
{
    if(generation!=tec103Generation_ || !ready_ || QDateTime::currentMSecsSinceEpoch()>=deadline) {
        emit extensionCompleted({{"op",request.value("op")},{"ticket",request.value("ticket")},{"ok",false},
            {"detail",QStringLiteral("FPGA 扩展事务等待已取消或超时；请求未发送。")}});return;
    }
    if(busy() && tec103PollExchange_ && FpgaRemote::validateControl(request)) {
        QTimer::singleShot(10,this,[this,request,generation,deadline] {
            deferExtensionOperation(request,generation,deadline);
        });return;
    }
    executeExtension(request);
}

void FpgaDeviceController::executeOperation(const QJsonObject& request)
{
    const auto requestedOp=request.value("op").toString();
    if(requestedOp=="uart_exchange") {
        deferExtensionOperation(request,tec103Generation_,QDateTime::currentMSecsSinceEpoch()+10000);return;
    }
    if(requestedOp=="motor_heartbeat") {
        if(FpgaRemote::validateControl(request) && ready_ && connected() && motorOwnerEnabled_
            && registers_.value(0x6700)==0x00470200) {
            if(const auto sequence=session_->motorSafetyAction(5))motorSafetySequences_.insert(sequence);
        }
        return;
    }
    const auto motorAction=request.value("action").toInt();
    if(requestedOp=="motor" && (motorAction==2 || (motorAction==4 && request.value("value").toInt()==0))
        && FpgaRemote::validateControl(request) && connected() && registers_.value(0x6700)==0x00470200) {
        // An explicit STOP/disable must not wait for a sensor transaction or
        // background register scan. Cancel only host work, never replay writes.
        const bool keepOwner=motorAction==2 && motorOwnerEnabled_;
        if(busy_) {
            interruptingForMotorStop_=true;
            fail(QStringLiteral("当前操作被显式电机停止请求中止，已发出的写操作结果请读回确认。"));
            interruptingForMotorStop_=false;
        }
        motorOwnerEnabled_=keepOwner;
        if(!begin(QStringLiteral("DM422 停止与状态读回")))return;
        Step safety;safety.kind=Kind::Management;safety.address=12;safety.source=0x47;safety.values={quint32(motorAction),0};
        current_=safety;
        pendingSequence_=session_->motorSafetyAction(quint32(motorAction));
        if(motorAction==4)verify(0x6704,0);
        readAll();
        if(!pendingSequence_)fail(QStringLiteral("DM422 停止命令未发送。"));
        return;
    }
    if(requestedOp=="save_device_defaults" || requestedOp=="restore_device_defaults" || requestedOp=="instrument" || requestedOp=="epsilon_mailbox" || requestedOp=="ai8_cache" || requestedOp=="dlia_cutoff" || requestedOp=="dlia_sos" || requestedOp=="wms_trigger" || requestedOp=="pps_snapshot" || requestedOp=="device_temperature") {
        deferExtensionOperation(request,tec103Generation_,QDateTime::currentMSecsSinceEpoch()+10000);return;
    }
    if(busy_ && !backgroundRefresh_) {report(QStringLiteral("FPGA 操作被拒绝：已有事务正在执行。"));return;}
    if(!FpgaRemote::validateControl(request)) {fail(QStringLiteral("FPGA 操作参数无效。"));return;}
    if(request.value("source").toInt()==0x4a) {fail(QStringLiteral("TEC103 GPIO 温控请使用独立连接及已确认的原生命令；旧 6A 控制路径已停用。"));return;}
    if(!ready_ || !begin(QStringLiteral("FPGA 高级控制与读回")))return;
    snapshotConfiguration();
    const auto op=request.value("op").toString();
    const quint32 action=quint32(request.value("action").toDouble()),value=quint32(qint64(request.value("value").toDouble()));
    const quint16 source=quint16(request.value("source").toInt());
    auto command=[&](quint16 message,quint16 target,QVector<quint32> words){Step s;s.kind=Kind::Management;s.address=message;s.source=target;s.values=words;steps_.push_back(s);};
    if(op=="time") {resetUtcClock();command(13,2,{action,value});}
    else if(op=="motor" || op=="motor_config") {
        if(registers_.value(0x6700)!=0x00470200) {fail(QStringLiteral("DM422 模块版本不匹配。"));return;}
        const bool presetMove = op=="motor" && request.contains("frequency");
        if(op=="motor_config" || presetMove) {
            motorOwnerEnabled_=false;
            waitFor(0x6708,8,0);write(0x6704,0);verify(0x6704,0);
            const auto frequency=quint32(request.value("frequency").toDouble());
            write(0x6714,frequency);
            // Integer divider reads the actual frequency, rounded down.
            read(0x6714);verify(0x6730,4);
            callback([this,frequency] {
                const quint32 clock=session_->capabilities().timeClockHz;
                const quint32 halfPeriod=(clock+2*frequency-1)/(2*frequency);
                if(!halfPeriod || registers_.value(0x6714)!=clock/(2*halfPeriod))
                    fail(QStringLiteral("DM422 实际频率读回与固定占空比分频结果不符。"));
            });
            persistParameters(FpgaParameterStorage::saveLast(FpgaParameterStorage::Common));
        }
        if(presetMove || (action==4 && value==1)) {
            write(0x0004,registers_.value(4)|1u);
            verify(0x0004,registers_.value(4)|1u);
            command(12,0x47,{5,0});
        }
        if(presetMove) {
            command(12,0x47,{4,1});
            verify(0x6704,1);
            callback([this]{motorOwnerEnabled_=true;});
        }
        if(op=="motor") {
            command(12,0x47,{action,value});
            if(action==4) {verify(0x6704,value);callback([this,value]{motorOwnerEnabled_=value!=0;});}
        }
    } else if(op=="channel_acquisition") {
        const int channel=request.value("channel").toInt();const quint32 mask=1u<<(16+channel);
        if(request.value("enabled").toBool() && !enableUpload())return;
        command(request.value("enabled").toBool()?6:7,1,{0,mask,0,0});
        if (!request.value("enabled").toBool())
            drainingSources_ = {quint16(0x20 + channel), quint16(0x30 + channel)};
    } else if(op=="sensor_action") {
        Step s;s.kind=Kind::Sensor;s.address=action;s.source=source;s.expected=value;steps_.push_back(s);
    } else if(op=="maintenance") {
        if(action==8 || action==9) {const quint64 mask=quint64(1)<<(source&63);command(quint16(action),source,{quint32(mask),quint32(mask>>32)});}
    } else if(op=="stream_config") {
        for(auto pair:{qMakePair(0x7010u,quint32(request.value("mode").toDouble())),qMakePair(0x7018u,quint32(request.value("high_water").toDouble())),qMakePair(0x7034u,quint32(request.value("burst").toDouble()))}) {write(pair.first,pair.second);verify(pair.first,pair.second);}
    } else if(op=="watchdog") {
        write(0x0040,value);verify(0x0040,value);write(0x0044,1);
        Step finish;finish.kind=Kind::FinishWatchdog;finish.expected=value;steps_.push_back(finish);
    }
    if(op=="stream_config" || op=="watchdog" || (op=="time" && (action==3 || action==4)))
        persistParameters(FpgaParameterStorage::saveLast(FpgaParameterStorage::Common));
    readAll();advance();
}

void FpgaDeviceController::requestRecordingRaw(bool required)
{
    recordingRawRequired_ = required;
    if (!ready_ || (!required && !recordingOwnsRaw_)) return;
    if (busy_ && !backgroundRefresh_) {
        if (!recordingRawRetry_) {
            recordingRawRetry_ = true;
            QTimer::singleShot(100, this, [this] {
                recordingRawRetry_ = false;
                requestRecordingRaw(recordingRawRequired_);
            });
        }
        return;
    }
    if (required && (registers_.value(0x50) & 3) == 3 && (registers_.value(0x403c) & 1) && (registers_.value(0x413c) & 1)) return;
    if (required && !recordingOwnsRaw_) {
        rawBeforeRecording_=((registers_.value(0x50)&3)<<6) | ((registers_.value(0x403c)&1)<<4)
            | ((registers_.value(0x413c)&1)<<5);
    }
    recordingOwnsRaw_ = required;
    setRawEnabled(required);
}

void FpgaDeviceController::setRawEnabled(bool enable)
{
    if (!ready_) {
        reportRawResult(enable,false,QStringLiteral("FPGA 未就绪。"));
        return;
    }
    if (busy_ && !backgroundRefresh_) {
        if (!enable) QTimer::singleShot(100,this,[this]{ setRawEnabled(false); });
        else reportRawResult(true,false,QStringLiteral("当前有其它 FPGA 操作正在执行。"));
        return;
    }
    if (!begin(enable?QStringLiteral("启动 RAW 上传"):QStringLiteral("停止 RAW 上传"))) {
        reportRawResult(enable,false,QStringLiteral("当前无法执行 FPGA 操作。"));
        return;
    }
    rawOperation_=enable;
    if (!enable) drainingSources_ = {0x20, 0x21};
    if(enable) {write(0x0050,3);verify(0x0050,3);}
    for (quint32 b:{0x4000u,0x4100u}) { write(b+0x3c,enable?1:0); verify(b+0x3c,enable?1:0); }
    if(!enable) {
        // Stop RAW producers first. Masking the framer finalizes its partial
        // tail; only then can its buffered-sample count reach zero.
        write(0x0050,0);verify(0x0050,0);
        for(quint32 a:{0x7020u,0x7024u})waitFor(a,0xffffffff,0);
    }
    readAll();if(!enable)steps_.push_back({Kind::FinishRawStop});advance();
}

void FpgaDeviceController::checkImplicitAi8Target()
{
    // The action has no channel field. Read the live selector, never the UI draft.
    read(0x661c);
    if (extensions() & FpgaExtensions::Ai8Scan) read(0x666c);
    callback([this] {
        const auto overrideChannel = (extensions() & FpgaExtensions::Ai8Scan) ? registers_.value(0x666c) : 0u;
        const auto channel = overrideChannel ? overrideChannel : registers_.value(0x661c);
        if (channel < 1 || channel > kAi8DisplayChannels)
            fail(QStringLiteral("AI8 设温被拒绝：请先将硬件通道配置为 CH1–CH6。"));
    });
}

void FpgaDeviceController::setTemperature(double celsius)
{
    if (busy_ && !backgroundRefresh_) { report(QStringLiteral("设温被拒绝：已有事务正在执行。")); return; }
    const double raw=celsius*10;
    if (!std::isfinite(celsius) || celsius < -999 || celsius > 2147.4 ||
        std::abs(raw-std::round(raw))>1e-6) { fail(QStringLiteral("AI8 温度必须为 0.1℃ 的整数倍，并位于设备允许范围。")); return; }
    if (!ready_ || !begin(QStringLiteral("AI8 设温与确认"))) return;
    startAi8BusPause();
    temperatureTarget_=qint16(std::llround(raw));
    Step baseline; baseline.kind=Kind::Read; baseline.address=0x6648; baseline.label=QStringLiteral("temperature_baseline");
    steps_.push_back(baseline);
    checkImplicitAi8Target();
    Step s; s.kind=Kind::Sensor; s.address=17; s.source=0x46; s.expected=quint32(qint32(std::llround(celsius*1000000)));
    steps_.push_back(s); read(0x6648,2); read(0x6654);
    steps_.push_back({Kind::CheckTemperature}); readAll(); advance();
}

void FpgaDeviceController::acceptReading(const FpgaSensor::Reading& reading)
{
    if(!replaying_ && reading.source==0x4a)return; // Live TEC103 data comes from the two GPIO instruments.
    if(reading.source==0x42 && reading.epsilonMessageId==Ppk::kMsgRawSatellite) {
        Ppk::RawSatellitePacket packet;std::string reason;
        if(!reading.validity.structure || !reading.validity.crc || (reading.flags&0x18) ||
            !Ppk::decodeRawSatellitePayload(reinterpret_cast<const std::uint8_t*>(reading.epsilonData.constData()),
                size_t(reading.epsilonData.size()),packet,reason)) {
            observations_.flush();
            LogRecord record;record.source=QStringLiteral("Ground");record.category=QStringLiteral("device.fpga");record.level=LogLevel::Warning;
            record.message=QStringLiteral("EPSILON 原始观测包无效：")+(reason.empty()?QStringLiteral("结构、CRC 或连续性校验失败。"):QString::fromStdString(reason));
            record.fields={{"event","fpga_firmware_event"},{"observation_event","invalid_packet"}};
            LogService::addCallLocation(record, VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE);
            emit logRecordGenerated(record);return;
        }
        packet.epoch.hostTimestampUs=nowUs();
        if(auto epoch=observations_.accept(std::move(packet))) {
            adapter_.recordObservationEpoch(reading, epoch->receiver);
            if(!replaying_)emit observationEpochReceived(Ppk::encodeEpoch(*epoch));
        }
        return; // Observations must not replace coalesced navigation state.
    }
    const quint16 key=reading.ai8Channel?quint16(0x4600+*reading.ai8Channel)
        :reading.rd105Channel?quint16(0x4a00+*reading.rd105Channel):reading.source;
    auto contextual=reading;
    contextual.hostSampleUs=nowUs();
    if(contextual.source==0x4a && !contextual.rd105Channel && registers_.contains(0x6a1c))contextual.rd105Channel=registers_.value(0x6a1c);
    if (reading.source == 0x46) deferAi8Expiry(QDateTime::currentMSecsSinceEpoch());
    auto adapted=adapter_.accept(contextual);
    if (!replaying_ && adapted.epsilon && reading.kind==FpgaSensor::SensorKind::Epsilon &&
        reading.source==0x42 && connectionStartTick_ && reading.timestamp>=*connectionStartTick_) {
        lastEpsilonFrame_.start();
        if (awaitingEpsilonFrames_) finishEpsilonPause(true);
        if (epsilonStreamWatch_.isValid()) epsilonStreamWatch_.restart();
        // Never pair an accumulated UTC field with an unrelated IMU packet's tick.
        const auto id=reading.epsilonMessageId;
        if (id==0x5a && (reading.flags & 0x79)==1) {
            satelliteTick_=reading.timestamp;
            satelliteCount_=adapted.epsilon->gnss_satellites;
        }
        if (!epsilonPause_.isValid() && (id==0x50 || id==0x51 || id==0x59)) {
            auto& sample=id==0x59 ? rawUtcSample_ : utcSample_;
            if (reading.timestamp<sample.tick) {
                utcPairing_={};utcSample_=rawUtcSample_={};
            }
            if (adapted.utcValid && (reading.flags & 0x79)==1) {
                sample.tick=reading.timestamp;
                sample.fix=adapted.epsilon->gnss_fix_code;
                sample.us=adapted.epsilon->utc_unix_s*1000000ULL+adapted.epsilon->utc_microseconds;
                sample.received.start();
            } else sample={};
        }
        if (id==0x53 && !adapted.utcInitialized) utcSample_={};
    }
    const bool keepHealthyScan=reading.source==0x46 && reading.schema==3 && !adapted.reading.validity.measurement
        && adapted.ai8Live && adapted.ai8Live->valid
        && latestReadings_.contains(reading.source) && latestReadings_.value(reading.source).reading.validity.measurement;
    if(!keepHealthyScan)latestReadings_[reading.source]=adapted;
    else latestReadings_[reading.source].ai8Live=adapted.ai8Live;
    if(key!=reading.source)latestReadings_[key]=adapted;
    const auto received=QDateTime::currentMSecsSinceEpoch();
    const bool ai8Reply = adapted.ai8 && adapted.ai8->snapshotValid && reading.validity.deviceOnline;
    if (ai8Reply && adapted.ai8->channel >= 1 && adapted.ai8->channel <= kAi8DisplayChannels) {
        lastAi8ReplyMs_ = received;
        lastAi8HostStatus_ = adapted.ai8->host;
    }
    if(!keepHealthyScan)lastReadingMs_[reading.source]=received;
    if (key != reading.source && (reading.source != 0x46 || reading.schema != 3 || ai8Reply))
        lastReadingMs_[key] = received;
    dirtyReadings_.insert(key); expiredReadings_.remove(key);
}

qint64 FpgaDeviceController::ai8WindowMs() const
{
    return FpgaSensor::ai8ScanWindowMs(registers_.value(0x662c), registers_.value(0x6660), registers_.value(0x6664));
}

void FpgaDeviceController::startAi8BusPause()
{
    if (!(registers_.value(0x6604) & 1)) return;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    deferAi8Expiry(now);
    if (!ai8Pause_.anchor) ai8Pause_ = {now, now + 30000, 0};
    ai8Pause_.gapEnd = 0;
}

void FpgaDeviceController::finishAi8BusPause()
{
    if (!ai8Pause_.anchor || ai8Pause_.gapEnd) return;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    deferAi8Expiry(now);
    ai8Pause_.gapEnd = now + 2000; // Bridge separate register requests in one page transfer.
}

void FpgaDeviceController::deferAi8Expiry(qint64 now)
{
    if (!ai8Pause_.anchor) return;
    const auto end = qMin(ai8Pause_.deadline, ai8Pause_.gapEnd ? qMin(now, ai8Pause_.gapEnd) : now);
    const auto delta = end - ai8Pause_.anchor;
    if (delta > 0) {
        const auto window = ai8WindowMs();
        const auto shift = [&](qint64& stamp) {
            if (stamp && ai8Pause_.anchor - stamp <= window) stamp += delta;
        };
        for (int channel = 0; channel <= 8; ++channel) {
            const quint16 key = channel ? 0x4600 + channel : 0x46;
            auto it = lastReadingMs_.find(key);
            if (it != lastReadingMs_.end() && !expiredReadings_.contains(key)) shift(it.value());
        }
        shift(lastAi8ReplyMs_);
        adapter_.deferAi8ScanExpiry(quint64(delta) * 100000ULL);
        ai8Pause_.anchor = end;
    }
    // Keep the exhausted deadline until the burst actually ends.
    if (ai8Pause_.gapEnd && now > ai8Pause_.gapEnd) ai8Pause_ = {};
}

void FpgaDeviceController::flushPresentation()
{
    if (epsilonPause_.isValid() && epsilonPause_.hasExpired(awaitingEpsilonFrames_ ? 3000 : 12000))
        finishEpsilonPause(false);
    // The FPGA timeout bit is sticky. After a masked pause a later real
    // outage may not generate a second edge; watch for that without W1C.
    if (!epsilonPause_.isValid() && epsilonStreamWatch_.isValid() && epsilonStreamWatch_.hasExpired(3000)) {
        epsilonStreamWatch_.invalidate();
        if (ready_ && (registers_.value(0x6204)&1)) report(QStringLiteral("EPSILON 导航数据超时，请检查设备和接线。"));
    }
    checkStartupWarnings();
    checkConnectionResults();
    const qint64 now=QDateTime::currentMSecsSinceEpoch();
    auto ai8ScanLive=latestReadings_.value(0x46).ai8Live;
    deferAi8Expiry(now);
    const qint64 ai8ScanWindowMs = ai8WindowMs();
    if(ai8ScanLive && !replaying_) {
        for(int channel=1;channel<=8;++channel) {
            const quint16 key=quint16(0x4600+channel);
            if(lastReadingMs_.contains(key) && now-lastReadingMs_.value(key)<=ai8ScanWindowMs)continue;
            const int index=channel-1,shift=channel%2?8:0;
            ai8ScanLive->measuredC[index]=std::numeric_limits<double>::quiet_NaN();
            ai8ScanLive->setpointsC[index]=std::numeric_limits<double>::quiet_NaN();
            ai8ScanLive->controlStates[index]=Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
            ai8ScanLive->alarmStatusRegisters[index/2]&=~quint16(0xffu<<shift);
            if(ai8ScanLive->detailedChannel==channel)ai8ScanLive->detailedChannel=0;
        }
        ai8ScanLive->valid=false;
        bool anyKnown=false,allKnown=true;
        for(int i=0;i<8;++i) {
            ai8ScanLive->valid|=std::isfinite(ai8ScanLive->measuredC[i]);
            const bool known=ai8ScanLive->controlStates[i]!=Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
            anyKnown|=known;allKnown&=known;
        }
        ai8ScanLive->alarmStatusValid=ai8ScanLive->controlStatesValid=allKnown;
        if(!anyKnown)ai8ScanLive->mainStatusValid=ai8ScanLive->setpointsValid=false;
        // Keep all eight individual readings, but publish an offline snapshot when
        // the only replies are from channels outside the installed six loops.
        if (!hasVisibleAi8Measurement(*ai8ScanLive) && !hasVisibleAi8State(*ai8ScanLive)) {
            *ai8ScanLive = {};
            ai8ScanLive->measuredC.fill(std::numeric_limits<double>::quiet_NaN());
        }
    }
    bool ai8ScanLivePublished=false;
    for (auto i=latestReadings_.begin(); i!=latestReadings_.end(); ++i) {
        const bool isAi8 = i.value().reading.source == 0x46;
        const bool expired=!replaying_ && now-lastReadingMs_.value(i.key())>(isAi8 ? ai8ScanWindowMs : 5000);
        if (!dirtyReadings_.contains(i.key()) && (!expired || expiredReadings_.contains(i.key()))) continue;
        auto value=i.value();
        const bool ai8Scan=value.reading.source==0x46 && value.reading.schema==3;
        if(ai8Scan)value.ai8Live.reset();
        if (expired) {
            value.sampleRateHz=0.0;
            value.reading.validity.measurement=false; value.reading.validity.deviceOnline=false;
            if (value.epsilon) value.epsilon->valid=false;
            value.epsilonPositionTime.reset();value.epsilonVelocityTime.reset();
            value.attitudeValid=value.navigationValid=value.utcValid=false;
            if (value.ai8Live) {
                value.ai8Live->valid=false;
                value.ai8Live->detailedChannel=0;
                value.ai8Live->mainStatusValid=false;
                value.ai8Live->alarmStatusValid=false;
                value.ai8Live->controlStatesValid=false;
                value.ai8Live->controlStates.fill(Ai8TemperatureControllerProtocol::ChannelControlState::Unknown);
                value.ai8Live->setpointsValid=false;
                value.ai8Live->setpointsC.fill(std::numeric_limits<double>::quiet_NaN());
            }
            expiredReadings_.insert(i.key());
        }
        // Per-channel slots retain their own rate and status, but every slot
        // contains an older full scan. Publish the newest aggregate only once.
        if(ai8Scan && !ai8ScanLivePublished && ai8ScanLive) {
            value.ai8Live=ai8ScanLive;
            ai8ScanLivePublished=true;
        }
        if (isAi8 && value.ai8Live && !replaying_) {
            value.ai8Live->mainStatusValid = lastAi8ReplyMs_ != 0 && now-lastAi8ReplyMs_ <= ai8ScanWindowMs
                && (!ai8Scan || hasVisibleAi8Measurement(*value.ai8Live) || hasVisibleAi8State(*value.ai8Live));
            if (value.ai8Live->mainStatusValid) value.ai8Live->mainStatusRaw = lastAi8HostStatus_;
        }
        emit measurementUpdated(value);
    }
    dirtyReadings_.clear();
    for (const auto& wave:latestWaves_) emit waveformUpdated(wave);
    latestWaves_.clear();
}

void FpgaDeviceController::replaySession(const QString& directory)
{
    if (session_ && session_->isOpen()) { report(QStringLiteral("离线回放前请先断开 USB。")); return; }
    disconnectDevice();
    installSession(makeFpgaUsbReplayTransport());
    replaying_=true;
    emit connectionChanged(false,true,QStringLiteral("正在解析离线 FPGA 会话"));
    QString error;
    QElapsedTimer presentation; presentation.start();
    const bool ok=VaporView::Session::FpgaSessionArchive::replay(directory,
        [this,&presentation](quint64, const FpgaVlp1::Frame& frame) {
            QByteArray bytes(reinterpret_cast<const char*>(frame.bytes.data()),qsizetype(frame.bytes.size()));
            while (bytes.size()%4) bytes.append(char(0));
            session_->ingestReplayBytes(bytes);
            if (presentation.elapsed()>=50) { flushPresentation(); presentation.restart(); }
            if (QThread::currentThread()->isInterruptionRequested()) return false;
            return true;
        }, &error, [this](quint64, const QJsonObject&) {
            session_->flushWaveforms(); flushPresentation();
            registers_.clear();
            adapter_.reset(); latestReadings_.clear(); latestWaves_.clear();
            dirtyReadings_.clear(); expiredReadings_.clear();
            session_->close();
        }, [] { return QThread::currentThread()->isInterruptionRequested(); }, [this](quint64,const QJsonObject& document) {
            if(document.value("event")!="config")return;
            const auto actual=document.value("hardware_registers").toObject();
            for(auto it=actual.begin();it!=actual.end();++it) {bool ok=false;const auto address=it.key().toUInt(&ok,0);if(ok)registers_[address]=quint32(it.value().toDouble());}
            if(registers_.contains(0x661c))adapter_.setAi8Channel(int(registers_.value(0x661c)));
            adapter_.setAi8ScanTiming(registers_.value(0x662c), registers_.value(0x6660), registers_.value(0x6664));
        });
    session_->flushWaveforms(); flushPresentation(); replaying_=false;
    emit connectionChanged(false,false,ok?QStringLiteral("离线会话已载入；USB 未连接"):error);
    emit replayFinished(ok,ok?directory:error);
}

void FpgaDeviceController::exportSession(const QString& directory, const QString& output)
{
    if (busy_ || replaying_ || (session_ && session_->isOpen())) {
        report(QStringLiteral("导出前请完成当前事务并断开 USB，确保接收循环不被文件解析阻塞。")); return;
    }
    using Archive=VaporView::Session::FpgaSessionArchive;
    const QString extension=QFileInfo(output).suffix().toLower();
    const auto format=extension=="bin"?Archive::ExportFormat::Bin:
        extension=="csv"?Archive::ExportFormat::Csv:Archive::ExportFormat::Json;
    QString error;
    const bool ok=Archive::exportTo(directory,output,format,&error,
        [] { return QThread::currentThread()->isInterruptionRequested(); });
    report(ok?QStringLiteral("FPGA 会话已导出：")+output:error,ok?LogLevel::Info:LogLevel::Error);
}
}

