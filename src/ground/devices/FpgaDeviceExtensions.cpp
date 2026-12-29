#include "FpgaDeviceController.h"
#include "FpgaAdvancedParameters.h"
#include "FpgaExtensions.h"
#include "FpgaTelemetry.h"
#include "FpgaDliaSos.h"
#include "FpgaRates.h"
#include "FpgaParameterStorage.h"
#include <QJsonArray>
#include <QtEndian>
#include <cmath>

namespace VaporView::Ground::Devices {
void FpgaDeviceController::probe(quint32 address, quint32 api)
{
    read(address);steps_.back().label=QStringLiteral("optional_api");
    callback([this,address,api] {
        if(registers_.value(address)!=api)return;
        auto remaining=std::move(steps_);steps_.clear();
        const quint32 base=address&~255u;
        if(api==FpgaParameterStorage::Api)read(FpgaParameterStorage::Status,2);
        else if(api==FpgaDliaSos::Api)read(base+0x60,40);
        else read(base+0x4c,16);
        for(auto& step:remaining)steps_.push_back(std::move(step));
    });
}

void FpgaDeviceController::callback(std::function<void()> action)
{
    Step step;step.kind=Kind::Callback;step.callback=std::move(action);steps_.push_back(std::move(step));
}

void FpgaDeviceController::readExtensions()
{
    // Capabilities arrive during the handshake, after readAll was queued.
    auto remaining=std::move(steps_);steps_.clear();
    const auto bits=extensions();emit capabilitiesUpdated(bits);
    // STREAM 1.01 ends at 0x7044; a read across an unmapped word fails the entire request.
    if(registers_.value(0x7000)==0x00500102) {
        read(0x7048,6);
        // The optional upload monitor keeps the original STREAM version.
        read(0x7060);steps_.back().label=QStringLiteral("optional_api");
        callback([this] {
            if(registers_.value(0x7060)!=0x00010001)return;
            auto tail=std::move(steps_);steps_.clear();
            read(0x7064,38); // through 70f8, the second snapshot sequence
            for(auto& step:tail)steps_.push_back(std::move(step));
        });
    }
    if(registers_.value(0x6200)==FpgaRemote::NavigationSelectorApi)read(FpgaRemote::NavigationSelector);
    if(bits&FpgaExtensions::EpsilonMailbox)read(0x6244,7);
    if(bits&FpgaExtensions::DliaCutoff)read(0x5058,2);
    probe(FpgaParameterStorage::ApiAddress,FpgaParameterStorage::Api);
    probe(0x50f0,FpgaDliaSos::Api);
    probe(0x2084,FpgaDliaSos::PpsApi);
    for(auto& step:remaining)steps_.push_back(std::move(step));
}

void FpgaDeviceController::persistParameters(quint32 command)
{
    using namespace FpgaParameterStorage;
    if (registers_.value(ApiAddress) != Api) return;
    read(Command);
    // Resolve the generation only when this queued operation reaches the wire.
    callback([this,command] {
        auto remaining = std::move(steps_);
        steps_.clear();
        const auto expected = registers_.value(Command) + 1u;
        write(Command, command);
        verify(Command, expected);
        read(Status);
        callback([this] {
            if (registers_.value(Status) & 9u)
                fail(QStringLiteral("FPGA 参数持久化未确认，请刷新板端状态。"));
        });
        for (auto& step : remaining) steps_.push_back(std::move(step));
    });
}

void FpgaDeviceController::logEpsilonAttempt(const QString& outcome)
{
    if (!epsilonAttemptTimer_.isValid()) return;
    const auto elapsed = epsilonAttemptTimer_.elapsed();
    epsilonAttemptTimer_.invalidate();
    const auto tx = QByteArray::fromBase64(extensionRequest_.value("data").toString().toLatin1());
    const auto rx = QByteArray::fromBase64(extensionResult_.value("data").toString().toLatin1());
    const bool sensitive = tx.trimmed().toLower().startsWith("#fdgnss");
    const bool error = rx.contains("*#ERROR");
    const bool ok = rx.contains("*#OK");
    const bool bareOk = !ok && rx.contains("#OK");
    LogRecord record;
    record.source = QStringLiteral("Ground");
    record.category = QStringLiteral("device.navigation.command");
    record.level = LogLevel::Debug;
    record.message = QStringLiteral("EPSILON FPGA 串口命令收发诊断");
    record.correlation_id = operationCorrelationId_;
    record.session_id = operationSessionId_;
    record.fields = {{"event", "epsilon_mailbox_trace"}, {"ui_visibility", "hidden"},
        {"ticket", extensionRequest_.value("ticket").toVariant()}, {"operation_id", operationGeneration_},
        {"attempt", extensionResult_.value("exit_retried").toBool() ? 2 : 1}, {"outcome", outcome},
        {"elapsed_ms", elapsed}, {"timeout_ms", extensionRequest_.value("timeout_ms").toInt(2000)},
        {"command", sensitive ? QStringLiteral("#fdgnss") : QString::fromLatin1(tx.trimmed())},
        {"tx_bytes", tx.size()}, {"rx_read_bytes", rx.size()},
        {"reply", error ? (ok || bareOk ? "mixed" : "error") : ok ? "ok" : bareOk ? "bare_ok" :
                  rx.isEmpty() ? "unavailable" : "other"}};
    if (!sensitive) {
        record.fields["tx_hex"] = QString::fromLatin1(tx.toHex());
        record.fields["rx_hex"] = QString::fromLatin1(rx.toHex());
        record.fields["rx_text"] = QString::fromLatin1(rx.left(256));
    } else {
        record.fields["redacted"] = true;
    }
    // Only use counter reads belonging to this attempt, never cached values on cancellation.
    if (extensionResult_.contains("status")) {
        record.fields["status"] = extensionResult_.value("status").toInt();
        record.fields["tx_delta"] = registers_.value(0x6250) - quint32(extensionResult_.value("tx_before").toDouble());
        record.fields["rx_bytes"] = registers_.value(0x625c);
        record.fields["completed_delta"] = registers_.value(0x6254) - quint32(extensionResult_.value("baseline").toDouble());
        record.fields["failed_delta"] = registers_.value(0x6258) - quint32(extensionResult_.value("failure_baseline").toDouble());
        if (extensionResult_.contains("frames_before_exit")) {
            record.fields["frames_before_exit"] = extensionResult_.value("frames_before_exit").toVariant();
            record.fields["frames_after_exit"] = registers_.value(0x6220);
            record.fields["exit_by_frames"] = extensionResult_.value("navigation_resumed").toBool();
        }
    }
    LogService::addCallLocation(record,VAPORVIEW_LOG_FILE,VAPORVIEW_LOG_FUNCTION,VAPORVIEW_LOG_LINE);
    emit logRecordGenerated(record);
}

void FpgaDeviceController::queueEpsilonMailbox(const QJsonObject& request, bool retry)
{
    const quint32 kind=quint32(request.value("kind").toInt());
    const auto data=QByteArray::fromBase64(request.value("data").toString().toLatin1());
    const bool exiting = kind == 0 && data == "#fdeconfig\r\n";
    if (kind == 0) {
        epsilonAttemptTimer_.start();
        extensionResult_.remove("status");
        read(0x6250,3);
    } else read(0x6254,2);
    callback([this,kind,exiting] {
        if (kind == 0) extensionResult_["tx_before"] = double(registers_.value(0x6250));
        if (exiting) extensionResult_["tx_before_exit"] = extensionResult_.value("tx_before");
        extensionResult_["baseline"]=double(registers_.value(0x6254));
        extensionResult_["failure_baseline"]=double(registers_.value(0x6258));
    });
    write(0x6248,kind);write(0x6244,quint32(data.size()));
    write(0x6274,quint32(request.value("target").toInt()));
    write(0x6270,quint32(request.value("timeout_ms").toInt(2000)));
    if(request.contains("baud"))write(0x6278,quint32(request.value("baud").toInt()));
    for(int i=0;i<(data.size()+3)/4;++i) {
        auto word=data.mid(i*4,4).leftJustified(4,'\0');write(0x6268,qFromLittleEndian<quint32>(word.constData()));
    }
    verify(0x626c,quint32((data.size()+3)/4));
    if (exiting) {
        read(0x6220);
        callback([this] { extensionResult_["frames_before_exit"] = double(registers_.value(0x6220)); });
    }
    write(0x6240,1);
    waitFor(0x624c,0x30000,0x20000);read(0x6250,4);read(0x627c);
    if (exiting) {
        // Give late navigation frames a chance to arrive before considering a silent exit lost.
        callback([this] {
            if (registers_.value(0x624c) == 0x20001 && !registers_.value(0x625c)) {
                Step delay; delay.kind=Kind::Delay; delay.expected=250; steps_.push_front(delay);
            }
        });
        read(0x6220);
    }
    callback([this,kind,data,exiting,retry] {
        const quint32 state=registers_.value(0x624c);
        extensionResult_["status"]=double(state);
        const bool counter=registers_.value(0x6254)==quint32(extensionResult_.value("baseline").toDouble())+1u;
        if(state!=0x20000 || !counter || registers_.value(0x6258)!=quint32(extensionResult_.value("failure_baseline").toDouble())) {
            // A continuous stream can time out or overflow before 50 ms of silence.
            // Require exactly one completed TX and one new failure on this mailbox.
            if (exiting && (state == 0x20001 || state == 0x20002) &&
                registers_.value(0x6250) == quint32(extensionResult_.value("tx_before_exit").toDouble()) + quint32(data.size()) &&
                registers_.value(0x6254) == quint32(extensionResult_.value("baseline").toDouble()) &&
                registers_.value(0x6258) == quint32(extensionResult_.value("failure_baseline").toDouble()) + 1u) {
                const auto before = quint32(extensionResult_.value("frames_before_exit").toDouble());
                const auto frames = registers_.value(0x6220);
                if (frames > before) {
                    extensionResult_["navigation_resumed"] = true;
                    return;
                }
                if (!retry && frames == before && state == 0x20001 && !registers_.value(0x625c) &&
                    extensionRequest_.value("timeout_ms").toInt(2000) >= 1500) {
                    logEpsilonAttempt(QStringLiteral("retry"));
                    extensionResult_["exit_retried"] = true;
                    queueEpsilonMailbox(extensionRequest_, true);
                    return;
                }
            }
            if (kind == 0 && state == 0x20001) {
                const auto stage = data == "#fdeconfig\r\n" ? QStringLiteral("退出配置模式") :
                    data == "#fconfig\r\n" ? QStringLiteral("进入配置模式") : QStringLiteral("命令");
                fail(QStringLiteral("EPSILON %1等待回包超时（0x00020001，已接收 %2 字节）。%3")
                         .arg(stage).arg(registers_.value(0x625c))
                         .arg(retry ? QStringLiteral("已补发一次退出命令。") : QStringLiteral("未自动重试。")));
                return;
            }
            fail(QStringLiteral("EPSILON 邮箱事务失败，状态 0x%1。%2").arg(state,8,16,QLatin1Char('0'))
                     .arg(retry ? QStringLiteral("已补发一次退出命令。") : QStringLiteral("未自动重试。")));return;
        }
        extensionResult_["uart_bytes"]=double(registers_.value(0x6250));
        extensionResult_["rtcm_bytes"]=double(registers_.value(0x627c));
        if(kind==1) {extensionResult_["data"]=QString();extensionResult_["verified"]=false;return;}
        const quint32 size=registers_.value(0x625c);
        if(size>2048) {fail(QStringLiteral("EPSILON 响应长度超出协议范围。"));return;}
        auto response=std::make_shared<QByteArray>();
        for(quint32 i=0;i<size;i+=4) {
            write(0x6260,i);read(0x6264);
            callback([this,response]{char word[4];qToLittleEndian(registers_.value(0x6264),word);response->append(word,4);});
        }
        callback([this,response,size] {
            response->truncate(int(size));extensionResult_["data"]=QString::fromLatin1(response->toBase64());
            // The existing EPSILON command parser determines device ACK / readback.
            extensionResult_["verified"]=false;
        });
    });
}

void FpgaDeviceController::executeExtension(const QJsonObject& request, bool polling)
{
    const auto reject=[this,&request](const QString& detail) {
        emit extensionCompleted({{"op",request.value("op")},{"ticket",request.value("ticket")},{"ok",false},{"detail",detail}});
        report(detail);
    };
    if(!FpgaRemote::validateControl(request)) {reject(QStringLiteral("扩展操作参数无效。"));return;}
    if(!ready_ || busy()) {reject(QStringLiteral("FPGA 未就绪或已有事务正在执行。"));return;}
    const auto op=request.value("op").toString();
    const quint16 source=quint16(request.value("source").toInt());
    const bool defaults=op=="save_device_defaults" || op=="restore_device_defaults";
    if(defaults && registers_.value(FpgaParameterStorage::ApiAddress)!=FpgaParameterStorage::Api) {reject(QStringLiteral("当前固件不支持设备默认参数。"));return;}
    const quint32 required=op=="epsilon_mailbox"?FpgaExtensions::EpsilonMailbox:
        op=="dlia_cutoff"?FpgaExtensions::DliaCutoff:0;
    if(required && !(extensions()&required)) {reject(QStringLiteral("当前固件未报告此扩展能力；请更新下位机后重新连接。"));return;}
    if(op=="epsilon_mailbox" && registers_.value(FpgaRemote::NavigationSelector)==1) {
        reject(QStringLiteral("当前组合导航设备为 BT982-K2。"));return;
    }
    const int channel=request.value("channel").toInt();
    if((op=="dlia_sos" && registers_.value(0x50f0+channel*0x100)!=FpgaDliaSos::Api)
        || ((op=="wms_trigger" || op=="pps_snapshot") && registers_.value(0x2084+channel*0x100)!=FpgaDliaSos::PpsApi)) {
        reject(QStringLiteral("当前通道未确认 SOS / PPS API；未发送新寄存器写入。"));return;
    }
    const QString label=defaults ? QStringLiteral("设备用户默认参数读写与校验") : op=="uart_exchange"?QStringLiteral("TEC103 GPIO 原生通信"):
        op=="epsilon_mailbox"?QStringLiteral("EPSILON 命令与 RTCM 转发"):
        op=="dlia_sos"?QStringLiteral("停止采集并提交 SOS 滤波器"):
        op=="wms_trigger"?QStringLiteral("停止采集并设置 PPS 触发"):op=="pps_snapshot"?QStringLiteral("读取 PPS 扫描快照"):QStringLiteral("DLIA 截止频率配置");
    const bool forwardingRtcm = op == "epsilon_mailbox" && request.value("kind").toInt() == 1;
    const auto notify = polling ? BusyNotification::Silent
        : forwardingRtcm ? BusyNotification::RtcmForwarding : BusyNotification::Normal;
    if(!begin(label,false,notify))return;
    tec103PollExchange_=polling;
    extensionRequest_=request;extensionResult_={{"op",op},{"ticket",request.value("ticket")},{"source",source},{"verified",false}};
    if(request.contains("channel"))extensionResult_["channel"]=request.value("channel");
    if(defaults) {
        persistParameters(op=="save_device_defaults" ? FpgaParameterStorage::SaveDefaults : FpgaParameterStorage::RestoreDefaults);
        readAll();
        callback([this]{extensionResult_["verified"]=true;});
    } else if(op=="uart_exchange") {
        const auto data=QByteArray::fromBase64(request.value("data").toString().toLatin1());
        if(!data.contains("=?@") && data!="INQUIRE=1@" && data!="DATADEMAND=1@") {
            const int channel=request.value("channel").toInt();
            if(channel>=1 && channel<=2) {
                tec103Identified_[size_t(channel-1)]=false;++tec103Revision_[size_t(channel-1)];
            }
        }
        steps_.push_back({Kind::UartExchange});
    } else if(op=="epsilon_mailbox") {
        if(!(registers_.value(0x6204)&1)) {fail(QStringLiteral("EPSILON 命令或 RTCM 转发前请先启用 EPSILON。"));return;}
        queueEpsilonMailbox(request, false);
    } else if(op=="wms_trigger") {
        const quint32 base=0x2000+channel*0x100;
        write(base+4,0);verify(base+4,0);waitFor(base+0x54,2,0);waitFor(base+8,4,0);
        stopAndDrain();
        const quint32 mode=request.value("mode").toInt(),idle=quint32(qint64(request.value("idle").toDouble()));
        extensionResult_["mode"]=double(mode);extensionResult_["idle_q31"]=double(qint32(idle));
        write(base+0x4c,mode);verify(base+0x4c,mode);write(base+0x50,idle);verify(base+0x50,idle);
        read(base+0x54,14);
        callback([this]{extensionResult_["verified"]=true;});
    } else if(op=="pps_snapshot") {
        const quint32 base=0x2000+channel*0x100;
        read(base+0x54,14);read(base+0x30);
        auto before=std::make_shared<QMap<quint32,quint32>>();
        callback([this,before]{*before=registers_;});
        read(base+0x54,14);read(base+0x30);
        callback([this,base,before,channel] {
            bool coherent=!(registers_.value(base+0x54)&2) && !(before->value(base+0x54)&2);
            for(quint32 offset:{0x30u,0x58u,0x60u,0x7cu,0x80u})
                coherent&=before->value(base+offset)==registers_.value(base+offset);
            const auto tick=[this,base](quint32 offset){return (quint64(registers_.value(base+offset+4))<<32)|registers_.value(base+offset);};
            if(!coherent) {fail(QStringLiteral("扫描正在变化，未取得一致快照；请在扫描间隙重新读取。"));return;}
            extensionResult_["channel"]=channel;extensionResult_["pps_sequence"]=double(registers_.value(base+0x60));
            extensionResult_["status"]=double(registers_.value(base+0x54));
            extensionResult_["accepted"]=double(registers_.value(base+0x58));
            extensionResult_["completed"]=double(registers_.value(base+0x7c));extensionResult_["aborted_count"]=double(registers_.value(base+0x80));
            extensionResult_["cycle_id"]=double(registers_.value(base+0x30));
            extensionResult_["pps_tick"]=QString::number(tick(0x64));
            extensionResult_["start_tick"]=QString::number(tick(0x6c));extensionResult_["end_tick"]=QString::number(tick(0x74));
            extensionResult_["window_valid"]=registers_.value(base+0x58)!=0 && tick(0x6c)>=tick(0x64) && tick(0x74)>=tick(0x6c);
            extensionResult_["aborted"]=bool(registers_.value(base+0x54)&128);
            extensionResult_["verified"]=true;
        });
    } else if(op=="dlia_sos") {
        const quint32 base=0x5000+channel*0x100;
        stopAndDrain();read(base+0xfc);read(base+0xf8);read(base+0xc);
        callback([this,base,request] {
            const auto fs=registers_.value(base+0xfc),fc=quint32(request.value("hz").toDouble());
            const int order=request.value("order").toInt();
            const auto words=FpgaDliaSos::design(order,fs,fc);
            if(words.size()!=30) {fail(QStringLiteral("截止频率须小于实际 ADC 采样率的一半，且量化后的 SOS 必须稳定。"));return;}
            if(registers_.value(base+0xc)&0x110) {fail(QStringLiteral("DLIA 有配置或采样率错误，请先检查并清除已记录的错误。"));return;}
            const auto generation=registers_.value(base+0xf8);
            extensionResult_["sample_rate_hz"]=double(fs);extensionResult_["cutoff_hz"]=double(fc);extensionResult_["order"]=order;
            QJsonArray bank;for(auto word:words)bank.append(double(word));extensionResult_["words_q46"]=bank;
            write(base+0x60,order);verify(base+0x60,order);
            write(base+0xe0,fs);verify(base+0xe0,fs);write(base+0xe4,fc);verify(base+0xe4,fc);
            for(int i=0;i<30;++i)write(base+0x68+i*4,words[i]);
            for(int i=0;i<30;++i)verify(base+0x68+i*4,words[i]);
            waitFor(base+0xf4,0x38,0x38);
            commit(quint16(0x30+(base-0x5000)/0x100),base);
            verify(base+0xf8,generation+1u);verify(base+0x64,order);
            verify(base+0xe8,fs);verify(base+0xec,fc);verify(base+0xfc,fs);
            verify(base+0x24,0x80000000u|quint32(order));waitFor(base+0xf4,5,1);read(base+0xc);
            callback([this,base,generation] {
                if(registers_.value(base+0xc)&0x110) {fail(QStringLiteral("SOS 提交后出现配置或采样率错误。"));return;}
                extensionResult_["generation"]=double(generation+1u);extensionResult_["verified"]=true;
                persistParameters(FpgaParameterStorage::saveLast(base==0x5000 ? FpgaParameterStorage::Dlia0 : FpgaParameterStorage::Dlia1));
            });
        });
    } else if(op=="dlia_cutoff") {
        const quint32 base=0x5000+quint32(request.value("channel").toInt())*0x100;
        const quint32 hz=quint32(request.value("hz").toInt());
        if(!FpgaRates::builtinSupported(registers_.value(0x4014),hz)) {fail(QStringLiteral("当前 ADC 实际采样率不支持该内置低通档位。"));return;}
        stopAndDrain();write(base+0x58,hz);verify(base+0x58,hz);commit(quint16(0x30+(base-0x5000)/0x100),base);verify(base+0x5c,hz);read(base+0x24);
        callback([this,base,hz]{configuration_.dlia[(base-0x5000)/0x100].cutoffHz=hz;extensionResult_["verified"]=true;});
    }
    if(op=="dlia_cutoff")persistParameters(FpgaParameterStorage::saveLast(channel ? FpgaParameterStorage::Dlia1 : FpgaParameterStorage::Dlia0));
    if(op=="wms_trigger")persistParameters(FpgaParameterStorage::saveLast(FpgaParameterStorage::Wms));
    advance();
}
}





