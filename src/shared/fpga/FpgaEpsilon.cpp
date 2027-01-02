#include "shared/fpga/FpgaEpsilon.h"
#include "EpsilonProtocol.h"
#include "FpgaExtensions.h"
#include "ground/devices/FpgaInstrumentService.h"

#include <QElapsedTimer>
#include <QThread>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace VaporView
{
namespace Ground::Devices
{
EpsilonSettingsExchange makeFpgaEpsilonExchange(FpgaInstrumentCall call)
{
    return [call = std::move(call)](const std::string& command, int interval) {
        const auto data = QByteArray::fromStdString(command);
        if (command == "#freboot\r\n") {
            const auto result = call({{"op", "epsilon_mailbox"}, {"kind", FpgaExtensions::Reboot}, {"target", 0},
                {"data", QString::fromLatin1(data.toBase64())}});
            if (!result.value("ok").toBool()) throw std::runtime_error(result.value("detail").toString().toStdString());
            return result.value("verified").toBool() && result.value("navigation_resumed").toBool()
                ? std::string("navigation_resumed") : std::string();
        }
        QElapsedTimer elapsed;
        elapsed.start();
        const auto result = call({{"op", "epsilon_mailbox"}, {"kind", 0}, {"target", 0},
            {"timeout_ms", qBound(100, interval + 500, 10000)}, {"data", QString::fromLatin1(data.toBase64())}});
        if (!result.value("ok").toBool()) throw std::runtime_error(result.value("detail").toString().toStdString());
        // The mailbox can finish after only 50 ms of UART silence. Keep the
        // requested command interval on the EPSILON worker even on fast ACKs.
        const auto remaining = interval - elapsed.elapsed();
        if (remaining > 0 && command != "#fdeconfig\r\n")
            QThread::msleep(static_cast<unsigned long>(remaining));
        // Map verified stream recovery to the exchange's exit success token.
        // No parameter or save acknowledgement may be inferred from navigation.
        if (command == "#fdeconfig\r\n" && result.value("navigation_resumed").toBool())
            return std::string("*#OK\r\n");
        auto reply = QByteArray::fromBase64(result.value("data").toString().toLatin1());
        // The last navigation packet can directly precede the ASCII entry ACK.
        if (command == "#fconfig\r\n" && reply.trimmed().endsWith("\xfd*#OK") && !reply.contains("*#ERROR"))
            return std::string("*#OK\r\n");
        return reply.toStdString();
    };
}
} // namespace Ground::Devices

EpsilonConfigurationResult FpgaEpsilon::configurePacketRates(const std::map<uint8_t, int>& rates) const
{
    EpsilonConfigurationResult result;
    auto& snapshot = result.settings_snapshot;
    snapshot.group = EpsilonSettingsGroup::Communication;
    const auto ok = [](const std::string& response) {
        return response.find("OK") != std::string::npos && response.find("ERROR") == std::string::npos;
    };
    const auto matches = [](const auto& actual, const auto& rate) {
        const auto it = actual.find(rate.first);
        return it != actual.end() && it->second == rate.second;
    };
    try {
        if (ok(exchange_("#fconfig\r\n", 1500)) && !rates.empty()) {
            std::map<uint8_t, int> current;
            try {
                current = EpsilonProtocol::parseFmsgRates(exchange_("#fmsg\r\n", 500));
            } catch (...) { /* Some D4G receivers silently ignore the optional list query. */ }
            const bool querySupported = !current.empty();
            bool changed = false;
            bool accepted = true;
            for (const auto& rate : rates) {
                if (matches(current, rate)) continue;
                changed = true;
                const auto command = QStringLiteral("#fmsg %1 %2\r\n")
                    .arg(QString::number(rate.first, 16).rightJustified(2, QLatin1Char('0')).toUpper()).arg(rate.second);
                if (!EpsilonProtocol::packetRateCommandAccepted(exchange_(command.toStdString(), 1500), rate.first, rate.second)) {
                    accepted = false;
                    break;
                }
            }
            if (!changed) snapshot.readback_verified = true;
            else if (accepted && ok(exchange_("#fsave\r\n", 1500))) {
                snapshot.saved = snapshot.restart_required = true;
                if (querySupported) {
                    const auto actual = EpsilonProtocol::parseFmsgRates(exchange_("#fmsg\r\n", 1500));
                    snapshot.readback_verified = std::all_of(rates.begin(), rates.end(), [&](const auto& rate) {
                        return matches(actual, rate);
                    });
                } else {
                    // Without list support, every individual rate and the save have been acknowledged.
                    snapshot.readback_verified = true;
                }
            }
        }
    } catch (...) { /* Entry or a write can have taken effect before the timeout. */ }
    try { result.live_stream_restarted = ok(exchange_("#fdeconfig\r\n", 1500)); } catch (...) {}
    result.command_succeeded = snapshot.readback_verified && result.live_stream_restarted;
    if (!result.command_succeeded)
        result.error_message = QStringLiteral("EPSILON 包频率的应答或读回未通过；部分参数可能已写入，请重新读取。");
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::readSettings(EpsilonSettingsGroup group) const
{
    EpsilonConfigurationResult result;
    std::string error;
    result.command_succeeded = readEpsilonSettings(group, exchange_, result.settings_snapshot, error);
    result.live_stream_restarted = true;
    result.error_message = QString::fromStdString(error);
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::applySettings(const EpsilonSettingsOperation& settings) const
{
    EpsilonConfigurationResult result;
    std::string error;
    result.command_succeeded = applyEpsilonSettings(settings, exchange_, result.settings_snapshot, error);
    result.live_stream_restarted = true;
    result.error_message = QString::fromStdString(error);
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::readDgnss() const
{
    EpsilonConfigurationResult result;
    std::string error;
    result.command_succeeded = readEpsilonDgnss(exchange_, result.dgnss_snapshot, error);
    result.live_stream_restarted = true;
    result.error_message = QString::fromStdString(error);
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::applyDgnss(const EpsilonDgnssOperation& settings) const
{
    EpsilonConfigurationResult result;
    std::string error;
    result.command_succeeded = applyEpsilonDgnss(settings, exchange_, result.dgnss_snapshot, error);
    result.live_stream_restarted = true;
    result.error_message = QString::fromStdString(error);
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::rebootDevice() const
{
    EpsilonConfigurationResult result;
    try {
        result.command_succeeded = result.live_stream_restarted = exchange_("#freboot\r\n", 0) == "navigation_resumed";
        if (!result.succeeded()) result.error_message = QStringLiteral("未确认 EPSILON 重启后的导航恢复，未重试。");
    } catch (const std::exception& error) {
        result.error_message = QString::fromUtf8(error.what());
    }
    return result;
}

QString FpgaEpsilon::magneticCalibrationUnsupported()
{
    return QStringLiteral("当前 FPGA 邮箱不支持磁标定所需的持续被动接收，请通过设备原生接口执行。");
}

EpsilonConfigurationResult FpgaEpsilon::calibrateMaintenance(EpsilonMaintenanceAction action,
    EpsilonMaintenanceProgress progress, std::function<bool()> cancelled) const
{
    EpsilonConfigurationResult result;
    result.live_stream_restarted = true;
    if (action == EpsilonMaintenanceAction::Magnetic2D || action == EpsilonMaintenanceAction::Magnetic3D) {
        result.maintenance_result.action = action;
        result.maintenance_result.status = EpsilonMaintenanceStatus::Unsupported;
        result.error_message = magneticCalibrationUnsupported();
        return result;
    }
    std::string error;
    result.command_succeeded = runEpsilonMaintenance(action, [this](const std::string& command, int interval,
        const EpsilonMaintenanceWriteTrace& trace) {
        // A timeout cannot prove that the receiver did not act.
        if (trace) trace();
        return exchange_(command, interval);
    }, result.maintenance_result, error, progress, cancelled);
    result.error_message = QString::fromStdString(error);
    return result;
}

EpsilonConfigurationResult FpgaEpsilon::applyMainAntennaLeverArm(double x, double y, double z) const
{
    return applySettings({EpsilonSettingsGroup::Installation,
        {{"GNSS_L_IMU_ANT1_X", x}, {"GNSS_L_IMU_ANT1_Y", y}, {"GNSS_L_IMU_ANT1_Z", z}}});
}

EpsilonConfigurationResult FpgaEpsilon::configureRtcmPort(int port, int baud) const
{
    constexpr std::array<int, 8> rates{9600, 19200, 38400, 76800, 115200, 230400, 460800, 921600};
    const auto it = std::find(rates.begin(), rates.end(), baud);
    if (port < 2 || port > 4 || it == rates.end()) {
        EpsilonConfigurationResult result;
        result.live_stream_restarted = true;
        result.error_message = QStringLiteral("仅允许配置外接空闲端口 COMM2..4；请先确认接线和内部 GNSS 预留端口。");
        return result;
    }
    return applySettings({EpsilonSettingsGroup::Communication,
        {{"COMM_BAUD" + std::to_string(port), double(it - rates.begin() + 1)}, {"COMM_STREAM_TYP" + std::to_string(port), 3}}});
}
} // namespace VaporView
