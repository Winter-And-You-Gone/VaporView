#include "shared/session/Tec103Session.h"
#include "SkyDeviceManager.h"
#include "LogContext.h"
#include "FpgaUsbSimulator.h"
#include "ground/devices/FpgaSimulatorTrajectory.h"
#include "Sdfm300Protocol.h"
#include "TemperatureControllerProtocol.h"
#include "shared/session/UnifiedRawDat.h"
#include "FpgaExtensions.h"
#include "ground/devices/FpgaInstrumentService.h"
#include "shared/fpga/FpgaEpsilon.h"
#include "TelemetryCodec.h"
#include "ppk/ObservationStore.h"

#include "SerialBaudRateCapabilities.h"
#include "serial_port.h"

#include <QDateTime>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace VaporView
{
namespace
{
constexpr int kWaveTcpHeaderSize = 4;
constexpr int kWaveTcpFloatSize = 4;
constexpr quint32 kMaxWaveTcpPayloadBytes = 16u * 1024u * 1024u;
constexpr int kRawEventDrainBatchSize = 64;
constexpr int kMaxRtcmCorrectionPayloadBytes = 4096;
constexpr double kPi = 3.14159265358979323846;

enum class WaveTcpHeaderOrder
{
    LittleEndian,
    BigEndian,
};

quint64 nowUs()
{
    return static_cast<quint64>(QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000ULL;
}

double degToRad(double degrees)
{
    return degrees * kPi / 180.0;
}

double positiveDegrees(double degrees)
{
    double value = std::fmod(degrees, 360.0);
    if (value < 0.0)
    {
        value += 360.0;
    }
    return value;
}

int temperatureRs485BaudRateForIndex(quint16 index)
{
    switch (index)
    {
    case 0: return 4800;
    case 1: return 9600;
    case 2: return 19200;
    case 3: return 38400;
    case 4: return 57600;
    case 5: return 115200;
    case 6: return 230400;
    case 7: return 460800;
    default: return 9600;
    }
}

QVariantMap structuredLogFieldsFromStd(const DataCollector::StructuredLogFields& fields)
{
    QVariantMap result;
    for (const auto& [key, value] : fields)
    {
        result.insert(QString::fromStdString(key), QString::fromStdString(value));
    }
    return result;
}

void setQuaternionFromEuler(EpsilonData& data)
{
    const double roll = degToRad(data.roll_deg);
    const double pitch = degToRad(data.pitch_deg);
    const double yaw = degToRad(data.yaw_deg);
    const double cr = std::cos(roll * 0.5);
    const double sr = std::sin(roll * 0.5);
    const double cp = std::cos(pitch * 0.5);
    const double sp = std::sin(pitch * 0.5);
    const double cy = std::cos(yaw * 0.5);
    const double sy = std::sin(yaw * 0.5);
    data.quat_w = cr * cp * cy + sr * sp * sy;
    data.quat_x = sr * cp * cy - cr * sp * sy;
    data.quat_y = cr * sp * cy + sr * cp * sy;
    data.quat_z = cr * cp * sy - sr * sp * cy;
}

template <typename Collector>
void stopCollector(std::shared_ptr<Collector>& collector)
{
    if (collector)
    {
        collector->stop();
        collector.reset();
    }
}

QJsonObject resultItem(bool changed, bool reconfigured, const DeviceStatusItem& status)
{
    QJsonObject item;
    item["changed"] = changed;
    item["reconfigured"] = reconfigured;
    item["state"] = deviceStateName(status.state);
    item["error_code"] = static_cast<int>(status.error_code);
    return item;
}

quint32 decodeWaveTcpHeader(const char *raw, WaveTcpHeaderOrder order)
{
    const uchar *bytes = reinterpret_cast<const uchar*>(raw);
    return order == WaveTcpHeaderOrder::LittleEndian
        ? qFromLittleEndian<quint32>(bytes)
        : qFromBigEndian<quint32>(bytes);
}

bool isValidWaveTcpPayloadSize(quint32 size)
{
    return size > 0 &&
           size <= kMaxWaveTcpPayloadBytes &&
           (size % kWaveTcpFloatSize) == 0;
}

QString waveTcpHeaderOrderText(WaveTcpHeaderOrder order)
{
    return order == WaveTcpHeaderOrder::LittleEndian
        ? QStringLiteral("little-endian")
        : QStringLiteral("big-endian");
}

bool deviceEnabled(const SkyConfig& config, SkyDeviceId id)
{
    switch (id)
    {
    case SkyDeviceId::Fpga: return config.fpga.enabled;
    case SkyDeviceId::Epsilon: return config.epsilon.enabled;
    case SkyDeviceId::Ptb: return config.ptb.enabled;
    case SkyDeviceId::Hc2a: return config.hc2a.enabled;
    case SkyDeviceId::Bmp390: return config.bmp390.enabled;
    case SkyDeviceId::Sht45: return config.sht45.enabled;
    case SkyDeviceId::Lidar: return config.lidar.enabled;
    case SkyDeviceId::Tec103Remote: return config.tec103_remote.enabled;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController: return config.temperature_controller.enabled;
    case SkyDeviceId::Ai8TemperatureController: return config.ai8_temperature_controller.enabled;
    case SkyDeviceId::WaveTcp: return config.wave_tcp.enabled;
    case SkyDeviceId::All: return true;
    }
    return false;
}

bool connectionActive(DeviceState state)
{
    return state == DeviceState::Connected || state == DeviceState::Connecting ||
           state == DeviceState::Reconnecting;
}

PressureSensorProtocol pressureProtocolForSource(const QString& source)
{
    return source.trimmed().compare(QStringLiteral("bmp390"), Qt::CaseInsensitive) == 0
        ? PressureSensorProtocol::Bmp390Serial
        : PressureSensorProtocol::Ptb210;
}

HumiditySensorProtocol humidityProtocolForSource(const QString& source)
{
    return source.trimmed().compare(QStringLiteral("sht45"), Qt::CaseInsensitive) == 0
        ? HumiditySensorProtocol::Sht45Serial
        : HumiditySensorProtocol::Hc2aRoAscii;
}

SerialDeviceConfig serialConfigFromTemperatureConfig(const TemperatureControllerConfig& config)
{
    SerialDeviceConfig serial;
    serial.enabled = config.enabled;
    serial.port = config.port;
    serial.baud_rate = config.baud_rate;
    serial.frequency_hz = config.frequency_hz;
    return serial;
}

SerialDeviceConfig serialConfigFromEpsilonConfig(const EpsilonSerialConfig& config)
{
    SerialDeviceConfig serial;
    serial.enabled = config.enabled;
    serial.port = config.port;
    serial.baud_rate = config.baud_rate;
    serial.frequency_hz = kDefaultEpsilonCallbackRateHz;
    return serial;
}

void initializeSimulatedTemperatureController(TemperatureControllerData& data)
{
    if (data.valid)
    {
        return;
    }
    data = TemperatureControllerData();
    data.valid = true;
    data.controller_mode = 0;
    data.device_address = 1;
    data.rs485_baud_index = 3;
    data.overtemp_output_mode = 1;
    data.internal_temperature_c = 32.0;
    for (int i = 0; i < static_cast<int>(data.channels.size()); ++i)
    {
        TemperatureControllerChannelData& channel = data.channels[static_cast<size_t>(i)];
        channel.target_temperature_c = 25.0 + i;
        channel.measured_temperature_c = 23.0 + i;
        channel.output_enabled = false;
        channel.output_mode = 1;
        channel.max_output_percent = 70;
        channel.output_percent = 0.0;
        channel.output_current_a = 0.0;
        channel.auto_pid_mode = 0;
        channel.kp = 100;
        channel.ki = 20;
        channel.kd = 5;
        channel.overtemp_upper_c = 80.0;
        channel.overtemp_lower_c = -20.0;
        channel.temperature_slope_c_per_s = 0.0;
        channel.startup_delay_s = 3;
        channel.sensor_resistance_ohm = 10000.0;
    }
}

void initializeSimulatedAi8State(
    std::array<Ai8TemperatureControllerProtocol::ChannelParameters,
               Ai8TemperatureControllerProtocol::kChannelCount>& channels,
    std::array<Ai8TemperatureControllerProtocol::InputParameters,
               Ai8TemperatureControllerProtocol::kParameterGroupCount>& inputs,
    std::array<Ai8TemperatureControllerProtocol::OutputParameters,
               Ai8TemperatureControllerProtocol::kParameterGroupCount>& outputs,
    Ai8TemperatureControllerProtocol::GlobalParameters& global)
{
    using namespace Ai8TemperatureControllerProtocol;
    for (int index = 0; index < kChannelCount; ++index)
    {
        auto& channel = channels[static_cast<size_t>(index)];
        channel = ChannelParameters{};
        channel.setpointC = Sounding::zoneTargetsC[index];
        channel.measuredC = channel.setpointC;
        channel.proportionalBand = 10.0;
        channel.integralTimeS = 20.0;
        channel.derivativeTimeS = 5.0;
        channel.channelInputGroup = 1;
        channel.channelOutputGroupRaw = 1;
        channel.highAlarmC = 80.0;
        channel.lowAlarmC = -20.0;
        channel.displayedSetpointC = channel.setpointC;
    }
    for (int index = 0; index < kParameterGroupCount; ++index)
    {
        auto& input = inputs[static_cast<size_t>(index)];
        input = InputParameters{};
        input.inputType = 1;
        input.scaleLow = 0.0;
        input.scaleHigh = 100.0;
        input.filter = 1;
        input.channelInputGroup = 1;

        auto& output = outputs[static_cast<size_t>(index)];
        output = OutputParameters{};
        output.controlAction = 0;
        output.deviationHighAlarm = 80.0;
        output.deviationLowAlarm = -20.0;
        output.outputLowPercent = 0;
        output.outputHighPercent = 100;
        output.outputHighThreshold = 100.0;
    }
    global = GlobalParameters{};
    global.address = 1;
    global.baudRate = 19200;
    global.localInputChannelCount = kChannelCount;
    global.expansionInputChannelCount = kChannelCount;
    global.controlChannelCount = kChannelCount;
    global.controlCycleS = 1.0;
    global.runStateIsDocumented = true;
    global.decimalPoint = 1;
}

Ai8TemperatureControllerProtocol::PageData simulatedAi8Page(
    Ai8TemperatureControllerProtocol::Page page,
    const Ai8TemperatureControllerProtocol::Selection& selection,
    const std::array<Ai8TemperatureControllerProtocol::ChannelParameters,
                     Ai8TemperatureControllerProtocol::kChannelCount>& channels,
    const std::array<Ai8TemperatureControllerProtocol::InputParameters,
                     Ai8TemperatureControllerProtocol::kParameterGroupCount>& inputs,
    const std::array<Ai8TemperatureControllerProtocol::OutputParameters,
                     Ai8TemperatureControllerProtocol::kParameterGroupCount>& outputs,
    const Ai8TemperatureControllerProtocol::GlobalParameters& global)
{
    using namespace Ai8TemperatureControllerProtocol;
    PageData data;
    data.page = page;
    data.selection = selection;
    data.channel = channels[static_cast<size_t>(selection.channel - 1)];
    data.input = inputs[static_cast<size_t>(selection.inputGroup - 1)];
    data.output = outputs[static_cast<size_t>(selection.outputGroup - 1)];
    data.global = global;
    return data;
}

bool finiteAi8PageValues(const Ai8TemperatureControllerProtocol::PageData& data)
{
    using namespace Ai8TemperatureControllerProtocol;
    const auto finite = [](double value) { return std::isfinite(value); };
    return finite(data.channel.setpointC) && finite(data.channel.measuredC) &&
           finite(data.channel.proportionalBand) && finite(data.channel.integralTimeS) &&
           finite(data.channel.derivativeTimeS) && finite(data.channel.measurementOffset) &&
           finite(data.channel.manualOutputPercent) && finite(data.channel.highAlarmC) &&
           finite(data.channel.lowAlarmC) && finite(data.channel.displayedSetpointC) &&
           finite(data.input.scaleLow) && finite(data.input.scaleHigh) &&
           finite(data.input.measurementOffset) && finite(data.output.deviationHighAlarm) &&
           finite(data.output.deviationLowAlarm) && finite(data.output.hysteresis) &&
           finite(data.output.outputHighThreshold) && finite(data.output.riseSlope) &&
           finite(data.output.fallSlope) && finite(data.output.setpointLowLimit) &&
           finite(data.output.setpointHighLimit);
}

void applySimulatedAi8Changes(Ai8TemperatureControllerProtocol::PageData& page,
                             const Ai8TemperatureControllerProtocol::PageData& changes)
{
    using namespace Ai8TemperatureControllerProtocol;
    const auto apply = [&page, &changes](WriteField field, auto group, auto member) {
        if (changes.writeFields & writeFieldBit(field)) (page.*group).*member = (changes.*group).*member;
    };
    apply(WriteField::Setpoint, &PageData::channel, &ChannelParameters::setpointC);
    apply(WriteField::ProportionalBand, &PageData::channel, &ChannelParameters::proportionalBand);
    apply(WriteField::IntegralTime, &PageData::channel, &ChannelParameters::integralTimeS);
    apply(WriteField::DerivativeTime, &PageData::channel, &ChannelParameters::derivativeTimeS);
    apply(WriteField::ChannelOutputGroup, &PageData::channel, &ChannelParameters::channelOutputGroupRaw);
    apply(WriteField::ProgramNumber, &PageData::channel, &ChannelParameters::programNumber);
    apply(WriteField::WorkMode, &PageData::channel, &ChannelParameters::workMode);
    apply(WriteField::ManualOutput, &PageData::channel, &ChannelParameters::manualOutputPercent);
    apply(WriteField::HighAlarm, &PageData::channel, &ChannelParameters::highAlarmC);
    apply(WriteField::LowAlarm, &PageData::channel, &ChannelParameters::lowAlarmC);
    apply(WriteField::InputType, &PageData::input, &InputParameters::inputType);
    apply(WriteField::ScaleLow, &PageData::input, &InputParameters::scaleLow);
    apply(WriteField::ScaleHigh, &PageData::input, &InputParameters::scaleHigh);
    apply(WriteField::Filter, &PageData::input, &InputParameters::filter);
    apply(WriteField::ChannelInputGroup, &PageData::input, &InputParameters::channelInputGroup);
    apply(WriteField::MeasurementOffset, &PageData::input, &InputParameters::measurementOffset);
    apply(WriteField::CorrectionEntry, &PageData::input, &InputParameters::correctionEntry);
    apply(WriteField::ControlAction, &PageData::output, &OutputParameters::controlAction);
    apply(WriteField::DeviationHighAlarm, &PageData::output, &OutputParameters::deviationHighAlarm);
    apply(WriteField::DeviationLowAlarm, &PageData::output, &OutputParameters::deviationLowAlarm);
    apply(WriteField::Hysteresis, &PageData::output, &OutputParameters::hysteresis);
    apply(WriteField::OutputLow, &PageData::output, &OutputParameters::outputLowPercent);
    apply(WriteField::OutputHigh, &PageData::output, &OutputParameters::outputHighPercent);
    apply(WriteField::OutputHighThreshold, &PageData::output, &OutputParameters::outputHighThreshold);
    apply(WriteField::RiseSlope, &PageData::output, &OutputParameters::riseSlope);
    apply(WriteField::FallSlope, &PageData::output, &OutputParameters::fallSlope);
    apply(WriteField::SetpointLowLimit, &PageData::output, &OutputParameters::setpointLowLimit);
    apply(WriteField::SetpointHighLimit, &PageData::output, &OutputParameters::setpointHighLimit);
    apply(WriteField::AlarmReset, &PageData::output, &OutputParameters::alarmResetFlags);
    apply(WriteField::ControlChannelCount, &PageData::global, &GlobalParameters::controlChannelCount);
    apply(WriteField::ControlCycle, &PageData::global, &GlobalParameters::controlCycleS);
    apply(WriteField::ParameterLock, &PageData::global, &GlobalParameters::parameterLock);
    apply(WriteField::SampleMode, &PageData::global, &GlobalParameters::sampleMode);
    apply(WriteField::DecimalPoint, &PageData::global, &GlobalParameters::decimalPoint);
    if ((changes.writeFields & writeFieldBit(WriteField::RunState)) && changes.global.runStateWriteRequested)
    {
        page.global.runStateRaw = changes.global.runStateWriteValue;
        page.global.runStateIsDocumented = true;
    }
}

bool validAi8PageValues(const Ai8TemperatureControllerProtocol::PageData& data)
{
    using namespace Ai8TemperatureControllerProtocol;
    return finiteAi8PageValues(data) &&
           data.channel.setpointC >= -999.0 && data.channel.setpointC <= 3200.0 &&
           data.channel.proportionalBand >= 0.0 && data.channel.proportionalBand <= 3200.0 &&
           data.channel.integralTimeS >= 0.0 && data.channel.integralTimeS <= 3200.0 &&
           data.channel.derivativeTimeS >= -327.6 && data.channel.derivativeTimeS <= 327.6 &&
           data.channel.channelInputGroup >= 0 && data.channel.channelInputGroup <= 4 &&
           data.channel.channelOutputGroupRaw >= 0 && data.channel.channelOutputGroupRaw <= 4 &&
           data.channel.programNumber >= 0 && data.channel.programNumber <= 9999 &&
           data.channel.workMode >= 0 && data.channel.workMode <= 5 &&
           data.channel.manualOutputPercent >= 0.0 && data.channel.manualOutputPercent <= 100.0 &&
           data.channel.highAlarmC >= -999.0 && data.channel.highAlarmC <= 3200.0 &&
           data.channel.lowAlarmC >= -999.0 && data.channel.lowAlarmC <= 3200.0 &&
           data.input.inputType >= 0 && data.input.inputType <= 51 &&
           data.input.scaleLow >= -999.0 && data.input.scaleLow <= 3200.0 &&
           data.input.scaleHigh >= -999.0 && data.input.scaleHigh <= 3200.0 &&
           data.input.filter >= 0 && data.input.filter <= 999 &&
           data.input.channelInputGroup >= 0 && data.input.channelInputGroup <= 4 &&
           data.input.measurementOffset >= -999.0 && data.input.measurementOffset <= 3200.0 &&
           data.input.correctionEntry >= 0 && data.input.correctionEntry <= 999 &&
           data.output.controlAction >= 0 && data.output.controlAction <= 1 &&
           data.output.deviationHighAlarm >= -999.0 && data.output.deviationHighAlarm <= 3200.0 &&
           data.output.deviationLowAlarm >= -999.0 && data.output.deviationLowAlarm <= 3200.0 &&
           data.output.hysteresis >= -999.0 && data.output.hysteresis <= 3200.0 &&
           data.output.outputLowPercent >= 0 && data.output.outputLowPercent <= 100 &&
           data.output.outputHighPercent >= 0 && data.output.outputHighPercent <= 105 &&
           data.output.outputHighThreshold >= -999.0 && data.output.outputHighThreshold <= 3200.0 &&
           data.output.riseSlope >= 0.0 && data.output.riseSlope <= 3200.0 &&
           data.output.fallSlope >= 0.0 && data.output.fallSlope <= 3200.0 &&
           data.output.setpointLowLimit >= -999.0 && data.output.setpointLowLimit <= 3200.0 &&
           data.output.setpointHighLimit >= -999.0 && data.output.setpointHighLimit <= 3200.0 &&
           data.output.alarmResetFlags >= 0 && data.output.alarmResetFlags <= 31 &&
           data.global.address >= 1 && data.global.address <= 247 &&
           isSupportedBaudRate(data.global.baudRate) &&
           data.global.controlChannelCount >= 1 && data.global.controlChannelCount <= kChannelCount &&
           data.global.controlCycleS >= 0.0 && data.global.controlCycleS <= 50.0 &&
           data.global.sampleMode >= 0 && data.global.sampleMode <= 3 &&
           data.global.decimalPoint >= 0 && data.global.decimalPoint <= 3 &&
           (!data.global.runStateWriteRequested || isDocumentedRunState(data.global.runStateWriteValue));
}

bool validAi8Selection(const Ai8TemperatureControllerProtocol::Selection& selection)
{
    using namespace Ai8TemperatureControllerProtocol;
    return selection.channel >= 1 && selection.channel <= kChannelCount &&
           selection.inputGroup >= 1 && selection.inputGroup <= kParameterGroupCount &&
           selection.outputGroup >= 1 && selection.outputGroup <= kParameterGroupCount;
}

bool validAi8Page(Ai8TemperatureControllerProtocol::Page page)
{
    return static_cast<int>(page) >= static_cast<int>(Ai8TemperatureControllerProtocol::Page::Channel) &&
           static_cast<int>(page) <= static_cast<int>(Ai8TemperatureControllerProtocol::Page::Global);
}

void setAi8Error(CommandErrorCode *errorCode, QString *errorMessage,
                 CommandErrorCode code, const QString& message)
{
    if (errorCode) *errorCode = code;
    if (errorMessage) *errorMessage = message;
}

bool validTemperatureChannel(quint8 channel)
{
    return channel >= 1 && channel <= 2;
}

const std::map<uint8_t, std::vector<int>>& supportedRemoteEpsilonPacketRates()
{
    static const std::map<uint8_t, std::vector<int>> kRates = {
        {0x40, {0, 1, 2, 5, 10, 20, 50, 100, 200, 250, 500, 1000}},
        {0x41, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x42, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x50, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x53, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x59, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x5A, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x5C, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x5D, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x63, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {0x64, {0, 1, 2, 5, 10, 20, 50, 100, 250, 500}},
        {Ppk::kMsgRawSatellite, {0, 1, 2, 5, 10, 20}},
    };
    return kRates;
}

bool supportedRemoteEpsilonPacketRate(uint8_t packetId, int rateHz)
{
    const auto it = supportedRemoteEpsilonPacketRates().find(packetId);
    return it != supportedRemoteEpsilonPacketRates().end() &&
           std::find(it->second.cbegin(), it->second.cend(), rateHz) != it->second.cend();
}

bool supportedEpsilonRtcmBaud(int baudRate)
{
    return isBaudRateSupported(epsilonRtcmForwardBaudCapabilities(), baudRate);
}

CommandErrorCode parseEpsilonConfiguration(const DeviceOperationRequest& request, EpsilonPacketRatesOperation& rates,
                                            EpsilonMainAntennaLeverArmOperation& lever, EpsilonRtcmInputOperation& rtcm)
{
    if (request.operation == DeviceOperation::ConfigureEpsilonPacketRates)
    {
        if (!TelemetryCodec::parseEpsilonPacketRatesOperation(request.payload, rates) ||
            rates.output_rate_hz <= 0 || rates.output_rate_hz > 1000 ||
            rates.callback_rate_hz <= 0 || rates.callback_rate_hz > 1000 || rates.packet_rates.empty())
            return CommandErrorCode::InvalidPayload;
        for (const auto& rate : rates.packet_rates)
            if (!supportedRemoteEpsilonPacketRate(rate.first, rate.second))
                return CommandErrorCode::ConfigInvalid;
    }
    else if (request.operation == DeviceOperation::ConfigureEpsilonMainAntennaLeverArm)
    {
        if (!TelemetryCodec::parseEpsilonMainAntennaLeverArmOperation(request.payload, lever) ||
            !std::isfinite(lever.x_m) || !std::isfinite(lever.y_m) || !std::isfinite(lever.z_m) ||
            std::abs(lever.x_m) > 100 || std::abs(lever.y_m) > 100 || std::abs(lever.z_m) > 100)
            return CommandErrorCode::InvalidPayload;
    }
    else if (request.operation == DeviceOperation::ConfigureEpsilonRtcmInput)
    {
        if (!TelemetryCodec::parseEpsilonRtcmInputOperation(request.payload, rtcm) ||
            rtcm.device_port_index < 2 || rtcm.device_port_index > 5 || !supportedEpsilonRtcmBaud(rtcm.forward_baud))
            return CommandErrorCode::InvalidPayload;
    }
    else return CommandErrorCode::InvalidPayload;
    return CommandErrorCode::Ok;
}

TemperatureControllerChannelData *simulatedTemperatureChannel(TemperatureControllerData& data, quint8 channel)
{
    if (!validTemperatureChannel(channel))
    {
        return nullptr;
    }
    initializeSimulatedTemperatureController(data);
    return &data.channels[static_cast<size_t>(channel - 1)];
}

}  // namespace

SkyDeviceManager::SkyDeviceManager(QObject *parent, TelemetryTransportType telemetryTransport)
    : QObject(parent), telemetry_transport_(telemetryTransport)
{
    initializeStatuses();
    internal_serial_=std::make_unique<InternalEnvironmentSerialController>();
    connect(internal_serial_.get(),&InternalEnvironmentSerialController::stateChanged,this,
        [this](SkyDeviceId id,DeviceState state){setState(id,state,state==DeviceState::Error?quint16(CommandErrorCode::DeviceConnectFailed):0);});
    connect(internal_serial_.get(),&InternalEnvironmentSerialController::logRecordGenerated,this,
        [this](LogRecord record){record.source=QStringLiteral("SkyCore");emit logRecord(record);});
    connect(internal_serial_.get(),&InternalEnvironmentSerialController::readingUpdated,this,
        [this](const FpgaSensor::Reading& reading){
            if(config_.sensor_transport_path!=SensorTransportPath::DirectDevices)return;
            auto &status=mutableStatus(reading.source==0x43?SkyDeviceId::Bmp390:SkyDeviceId::Sht45);
            ++status.rx_count;status.last_data_time_us=nowUs();
            emit internalEnvironmentUpdated(reading);
        });
    pending_raw_events_.reset(true);
    connect(&simulate_timer_, &QTimer::timeout, this, &SkyDeviceManager::generateSimulatedData);
}

SkyDeviceManager::~SkyDeviceManager()
{
    shutdown(false);
    pending_raw_events_.close();
}

void SkyDeviceManager::publishDeviceLog(LogLevel level,
                                        const QString& category,
                                        const QString& event,
                                        const QString& message,
                                        QVariantMap fields, const char *file, const char *function, int line)
{
    fields.insert(QStringLiteral("event"), event);
    if (level >= LogLevel::Error &&
        !fields.contains(QStringLiteral("error_code")) &&
        !fields.contains(QStringLiteral("reason_code")))
    {
        fields.insert(QStringLiteral("error_code"), QStringLiteral("SKY_DEVICE_ERROR"));
    }

    LogRecord record;
    record.level = level;
    record.source = QStringLiteral("SkyCore");
    record.category = category;
    record.message = message;
    record.thread_id = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    record.fields = fields;
    if (const auto *context = currentLogContext()) {
        record.correlation_id = context->correlationId;
        record.session_id = context->sessionId;
    }
    LogService::addCallLocation(record, file, function, line);
    emit logRecord(record);
}

void SkyDeviceManager::scheduleRawEventDrain()
{
    if (raw_event_drain_scheduled_.exchange(true))
    {
        return;
    }

    QPointer<SkyDeviceManager> self(this);
    QMetaObject::invokeMethod(this, [self]() {
        if (self)
        {
            self->drainRawEvents();
        }
    }, Qt::QueuedConnection);
}

void SkyDeviceManager::enqueueRawEvent(PendingRawEvent event)
{
    const quint64 payloadBytes = static_cast<quint64>(event.payload.size());
    const auto result = pending_raw_events_.push(std::move(event), payloadBytes);
    if (result.status == BoundedByteQueue<PendingRawEvent>::PushStatus::Enqueued ||
        result.status == BoundedByteQueue<PendingRawEvent>::PushStatus::Full)
    {
        scheduleRawEventDrain();
    }
}

void SkyDeviceManager::drainRawEvents()
{
    PendingRawEvent event;
    for (int i = 0; i < kRawEventDrainBatchSize && pending_raw_events_.tryPop(&event); ++i)
    {
        switch (event.deviceId)
        {
        case SkyDeviceId::Epsilon:
            if (epsilon_.get() == event.collectorIdentity)
            {
                if(event.observationEpoch)
                {
                    emit epsilonObservationEpochReceived(event.payload);
                    break;
                }
                emit epsilonRawFrameReceived(event.timestampUs,
                                             static_cast<quint8>(event.metadata),
                                             event.serialNumber,
                                             event.payload);
            }
            break;
        case SkyDeviceId::Ptb:
            if (ptb_.get() == event.collectorIdentity)
            {
                emit ptbRawResponseReceived(event.timestampUs, event.payload);
            }
            break;
        case SkyDeviceId::Hc2a:
            if (hc2a_.get() == event.collectorIdentity)
            {
                emit hc2aRawResponseReceived(event.timestampUs, event.payload);
            }
            break;
        case SkyDeviceId::Lidar:
            if (lidar_.get() == event.collectorIdentity)
            {
                emit lidarRawFrameReceived(event.timestampUs, event.metadata, event.payload);
            }
            break;
        case SkyDeviceId::Tec103Remote:
        case SkyDeviceId::Tec103InSitu:
        case SkyDeviceId::TemperatureController:
            if ((event.deviceId == SkyDeviceId::Tec103Remote ? tec103_remote_ : temperature_controller_).get() == event.collectorIdentity)
            {
                emit laserTemperatureControllerRawResponseReceived(event.timestampUs,
                                                                   event.metadata,
                                                                   event.payload);
            }
            break;
        case SkyDeviceId::Ai8TemperatureController:
            if (ai8_temperature_controller_.get() == event.collectorIdentity)
            {
                emit systemTemperatureControllerRawResponseReceived(event.timestampUs,
                                                                    event.metadata,
                                                                    event.payload);
            }
            break;
        case SkyDeviceId::WaveTcp:
        case SkyDeviceId::All:
            break;
        }
    }

    const quint64 dropped = pending_raw_events_.droppedRecords();
    if (dropped > raw_event_drops_reported_)
    {
        publishDeviceLog(LogLevel::Warning,
                         QStringLiteral("device.raw_queue"),
                         QStringLiteral("raw_frame_queue_overloaded"),
                         QStringLiteral("原始数据帧队列已满，已丢弃部分数据。"),
                         {{QStringLiteral("reason_code"), QStringLiteral("RAW_FRAME_QUEUE_FULL")},
                          {QStringLiteral("dropped_count"),
                           static_cast<qulonglong>(dropped - raw_event_drops_reported_)},
                          {QStringLiteral("total_dropped_count"), static_cast<qulonglong>(dropped)}});
        raw_event_drops_reported_ = dropped;
    }

    raw_event_drain_scheduled_.store(false);
    if (!pending_raw_events_.empty())
    {
        scheduleRawEventDrain();
    }
}

void SkyDeviceManager::setSimulateData(bool simulate, SimulatorDataMode mode)
{
    if (simulate != simulate_data_) stopRtcmWriter();
    simulate_mode_ = mode;
    simulate_data_ = simulate;
    if (simulate_data_ && config_.sensor_transport_path == SensorTransportPath::DirectDevices)
    {
        if (!simulate_timer_.isActive()) sounding_clock_.start();
        simulate_timer_.start(100);
    }
    else
    {
        simulate_timer_.stop();
    }
}

void SkyDeviceManager::loadConfig(const SkyConfig& config)
{
    disconnectAll(false);
    stopRtcmWriter();
    config_ = config;
    config_.normalizeEnvironmentalDevices();
    for (const auto id : {SkyDeviceId::Fpga, SkyDeviceId::Epsilon, SkyDeviceId::Ptb,
                         SkyDeviceId::Hc2a, SkyDeviceId::Lidar, SkyDeviceId::TemperatureController, SkyDeviceId::Tec103Remote,
                         SkyDeviceId::Ai8TemperatureController, SkyDeviceId::WaveTcp,
                         SkyDeviceId::Bmp390, SkyDeviceId::Sht45}) {
        mutableStatus(id) = {id, deviceEnabled(config_, id) ? DeviceState::Disconnected : DeviceState::Disabled};
    }
    simulated_epsilon_packet_rates_ = config_.epsilon.packet_rates;
}

const SkyConfig& SkyDeviceManager::config() const
{
    return config_;
}

void SkyDeviceManager::setFpgaTransportForTesting(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport)
{
    if (fpga_backend_) { fpga_backend_->shutdown(); fpga_backend_.reset(); }
    fpga_test_transport_ = std::move(transport);
}

void SkyDeviceManager::setFpgaSimulationEnabled(bool enabled)
{
    if (fpga_backend_) { fpga_backend_->shutdown(); fpga_backend_.reset(); }
    simulate_fpga_ = enabled;
}

QJsonObject SkyDeviceManager::fpgaStatus() const
{
    auto document = fpga_backend_ ? fpga_backend_->statusDocument() : QJsonObject{{"version",1},{"connected",false},{"ready",false},
        {"busy",false},{"detail",config_.fpga.enabled ? QStringLiteral("FPGA disconnected") : QStringLiteral("FPGA disabled")},
        {"configuration",config_.fpga.configuration.toJson()},
        {"registers",QJsonObject{}},{"archived_records",QStringLiteral("0")}};
    if (simulate_fpga_ || (simulate_data_ && config_.sensor_transport_path == SensorTransportPath::FpgaRelay)) {
        document["simulation"] = true;
        document["detail"] = QStringLiteral("FPGA 协议模拟 · ") + document.value("detail").toString();
    }
    return document;
}

void SkyDeviceManager::ensureFpgaBackend()
{
    if (fpga_backend_) return;
    auto transport = std::move(fpga_test_transport_);
    if (!transport && (simulate_fpga_ || simulate_data_)) {
        transport = Ground::Devices::makeFpgaUsbSimulator(nullptr, Ground::Devices::FpgaSimulatorStartup::Idle,
            Ground::Devices::FpgaSimulatorFirmware::SkySimulation, simulate_mode_);
    }
    fpga_backend_ = std::make_unique<SkyFpgaBackend>(std::move(transport), telemetry_transport_);
    fpga_backend_->setPreviewConfiguration(config_);
    fpga_backend_->setConfiguration(config_.fpga.configuration);
    connect(fpga_backend_.get(),&SkyFpgaBackend::tec103PortRequested,this,[this](int port,bool enabled) {
        const int bit=1<<port;
        auto& mask=config_.fpga.tec103StartupPorts;
        if (bool(mask&bit)==enabled) return;
        mask=enabled ? mask|bit : mask&~bit;
        emit fpgaConfigurationApplied();
    });
    const QPointer<SkyFpgaBackend> backend(fpga_backend_.get());
    const auto currentBackend = [this, backend] {
        return backend && backend.data() == fpga_backend_.get() && config_.fpga.enabled;
    };
    const auto activeRelay = [this, currentBackend] {
        return currentBackend() && config_.sensor_transport_path == SensorTransportPath::FpgaRelay;
    };
    connect(fpga_backend_.get(), &SkyFpgaBackend::statusChanged, this, [this, currentBackend](QJsonObject document) {
        if (!currentBackend()) return;
        const bool ready = document.value("ready").toBool();
        setState(SkyDeviceId::Fpga, document.value("busy").toBool() ? DeviceState::Connecting :
            ready ? DeviceState::Connected : document.value("connected").toBool() ? DeviceState::Error : DeviceState::Disconnected);
        if (!ready && config_.sensor_transport_path == SensorTransportPath::FpgaRelay)
            invalidateFpgaMeasurements();
        emit fpgaStatusChanged(document);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::observationEpochReceived, this,
            [this, activeRelay](const QByteArray& epoch) {
        if (activeRelay()) emit epsilonObservationEpochReceived(epoch);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::measurementUpdated, this,
            [this, activeRelay](const FpgaSensor::AdaptedMeasurements& measurement) {
        if (activeRelay()) acceptFpgaMeasurement(measurement);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::temperatureDataUpdated, this,
            [this, activeRelay](const TemperatureControllerData& data) {
        if (!activeRelay()) return;
        handleTemperatureControllerData(data);
        if(fpgaStatus().value("tec103_connected").toBool())
            setState(SkyDeviceId::TemperatureController,data.valid?DeviceState::Connected:DeviceState::Error);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::temperatureConnectionChanged, this,
            [this, activeRelay](bool connected, const QString&) {
        if (activeRelay())
            setState(SkyDeviceId::TemperatureController,connected?DeviceState::Connected:DeviceState::Disconnected);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::waveformUpdated, this,
            [this, activeRelay](const FpgaWave::CompletedStream& stream) {
        if (activeRelay()) emit fpgaWaveformUpdated(stream);
    });
    connect(fpga_backend_.get(), &SkyFpgaBackend::harmonicCycleReady, this, &SkyDeviceManager::fpgaHarmonicCycleReady, Qt::DirectConnection);
    connect(this, &SkyDeviceManager::recordingRawRequested, fpga_backend_.get(), &SkyFpgaBackend::recordingRawRequested);
    connect(fpga_backend_.get(), &SkyFpgaBackend::adcCycleReady, this, &SkyDeviceManager::fpgaAdcCycleReady, Qt::DirectConnection);
    connect(fpga_backend_.get(), &SkyFpgaBackend::rawFrame, this, &SkyDeviceManager::fpgaRawFrameReceived, Qt::DirectConnection);
    connect(fpga_backend_.get(), &SkyFpgaBackend::rawCommand, this, &SkyDeviceManager::fpgaRawCommandReceived, Qt::DirectConnection);
    connect(fpga_backend_.get(), &SkyFpgaBackend::rawUsbBytes, this, &SkyDeviceManager::fpgaRawUsbBytesReceived, Qt::DirectConnection);
    connect(fpga_backend_.get(), &SkyFpgaBackend::snapshot, this, &SkyDeviceManager::fpgaSnapshotReceived, Qt::DirectConnection);
    connect(fpga_backend_.get(), &SkyFpgaBackend::logRecord, this, &SkyDeviceManager::logRecord);
}

void SkyDeviceManager::submitFpgaControl(QJsonObject operation, SkyFpgaBackend::Completion completion, const QString& correlationId, const QString& sessionId)
{
    if (!config_.fpga.enabled) { completion(CommandErrorCode::ConfigInvalid, QStringLiteral("Enable fpga.enabled in Sky config first."), fpgaStatus()); return; }
    ensureFpgaBackend();
    // Configuration/USB selection comes from the request only when explicitly present.
    if (operation.value("op").toString() == "connect") {
        if (!operation.contains("locator")) operation["locator"] = config_.fpga.locator;
        if (!operation.contains("backend")) operation["backend"] = config_.fpga.configuration.backend;
    }
    fpga_backend_->submit(operation, [this, operation, completion = std::move(completion)](CommandErrorCode code, QString error, QJsonObject document) {
        const auto op = operation.value("op").toString();
        const bool applied = op == "configure" || (op == "acquisition" && document.value("operation_result").toObject().value("wms_applied").toBool());
        if (code == CommandErrorCode::Ok && (applied || op == "sensor" || op == "sensor_config")) {
            const auto configuration = document.value("configuration").toObject();
            if (!configuration.isEmpty() && (applied || configuration != config_.fpga.configuration.toJson())) {
                config_.fpga.configuration = FpgaControlConfig::fromJson(configuration);
                emit fpgaConfigurationApplied();
            }
        }
        if (simulate_fpga_ || (simulate_data_ && config_.sensor_transport_path == SensorTransportPath::FpgaRelay)) document["simulation"] = true;
        completion(code, error, document);
    }, correlationId, sessionId,config_.fpga.tec103StartupPorts);
}

void SkyDeviceManager::invalidateFpgaMeasurements()
{
    fpga_display_position_.reset();
    fpga_position_valid_ = fpga_velocity_valid_ = false;
    fpga_position_time_us_ = fpga_velocity_time_us_ = 0;
    for (auto id : {SkyDeviceId::Epsilon,SkyDeviceId::Ptb,SkyDeviceId::Hc2a,SkyDeviceId::Lidar,SkyDeviceId::TemperatureController,SkyDeviceId::Ai8TemperatureController,SkyDeviceId::WaveTcp}) {
        invalidateDeviceData(id);
        setState(id, deviceEnabled(config_, id) ? DeviceState::Disconnected : DeviceState::Disabled);
    }
    latest_ai8_temperature_controller_.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
}

void SkyDeviceManager::acceptFpgaMeasurement(const FpgaSensor::AdaptedMeasurements& m)
{
    if (config_.sensor_transport_path != SensorTransportPath::FpgaRelay ||
        !fpgaStatus().value("ready").toBool()) return;
    const auto& r = m.reading;
    const bool valid = r.validity.structure && r.validity.crc && r.validity.deviceOnline && r.validity.measurement;
    const auto timestamp = std::chrono::steady_clock::now();
    if (r.kind == FpgaSensor::SensorKind::Ptb210 && r.source == 0x40) {
        PtbData data; if (valid && r.pressurePa) { data.pressure_hpa = *r.pressurePa/100.; data.valid=true; data.timestamp=timestamp; }
        setState(SkyDeviceId::Ptb, valid ? DeviceState::Connected : DeviceState::Error); handlePtbData(data);
    } else if (r.kind == FpgaSensor::SensorKind::Hc2a) {
        Hc2aData data;if(valid && r.temperatureC && r.humidityPct) {
            data.temperature=*r.temperatureC;data.humidity=*r.humidityPct;data.valid=true;data.timestamp=timestamp;
        }
        setState(SkyDeviceId::Hc2a,valid?DeviceState::Connected:DeviceState::Error);handleHc2aData(data);
    } else if (r.kind == FpgaSensor::SensorKind::Sdfm300) {
        LidarData data; if (valid && r.distanceMm) { data.distance_m=*r.distanceMm/1000.;data.valid=true;data.timestamp=timestamp; }
        setState(SkyDeviceId::Lidar, valid ? DeviceState::Connected : DeviceState::Error); handleLidarData(data);
    } else if (r.kind == FpgaSensor::SensorKind::Epsilon || r.kind == FpgaSensor::SensorKind::Bt982) {
        EpsilonData data = m.epsilon.value_or(EpsilonData{});
        fpga_display_position_ = m.epsilonDisplayPosition;
        fpga_position_valid_=m.epsilonPositionTime.has_value();
        fpga_velocity_valid_=m.epsilonVelocityTime.has_value();
        const auto measurementTimeUs=[&](const auto& time) -> quint64 {
            if(!time)return 0;
            const auto age=std::chrono::duration_cast<std::chrono::microseconds>(timestamp-*time).count();
            const auto now=nowUs();
            return age>=0 && quint64(age)<now?now-quint64(age):0;
        };
        fpga_position_time_us_=measurementTimeUs(m.epsilonPositionTime);
        fpga_velocity_time_us_=measurementTimeUs(m.epsilonVelocityTime);
        data.timestamp=timestamp; data.valid=data.valid && (valid || r.kind==FpgaSensor::SensorKind::Bt982);
        if (!m.epsilonStatusFresh) data.filter_status_bits &= ~quint16(0xf);
        if (!fpga_position_valid_) data.latitude_deg=data.longitude_deg=data.height_m=std::numeric_limits<double>::quiet_NaN();
        if (!fpga_velocity_valid_) data.vel_n_mps=data.vel_e_mps=data.vel_d_mps=std::numeric_limits<float>::quiet_NaN();
        setState(SkyDeviceId::Epsilon, data.valid ? DeviceState::Connected : DeviceState::Error); handleEpsilonData(data);
    } else if (r.kind == FpgaSensor::SensorKind::Ai8) {
        if (m.ai8Live) {
            setState(SkyDeviceId::Ai8TemperatureController, m.ai8Live->mainStatusValid ? DeviceState::Connected : DeviceState::Error);
            handleAi8TemperatureControllerData(*m.ai8Live);
        }
    }
    fpga_status_.rx_count++; fpga_status_.last_data_time_us=nowUs();
    emit fpgaSensorUpdated(r);
}

bool SkyDeviceManager::connectDevice(SkyDeviceId id, CommandErrorCode *errorCode, const QString& correlationId, const QString& sessionId)
{
    ScopedLogContext scope({correlationId, sessionId});
    if (id == SkyDeviceId::Fpga || config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        if (id != SkyDeviceId::Fpga && id != SkyDeviceId::All) {
            if (errorCode) *errorCode = CommandErrorCode::UnknownCommand; return false;
        }
        if (!config_.fpga.enabled) { if (errorCode) *errorCode = CommandErrorCode::ConfigInvalid; return false; }
        ensureFpgaBackend();
        QPointer<SkyDeviceManager> self(this);
        submitFpgaControl({{"op","connect"},{"locator",config_.fpga.locator},{"backend",config_.fpga.configuration.backend}},
                          [self, correlationId, sessionId](CommandErrorCode code, const QString& detail, QJsonObject) {
            if (!self) return;
            ScopedLogContext scope({correlationId, sessionId});
            const bool succeeded = code == CommandErrorCode::Ok;
            self->publishDeviceLog(succeeded ? LogLevel::Info : LogLevel::Warning,
                                   QStringLiteral("device.fpga"),
                                   QStringLiteral("fpga_async_connection_result"),
                                   succeeded ? QStringLiteral("FPGA 异步连接已完成。")
                                             : QStringLiteral("FPGA 异步连接未完成，请核对设备状态。"),
                                   {{QStringLiteral("result_code"), static_cast<int>(code)},
                                    {QStringLiteral("detail"), detail}});
        }, correlationId, sessionId);
        // Connecting is asynchronous; this return only schedules startup, never a remote command ACK.
        if (errorCode) *errorCode = CommandErrorCode::Ok; return true;
    }
    if (id == SkyDeviceId::All)
    {
        connectAll(correlationId,sessionId);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    DeviceStatusItem& statusItem = mutableStatus(id);
    if (statusItem.state == DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceAlreadyConnected;
        return false;
    }

    if (!deviceEnabled(config_, id))
    {
        invalidateDeviceData(id);
        setState(id, DeviceState::Disabled);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }

    if (simulate_data_)
    {
        setState(id, DeviceState::Connected);
        if (id == SkyDeviceId::Epsilon)
        {
            simulated_epsilon_packet_rates_ = config_.epsilon.packet_rates;
        }
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }

    if (id == SkyDeviceId::WaveTcp)
    {
        return connectWaveTcp(errorCode);
    }

    if (id == SkyDeviceId::Tec103Remote)
        return connectSerialCollector(id, serialConfigFromTemperatureConfig(config_.tec103_remote), errorCode);
    if (id == SkyDeviceId::TemperatureController || id == SkyDeviceId::Tec103InSitu)
    {
        return connectSerialCollector(id, serialConfigFromTemperatureConfig(config_.temperature_controller), errorCode);
    }

    if (id == SkyDeviceId::Ai8TemperatureController)
    {
        return connectSerialCollector(id, serialConfigFromTemperatureConfig(config_.ai8_temperature_controller), errorCode);
    }

    if(id==SkyDeviceId::Bmp390||id==SkyDeviceId::Sht45) {
        internal_serial_->configure(id,id==SkyDeviceId::Bmp390?config_.bmp390:config_.sht45);
        const bool accepted=internal_serial_->connectDevice(id,correlationId,sessionId);
        if(errorCode)*errorCode=accepted?CommandErrorCode::Ok:CommandErrorCode::DeviceConnectFailed;
        return accepted;
    }
    return connectSerialCollector(id, serialConfigFor(id), errorCode);
}

bool SkyDeviceManager::disconnectDevice(SkyDeviceId id, CommandErrorCode *errorCode)
{
    return disconnectDeviceInternal(id, errorCode, true);
}

bool SkyDeviceManager::disconnectDeviceInternal(SkyDeviceId id,
                                                CommandErrorCode *errorCode,
                                                bool publishLog)
{
    if (id == SkyDeviceId::All)
    {
        disconnectAll(publishLog);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    const DeviceStatusItem previousStatus = status(id);
    const bool shouldPublishDisconnectLog =
        previousStatus.state != DeviceState::Disconnected &&
        previousStatus.state != DeviceState::Disabled;
    switch (id)
    {
    case SkyDeviceId::Fpga:
        if (fpga_backend_) { fpga_backend_->shutdown(); fpga_backend_.reset(); }
        if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay)
            invalidateFpgaMeasurements();
        break;
    case SkyDeviceId::Bmp390:
    case SkyDeviceId::Sht45:
        internal_serial_->disconnectDevice(id);break;
    case SkyDeviceId::Epsilon:
        stopCollector(epsilon_);
        break;
    case SkyDeviceId::Ptb:
        stopCollector(ptb_);
        break;
    case SkyDeviceId::Hc2a:
        stopCollector(hc2a_);
        break;
    case SkyDeviceId::Lidar:
        stopCollector(lidar_);
        break;
    case SkyDeviceId::Tec103Remote:
        stopCollector(tec103_remote_);
        break;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController:
        stopCollector(temperature_controller_);
        break;
    case SkyDeviceId::Ai8TemperatureController:
        stopCollector(ai8_temperature_controller_);
        break;
    case SkyDeviceId::WaveTcp:
    {
        const quint64 generation = wave_connection_generation_ + 1;
        QPointer<SkyDeviceManager> self(this);
        disconnectWaveTcp();
        if (!self || wave_connection_generation_ != generation)
            return false;
        break;
    }
    case SkyDeviceId::All:
        break;
    }
    invalidateDeviceData(id);
    const quint64 waveGeneration = wave_connection_generation_;
    QPointer<SkyDeviceManager> self(this);
    setState(id, deviceEnabled(config_, id) ? DeviceState::Disconnected : DeviceState::Disabled);
    if (!self || (id == SkyDeviceId::WaveTcp && wave_connection_generation_ != waveGeneration))
        return false;
    if (publishLog && shouldPublishDisconnectLog)
    {
        publishDeviceLog(LogLevel::Info,
                         QStringLiteral("device.connection"),
                         QStringLiteral("device_disconnected"),
                         QStringLiteral("设备已断开，缓存数据已失效。"),
                         {{QStringLiteral("device_id"), skyDeviceIdName(id)}});
    }
    if (errorCode) *errorCode = CommandErrorCode::Ok;
    return true;
}

bool SkyDeviceManager::reconnectDevice(SkyDeviceId id, CommandErrorCode *errorCode, const QString& correlationId, const QString& sessionId)
{
    ScopedLogContext scope({correlationId, sessionId});
    if (id == SkyDeviceId::All)
    {
        reconnectAll(correlationId,sessionId);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    setState(id, DeviceState::Reconnecting);
    disconnectDevice(id);
    return connectDevice(id, errorCode, correlationId, sessionId);
}

void SkyDeviceManager::connectAll(const QString& correlationId, const QString& sessionId)
{
    ScopedLogContext scope({correlationId, sessionId});
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay)
    {
        connectDevice(SkyDeviceId::Fpga, nullptr, correlationId, sessionId);
        return;
    }
    for (SkyDeviceId id : {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a, SkyDeviceId::Lidar, SkyDeviceId::TemperatureController, SkyDeviceId::Tec103Remote, SkyDeviceId::Ai8TemperatureController, SkyDeviceId::WaveTcp, SkyDeviceId::Bmp390, SkyDeviceId::Sht45})
    {
        if (deviceEnabled(config_, id))
        {
            CommandErrorCode ignored = CommandErrorCode::Ok;
            connectDevice(id, &ignored, correlationId, sessionId);
        }
        else
        {
            setState(id, DeviceState::Disabled);
        }
    }
}

void SkyDeviceManager::disconnectAll(bool publishLogs)
{
    if (fpga_backend_) disconnectDeviceInternal(SkyDeviceId::Fpga, nullptr, publishLogs);
    disconnectDeviceInternal(SkyDeviceId::Bmp390,nullptr,publishLogs);
    disconnectDeviceInternal(SkyDeviceId::Sht45,nullptr,publishLogs);
    for (SkyDeviceId id : {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a, SkyDeviceId::Lidar, SkyDeviceId::TemperatureController, SkyDeviceId::Tec103Remote, SkyDeviceId::Ai8TemperatureController, SkyDeviceId::WaveTcp})
    {
        disconnectDeviceInternal(id, nullptr, publishLogs);
    }
}

void SkyDeviceManager::reconnectAll(const QString& correlationId, const QString& sessionId)
{
    ScopedLogContext scope({correlationId, sessionId});
    disconnectAll();
    connectAll(correlationId,sessionId);
}

void SkyDeviceManager::shutdown(bool publishLogs)
{
    if (epsilon_worker_) {
        epsilon_worker_->requestInterruption();
        epsilon_worker_->wait();
        epsilon_worker_.reset();
    }
    if (ai8_page_worker_) {
        ai8_page_worker_->requestInterruption();
        ai8_page_worker_->wait();
    }
    simulate_timer_.stop();
    simulate_data_ = false;
    disconnectAll(publishLogs);
    stopRtcmWriter();
}

DeviceStatusItem SkyDeviceManager::status(SkyDeviceId id) const
{
    switch (id)
    {
    case SkyDeviceId::Bmp390: return bmp390_status_;
    case SkyDeviceId::Sht45: return sht45_status_;
    case SkyDeviceId::Fpga: return fpga_status_;
    case SkyDeviceId::Epsilon:
        return epsilon_status_;
    case SkyDeviceId::Ptb:
        return ptb_status_;
    case SkyDeviceId::Hc2a:
        return hc2a_status_;
    case SkyDeviceId::Lidar:
        return lidar_status_;
    case SkyDeviceId::Tec103Remote: return tec103_remote_status_;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController:
        return temperature_controller_status_;
    case SkyDeviceId::Ai8TemperatureController:
        return ai8_temperature_controller_status_;
    case SkyDeviceId::WaveTcp:
        return wave_tcp_status_;
    case SkyDeviceId::All:
        break;
    }
    return {};
}

QVector<DeviceStatusItem> SkyDeviceManager::allStatuses() const
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay)
    {
        return {fpga_status_,epsilon_status_,ptb_status_,hc2a_status_,lidar_status_,temperature_controller_status_,ai8_temperature_controller_status_,wave_tcp_status_};
    }
    auto inSitu = temperature_controller_status_;
    inSitu.device_id = SkyDeviceId::Tec103InSitu;
    return {epsilon_status_, ptb_status_, hc2a_status_, lidar_status_, inSitu, tec103_remote_status_, ai8_temperature_controller_status_, wave_tcp_status_,bmp390_status_,sht45_status_};
}

ApplyConfigResult SkyDeviceManager::applyConfig(const SkyConfig& requestedConfig, const QString& correlationId, const QString& sessionId)
{
    ScopedLogContext scope({correlationId, sessionId});
    auto newConfig = requestedConfig;
    newConfig.normalizeEnvironmentalDevices();
    ApplyConfigResult result;
    const SkyConfig oldConfig = config_;
    const SkyConfigDiff diff = oldConfig.diff(newConfig);
    auto previousFpga = oldConfig.fpga.configuration.toJson();
    auto desiredFpga = newConfig.fpga.configuration.toJson();
    previousFpga.remove("pressureSource"); desiredFpga.remove("pressureSource");
    const bool selectionOnly = oldConfig.fpga.enabled == newConfig.fpga.enabled &&
        oldConfig.fpga.locator == newConfig.fpga.locator && previousFpga == desiredFpga;
    const bool resetFpga = diff.fpga_changed && !selectionOnly;
    const bool reconnectFpga = resetFpga && !diff.sensor_transport_path_changed &&
        newConfig.fpga.enabled && connectionActive(fpga_status_.state);
    if (diff.sensor_transport_path_changed)
    {
        disconnectAll(false);
        stopRtcmWriter();
    }
    else if (resetFpga && fpga_backend_)
    {
        disconnectDeviceInternal(SkyDeviceId::Fpga, nullptr, false);
    }
    config_ = newConfig;
    if (fpga_backend_) fpga_backend_->setPreviewConfiguration(config_);
    if (resetFpga || diff.sensor_transport_path_changed)
    {
        fpga_status_ = {SkyDeviceId::Fpga, config_.fpga.enabled ? DeviceState::Disconnected : DeviceState::Disabled};
        emit deviceStatusChanged(SkyDeviceId::Fpga, status(SkyDeviceId::Fpga));
        emit fpgaStatusChanged(fpgaStatus());
    }
    if (diff.sensor_transport_path_changed && simulate_data_)
        setSimulateData(true, simulate_mode_);

    if (diff.sensor_transport_path_changed ||
        (newConfig.sensor_transport_path == SensorTransportPath::FpgaRelay && !connectionActive(fpga_status_.state)))
    {
        for (const auto id : {SkyDeviceId::Epsilon, SkyDeviceId::Ptb, SkyDeviceId::Hc2a,
                              SkyDeviceId::Lidar, SkyDeviceId::TemperatureController, SkyDeviceId::Tec103Remote,
                              SkyDeviceId::Ai8TemperatureController, SkyDeviceId::WaveTcp,
                              SkyDeviceId::Bmp390, SkyDeviceId::Sht45})
        {
            setState(id, deviceEnabled(config_, id) ? DeviceState::Disconnected : DeviceState::Disabled);
        }
    }
    if (reconnectFpga) connectDevice(SkyDeviceId::Fpga, nullptr, correlationId, sessionId);

    if (newConfig.sensor_transport_path == SensorTransportPath::FpgaRelay)
    {
        if (fpga_backend_) fpga_backend_->setConfiguration(config_.fpga.configuration);
        if (oldConfig.fpga.configuration.pressureSource != newConfig.fpga.configuration.pressureSource) {
            latest_ptb_ = {}; invalidateDeviceData(SkyDeviceId::Ptb);
        }
        if (diff.epsilon_rtcm_changed || diff.sensor_transport_path_changed) stopRtcmWriter();
        // Persist desired config only; hardware writes require the verified asynchronous FPGA operation.
        result.json = {{"success",true},
                       {"fpga_pending",newConfig.fpga.enabled},
                       {"sensor_transport_path",sensorTransportPathToString(newConfig.sensor_transport_path)}};
        return result;
    }
    if (diff.sensor_transport_path_changed)
    {
        result.json = {{"success", true},
                       {"sensor_transport_path", sensorTransportPathToString(newConfig.sensor_transport_path)}};
        return result;
    }

    auto reconfigureDevice = [this, &result, &correlationId, &sessionId](SkyDeviceId id, bool changed) {
        if (!changed) return false;

        const bool reconnect = deviceEnabled(config_, id) && connectionActive(status(id).state);
        disconnectDevice(id);
        if (reconnect)
        {
            CommandErrorCode connectError = CommandErrorCode::Ok;
            if (!connectDevice(id, &connectError, correlationId, sessionId))
            {
                result.success = false;
                if (result.error_code == CommandErrorCode::Ok)
                    result.error_code = connectError;
            }
        }
        return true;
    };

    const bool epsilonReconfigured = reconfigureDevice(SkyDeviceId::Epsilon, diff.epsilon_changed);
    const bool ptbReconfigured = reconfigureDevice(SkyDeviceId::Ptb, diff.ptb_changed);
    const bool hc2aReconfigured = reconfigureDevice(SkyDeviceId::Hc2a, diff.hc2a_changed);
    reconfigureDevice(SkyDeviceId::Bmp390, diff.bmp390_changed);
    reconfigureDevice(SkyDeviceId::Sht45, diff.sht45_changed);
    const bool lidarReconfigured = reconfigureDevice(SkyDeviceId::Lidar, diff.lidar_changed);
    const bool temperatureControllerReconfigured = reconfigureDevice(SkyDeviceId::TemperatureController, diff.temperature_controller_changed);
    const bool remoteTecReconfigured = reconfigureDevice(SkyDeviceId::Tec103Remote, diff.tec103_remote_changed);
    const bool ai8TemperatureControllerReconfigured = reconfigureDevice(SkyDeviceId::Ai8TemperatureController, diff.ai8_temperature_controller_changed);
    const bool waveEndpointChanged = oldConfig.wave_tcp.enabled != newConfig.wave_tcp.enabled ||
        oldConfig.wave_tcp.host != newConfig.wave_tcp.host || oldConfig.wave_tcp.port != newConfig.wave_tcp.port;
    const bool waveReconfigured = reconfigureDevice(SkyDeviceId::WaveTcp, waveEndpointChanged);
    if (diff.epsilon_rtcm_changed)
    {
        stopRtcmWriter();
    }

    bool epsilonPacketRatesApplied = false;
    bool epsilonPacketRatesPending = false;
    QString epsilonPacketRatesError;
    if (diff.epsilon_packet_rates_changed)
    {
        bool packetRatesSupported = true;
        for (const auto& entry : config_.epsilon.packet_rates)
        {
            if (!supportedRemoteEpsilonPacketRate(entry.first, entry.second))
            {
                packetRatesSupported = false;
                break;
            }
        }
        if (!packetRatesSupported)
        {
            epsilonPacketRatesError = QStringLiteral("EPSILON packet id or rate is unsupported.");
            result.success = false;
            result.error_code = CommandErrorCode::ConfigInvalid;
        }
        else if (!config_.epsilon.enabled || epsilon_status_.state != DeviceState::Connected)
        {
            epsilonPacketRatesPending = true;
        }
        else
        {
            EpsilonPacketRatesOperation operation;
            operation.packet_rates = config_.epsilon.packet_rates;
            int maxPacketRateHz = 0;
            for (const auto& entry : operation.packet_rates)
            {
                maxPacketRateHz = std::max(maxPacketRateHz, entry.second);
            }
            const int callbackRateHz = maxPacketRateHz > 0
                ? maxPacketRateHz
                : static_cast<int>(kDefaultEpsilonCallbackRateHz);
            operation.output_rate_hz = callbackRateHz;
            operation.callback_rate_hz = callbackRateHz;
            CommandErrorCode packetRateError = CommandErrorCode::Ok;
            epsilonPacketRatesApplied = configureEpsilonPacketRates(
                operation, &packetRateError, &epsilonPacketRatesError, false);
            if (!epsilonPacketRatesApplied)
            {
                result.success = false;
                if (result.error_code == CommandErrorCode::Ok)
                {
                    result.error_code = packetRateError;
                }
            }
        }
    }

    QJsonObject devices;
    devices["epsilon"] = resultItem(diff.epsilon_changed, epsilonReconfigured, epsilon_status_);
    devices["ptb"] = resultItem(diff.ptb_changed, ptbReconfigured, ptb_status_);
    devices["hc2a"] = resultItem(diff.hc2a_changed, hc2aReconfigured, hc2a_status_);
    devices["lidar"] = resultItem(diff.lidar_changed, lidarReconfigured, lidar_status_);
    devices["temperature_controller"] = resultItem(diff.temperature_controller_changed, temperatureControllerReconfigured, temperature_controller_status_);
    devices["tec103_remote"] = resultItem(diff.tec103_remote_changed, remoteTecReconfigured, tec103_remote_status_);
    devices["ai8_temperature_controller"] = resultItem(diff.ai8_temperature_controller_changed, ai8TemperatureControllerReconfigured, ai8_temperature_controller_status_);
    devices["wave_tcp"] = resultItem(diff.wave_tcp_changed, waveReconfigured, wave_tcp_status_);

    QJsonObject telemetry;
    telemetry["changed"] = diff.telemetry_changed;
    telemetry["timers_updated"] = diff.telemetry_changed;

    QJsonObject epsilonRtcm;
    epsilonRtcm["changed"] = diff.epsilon_rtcm_changed;
    epsilonRtcm["enabled"] = config_.epsilon_rtcm.enabled;
    epsilonRtcm["device_port_index"] = config_.epsilon_rtcm.device_port_index;
    epsilonRtcm["forward_port"] = config_.epsilon_rtcm.forward_port;
    epsilonRtcm["baud"] = config_.epsilon_rtcm.baud_rate;

    QJsonObject epsilonPacketRates;
    epsilonPacketRates["changed"] = diff.epsilon_packet_rates_changed;
    epsilonPacketRates["applied"] = epsilonPacketRatesApplied;
    epsilonPacketRates["pending"] = epsilonPacketRatesPending;
    if (!epsilonPacketRatesError.isEmpty())
    {
        epsilonPacketRates["error"] = epsilonPacketRatesError;
    }

    result.json["success"] = result.success;
    result.json["error_code"] = static_cast<int>(result.error_code);
    result.json["error"] = commandErrorCodeText(result.error_code);
    result.json["devices"] = devices;
    result.json["telemetry"] = telemetry;
    result.json["epsilon_rtcm"] = epsilonRtcm;
    result.json["epsilon_packet_rates"] = epsilonPacketRates;
    return result;
}

bool SkyDeviceManager::setPeakSearchRange(quint32 startIndex, quint32 endIndex, CommandErrorCode *errorCode)
{
    if (startIndex > static_cast<quint32>(std::numeric_limits<int>::max()) ||
        endIndex > static_cast<quint32>(std::numeric_limits<int>::max()) ||
        (endIndex > 0 && endIndex <= startIndex))
    {
        if (errorCode) *errorCode = CommandErrorCode::ConfigInvalid;
        return false;
    }
    config_.wave_tcp.peak_search_start_index = static_cast<int>(startIndex);
    config_.wave_tcp.peak_search_end_index = static_cast<int>(endIndex);
    publishDeviceLog(LogLevel::Info,
                     QStringLiteral("device.wave_tcp"),
                     QStringLiteral("wave_tcp_peak_search_range_updated"),
                     QStringLiteral("Wave TCP 峰值搜索范围已更新。"),
                     {{QStringLiteral("start_index"), startIndex},
                      {QStringLiteral("end_index"), endIndex}});
    if (errorCode) *errorCode = CommandErrorCode::Ok;
    return true;
}

std::function<CommandErrorCode()> SkyDeviceManager::prepareEpsilonOperation(const DeviceOperationRequest& request,
    std::shared_ptr<EpsilonSettingsSnapshot> snapshot, std::shared_ptr<QString> message,
    std::shared_ptr<EpsilonMaintenanceResult> maintenance, std::shared_ptr<EpsilonDgnssSnapshot> dgnss,
    std::shared_ptr<std::atomic_bool> cancel, EpsilonMaintenanceProgress progress)
{
    auto rejected = [](CommandErrorCode error) { return [error]() { return error; }; };
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        if (message) *message = QStringLiteral("Use asynchronous EPSILON DeviceOperation for FPGA relay.");
        return rejected(CommandErrorCode::UnknownCommand);
    }
    if (request.operation == DeviceOperation::CalibrateEpsilonLevel ||
        request.operation == DeviceOperation::CalibrateEpsilonAccelerometer ||
        request.operation == DeviceOperation::CalibrateEpsilonGyroscope ||
        request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D || request.operation == DeviceOperation::CalibrateEpsilonMagnetic3D)
    {
        const auto expectedAction = request.operation == DeviceOperation::CalibrateEpsilonLevel ? EpsilonMaintenanceAction::Level :
            request.operation == DeviceOperation::CalibrateEpsilonAccelerometer ? EpsilonMaintenanceAction::Accelerometer :
            request.operation == DeviceOperation::CalibrateEpsilonGyroscope ? EpsilonMaintenanceAction::Gyroscope :
            request.operation == DeviceOperation::CalibrateEpsilonMagnetic2D ? EpsilonMaintenanceAction::Magnetic2D : EpsilonMaintenanceAction::Magnetic3D;
        if (maintenance) maintenance->action = expectedAction;
        EpsilonMaintenanceAction action = expectedAction;
        if (!TelemetryCodec::parseEpsilonMaintenanceAction(request.payload, action) || action != expectedAction)
            return rejected(CommandErrorCode::InvalidPayload);
        if (epsilon_status_.state != DeviceState::Connected) return rejected(CommandErrorCode::DeviceNotConnected);
        if (simulate_data_) return rejected(CommandErrorCode::UnknownCommand);
        const auto collector = epsilon_;
        if (!collector || !collector->isRunning()) return rejected(CommandErrorCode::DeviceNotConnected);
        const auto port = config_.epsilon.port.toStdString();
        const auto serial = SerialConfig::N81(config_.epsilon.baud_rate);
        return [collector, port, serial, action, maintenance, message, cancel, progress]() {
            collector->stop();
            EpsilonMaintenanceResult result;
            result.action = action;
            std::string error;
            const bool ok = collector->start(port, serial) && collector->runMaintenance(action, result, error, progress,
                [cancel]() { return cancel && cancel->load(); });
            bool restored = false;
            try
            {
                collector->stop();
                restored = collector->start(port, serial) && collector->checkDeviceResponse() && collector->startStreaming();
            }
            catch (...) { }
            if (!restored)
            {
                try { collector->stop(); } catch (...) { }
                result.status = EpsilonMaintenanceStatus::Failed;
                if (!error.empty()) error += "; ";
                error += "EPSILON navigation stream recovery failed; reconnect the device manually";
                result.error = error;
                if (maintenance) *maintenance = result;
                if (message) *message = QString::fromStdString(error);
                return CommandErrorCode::InternalError;
            }
            if (maintenance) *maintenance = result;
            if (message) *message = QString::fromStdString(error);
            return ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
        };
    }
    if (epsilon_status_.state != DeviceState::Connected)
        return rejected(CommandErrorCode::DeviceNotConnected);
    if (request.operation == DeviceOperation::ReadEpsilonDgnss || request.operation == DeviceOperation::ApplyEpsilonDgnss)
    {
        EpsilonDgnssOperation operation;
        if ((request.operation == DeviceOperation::ReadEpsilonDgnss && !request.payload.isEmpty()) ||
            (request.operation == DeviceOperation::ApplyEpsilonDgnss && !TelemetryCodec::parseEpsilonDgnssOperation(request.payload, operation)))
            return rejected(CommandErrorCode::InvalidPayload);
        if (simulate_data_) return rejected(CommandErrorCode::UnknownCommand);
        const auto collector = epsilon_;
        if (!collector || !collector->isRunning()) return rejected(CommandErrorCode::DeviceNotConnected);
        const auto port = config_.epsilon.port.toStdString();
        const auto serial = SerialConfig::N81(config_.epsilon.baud_rate);
        return [collector, port, serial, operation, type = request.operation, dgnss, message]() {
            EpsilonDgnssSnapshot result;
            std::string error;
            collector->stop();
            const bool ok = collector->start(port, serial) && (type == DeviceOperation::ReadEpsilonDgnss
                ? collector->readDgnss(result, error) : collector->applyDgnss(operation, result, error));
            if (dgnss) *dgnss = result;
            bool restored = false;
            try { collector->stop(); restored = collector->start(port, serial) && collector->checkDeviceResponse() && collector->startStreaming(); }
            catch (...) { }
            if (!restored)
            {
                try { collector->stop(); } catch (...) { }
                if (!error.empty()) error += "; ";
                error += "EPSILON navigation stream recovery failed; reconnect manually";
            }
            if (message) *message = QString::fromStdString(error);
            return !restored ? CommandErrorCode::InternalError : ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
        };
    }
    EpsilonPacketRatesOperation rates;
    EpsilonMainAntennaLeverArmOperation lever;
    EpsilonRtcmInputOperation rtcm;
    if (request.operation == DeviceOperation::ConfigureEpsilonPacketRates ||
        request.operation == DeviceOperation::ConfigureEpsilonMainAntennaLeverArm ||
        request.operation == DeviceOperation::ConfigureEpsilonRtcmInput)
    {
        const auto code = parseEpsilonConfiguration(request, rates, lever, rtcm);
        if (code != CommandErrorCode::Ok) return rejected(code);
    }
    else if (request.operation == DeviceOperation::ReadEpsilonSettings ||
             request.operation == DeviceOperation::ApplyEpsilonSettings ||
             request.operation == DeviceOperation::RestartEpsilonDevice)
    {
        EpsilonSettingsOperation settings;
        if ((request.operation == DeviceOperation::ReadEpsilonSettings &&
             !TelemetryCodec::parseEpsilonSettingsRead(request.payload, settings.group)) ||
            (request.operation == DeviceOperation::ApplyEpsilonSettings &&
             !TelemetryCodec::parseEpsilonSettingsOperation(request.payload, settings)) ||
            (request.operation == DeviceOperation::RestartEpsilonDevice && !request.payload.isEmpty()))
            return rejected(CommandErrorCode::InvalidPayload);
        // Simulation cannot supply values for hardware parameters it never queried.
        if (simulate_data_) return rejected(CommandErrorCode::UnknownCommand);
        const auto collector = epsilon_;
        if (!collector || !collector->isRunning()) return rejected(CommandErrorCode::DeviceNotConnected);
        const auto port = config_.epsilon.port.toStdString();
        const auto serial = SerialConfig::N81(config_.epsilon.baud_rate);
        return [collector, port, serial, operation = request.operation, settings, snapshot, message]() {
            collector->stop();
            bool ok = false;
            std::string error;
            EpsilonSettingsSnapshot result;
            result.group = settings.group;
            if (collector->start(port, serial))
            {
                if (operation == DeviceOperation::ReadEpsilonSettings)
                    ok = collector->readSettings(settings.group, result, error);
                else if (operation == DeviceOperation::ApplyEpsilonSettings)
                    ok = collector->applySettings(settings, result, error);
                else ok = collector->rebootDevice(error);
            }
            else error = "Could not reopen EPSILON for configuration.";
            if (snapshot) *snapshot = result;
            if (message) *message = QString::fromStdString(error);
            collector->stop();
            // Always attempt restoration, including after a partial write or failed reboot.
            if (!collector->start(port, serial) || !collector->checkDeviceResponse() || !collector->startStreaming())
            {
                if (message) *message += QStringLiteral(" EPSILON live stream could not be restored.");
                return CommandErrorCode::InternalError;
            }
            return ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
        };
    }
    else return rejected(CommandErrorCode::InvalidPayload);
    if (simulate_data_) return rejected(CommandErrorCode::Ok);
    const auto collector = epsilon_;
    if (!collector || !collector->isRunning()) return rejected(CommandErrorCode::DeviceNotConnected);
    const auto port = config_.epsilon.port.toStdString();
    const auto serial = SerialConfig::N81(config_.epsilon.baud_rate);
    // Only the collector and immutable values cross into the worker. QObject
    // state and configuration changes stay in completeEpsilonOperation().
    return [collector, port, serial, operation = request.operation, rates, lever, rtcm]() {
        if (operation == DeviceOperation::ConfigureEpsilonPacketRates)
        {
            const bool ok = collector->setOutputPacketRates(rates.packet_rates, true);
            if (ok) collector->setSampleRate(rates.callback_rate_hz);
            return ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
        }
        collector->stop();
        if (!collector->start(port, serial)) return CommandErrorCode::DeviceConnectFailed;
        const bool ok = operation == DeviceOperation::ConfigureEpsilonMainAntennaLeverArm
            ? collector->configureMainAntennaLeverArm(lever.x_m, lever.y_m, lever.z_m)
            : collector->configureRtcmPort(rtcm.device_port_index, rtcm.forward_baud);
        collector->stop();
        if (!collector->start(port, serial) || !collector->checkDeviceResponse() || !collector->startStreaming())
            return CommandErrorCode::InternalError;
        return ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    };
}

void SkyDeviceManager::completeEpsilonOperation(const DeviceOperationRequest& request, CommandErrorCode result,
    const EpsilonSettingsSnapshot& snapshot)
{
    if (result == CommandErrorCode::InternalError || result == CommandErrorCode::DeviceConnectFailed)
        setState(SkyDeviceId::Epsilon, DeviceState::Error, static_cast<quint16>(result));
    if (result != CommandErrorCode::Ok) return;
    if ((request.operation == DeviceOperation::ReadEpsilonSettings || request.operation == DeviceOperation::ApplyEpsilonSettings) &&
        snapshot.group == EpsilonSettingsGroup::Installation)
    {
        const std::array<std::string, 3> names{"GNSS_L_IMU_ANT1_X", "GNSS_L_IMU_ANT1_Y", "GNSS_L_IMU_ANT1_Z"};
        const bool completeRead = std::all_of(names.begin(), names.end(), [&](const auto& name) { return snapshot.values.count(name); });
        if (request.operation == DeviceOperation::ApplyEpsilonSettings || completeRead)
            for (size_t i = 0; i < names.size(); ++i)
            {
                const auto value = snapshot.values.find(names[i]);
                if (value != snapshot.values.end()) config_.epsilon.imu_to_main_antenna_body_m[i] = value->second;
            }
    }

    if (request.operation == DeviceOperation::ConfigureEpsilonPacketRates)
    {
        EpsilonPacketRatesOperation rates;
        TelemetryCodec::parseEpsilonPacketRatesOperation(request.payload, rates);
        if (simulate_data_) simulated_epsilon_packet_rates_ = rates.packet_rates;
        config_.epsilon.packet_rates = rates.packet_rates;
    }
    else if (request.operation == DeviceOperation::ConfigureEpsilonMainAntennaLeverArm)
    {
        TelemetryCodec::parseEpsilonMainAntennaLeverArmOperation(request.payload, simulated_epsilon_lever_arm_);
        config_.epsilon.imu_to_main_antenna_body_m = {simulated_epsilon_lever_arm_.x_m,simulated_epsilon_lever_arm_.y_m,simulated_epsilon_lever_arm_.z_m};
    }
    else if (request.operation == DeviceOperation::ConfigureEpsilonRtcmInput)
    {
        EpsilonRtcmInputOperation rtcm;
        TelemetryCodec::parseEpsilonRtcmInputOperation(request.payload, rtcm);
        simulated_epsilon_rtcm_input_ = rtcm;
        config_.epsilon_rtcm.enabled = !rtcm.forward_port.trimmed().isEmpty();
        config_.epsilon_rtcm.device_port_index = rtcm.device_port_index;
        config_.epsilon_rtcm.forward_port = rtcm.forward_port.trimmed();
        config_.epsilon_rtcm.baud_rate = rtcm.forward_baud;
        if (!simulate_data_) stopRtcmWriter();
    }
}

bool SkyDeviceManager::configureEpsilonPacketRates(
    const EpsilonPacketRatesOperation& operation,
    CommandErrorCode *errorCode,
    QString *errorMessage,
    bool forceApply)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        if (errorCode) *errorCode=CommandErrorCode::UnknownCommand;
        if (errorMessage) *errorMessage=QStringLiteral("Use asynchronous EPSILON DeviceOperation for FPGA relay."); return false;
    }
    if (operation.output_rate_hz <= 0 || operation.output_rate_hz > 1000 ||
        operation.callback_rate_hz <= 0 || operation.callback_rate_hz > 1000 ||
        operation.packet_rates.empty())
    {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON packet-rate payload is invalid.");
        return false;
    }
    for (const auto& entry : operation.packet_rates)
    {
        if (!supportedRemoteEpsilonPacketRate(entry.first, entry.second))
        {
            if (errorCode) *errorCode = CommandErrorCode::ConfigInvalid;
            if (errorMessage) *errorMessage = QStringLiteral("EPSILON packet id or rate is unsupported.");
            return false;
        }
    }
    if (epsilon_status_.state != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON is not connected.");
        return false;
    }
    if (simulate_data_)
    {
        simulated_epsilon_packet_rates_ = operation.packet_rates;
        config_.epsilon.packet_rates = operation.packet_rates;
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON packet rates were applied in simulation.");
        return true;
    }
    if (!epsilon_ || !epsilon_->isRunning())
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON collector is not running.");
        return false;
    }
    const bool ok = epsilon_->setOutputPacketRates(operation.packet_rates, forceApply);
    if (ok)
    {
        epsilon_->setSampleRate(operation.callback_rate_hz);
        config_.epsilon.packet_rates = operation.packet_rates;
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    if (errorMessage && !ok) *errorMessage = QStringLiteral("EPSILON packet-rate configuration failed.");
    return ok;
}

bool SkyDeviceManager::configureEpsilonMainAntennaLeverArm(
    const EpsilonMainAntennaLeverArmOperation& operation,
    CommandErrorCode *errorCode,
    QString *errorMessage)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        if (errorCode) *errorCode=CommandErrorCode::UnknownCommand;
        if (errorMessage) *errorMessage=QStringLiteral("Use asynchronous EPSILON DeviceOperation for FPGA relay."); return false;
    }
    if (!std::isfinite(operation.x_m) || !std::isfinite(operation.y_m) ||
        !std::isfinite(operation.z_m) || std::abs(operation.x_m) > 100.0 ||
        std::abs(operation.y_m) > 100.0 || std::abs(operation.z_m) > 100.0)
    {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON lever-arm payload is invalid.");
        return false;
    }
    if (epsilon_status_.state != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON is not connected.");
        return false;
    }
    if (simulate_data_)
    {
        simulated_epsilon_lever_arm_ = operation;
        config_.epsilon.imu_to_main_antenna_body_m = {operation.x_m,operation.y_m,operation.z_m};
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON lever arm was applied in simulation.");
        return true;
    }
    if (!epsilon_ || !epsilon_->isRunning())
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON collector is not running.");
        return false;
    }
    const QString port = config_.epsilon.port;
    const int baudRate = config_.epsilon.baud_rate;
    epsilon_->stop();
    if (!epsilon_->start(port.toStdString(), SerialConfig::N81(baudRate)))
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceConnectFailed;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON serial port could not be reopened for lever-arm configuration.");
        return false;
    }
    const bool ok = epsilon_->configureMainAntennaLeverArm(
        operation.x_m, operation.y_m, operation.z_m);
    epsilon_->stop();
    const bool restored = epsilon_->start(port.toStdString(), SerialConfig::N81(baudRate)) &&
                          epsilon_->checkDeviceResponse() &&
                          epsilon_->startStreaming();
    if (!restored)
    {
        setState(SkyDeviceId::Epsilon, DeviceState::Error,
                 static_cast<quint16>(CommandErrorCode::InternalError));
        if (errorCode) *errorCode = CommandErrorCode::InternalError;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON lever-arm operation finished but live stream restore failed.");
        return false;
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    if (errorMessage && !ok) *errorMessage = QStringLiteral("EPSILON lever-arm configuration failed.");
    if(ok)config_.epsilon.imu_to_main_antenna_body_m = {operation.x_m,operation.y_m,operation.z_m};
    return ok;
}

bool SkyDeviceManager::configureEpsilonRtcmInput(
    const EpsilonRtcmInputOperation& operation,
    CommandErrorCode *errorCode,
    QString *errorMessage)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        if (errorCode) *errorCode=CommandErrorCode::UnknownCommand;
        if (errorMessage) *errorMessage=QStringLiteral("Use asynchronous EPSILON DeviceOperation for FPGA relay."); return false;
    }
    if (operation.device_port_index < 2 || operation.device_port_index > 5 ||
        !supportedEpsilonRtcmBaud(operation.forward_baud))
    {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON RTCM input payload is invalid.");
        return false;
    }
    if (epsilon_status_.state != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON is not connected.");
        return false;
    }
    if (simulate_data_)
    {
        simulated_epsilon_rtcm_input_ = operation;
        config_.epsilon_rtcm.enabled = true;
        config_.epsilon_rtcm.device_port_index = operation.device_port_index;
        config_.epsilon_rtcm.forward_port = operation.forward_port.trimmed();
        config_.epsilon_rtcm.baud_rate = operation.forward_baud;
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON RTCM input was applied in simulation.");
        return true;
    }
    if (!epsilon_ || !epsilon_->isRunning())
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON collector is not running.");
        return false;
    }
    const QString port = config_.epsilon.port;
    const int baudRate = config_.epsilon.baud_rate;
    epsilon_->stop();
    if (!epsilon_->start(port.toStdString(), SerialConfig::N81(baudRate)))
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceConnectFailed;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON serial port could not be reopened for RTCM configuration.");
        return false;
    }
    const bool ok = epsilon_->configureRtcmPort(
        operation.device_port_index, operation.forward_baud);
    epsilon_->stop();
    const bool restored = epsilon_->start(port.toStdString(), SerialConfig::N81(baudRate)) &&
                          epsilon_->checkDeviceResponse() &&
                          epsilon_->startStreaming();
    if (!restored)
    {
        setState(SkyDeviceId::Epsilon, DeviceState::Error,
                 static_cast<quint16>(CommandErrorCode::InternalError));
        if (errorCode) *errorCode = CommandErrorCode::InternalError;
        if (errorMessage) *errorMessage = QStringLiteral("EPSILON RTCM operation finished but live stream restore failed.");
        return false;
    }
    if (ok)
    {
        config_.epsilon_rtcm.enabled = !operation.forward_port.trimmed().isEmpty();
        config_.epsilon_rtcm.device_port_index = operation.device_port_index;
        config_.epsilon_rtcm.forward_port = operation.forward_port.trimmed();
        config_.epsilon_rtcm.baud_rate = operation.forward_baud;
        stopRtcmWriter();
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    if (errorMessage && !ok) *errorMessage = QStringLiteral("EPSILON RTCM input configuration failed.");
    return ok;
}

bool SkyDeviceManager::receiveRtcmCorrectionData(
    const QByteArray& data,
    CommandErrorCode *errorCode)
{
    if (data.isEmpty() || data.size() > kMaxRtcmCorrectionPayloadBytes)
    {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    // Arrival and forwarding are distinct: even a locally rejected chunk has
    // reached Sky and must contribute to the receive rate and last-arrival age.
    rtcm_correction_bytes_received_.fetch_add(static_cast<quint64>(data.size()));
    rtcm_correction_chunks_received_.fetch_add(1);
    rtcm_correction_last_receive_time_us_.store(nowUs());
    const bool requirePort = !simulate_data_ || config_.sensor_transport_path == SensorTransportPath::FpgaRelay;
    if (requirePort && (!config_.epsilon_rtcm.enabled || config_.epsilon_rtcm.forward_port.trimmed().isEmpty() ||
                        config_.epsilon_rtcm.baud_rate <= 0))
    {
        rtcm_correction_dropped_bytes_.fetch_add(static_cast<quint64>(data.size()));
        rtcm_correction_dropped_chunks_.fetch_add(1);
        if (errorCode) *errorCode = CommandErrorCode::ConfigInvalid;
        return false;
    }
    if (simulate_data_)
    {
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    if (!rtcm_writer_thread_.joinable()) startRtcmWriter();
    const auto push = pending_rtcm_corrections_.push(data, static_cast<quint64>(data.size()));
    if (push.status != BoundedByteQueue<QByteArray>::PushStatus::Enqueued)
    {
        rtcm_correction_dropped_bytes_.fetch_add(static_cast<quint64>(data.size()));
        rtcm_correction_dropped_chunks_.fetch_add(1);
        if (errorCode) *errorCode = CommandErrorCode::ConfigApplyFailed;
        return false;
    }
    if (errorCode) *errorCode = CommandErrorCode::Ok;
    return true;
}

RtcmCorrectionStats SkyDeviceManager::rtcmCorrectionStats() const
{
    RtcmCorrectionStats stats;
    stats.bytes_received = rtcm_correction_bytes_received_.load();
    stats.chunks_received = rtcm_correction_chunks_received_.load();
    stats.dropped_bytes = rtcm_correction_dropped_bytes_.load();
    stats.dropped_chunks = rtcm_correction_dropped_chunks_.load();
    stats.last_receive_time_us = rtcm_correction_last_receive_time_us_.load();
    return stats;
}

void SkyDeviceManager::startRtcmWriter()
{
    pending_rtcm_corrections_.reset(true);
    const quint64 generation = rtcm_writer_generation_;
    {
        std::lock_guard<std::mutex> lock(rtcm_diagnostic_mutex_);
        rtcm_diagnostic_generation_ = generation;
        rtcm_diagnostics_active_ = true;
        rtcm_diagnostic_scheduled_ = false;
        rtcm_first_failure_delivered_ = false;
        rtcm_reported_failure_ = false;
        rtcm_first_failure_.reset();
        rtcm_latest_diagnostic_.reset();
        rtcm_diagnostic_clock_.invalidate();
    }
    rtcm_writer_thread_ = std::thread([this,
                                       port = config_.epsilon_rtcm.forward_port.trimmed(),
                                       baud = config_.epsilon_rtcm.baud_rate, generation]() {
        rtcmWriterLoop(port, baud, generation);
    });
}

void SkyDeviceManager::stopRtcmWriter()
{
    ++rtcm_writer_generation_;
    {
        std::lock_guard<std::mutex> lock(rtcm_diagnostic_mutex_);
        rtcm_diagnostics_active_ = false;
        rtcm_diagnostic_scheduled_ = false;
        rtcm_first_failure_.reset();
        rtcm_latest_diagnostic_.reset();
    }
    pending_rtcm_corrections_.close();
    if (rtcm_writer_thread_.joinable())
    {
        rtcm_writer_thread_.join();
    }
    pending_rtcm_corrections_.reset(false);
}

void SkyDeviceManager::drainRtcmDiagnostics(quint64 generation)
{
    QPointer<SkyDeviceManager> self(this);
    RtcmDiagnostic diagnostic;
    {
        std::lock_guard<std::mutex> lock(rtcm_diagnostic_mutex_);
        if (!rtcm_diagnostics_active_ || rtcm_diagnostic_generation_ != generation) return;
        if (rtcm_diagnostic_clock_.isValid() && rtcm_diagnostic_clock_.elapsed() < 1000) {
            const int delay = static_cast<int>(1000 - rtcm_diagnostic_clock_.elapsed());
            QTimer::singleShot(qMax(1, delay), this, [self, generation] {
                if (self) self->drainRtcmDiagnostics(generation);
            });
            return;
        }
        if (rtcm_first_failure_) {
            diagnostic = std::move(*rtcm_first_failure_);
            rtcm_first_failure_.reset();
            rtcm_first_failure_delivered_ = true;
            if (rtcm_latest_diagnostic_ && !rtcm_latest_diagnostic_->recovered)
                rtcm_latest_diagnostic_.reset();
        } else if (rtcm_latest_diagnostic_) {
            diagnostic = std::move(*rtcm_latest_diagnostic_);
            rtcm_latest_diagnostic_.reset();
            if (diagnostic.recovered != rtcm_reported_failure_) {
                rtcm_diagnostic_scheduled_ = false;
                return;
            }
        } else {
            rtcm_diagnostic_scheduled_ = false;
            return;
        }
        rtcm_reported_failure_ = !diagnostic.recovered;
        rtcm_diagnostic_clock_.start();
        if (rtcm_latest_diagnostic_) {
            QTimer::singleShot(1000, this, [self, generation] {
                if (self) self->drainRtcmDiagnostics(generation);
            });
        } else {
            rtcm_diagnostic_scheduled_ = false;
        }
    }
    LogRecord record;
    record.level = diagnostic.recovered ? LogLevel::Info : LogLevel::Warning;
    record.source = QStringLiteral("SkyCore");
    record.category = QStringLiteral("device.rtcm.output");
    record.message = diagnostic.recovered ? QStringLiteral("RTCM 串口输出已恢复。")
                                          : QStringLiteral("RTCM 串口输出失败，数据已丢弃。");
    record.thread_id = diagnostic.threadId;
    record.timestamp_us = diagnostic.timestampUs;
    record.timestamp_utc = QDateTime::fromMSecsSinceEpoch(
        static_cast<qint64>(diagnostic.timestampUs / 1000), Qt::UTC).toString(Qt::ISODateWithMs);
    record.fields = {{QStringLiteral("port"), diagnostic.port},
                     {QStringLiteral("baud"), diagnostic.baudRate}};
    if (diagnostic.recovered)
        record.fields.insert(QStringLiteral("event"), QStringLiteral("rtcm_serial_output_recovered"));
    else
        record.fields.insert(QStringLiteral("event"), QStringLiteral("rtcm_serial_output_failed"));
    if (!diagnostic.recovered) {
        record.fields.insert(QStringLiteral("reason_code"), diagnostic.reason);
        record.fields.insert(QStringLiteral("system_error"), diagnostic.detail);
        record.fields.insert(QStringLiteral("requested_bytes"), diagnostic.requestedBytes);
        record.fields.insert(QStringLiteral("written_bytes"), diagnostic.writtenBytes);
    }
    LogService::addCallLocation(record, diagnostic.file, diagnostic.function, diagnostic.line);
    emit logRecord(record);
}

void SkyDeviceManager::rtcmWriterLoop(QString port, int baudRate, quint64 generation)
{
    SerialPort serial;
    const auto testIo = rtcm_test_io_;
    const auto closeSerial = [&] { if (testIo) testIo->close(); else serial.close(); };
    auto report = [this, generation, &port, baudRate](bool recovered, const QString& reason,
                                                       const QString& detail, qint64 requested, qint64 written) {
        RtcmDiagnostic diagnostic;
        diagnostic.recovered = recovered;
        diagnostic.port = port.left(4096);
        diagnostic.baudRate = baudRate;
        diagnostic.reason = reason;
        diagnostic.detail = detail.left(4096);
        diagnostic.requestedBytes = requested;
        diagnostic.writtenBytes = written;
        diagnostic.threadId = static_cast<quint64>(reinterpret_cast<quintptr>(QThread::currentThreadId()));
        diagnostic.timestampUs = nowUs();
        diagnostic.file = VAPORVIEW_LOG_FILE;
        diagnostic.function = VAPORVIEW_LOG_FUNCTION;
        diagnostic.line = VAPORVIEW_LOG_LINE;
        bool schedule = false;
        {
            std::lock_guard<std::mutex> lock(rtcm_diagnostic_mutex_);
            if (!rtcm_diagnostics_active_ || rtcm_diagnostic_generation_ != generation) return;
            if (!rtcm_first_failure_delivered_ && !rtcm_first_failure_ && !recovered)
                rtcm_first_failure_ = std::move(diagnostic);
            else
                rtcm_latest_diagnostic_ = std::move(diagnostic);
            if (!rtcm_diagnostic_scheduled_) {
                rtcm_diagnostic_scheduled_ = true;
                schedule = true;
            }
        }
        if (schedule) {
            QPointer<SkyDeviceManager> self(this);
            QMetaObject::invokeMethod(this, [self, generation] { if (self) self->drainRtcmDiagnostics(generation); }, Qt::QueuedConnection);
        }
    };
    bool opened = false;
    bool failed = false;
    QByteArray payload;
    while (pending_rtcm_corrections_.waitPop(&payload))
    {
        if (!opened)
        {
            opened = testIo ? testIo->open() : serial.open(port.toStdString(), SerialConfig::N81(baudRate));
        }
        if (!opened)
        {
            rtcm_correction_dropped_bytes_.fetch_add(static_cast<quint64>(payload.size()));
            rtcm_correction_dropped_chunks_.fetch_add(1);
            if (!failed) report(false, QStringLiteral("SERIAL_OPEN_FAILED"),
                                testIo ? testIo->error() : QString::fromStdString(serial.lastError()), payload.size(), 0);
            failed = true;
            continue;
        }
        const qint64 written = testIo ? testIo->write(payload) : serial.write(payload.constData(), static_cast<size_t>(payload.size()));
        if (written != payload.size())
        {
            rtcm_correction_dropped_bytes_.fetch_add(static_cast<quint64>(payload.size()));
            rtcm_correction_dropped_chunks_.fetch_add(1);
            if (!failed) report(false, QStringLiteral("SERIAL_WRITE_FAILED"),
                                testIo ? testIo->error() : QString::fromStdString(serial.lastError()), payload.size(), written);
            failed = true;
            closeSerial();
            opened = false;
        }
        else if (failed) {
            report(true, {}, {}, 0, 0);
            failed = false;
        }
    }
    closeSerial();
}

bool SkyDeviceManager::setTemperatureTarget(quint8 channel, double celsius, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && std::isfinite(celsius) && celsius >= -40.0 && celsius <= 100.0;
        if (ok) simulated->target_temperature_c = celsius;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setTargetTemperature(1, celsius);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureOutputEnabled(quint8 channel, bool enabled, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated != nullptr;
        if (ok) simulated->output_enabled = enabled;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setOutputEnabled(1, enabled);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureOutputMode(quint8 channel, quint16 mode, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && mode <= 3;
        if (ok) simulated->output_mode = mode;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setOutputMode(1, mode);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureMaxOutputPercent(quint8 channel, quint16 percent, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && percent <= 100;
        if (ok) simulated->max_output_percent = percent;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setMaxOutputPercent(1, percent);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperaturePid(quint8 channel, quint32 kp, quint32 ki, quint32 kd, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && kp <= 999999 && ki <= 999999 && kd <= 999999;
        if (ok)
        {
            simulated->kp = static_cast<int>(kp);
            simulated->ki = static_cast<int>(ki);
            simulated->kd = static_cast<int>(kd);
        }
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setPid(1, kp, ki, kd);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureAutoPid(quint8 channel, quint16 mode, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && mode <= 2;
        if (ok) simulated->auto_pid_mode = mode;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setAutoPid(1, mode);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureOvertempUpper(quint8 channel, double celsius, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && std::isfinite(celsius);
        if (ok) simulated->overtemp_upper_c = celsius;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setOvertempUpper(1, celsius);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureOvertempLower(quint8 channel, double celsius, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && std::isfinite(celsius);
        if (ok) simulated->overtemp_lower_c = celsius;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setOvertempLower(1, celsius);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureSlope(quint8 channel, double celsiusPerSecond, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated && std::isfinite(celsiusPerSecond) && celsiusPerSecond >= 0.0;
        if (ok) simulated->temperature_slope_c_per_s = celsiusPerSecond;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setTemperatureSlope(1, celsiusPerSecond);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureStartupDelay(quint8 channel, quint16 seconds, CommandErrorCode *errorCode)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated != nullptr;
        if (ok) simulated->startup_delay_s = seconds;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setStartupDelay(1, seconds);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureControllerMode(quint16 mode, CommandErrorCode *errorCode, quint8 channel)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        const bool ok = mode <= 2;
        initializeSimulatedTemperatureController(sample);
        if (ok) sample.controller_mode = mode;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setControllerMode(mode);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureDeviceAddress(quint16 address, CommandErrorCode *errorCode, quint8 channel)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        const bool ok = address >= 1 && address <= 247;
        initializeSimulatedTemperatureController(sample);
        if (ok)
        {
            sample.device_address = address;
            (channel == 2 ? config_.tec103_remote : config_.temperature_controller).slave_address = address;
        }
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setDeviceAddress(address);
    if (ok)
    {
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).slave_address = static_cast<int>(address);
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureRs485Baud(quint16 baudIndex, CommandErrorCode *errorCode, quint8 channel)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        const bool ok = baudIndex <= 7;
        initializeSimulatedTemperatureController(sample);
        if (ok)
        {
            sample.rs485_baud_index = baudIndex;
            (channel == 2 ? config_.tec103_remote : config_.temperature_controller).baud_rate = temperatureRs485BaudRateForIndex(baudIndex);
        }
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setRs485BaudIndex(baudIndex);
    if (ok)
    {
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).baud_rate = temperatureRs485BaudRateForIndex(baudIndex);
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureOvertempOutputMode(quint16 mode, CommandErrorCode *errorCode, quint8 channel)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        const bool ok = mode <= 1;
        initializeSimulatedTemperatureController(sample);
        if (ok) sample.overtemp_output_mode = mode;
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setOvertempOutputMode(mode);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

bool SkyDeviceManager::setTemperatureSensorConfig(const TemperatureControllerCommand& command, CommandErrorCode *errorCode)
{
    const auto channel = command.channel;
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        TemperatureControllerChannelData *simulated = simulatedTemperatureChannel(sample, 1);
        const bool ok = simulated != nullptr;
        if (ok)
        {
            simulated->sensor_model = command.sensor_model;
            simulated->ntc_b = static_cast<int>(command.ntc_b);
            simulated->ntc_r0 = static_cast<int>(command.ntc_r0);
            simulated->pt_r0 = static_cast<int>(command.pt_r0);
            simulated->pt_a = static_cast<int>(command.pt_a);
            simulated->pt_b = static_cast<int>(command.pt_b);
            simulated->pt_c = static_cast<int>(command.pt_c);
            simulated->polynomial_mantissas = command.polynomial_mantissas;
            for (size_t i = 0; i < simulated->polynomial_exponents.size(); ++i)
            {
                simulated->polynomial_exponents[i] = command.polynomial_exponents[i];
            }
        }
        if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::InvalidPayload;
        return ok;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->setSensorConfig(1,
                                                            command.sensor_model,
                                                            command.ntc_b,
                                                            command.ntc_r0,
                                                            command.pt_r0,
                                                            command.pt_a,
                                                            command.pt_b,
                                                            command.pt_c,
                                                            command.polynomial_mantissas,
                                                            command.polynomial_exponents);
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

void SkyDeviceManager::completeTemperatureOperation(const CommandMessage& command, CommandErrorCode result)
{
    if (result != CommandErrorCode::Ok) return;
    TemperatureControllerCommand request;
    if (!TelemetryCodec::parseTemperatureControllerCommand(command.payload, request)) return;
    auto& config = request.device_id == SkyDeviceId::Tec103Remote ? config_.tec103_remote : config_.temperature_controller;
    if (command.command_id == CommandId::SetTemperatureDeviceAddress) config.slave_address = request.device_address;
    else if (command.command_id == CommandId::SetTemperatureRs485Baud)
        config.baud_rate = temperatureRs485BaudRateForIndex(request.rs485_baud_index);
    else if (command.command_id == CommandId::RestoreTemperatureFactoryDefaults) {
        config.slave_address = 1;
        config.baud_rate = 9600;
    }
}

bool SkyDeviceManager::restoreTemperatureFactoryDefaults(CommandErrorCode *errorCode, quint8 channel)
{
    if (channel < 1 || channel > 2) {
        if (errorCode) *errorCode = CommandErrorCode::InvalidPayload;
        return false;
    }
    const auto endpointState = channel == 2 ? tec103_remote_status_.state : temperature_controller_status_.state;
    const auto& collector = channel == 2 ? tec103_remote_ : temperature_controller_;
    auto& sample = tec_samples_[channel - 1];
    if (simulate_data_ && endpointState == DeviceState::Connected)
    {
        sample = TemperatureControllerData();
        initializeSimulatedTemperatureController(sample);
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).slave_address = 1;
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).baud_rate = 9600;
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    if (!collector || endpointState != DeviceState::Connected)
    {
        if (errorCode) *errorCode = CommandErrorCode::DeviceNotConnected;
        return false;
    }
    const bool ok = collector->restoreFactoryDefaults();
    if (ok)
    {
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).slave_address = 1;
        (channel == 2 ? config_.tec103_remote : config_.temperature_controller).baud_rate = 9600;
        collector->setSlaveAddress(1);
    }
    if (errorCode) *errorCode = ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed;
    return ok;
}

void SkyDeviceManager::submitFpgaEpsilonOperation(const DeviceOperationRequest& request, EpsilonCompletion completion,
                                                 const QString& correlationId, const QString& sessionId)
{
    using namespace Ground::Devices;
    const auto status = fpgaStatus();
    const auto registers = status.value("registers").toObject();
    const auto reg = [&](int address) {
        const auto decimal = registers.value(QString::number(address));
        return decimal.isUndefined() ? registers.value(QStringLiteral("0x%1").arg(address, 0, 16)).toInt() : decimal.toInt();
    };
    if (!fpga_backend_ || !status.value("ready").toBool())
        return completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA is not ready."), {});
    if (!(status.value("extensions").toInt() & FpgaExtensions::EpsilonMailbox) || reg(0x6280) == 1)
        return completion(CommandErrorCode::UnknownCommand, QStringLiteral("EPSILON mailbox unavailable on this firmware or BT982-K2."), {});
    if (!(reg(0x6204) & 1))
        return completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA EPSILON is disabled."), {});
    if (epsilon_worker_ && epsilon_worker_->isRunning())
        return completion(CommandErrorCode::DeviceOperationBusy, QStringLiteral("EPSILON operation in progress."), {});

    const auto op = request.operation;
    const auto invalid = [&] { completion(CommandErrorCode::InvalidPayload, QStringLiteral("Invalid EPSILON payload."), {}); };
    std::function<EpsilonConfigurationResult(const FpgaEpsilon&)> work;
    switch (op) {
    case DeviceOperation::ConfigureEpsilonPacketRates:
    case DeviceOperation::ConfigureEpsilonMainAntennaLeverArm:
    case DeviceOperation::ConfigureEpsilonRtcmInput: {
        EpsilonPacketRatesOperation rates;
        EpsilonMainAntennaLeverArmOperation lever;
        EpsilonRtcmInputOperation rtcm;
        const auto code = parseEpsilonConfiguration(request, rates, lever, rtcm);
        if (code != CommandErrorCode::Ok) return completion(code, QStringLiteral("Invalid EPSILON configuration."), {});
        if (op == DeviceOperation::ConfigureEpsilonPacketRates)
            work = [rates](const auto& device) { return device.configurePacketRates(rates.packet_rates); };
        else if (op == DeviceOperation::ConfigureEpsilonMainAntennaLeverArm)
            work = [lever](const auto& device) { return device.applyMainAntennaLeverArm(lever.x_m, lever.y_m, lever.z_m); };
        else {
            if (rtcm.device_port_index > 4) return invalid();
            work = [rtcm](const auto& device) { return device.configureRtcmPort(rtcm.device_port_index, rtcm.forward_baud); };
        }
        break;
    }
    case DeviceOperation::ReadEpsilonSettings: {
        EpsilonSettingsGroup group;
        if (!TelemetryCodec::parseEpsilonSettingsRead(request.payload, group)) return invalid();
        work = [group](const auto& device) { return device.readSettings(group); };
        break;
    }
    case DeviceOperation::ApplyEpsilonSettings: {
        EpsilonSettingsOperation settings;
        if (!TelemetryCodec::parseEpsilonSettingsOperation(request.payload, settings)) return invalid();
        work = [settings](const auto& device) { return device.applySettings(settings); };
        break;
    }
    case DeviceOperation::ReadEpsilonDgnss:
        if (!request.payload.isEmpty()) return invalid();
        work = [](const auto& device) { return device.readDgnss(); };
        break;
    case DeviceOperation::ApplyEpsilonDgnss: {
        EpsilonDgnssOperation settings;
        if (!TelemetryCodec::parseEpsilonDgnssOperation(request.payload, settings)) return invalid();
        work = [settings](const auto& device) { return device.applyDgnss(settings); };
        break;
    }
    case DeviceOperation::CalibrateEpsilonLevel:
    case DeviceOperation::CalibrateEpsilonAccelerometer:
    case DeviceOperation::CalibrateEpsilonGyroscope: {
        const auto expected = op == DeviceOperation::CalibrateEpsilonLevel ? EpsilonMaintenanceAction::Level :
            op == DeviceOperation::CalibrateEpsilonAccelerometer ? EpsilonMaintenanceAction::Accelerometer : EpsilonMaintenanceAction::Gyroscope;
        EpsilonMaintenanceAction action;
        if (!TelemetryCodec::parseEpsilonMaintenanceAction(request.payload, action) || action != expected) return invalid();
        work = [action](const auto& device) { return device.calibrateMaintenance(action); };
        break;
    }
    case DeviceOperation::RestartEpsilonDevice:
        if (!request.payload.isEmpty()) return invalid();
        if (!(status.value("extensions").toInt() & FpgaExtensions::EpsilonExtendedMailbox))
            return completion(CommandErrorCode::UnknownCommand, QStringLiteral("Update FPGA firmware for EPSILON restart."), {});
        work = [](const auto& device) { return device.rebootDevice(); };
        break;
    case DeviceOperation::CalibrateEpsilonMagnetic2D:
    case DeviceOperation::CalibrateEpsilonMagnetic3D:
        return completion(CommandErrorCode::UnknownCommand, FpgaEpsilon::magneticCalibrationUnsupported(), {});
    default: return invalid();
    }

    auto code = std::make_shared<CommandErrorCode>(CommandErrorCode::Ok);
    QPointer<SkyFpgaBackend> backend(fpga_backend_.get());
    auto call = makeFpgaInstrumentCall(this, [backend, code, correlationId, sessionId](const QJsonObject& command, FpgaInstrumentReply reply) {
        if (!backend) {
            *code = CommandErrorCode::DeviceNotConnected;
            reply({{"ok", false}, {"detail", "FPGA disconnected during EPSILON operation."}});
            return;
        }
        backend->submit(command, [code, reply = std::move(reply)](CommandErrorCode error, QString detail, QJsonObject status) {
            if (error == CommandErrorCode::Ok) reply(status.value("operation_result").toObject());
            else {
                *code = error;
                reply({{"ok", false}, {"detail", detail}});
            }
        }, correlationId, sessionId);
    });
    auto result = std::make_shared<EpsilonConfigurationResult>();
    epsilon_worker_.reset(QThread::create([call, work = std::move(work), result] {
        try { *result = work(FpgaEpsilon(makeFpgaEpsilonExchange(call))); }
        catch (...) { result->error_message = QStringLiteral("EPSILON mailbox failed. Check device state before retrying."); }
    }));
    // The QThread object lives on the manager thread. Resetting it at shutdown also drops stale completions.
    connect(epsilon_worker_.get(), &QThread::finished, epsilon_worker_.get(), [this, request, result, code, done = std::move(completion)] {
        const auto error = result->succeeded() ? CommandErrorCode::Ok :
            (*code == CommandErrorCode::Ok ? CommandErrorCode::ConfigApplyFailed : *code);
        completeEpsilonOperation(request, error, result->settings_snapshot);
        QByteArray payload;
        const auto op = request.operation;
        if (op == DeviceOperation::ConfigureEpsilonPacketRates || op == DeviceOperation::ReadEpsilonSettings || op == DeviceOperation::ApplyEpsilonSettings)
            payload = TelemetryCodec::serializeEpsilonSettingsSnapshot(result->settings_snapshot);
        else if (op == DeviceOperation::ReadEpsilonDgnss || op == DeviceOperation::ApplyEpsilonDgnss)
            payload = TelemetryCodec::serializeEpsilonDgnssSnapshot(result->dgnss_snapshot);
        else if (op == DeviceOperation::CalibrateEpsilonLevel || op == DeviceOperation::CalibrateEpsilonAccelerometer || op == DeviceOperation::CalibrateEpsilonGyroscope)
            payload = TelemetryCodec::serializeEpsilonMaintenanceResult(result->maintenance_result);
        done(error, result->error_message, payload);
    });
    epsilon_worker_->start();
}

void SkyDeviceManager::submitFpgaAi8Page(const Ai8TemperatureControllerProtocol::PageData& page,
                                         bool write, Ai8PageCompletion completion)
{
    using namespace Ground::Devices;
    const auto status = fpgaStatus();
    if (!validAi8Page(page.page) || !validAi8Selection(page.selection) ||
        (write && (!Ai8TemperatureControllerProtocol::validWriteFields(page) || !validAi8PageValues(page)))) {
        completion(CommandErrorCode::InvalidPayload, QStringLiteral("Invalid AI-8 parameter page."), {});
        return;
    }
    if (!fpga_backend_ || !status.value("ready").toBool()) {
        completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA is not ready."), {});
        return;
    }
    if (!(status.value("extensions").toInt() & FpgaExtensions::Ai8Parameters)) {
        completion(CommandErrorCode::UnknownCommand, QStringLiteral("FPGA firmware does not support AI-8 parameter pages."), {});
        return;
    }
    if (!(status.value("registers").toObject().value(QString::number(0x6604)).toInt() & 1)) {
        completion(CommandErrorCode::DeviceNotConnected, QStringLiteral("FPGA AI-8 is disabled."), {});
        return;
    }
    if (ai8_page_worker_ && ai8_page_worker_->isRunning()) {
        completion(CommandErrorCode::DeviceOperationBusy, QStringLiteral("AI-8 page operation in progress."), {});
        return;
    }
    auto code = std::make_shared<CommandErrorCode>(CommandErrorCode::Ok);
    QPointer<SkyFpgaBackend> backend(fpga_backend_.get());
    auto call = makeFpgaInstrumentCall(this, [backend, code](const QJsonObject& request, FpgaInstrumentReply reply) {
        if (!backend) {
            *code = CommandErrorCode::DeviceNotConnected;
            reply({{"ok", false}, {"detail", QStringLiteral("FPGA disconnected during the page operation.")}});
            return;
        }
        backend->submit(request, [code, reply = std::move(reply)](CommandErrorCode error, QString detail, QJsonObject status) {
            *code = error;
            if (error == CommandErrorCode::Ok) reply(status.value("operation_result").toObject());
            else {
                const auto opResult = status.value("operation_result").toObject();
                const bool applyFailed = error == CommandErrorCode::ConfigApplyFailed;
                reply({{"ok", false}, {"detail", detail}, {"retryable_read", applyFailed && opResult.value("retryable_read").toBool()},
                       {"retryable_verify", applyFailed && opResult.value("retryable_verify").toBool()}});
            }
        });
    });
    auto result = std::make_shared<LocalAi8OperationResult>();
    ai8_page_worker_.reset(QThread::create([call, page, write, result] {
        *result = write ? writeFpgaAi8Page(call, page) : readFpgaAi8Page(call, page.page, page.selection);
    }));
    connect(ai8_page_worker_.get(), &QThread::finished, this, [result, code, done = std::move(completion)] {
        done(result->success ? CommandErrorCode::Ok : (*code == CommandErrorCode::Ok ? CommandErrorCode::ConfigApplyFailed : *code),
             result->message, result->data);
    });
    ai8_page_worker_->start();
}

bool SkyDeviceManager::readAi8Page(Ai8TemperatureControllerProtocol::Page page,
                                   const Ai8TemperatureControllerProtocol::Selection& selection,
                                   Ai8TemperatureControllerProtocol::PageData& data,
                                   CommandErrorCode *errorCode,
                                   QString *errorMessage)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) { setAi8Error(errorCode,errorMessage,CommandErrorCode::UnknownCommand,
        QStringLiteral("FPGA pages require asynchronous submission."));return false; }
    if (!validAi8Page(page) || !validAi8Selection(selection))
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::InvalidPayload,
                    QStringLiteral("AI-8 page or selection is invalid."));
        return false;
    }
    if (ai8_temperature_controller_status_.state != DeviceState::Connected)
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::DeviceNotConnected,
                    QStringLiteral("AI-8 is not connected."));
        return false;
    }
    if (simulate_data_)
    {
        if (!simulated_ai8_pages_initialized_)
        {
            initializeSimulatedAi8State(simulated_ai8_channels_,
                                        simulated_ai8_inputs_,
                                        simulated_ai8_outputs_,
                                        simulated_ai8_global_);
            simulated_ai8_pages_initialized_ = true;
        }
        data = simulatedAi8Page(page,
                                selection,
                                simulated_ai8_channels_,
                                simulated_ai8_inputs_,
                                simulated_ai8_outputs_,
                                simulated_ai8_global_);
        setAi8Error(errorCode, errorMessage, CommandErrorCode::Ok,
                    QStringLiteral("AI-8 parameters were read from simulation."));
        return true;
    }
    if (!ai8_temperature_controller_ || !ai8_temperature_controller_->isRunning())
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::DeviceNotConnected,
                    QStringLiteral("AI-8 collector is not running."));
        return false;
    }
    QString collectorError;
    const bool ok = ai8_temperature_controller_->readPage(page, selection, data, &collectorError);
    setAi8Error(errorCode, errorMessage,
                ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed,
                ok ? QStringLiteral("AI-8 parameters were read.") : collectorError);
    return ok;
}

bool SkyDeviceManager::writeAi8Page(const Ai8TemperatureControllerProtocol::PageData& requested,
                                    Ai8TemperatureControllerProtocol::PageData& confirmed,
                                    CommandErrorCode *errorCode,
                                    QString *errorMessage)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) { setAi8Error(errorCode,errorMessage,CommandErrorCode::UnknownCommand,
        QStringLiteral("FPGA pages require asynchronous submission."));return false; }
    if (!validAi8Page(requested.page) || !validAi8Selection(requested.selection) ||
        !Ai8TemperatureControllerProtocol::validWriteFields(requested) || !validAi8PageValues(requested))
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::InvalidPayload,
                    QStringLiteral("AI-8 page values are invalid."));
        return false;
    }
    if (ai8_temperature_controller_status_.state != DeviceState::Connected)
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::DeviceNotConnected,
                    QStringLiteral("AI-8 is not connected."));
        return false;
    }
    if (simulate_data_)
    {
        if (!simulated_ai8_pages_initialized_)
        {
            initializeSimulatedAi8State(simulated_ai8_channels_,
                                        simulated_ai8_inputs_,
                                        simulated_ai8_outputs_,
                                        simulated_ai8_global_);
            simulated_ai8_pages_initialized_ = true;
        }
        auto effective = requested;
        if (requested.writeFields)
        {
            effective = simulatedAi8Page(requested.page, requested.selection, simulated_ai8_channels_,
                                         simulated_ai8_inputs_, simulated_ai8_outputs_, simulated_ai8_global_);
            applySimulatedAi8Changes(effective, requested);
            using namespace Ai8TemperatureControllerProtocol;
            if ((requested.writeFields & writeFieldBit(WriteField::ManualOutput)) && effective.channel.workMode != 3)
            {
                setAi8Error(errorCode, errorMessage, CommandErrorCode::ConfigApplyFailed,
                            QStringLiteral("Manual output requires manual work mode."));
                return false;
            }
        }
        switch (requested.page)
        {
        case Ai8TemperatureControllerProtocol::Page::Channel:
            effective.channel.displayedSetpointC = effective.channel.setpointC;
            simulated_ai8_channels_[static_cast<size_t>(requested.selection.channel - 1)] = effective.channel;
            break;
        case Ai8TemperatureControllerProtocol::Page::InputGroup:
            simulated_ai8_inputs_[static_cast<size_t>(requested.selection.inputGroup - 1)] = effective.input;
            break;
        case Ai8TemperatureControllerProtocol::Page::OutputGroup:
            simulated_ai8_outputs_[static_cast<size_t>(requested.selection.outputGroup - 1)] = effective.output;
            break;
        case Ai8TemperatureControllerProtocol::Page::Global:
            simulated_ai8_global_ = effective.global;
            break;
        }
        confirmed = simulatedAi8Page(requested.page,
                                     requested.selection,
                                     simulated_ai8_channels_,
                                     simulated_ai8_inputs_,
                                     simulated_ai8_outputs_,
                                     simulated_ai8_global_);
        setAi8Error(errorCode, errorMessage, CommandErrorCode::Ok,
                    QStringLiteral("AI-8 parameters were written and read back from simulation."));
        return true;
    }
    if (!ai8_temperature_controller_ || !ai8_temperature_controller_->isRunning())
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::DeviceNotConnected,
                    QStringLiteral("AI-8 collector is not running."));
        return false;
    }
    QString collectorError;
    if (!ai8_temperature_controller_->writePage(requested, &collectorError))
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::ConfigApplyFailed, collectorError);
        return false;
    }
    const bool ok = ai8_temperature_controller_->readPage(requested.page,
                                                           requested.selection,
                                                           confirmed,
                                                           &collectorError);
    setAi8Error(errorCode, errorMessage,
                ok ? CommandErrorCode::Ok : CommandErrorCode::ConfigApplyFailed,
                ok ? QStringLiteral("AI-8 parameters were written and read back.") : collectorError);
    return ok;
}

bool SkyDeviceManager::restoreAi8FactoryDefaults(Ai8TemperatureControllerProtocol::Page page,
                                                 const Ai8TemperatureControllerProtocol::Selection& selection,
                                                 Ai8TemperatureControllerProtocol::PageData& data,
                                                 CommandErrorCode *errorCode,
                                                 QString *errorMessage)
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) { setAi8Error(errorCode,errorMessage,CommandErrorCode::UnknownCommand,
        QStringLiteral("Unsupported: VLP1 does not expose AI8 factory reset."));return false; }
    if (!validAi8Page(page) || !validAi8Selection(selection))
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::InvalidPayload,
                    QStringLiteral("AI-8 page or selection is invalid."));
        return false;
    }
    if (ai8_temperature_controller_status_.state != DeviceState::Connected)
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::DeviceNotConnected,
                    QStringLiteral("AI-8 is not connected."));
        return false;
    }
    if (!simulate_data_)
    {
        setAi8Error(errorCode, errorMessage, CommandErrorCode::ConfigApplyFailed,
                    QStringLiteral("AI-8 factory reset is not supported by the collector."));
        return false;
    }
    initializeSimulatedAi8State(simulated_ai8_channels_,
                                simulated_ai8_inputs_,
                                simulated_ai8_outputs_,
                                simulated_ai8_global_);
    simulated_ai8_pages_initialized_ = true;
    data = simulatedAi8Page(page,
                            selection,
                            simulated_ai8_channels_,
                            simulated_ai8_inputs_,
                            simulated_ai8_outputs_,
                            simulated_ai8_global_);
    setAi8Error(errorCode, errorMessage, CommandErrorCode::Ok,
                QStringLiteral("AI-8 simulation parameters were restored to factory defaults."));
    return true;
}

EpsilonData SkyDeviceManager::latestEpsilon() const
{
    auto data=latest_epsilon_;
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) {
        const quint64 now=nowUs();
        if (!fpga_position_valid_ || !fpga_position_time_us_ || now-fpga_position_time_us_>2000000) {
            data.latitude_deg=data.longitude_deg=data.height_m=std::numeric_limits<double>::quiet_NaN();
            data.ecef_x_m=data.ecef_y_m=data.ecef_z_m=std::numeric_limits<double>::quiet_NaN();
            data.heading_valid=false;
        }
        if (!fpga_velocity_valid_ || !fpga_velocity_time_us_ || now-fpga_velocity_time_us_>2000000)
            data.vel_n_mps=data.vel_e_mps=data.vel_d_mps=std::numeric_limits<double>::quiet_NaN();
    }
    return data;
}

PtbData SkyDeviceManager::latestPtb() const
{
    return latest_ptb_;
}

Hc2aData SkyDeviceManager::latestHc2a() const
{
    return latest_hc2a_;
}

LidarData SkyDeviceManager::latestLidar() const
{
    return latest_lidar_;
}

TemperatureControllerData SkyDeviceManager::latestTemperatureController() const
{
    return latest_temperature_controller_;
}

Ai8TemperatureControllerProtocol::LiveData SkyDeviceManager::latestAi8TemperatureController() const
{
    return latest_ai8_temperature_controller_;
}

QVector<float> SkyDeviceManager::latestRawWaveform() const
{
    if (latest_raw_waveform_dirty_) {
        latest_raw_waveform_ = decodeTcpFloatPayload(latest_raw_waveform_payload_, latest_raw_waveform_encoding_);
        latest_raw_waveform_payload_.clear();
        latest_raw_waveform_dirty_ = false;
    }
    return latest_raw_waveform_;
}

QVector<float> SkyDeviceManager::latestWaveform() const
{
    return latest_waveform_;
}

WaveformFeature SkyDeviceManager::latestWaveformFeature() const
{
    return latest_feature_;
}

double SkyDeviceManager::waveTcpActualRateHz() const
{
    if (wave_tcp_status_.state != DeviceState::Connected || wave_tcp_status_.last_data_time_us == 0)
    {
        return 0.0;
    }
    const quint64 now = nowUs();
    if (now < wave_tcp_status_.last_data_time_us || now - wave_tcp_status_.last_data_time_us > 3'000'000ULL)
    {
        return 0.0;
    }
    if (wave_frame_time_samples_us_.size() < 2)
    {
        return 0.0;
    }
    const quint64 first = wave_frame_time_samples_us_.first();
    const quint64 last = wave_frame_time_samples_us_.last();
    if (last <= first)
    {
        return 0.0;
    }
    return static_cast<double>(wave_frame_time_samples_us_.size() - 1) * 1'000'000.0 /
           static_cast<double>(last - first);
}

void SkyDeviceManager::generateSimulatedData()
{
    if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay) return;
    simulate_phase_ += 0.04;
    const double seconds = sounding_clock_.elapsed() / 1000.0;
    constexpr double degrees=57.29577951308232;
    const auto nav=Ground::Devices::fpgaSimulatorNavigationAt(seconds);
    const auto air=Sounding::observeAt(seconds,nav.latitudeRadians*degrees,nav.longitudeRadians*degrees,-nav.downM,simulate_mode_);
    const double pressureHpa=air.pressurePa/100;
    const quint64 t = nowUs();
    for(auto id:{SkyDeviceId::Bmp390,SkyDeviceId::Sht45}) {
        auto &item=mutableStatus(id);const auto &bridge=id==SkyDeviceId::Bmp390?config_.bmp390:config_.sht45;
        if(item.state!=DeviceState::Connected||t-item.last_data_time_us<quint64(1000000/bridge.frequency_hz))continue;
        FpgaSensor::Reading reading;reading.source=id==SkyDeviceId::Bmp390?0x43:0x44;
        reading.kind=id==SkyDeviceId::Bmp390?FpgaSensor::SensorKind::Bmp390:FpgaSensor::SensorKind::Sht45;
        reading.validity={true,true,true,true};
        if(id==SkyDeviceId::Bmp390){reading.pressurePa=air.pressurePa+22+5*Sounding::noise();reading.temperatureC=air.cabinC+1.2;}
        else{reading.temperatureC=air.cabinC;reading.humidityPct=air.cabinHumidityPct;}
        ++item.rx_count;item.last_data_time_us=t;emit internalEnvironmentUpdated(reading);
    }

    if (epsilon_status_.state == DeviceState::Connected)
    {
        const auto attitude=Ground::Devices::simulatorAttitudeAt(seconds,nav);
        latest_epsilon_.valid = true;
        latest_epsilon_.timestamp = std::chrono::steady_clock::now();
        latest_epsilon_.device_timestamp_us = t;
        latest_epsilon_.utc_unix_s = t / 1000000ULL;
        latest_epsilon_.utc_microseconds = static_cast<quint32>(t % 1000000ULL);
        latest_epsilon_.gnss_fix_code = 6;
        latest_epsilon_.gnss_fix_text = "RTK_FIXED";
        latest_epsilon_.filter_status_bits = static_cast<uint16_t>(latest_epsilon_.gnss_fix_code << 4);
        latest_epsilon_.latitude_deg=nav.latitudeRadians*degrees;
        latest_epsilon_.longitude_deg=nav.longitudeRadians*degrees;
        latest_epsilon_.height_m=nav.heightM;
        const double n=6378137/std::sqrt(1-0.00669437999014*std::pow(std::sin(nav.latitudeRadians),2));
        latest_epsilon_.ecef_x_m=(n+nav.heightM)*std::cos(nav.latitudeRadians)*std::cos(nav.longitudeRadians);
        latest_epsilon_.ecef_y_m=(n+nav.heightM)*std::cos(nav.latitudeRadians)*std::sin(nav.longitudeRadians);
        latest_epsilon_.ecef_z_m=(n*(1-0.00669437999014)+nav.heightM)*std::sin(nav.latitudeRadians);
        latest_epsilon_.ned_n_m=nav.northM;
        latest_epsilon_.ned_e_m=nav.eastM;
        latest_epsilon_.ned_d_m=nav.downM;
        latest_epsilon_.roll_deg=attitude.roll*degrees;
        latest_epsilon_.pitch_deg=attitude.pitch*degrees;
        latest_epsilon_.yaw_deg=positiveDegrees(attitude.yaw*degrees);
        setQuaternionFromEuler(latest_epsilon_);
        const auto velocity=attitude.body(nav.velocityNed);
        const auto acceleration=attitude.body(nav.accelerationNed);
        const auto imu=attitude.body({nav.accelerationNed[0],nav.accelerationNed[1],nav.accelerationNed[2]-9.7936});
        const auto magnetic=attitude.body({335.8,-34.7,351.5});
        latest_epsilon_.vel_n_mps=nav.velocityNed[0];
        latest_epsilon_.vel_e_mps=nav.velocityNed[1];
        latest_epsilon_.vel_d_mps=nav.velocityNed[2];
        latest_epsilon_.body_vel_x_mps=velocity[0];
        latest_epsilon_.body_vel_y_mps=velocity[1];
        latest_epsilon_.body_vel_z_mps=velocity[2];
        latest_epsilon_.body_acc_x_mps2=acceleration[0];
        latest_epsilon_.body_acc_y_mps2=acceleration[1];
        latest_epsilon_.body_acc_z_mps2=acceleration[2];
        latest_epsilon_.ang_vel_x_radps=attitude.angularVelocity[0];
        latest_epsilon_.ang_vel_y_radps=attitude.angularVelocity[1];
        latest_epsilon_.ang_vel_z_radps=attitude.angularVelocity[2];
        latest_epsilon_.imu_gyr_x_radps=attitude.angularVelocity[0];
        latest_epsilon_.imu_gyr_y_radps=attitude.angularVelocity[1];
        latest_epsilon_.imu_gyr_z_radps=attitude.angularVelocity[2];
        latest_epsilon_.imu_acc_x_mps2=imu[0];
        latest_epsilon_.imu_acc_y_mps2=imu[1];
        latest_epsilon_.imu_acc_z_mps2=imu[2];
        latest_epsilon_.mag_x_mg=magnetic[0] + 0.8*Sounding::noise();
        latest_epsilon_.mag_y_mg=magnetic[1] + 0.8*Sounding::noise();
        latest_epsilon_.mag_z_mg=magnetic[2] + 0.8*Sounding::noise();
        const double canopy=Ground::Devices::simulatorCanopy(nav);
        latest_epsilon_.gnss_satellites=25-int(std::lround(5*canopy));
        latest_epsilon_.hdop=0.58+0.34*canopy;
        latest_epsilon_.vdop=0.88+0.44*canopy;
        latest_epsilon_.hacc_m=0.012+0.014*canopy;
        latest_epsilon_.vacc_m=0.020+0.022*canopy;
        latest_epsilon_.lat_std_m=latest_epsilon_.lon_std_m=latest_epsilon_.hacc_m*0.7071;
        latest_epsilon_.height_std_m=latest_epsilon_.vacc_m;
        latest_epsilon_.diff_age_s=0.3+std::fmod(seconds,1.0);
        latest_epsilon_.ned_acc_n_mps2=nav.accelerationNed[0];
        latest_epsilon_.ned_acc_e_mps2=nav.accelerationNed[1];
        latest_epsilon_.ned_acc_d_mps2=nav.accelerationNed[2];
        latest_epsilon_.imu_temp_c=air.cabinC+5.5;
        latest_epsilon_.pressure_temp_c=latest_epsilon_.imu_temp_c+0.2;
        latest_epsilon_.pressure_pa=air.pressurePa+12*Sounding::noise();
        latest_epsilon_.pressure_altitude_m=44330*(1-std::pow(latest_epsilon_.pressure_pa/101325,1/5.255));
        latest_epsilon_.heading_valid = true;
        latest_epsilon_.raw_frame_count++;
        const auto simulatedPacketRate = [this](uint8_t packetId, double fallbackHz) {
            const auto it = simulated_epsilon_packet_rates_.find(packetId);
            return it != simulated_epsilon_packet_rates_.end()
                ? static_cast<double>(it->second)
                : fallbackHz;
        };
        latest_epsilon_.imu_packet_rate_hz = simulatedPacketRate(0x40, 100.0);
        latest_epsilon_.ahrs_packet_rate_hz = simulatedPacketRate(0x41, 50.0);
        latest_epsilon_.insgps_packet_rate_hz = simulatedPacketRate(0x42, 50.0);
        latest_epsilon_.sys_state_packet_rate_hz = simulatedPacketRate(0x50, 10.0);
        latest_epsilon_.status_packet_rate_hz = simulatedPacketRate(0x53, 10.0);
        latest_epsilon_.raw_gnss_packet_rate_hz = simulatedPacketRate(0x59, 1.0);
        latest_epsilon_.satellite_packet_rate_hz = simulatedPacketRate(0x5A, 1.0);
        latest_epsilon_.geodetic_packet_rate_hz = simulatedPacketRate(0x5C, 10.0);
        latest_epsilon_.ecef_packet_rate_hz = simulatedPacketRate(0x5D, 10.0);
        latest_epsilon_.euler_orien_packet_rate_hz = simulatedPacketRate(0x63, 50.0);
        latest_epsilon_.quat_orien_packet_rate_hz = simulatedPacketRate(0x64, 50.0);
        const int observationRate=static_cast<int>(simulatedPacketRate(Ppk::kMsgRawSatellite,Ppk::kDefaultObservationRateHz));
        latest_epsilon_.raw_satellite_epoch_rate_hz=observationRate;
        if(observationRate>0 && t-simulated_observation_time_us_>=1000000ULL/observationRate)
        {
            simulated_observation_time_us_=t;
            Ppk::RawSatellitePacket packet;
            packet.epoch.unixSeconds=static_cast<uint32_t>(t/1000000ULL);
            packet.epoch.nanoseconds=static_cast<uint32_t>((t%1000000ULL)*1000ULL);
            packet.epoch.hostTimestampUs=t;packet.epoch.receiver=1;packet.totalPackets=1;
            for(uint8_t system: {uint8_t(1),uint8_t(2),uint8_t(3),uint8_t(4),uint8_t(6)})
            {
                Ppk::RawSatelliteObservation o;
                o.system=system;o.prn=1;o.elevationDeg=45;o.azimuthDeg=120;o.frequency=0;
                o.pseudoRangeM=22000000+system*100;o.carrierPhaseCycles=o.pseudoRangeM/0.19;
                o.dopplerHz=-150;o.snrDbHz=45;packet.epoch.observations.push_back(o);
            }
            const auto frame=Ppk::encodeRawSatelliteFrame(packet,simulated_navigation_serial_++);
            Ppk::RawSatelliteAssembler assembler;
            EpsilonCollector replay;
            replay.setRawFrameCallback([this](uint64_t host,uint8_t id,uint8_t serial,const uint8_t *data,size_t size){
                emit epsilonRawFrameReceived(host,id,serial,QByteArray(reinterpret_cast<const char *>(data),size));
            });
            replay.setRawSatelliteEpochCallback([this](const Ppk::RawSatelliteEpoch& epoch){
                emit epsilonObservationEpochReceived(Ppk::encodeEpoch(epoch));
            });
            replay.consumeRawSatelliteFrame(frame.data(),frame.size(),t,assembler);
        }
        std::vector<uint8_t> state(102,0);
        auto put=[&](size_t offset,auto value){std::memcpy(state.data()+offset,&value,sizeof(value));};
        put(6,static_cast<uint32_t>(t/1000000ULL));put(10,static_cast<uint32_t>(t%1000000ULL));
        put(2,quint16(0x6f));
        put(14,nav.latitudeRadians);put(22,nav.longitudeRadians);put(30,nav.heightM);
        for (int axis=0;axis<3;++axis) {
            put(38+4*axis,float(nav.velocityNed[axis]));
            put(50+4*axis,float(acceleration[axis]));
            put(78+4*axis,float(attitude.angularVelocity[axis]));
        }
        put(62,9.7936f);
        put(90,float(latest_epsilon_.lat_std_m));put(94,float(latest_epsilon_.lon_std_m));put(98,float(latest_epsilon_.vacc_m));
        put(66,static_cast<float>(degToRad(latest_epsilon_.roll_deg)));
        put(70,static_cast<float>(degToRad(latest_epsilon_.pitch_deg)));
        put(74,static_cast<float>(degToRad(latest_epsilon_.yaw_deg)));
        const auto stateFrame=Ppk::encodeFdilinkFrame(0x50,state,simulated_navigation_serial_++);
        emit epsilonRawFrameReceived(t,0x50,stateFrame[3],QByteArray(reinterpret_cast<const char *>(stateFrame.data()),stateFrame.size()));
        epsilon_status_.rx_count++;
        epsilon_status_.last_data_time_us = t;
        emit epsilonDataUpdated(latest_epsilon_);
    }

    const auto timestamp = latest_epsilon_.timestamp.time_since_epoch().count() == 0
        ? std::chrono::steady_clock::now()
        : latest_epsilon_.timestamp;

    if (ptb_status_.state == DeviceState::Connected)
    {
        latest_ptb_.valid = true;
        latest_ptb_.timestamp = timestamp;
        latest_ptb_.pressure_hpa = pressureHpa;
        ptb_status_.rx_count++;
        ptb_status_.last_data_time_us = t;
        emit ptbRawResponseReceived(t,QByteArray::number(pressureHpa,'f',2)+"\r\n");
        emit ptbDataUpdated(latest_ptb_);
    }

    if (hc2a_status_.state == DeviceState::Connected)
    {
        latest_hc2a_.valid = true;
        latest_hc2a_.timestamp = timestamp;
        latest_hc2a_.temperature = air.temperatureC;
        latest_hc2a_.humidity = air.humidityPct;
        hc2a_status_.rx_count++;
        hc2a_status_.last_data_time_us = t;
        QByteArray raw="{F00rdd 001;"+QByteArray::number(air.humidityPct,'f',2)+";%rh;000;=;"
            +QByteArray::number(air.temperatureC,'f',2)+";\xB0" "C;000;=;nc;---.--;\xB0" "C;000; ;020;V1.2-1;0000000002;HC2A;000;";
        unsigned sum=0;
        for(unsigned char c : raw) sum+=c;
        raw.append(char((sum&0x3f)+0x20)).append('\r');
        emit hc2aRawResponseReceived(t,raw);
        emit hc2aDataUpdated(latest_hc2a_);
    }

    if (lidar_status_.state == DeviceState::Connected)
    {
        latest_lidar_.valid = true;
        latest_lidar_.timestamp = timestamp;
        latest_lidar_.distance_m = air.heightM;
        lidar_status_.rx_count++;
        lidar_status_.last_data_time_us = t;
        const auto cm=quint16(std::lround(air.heightM*100));
        QByteArray raw;
        raw.append(char(Sdfm300::kHeader)).append(char(cm)).append(char(cm>>8)).append(char(~((cm&255)+(cm>>8))));
        emit lidarRawFrameReceived(t,Sdfm300::kRecordType,raw);
        emit lidarDataUpdated(latest_lidar_);
    }

    const auto modbusResponse=[](int slave,const QByteArray& words) {
        QByteArray frame;
        frame.append(char(slave)).append(char(3)).append(char(words.size())).append(words);
        const auto crc=TemperatureControllerProtocol::modbusCrc16(frame);
        return frame.append(char(crc)).append(char(crc>>8));
    };
    for (int i = 0; i < 2; ++i)
    {
        auto& endpoint = i ? tec103_remote_status_ : temperature_controller_status_;
        if (endpoint.state != DeviceState::Connected) continue;
        auto& sample = tec_samples_[i];
        const auto& config = i ? config_.tec103_remote : config_.temperature_controller;
        initializeSimulatedTemperatureController(sample);
        sample.timestamp = timestamp;
        sample.valid = true;
        sample.internal_temperature_c =
            air.cabinC + 1.5;
        sample.device_address = config.slave_address;
        {
            auto& channel = sample.channels[0];
            if (!std::isfinite(channel.measured_temperature_c))
            {
                channel.measured_temperature_c = std::isfinite(channel.target_temperature_c)
                    ? channel.target_temperature_c - 1.5
                    : 24.0;
            }
            const double target = std::isfinite(channel.target_temperature_c)
                ? channel.target_temperature_c
                : 25.0;
            channel.measured_temperature_c += ((channel.output_enabled ? target : air.cabinC) + 0.035 * std::sin(seconds*0.4) - channel.measured_temperature_c) * 0.06;
            if (channel.output_enabled)
            {
                const double demand = std::abs(target - channel.measured_temperature_c) * 18.0;
                const double maxOutput = std::max(0, channel.max_output_percent);
                channel.output_percent = std::clamp(demand, 0.0, maxOutput);
                channel.output_current_a = channel.output_percent * 0.02;
            }
            else
            {
                channel.output_percent = 0.0;
                channel.output_current_a = 0.0;
            }
        }
        {
            const auto value=qint32(std::lround(sample.channels[0].measured_temperature_c*100000));
            QByteArray words;
            for(int shift : {24,16,8,0}) words.append(char(quint32(value)>>shift));
            emit laserTemperatureControllerRawResponseReceived(t,quint16((i+1)*0x1000+2),
                modbusResponse(config.slave_address,words));
        }
        endpoint.rx_count++;
        endpoint.last_data_time_us = t;
        latest_temperature_controller_.updateTec103(i, sample);
        emit temperatureControllerDataUpdated(latest_temperature_controller_);
    }

    if (ai8_temperature_controller_status_.state == DeviceState::Connected)
    {
        latest_ai8_temperature_controller_.valid = true;
        latest_ai8_temperature_controller_.controlStatesValid = true;
        latest_ai8_temperature_controller_.alarmStatusValid = true;
        latest_ai8_temperature_controller_.mainStatusValid = true;
        latest_ai8_temperature_controller_.mainStatusRaw = 0;
        latest_ai8_temperature_controller_.errorMessage.clear();
        for (int i = 0; i < Ai8TemperatureControllerProtocol::kChannelCount; ++i)
        {
            auto &measured = latest_ai8_temperature_controller_.measuredC[i];
            const double target = simulated_ai8_pages_initialized_ ? simulated_ai8_channels_[i].setpointC : Sounding::zoneTargetsC[i];
            if (!std::isfinite(measured)) measured = target;
            measured += (target + 0.035 * std::sin(seconds*0.4+i) - measured) * 0.06;
            latest_ai8_temperature_controller_.controlStates[static_cast<size_t>(i)] =
                Ai8TemperatureControllerProtocol::decodeChannelControlState(
                    Ai8TemperatureControllerProtocol::simulatedControlByte(
                        simulated_ai8_channels_[i].workMode, simulated_ai8_global_.runStateRaw), 2);
        }
        latest_ai8_temperature_controller_.alarmStatusRegisters.fill(0);
        QByteArray words;
        for (double temperature : latest_ai8_temperature_controller_.measuredC) {
            const auto value=quint16(std::lround(temperature*10));
            words.append(char(value>>8)).append(char(value));
        }
        emit systemTemperatureControllerRawResponseReceived(t,SessionRawDat::kRecordTypeSystemTemperatureMeasuredValues,
            modbusResponse(config_.ai8_temperature_controller.slave_address,words));
        ai8_temperature_controller_status_.rx_count++;
        ai8_temperature_controller_status_.last_data_time_us = t;
        emit ai8TemperatureControllerDataUpdated(latest_ai8_temperature_controller_);
    }

    if (wave_tcp_status_.state == DeviceState::Connected)
    {
        latest_raw_waveform_dirty_ = false;
        latest_raw_waveform_payload_.clear();
        if (latest_raw_waveform_.isEmpty())
        {
            latest_raw_waveform_.resize(50000);
        }
        if (latest_waveform_.isEmpty())
        {
            latest_waveform_.resize(50000);
        }
        const double peak = air.inSitu1368/Sounding::kSimulatedInSitu1368Slope;
        const double center = simulate_mode_ == SimulatorDataMode::Random ? 0.5 + 0.25*Sounding::noise() : 0.5;
        for (int i = 0; i < latest_waveform_.size(); ++i)
        {
            const double u = double(i) / (latest_waveform_.size()-1);
            const double z = (u-center) / (0.09*(0.65+0.35*air.pressurePa/101325));
            latest_raw_waveform_[i] = float(u - 0.5 + 0.1*std::sin(2*3.141592653589793*24*u) - peak*Sounding::absorption(z));
            latest_waveform_[i] = float(peak*Sounding::secondHarmonic(z));
        }
        wave_tcp_status_.rx_count++;
        wave_tcp_status_.last_data_time_us = t;
        emit tcpRawWaveFrameReceived(t,
            QByteArray(reinterpret_cast<const char*>(latest_raw_waveform_.constData()),latest_raw_waveform_.size()*sizeof(float)),
            QByteArray(reinterpret_cast<const char*>(latest_waveform_.constData()),latest_waveform_.size()*sizeof(float)),
            Q_BYTE_ORDER==Q_LITTLE_ENDIAN ? TcpFloatEncoding::LittleEndian : TcpFloatEncoding::BigEndian);
        publishWaveform(latest_waveform_);
    }
}

void SkyDeviceManager::onWaveTcpConnected()
{
    const auto generation = wave_connection_generation_;
    QPointer<SkyDeviceManager> self(this);
    finishWaveTcpConnect(QStringLiteral("wave_tcp_connect_succeeded"), false);
    if (!self || generation != wave_connection_generation_) return;
    setState(SkyDeviceId::WaveTcp, DeviceState::Connected);
}

void SkyDeviceManager::onWaveTcpDisconnected()
{
    const auto generation = wave_connection_generation_;
    QPointer<SkyDeviceManager> self(this);
    finishWaveTcpConnect(QStringLiteral("wave_tcp_connect_failed"), true);
    if (!self || generation != wave_connection_generation_) return;
    invalidateDeviceData(SkyDeviceId::WaveTcp);
    setState(SkyDeviceId::WaveTcp, DeviceState::Disconnected);
}

void SkyDeviceManager::onWaveTcpReadyRead()
{
    if (!wave_socket_)
    {
        return;
    }
    wave_buffer_.append(wave_socket_->readAll());
    processWaveTcpBuffer();
}

void SkyDeviceManager::onWaveTcpError(QAbstractSocket::SocketError error)
{
    const auto generation = wave_connection_generation_;
    QPointer<SkyDeviceManager> self(this);
    const QVariantMap details{{QStringLiteral("socket_error"), static_cast<int>(error)},
                              {QStringLiteral("system_error"), wave_socket_ ? wave_socket_->errorString() : QString()}};
    finishWaveTcpConnect(QStringLiteral("wave_tcp_connect_failed"), true, details);
    if (!self || generation != wave_connection_generation_) return;
    invalidateDeviceData(SkyDeviceId::WaveTcp);
    setState(SkyDeviceId::WaveTcp, DeviceState::Error, 1);
}

void SkyDeviceManager::initializeStatuses()
{
    bmp390_status_.device_id=SkyDeviceId::Bmp390;
    sht45_status_.device_id=SkyDeviceId::Sht45;
    fpga_status_.device_id = SkyDeviceId::Fpga;
    epsilon_status_.device_id = SkyDeviceId::Epsilon;
    ptb_status_.device_id = SkyDeviceId::Ptb;
    hc2a_status_.device_id = SkyDeviceId::Hc2a;
    lidar_status_.device_id = SkyDeviceId::Lidar;
    wave_tcp_status_.device_id = SkyDeviceId::WaveTcp;
    temperature_controller_status_.device_id = SkyDeviceId::TemperatureController;
    tec103_remote_status_.device_id = SkyDeviceId::Tec103Remote;
    ai8_temperature_controller_status_.device_id = SkyDeviceId::Ai8TemperatureController;
}

void SkyDeviceManager::setState(SkyDeviceId id, DeviceState state, quint16 errorCode)
{
    DeviceStatusItem& item = mutableStatus(id);
    if (item.state == state && item.error_code == errorCode)
    {
        return;
    }
    item.state = state;
    item.error_code = errorCode;
    const DeviceStatusItem snapshot = item;
    emit deviceStatusChanged(id, snapshot);
}

DeviceStatusItem& SkyDeviceManager::mutableStatus(SkyDeviceId id)
{
    switch (id)
    {
    case SkyDeviceId::Bmp390: return bmp390_status_;
    case SkyDeviceId::Sht45: return sht45_status_;
    case SkyDeviceId::Fpga: return fpga_status_;
    case SkyDeviceId::Epsilon:
        return epsilon_status_;
    case SkyDeviceId::Ptb:
        return ptb_status_;
    case SkyDeviceId::Hc2a:
        return hc2a_status_;
    case SkyDeviceId::Lidar:
        return lidar_status_;
    case SkyDeviceId::Tec103Remote: return tec103_remote_status_;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController:
        return temperature_controller_status_;
    case SkyDeviceId::Ai8TemperatureController:
        return ai8_temperature_controller_status_;
    case SkyDeviceId::WaveTcp:
        return wave_tcp_status_;
    case SkyDeviceId::All:
        break;
    }
    return epsilon_status_;
}

SerialDeviceConfig SkyDeviceManager::serialConfigFor(SkyDeviceId id) const
{
    switch (id)
    {
    case SkyDeviceId::Epsilon:
        return serialConfigFromEpsilonConfig(config_.epsilon);
    case SkyDeviceId::Ptb:
        return config_.ptb;
    case SkyDeviceId::Hc2a:
        return config_.hc2a;
    case SkyDeviceId::Lidar:
        return config_.lidar;
    case SkyDeviceId::Tec103Remote:
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController:
    case SkyDeviceId::Ai8TemperatureController:
    case SkyDeviceId::WaveTcp:
    case SkyDeviceId::All:
        break;
    }
    return SerialDeviceConfig();
}

bool SkyDeviceManager::connectSerialCollector(SkyDeviceId id, const SerialDeviceConfig& config, CommandErrorCode *errorCode)
{
    if (!config.enabled)
    {
        setState(id, DeviceState::Disabled);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }

    setState(id, DeviceState::Connecting);
    auto fail = [&](CommandErrorCode code) {
        QString systemError;
        const auto stop = [&systemError](auto& collector) {
            if (collector) systemError = QString::fromStdString(collector->getLastError());
            stopCollector(collector);
        };
        switch (id)
        {
        case SkyDeviceId::Epsilon:
            stop(epsilon_);
            break;
        case SkyDeviceId::Ptb:
            stop(ptb_);
            break;
        case SkyDeviceId::Hc2a:
            stop(hc2a_);
            break;
        case SkyDeviceId::Lidar:
            stop(lidar_);
            break;
        case SkyDeviceId::Tec103Remote:
            stop(tec103_remote_);
            break;
        case SkyDeviceId::Tec103InSitu:
        case SkyDeviceId::TemperatureController:
            stop(temperature_controller_);
            break;
        case SkyDeviceId::Ai8TemperatureController:
            stop(ai8_temperature_controller_);
            break;
        case SkyDeviceId::WaveTcp:
        case SkyDeviceId::All:
            break;
        }
        invalidateDeviceData(id);
        setState(id, DeviceState::Error, static_cast<quint16>(code));
        publishDeviceLog(LogLevel::Warning,
                         QStringLiteral("device.connection"),
                         QStringLiteral("sky_serial_connection_failed"),
                         QStringLiteral("%1 连接失败。").arg(skyDeviceIdName(id)),
                         {{QStringLiteral("device_id"), skyDeviceIdName(id)},
                          {QStringLiteral("port"), config.port},
                          {QStringLiteral("baud"), config.baud_rate},
                          {QStringLiteral("result_code"), static_cast<int>(code)},
                          {QStringLiteral("system_error"), systemError}});
        if (errorCode) *errorCode = code;
        return false;
    };

    auto logCallback = [this, id](const std::string& message) {
        const QString raw = QString::fromStdString(message);
        const QString summary = raw.simplified().left(240);
        publishDeviceLog(LogLevel::Debug,
                         QStringLiteral("device.collector"),
                         QStringLiteral("device_collector_output"),
                         QStringLiteral("%1：%2").arg(skyDeviceIdName(id), summary),
                         {{QStringLiteral("device_id"), skyDeviceIdName(id)},
                          {QStringLiteral("process_output"), raw},
                          {QStringLiteral("external_raw_text"), true}});
    };
    auto structuredLogCallback = [this, id](LogLevel level,
                                            const std::string& category,
                                            const std::string& event,
                                            const std::string& message,
                                            DataCollector::StructuredLogFields fields,
                                            const char *file, const char *function, int line) {
        QVariantMap mappedFields = structuredLogFieldsFromStd(fields);
        mappedFields.insert(QStringLiteral("device_id"), skyDeviceIdName(id));
        publishDeviceLog(level,
                         QString::fromStdString(category),
                         QString::fromStdString(event),
                         QString::fromStdString(message),
                         mappedFields, file, function, line);
    };

    switch (id)
    {
    case SkyDeviceId::Epsilon:
        epsilon_ = std::make_shared<EpsilonCollector>();
        epsilon_->setLogCallback(logCallback);
        epsilon_->setLocatedStructuredLogCallback(structuredLogCallback);
        epsilon_->setSampleRate(static_cast<int>(config.frequency_hz));
        epsilon_->setDataCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<EpsilonCollector>(epsilon_)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<EpsilonCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const EpsilonData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, collector, data]() {
                if (!self || self->epsilon_ != collector)
                {
                    return;
                }
                self->handleEpsilonData(data);
            }, Qt::QueuedConnection);
        });
        epsilon_->setRawFrameCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<EpsilonCollector>(epsilon_)](
                                          uint64_t hostTimestampUs,
                                          uint8_t packetId,
                                          uint8_t serialNumber,
                                          const uint8_t* frameData,
                                          size_t size) {
            if (!self || !frameData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<EpsilonCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = SkyDeviceId::Epsilon;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.metadata = packetId;
            event.serialNumber = serialNumber;
            event.payload = QByteArray(reinterpret_cast<const char*>(frameData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        epsilon_->setRawSatelliteEpochCallback([self = QPointer<SkyDeviceManager>(this),
            weakCollector = std::weak_ptr<EpsilonCollector>(epsilon_)](const Ppk::RawSatelliteEpoch& epoch) {
            if (!self) return;
            const auto collector=weakCollector.lock();if(!collector)return;
            PendingRawEvent event;event.deviceId=SkyDeviceId::Epsilon;event.collectorIdentity=collector.get();
            event.observationEpoch=true;event.timestampUs=epoch.hostTimestampUs;event.payload=Ppk::encodeEpoch(epoch);
            self->enqueueRawEvent(std::move(event));
        });
        if (!epsilon_->start(config.port.toStdString(), SerialConfig::N81(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!epsilon_->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!epsilon_->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    case SkyDeviceId::Ptb:
        ptb_ = std::make_shared<PtbCollector>();
        ptb_->setProtocol(pressureProtocolForSource(config.source));
        ptb_->setLogCallback(logCallback);
        ptb_->setLocatedStructuredLogCallback(structuredLogCallback);
        ptb_->setSampleRate(static_cast<int>(config.frequency_hz));
        ptb_->setDataCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<PtbCollector>(ptb_)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<PtbCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const PtbData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, collector, data]() {
                if (!self || self->ptb_ != collector)
                {
                    return;
                }
                self->handlePtbData(data);
            }, Qt::QueuedConnection);
        });
        ptb_->setRawResponseCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<PtbCollector>(ptb_)](
                                         uint64_t hostTimestampUs,
                                         const uint8_t* responseData,
                                         size_t size) {
            if (!self || !responseData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<PtbCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = SkyDeviceId::Ptb;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.payload = QByteArray(reinterpret_cast<const char*>(responseData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        if (!ptb_->start(config.port.toStdString(),
                         pressureProtocolForSource(config.source) == PressureSensorProtocol::Bmp390Serial
                             ? SerialConfig::N81(config.baud_rate)
                             : SerialConfig::E71(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!ptb_->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        ptb_->setDeviceSampleRate(static_cast<int>(config.frequency_hz));
        if (ptb_->protocol() == PressureSensorProtocol::Ptb210)
            if (const auto *context = currentLogContext()) ptb_->setStartupLogContext(*context);
        if (!ptb_->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    case SkyDeviceId::Hc2a:
        hc2a_ = std::make_shared<Hc2aCollector>();
        hc2a_->setProtocol(humidityProtocolForSource(config.source));
        hc2a_->setLogCallback(logCallback);
        hc2a_->setLocatedStructuredLogCallback(structuredLogCallback);
        hc2a_->setSampleRate(static_cast<int>(config.frequency_hz));
        hc2a_->setDataCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<Hc2aCollector>(hc2a_)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<Hc2aCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const Hc2aData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, collector, data]() {
                if (!self || self->hc2a_ != collector)
                {
                    return;
                }
                self->handleHc2aData(data);
            }, Qt::QueuedConnection);
        });
        hc2a_->setRawResponseCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<Hc2aCollector>(hc2a_)](
                                         uint64_t hostTimestampUs,
                                         const uint8_t* responseData,
                                         size_t size) {
            if (!self || !responseData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<Hc2aCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = SkyDeviceId::Hc2a;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.payload = QByteArray(reinterpret_cast<const char*>(responseData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        if (!hc2a_->start(config.port.toStdString(),
                         SerialConfig::N81(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!hc2a_->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!hc2a_->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    case SkyDeviceId::Lidar:
        lidar_ = std::make_shared<LidarCollector>();
        lidar_->setLogCallback(logCallback);
        lidar_->setLocatedStructuredLogCallback(structuredLogCallback);
        lidar_->setSampleRate(static_cast<int>(config.frequency_hz));
        lidar_->setDataCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<LidarCollector>(lidar_)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<LidarCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const LidarData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, collector, data]() {
                if (!self || self->lidar_ != collector)
                {
                    return;
                }
                self->handleLidarData(data);
            }, Qt::QueuedConnection);
        });
        lidar_->setRawFrameCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<LidarCollector>(lidar_)](
                                        uint64_t hostTimestampUs,
                                        LidarProtocol protocol,
                                        const uint8_t* frameData,
                                        size_t size) {
            if (!self || !frameData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<LidarCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = SkyDeviceId::Lidar;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.metadata = static_cast<quint16>(protocol);
            event.payload = QByteArray(reinterpret_cast<const char*>(frameData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        if (!lidar_->start(config.port.toStdString(), SerialConfig::N81(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!lidar_->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        lidar_->setDeviceSampleRate(static_cast<int>(config.frequency_hz));
        if (!lidar_->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::Tec103Remote:
    case SkyDeviceId::TemperatureController: {
        const bool remote = id == SkyDeviceId::Tec103Remote;
        auto& endpoint = remote ? tec103_remote_ : temperature_controller_;
        endpoint = std::make_shared<TemperatureControllerCollector>();
        endpoint->setLogCallback(logCallback);
        endpoint->setLocatedStructuredLogCallback(structuredLogCallback);
        endpoint->setSampleRate(static_cast<int>(config.frequency_hz));
        endpoint->setSlaveAddress(static_cast<uint8_t>(std::clamp((remote ? config_.tec103_remote : config_.temperature_controller).slave_address, 1, 247)));
        endpoint->setDataCallback([id, self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<TemperatureControllerCollector>(endpoint)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<TemperatureControllerCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const TemperatureControllerData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, id, collector, data]() {
                if (!self || (id == SkyDeviceId::Tec103Remote ? self->tec103_remote_ : self->temperature_controller_) != collector)
                {
                    return;
                }
                auto& status = self->mutableStatus(id);
                status.last_data_time_us = data.valid ? nowUs() : 0;
                if (data.valid) ++status.rx_count;
                self->latest_temperature_controller_.updateTec103(id == SkyDeviceId::Tec103Remote, data);
                emit self->temperatureControllerDataUpdated(self->latest_temperature_controller_);
            }, Qt::QueuedConnection);
        });
        endpoint->setRawFrameCallback(
            [id, self = QPointer<SkyDeviceManager>(this),
             weakCollector = std::weak_ptr<TemperatureControllerCollector>(endpoint)](
                uint64_t hostTimestampUs,
                uint16_t recordType,
                const uint8_t* frameData,
                size_t size) {
            if (!self || !frameData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<TemperatureControllerCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = id;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.metadata = Session::tec103RawRecordType(id == SkyDeviceId::Tec103Remote, recordType);
            event.payload = QByteArray(reinterpret_cast<const char*>(frameData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        if (!endpoint->start(config.port.toStdString(), SerialConfig::N81(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!endpoint->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!endpoint->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    }
    case SkyDeviceId::Ai8TemperatureController:
        ai8_temperature_controller_ = std::make_shared<Ai8TemperatureControllerCollector>();
        ai8_temperature_controller_->setLogCallback(logCallback);
        ai8_temperature_controller_->setLocatedStructuredLogCallback(structuredLogCallback);
        ai8_temperature_controller_->setSampleRate(static_cast<int>(config.frequency_hz));
        ai8_temperature_controller_->setSlaveAddress(
            static_cast<uint8_t>(std::clamp(config_.ai8_temperature_controller.slave_address, 1, 88)));
        ai8_temperature_controller_->setDataCallback([self = QPointer<SkyDeviceManager>(this), weakCollector = std::weak_ptr<Ai8TemperatureControllerCollector>(ai8_temperature_controller_)]() {
            if (!self)
            {
                return;
            }
            const std::shared_ptr<Ai8TemperatureControllerCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            const Ai8TemperatureControllerProtocol::LiveData data = collector->getLatestData();
            QMetaObject::invokeMethod(self.data(), [self, collector, data]() {
                if (!self || self->ai8_temperature_controller_ != collector)
                {
                    return;
                }
                self->handleAi8TemperatureControllerData(data);
            }, Qt::QueuedConnection);
        });
        ai8_temperature_controller_->setRawFrameCallback(
            [self = QPointer<SkyDeviceManager>(this),
             weakCollector = std::weak_ptr<Ai8TemperatureControllerCollector>(ai8_temperature_controller_)](
                uint64_t hostTimestampUs,
                uint16_t recordType,
                const uint8_t* frameData,
                size_t size) {
            if (!self || !frameData || size > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return;
            }
            const std::shared_ptr<Ai8TemperatureControllerCollector> collector = weakCollector.lock();
            if (!collector)
            {
                return;
            }
            PendingRawEvent event;
            event.deviceId = SkyDeviceId::Ai8TemperatureController;
            event.collectorIdentity = collector.get();
            event.timestampUs = static_cast<quint64>(hostTimestampUs);
            event.metadata = recordType;
            event.payload = QByteArray(reinterpret_cast<const char*>(frameData), static_cast<int>(size));
            self->enqueueRawEvent(std::move(event));
        });
        if (!ai8_temperature_controller_->start(config.port.toStdString(), SerialConfig::N81(config.baud_rate))) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!ai8_temperature_controller_->checkDeviceResponse()) return fail(CommandErrorCode::DeviceConnectFailed);
        if (!ai8_temperature_controller_->startStreaming()) return fail(CommandErrorCode::DeviceConnectFailed);
        break;
    case SkyDeviceId::WaveTcp:
    case SkyDeviceId::All:
        return fail(CommandErrorCode::InvalidDeviceId);
    }

    setState(id, DeviceState::Connected);
    if (id == SkyDeviceId::Epsilon && !config_.epsilon.packet_rates.empty())
    {
        EpsilonPacketRatesOperation operation;
        operation.packet_rates = config_.epsilon.packet_rates;
        int maxPacketRateHz = 0;
        for (const auto& entry : operation.packet_rates)
        {
            maxPacketRateHz = std::max(maxPacketRateHz, entry.second);
        }
        const int callbackRateHz = maxPacketRateHz > 0
            ? maxPacketRateHz
            : static_cast<int>(kDefaultEpsilonCallbackRateHz);
        operation.output_rate_hz = callbackRateHz;
        operation.callback_rate_hz = callbackRateHz;
        CommandErrorCode packetRateError = CommandErrorCode::Ok;
        QString packetRateErrorMessage;
        if (!configureEpsilonPacketRates(operation,
                                         &packetRateError,
                                         &packetRateErrorMessage,
                                         false))
        {
            disconnectDeviceInternal(id, nullptr, false);
            if (errorCode) *errorCode = packetRateError;
            return false;
        }
    }
    if (errorCode) *errorCode = CommandErrorCode::Ok;
    return true;
}

void SkyDeviceManager::handleEpsilonData(const EpsilonData& data)
{
    latest_epsilon_ = data;
    epsilon_status_.rx_count++;
    epsilon_status_.last_data_time_us = nowUs();
    emit epsilonDataUpdated(latest_epsilon_);
}

void SkyDeviceManager::handlePtbData(const PtbData& data)
{
    latest_ptb_ = data;
    ptb_status_.rx_count++;
    ptb_status_.last_data_time_us = nowUs();
    emit ptbDataUpdated(latest_ptb_);
}

void SkyDeviceManager::handleHc2aData(const Hc2aData& data)
{
    latest_hc2a_ = data;
    hc2a_status_.rx_count++;
    hc2a_status_.last_data_time_us = nowUs();
    emit hc2aDataUpdated(latest_hc2a_);
}

void SkyDeviceManager::handleLidarData(const LidarData& data)
{
    latest_lidar_ = data;
    lidar_status_.rx_count++;
    lidar_status_.last_data_time_us = nowUs();
    emit lidarDataUpdated(latest_lidar_);
}

void SkyDeviceManager::handleTemperatureControllerData(const TemperatureControllerData& data)
{
    latest_temperature_controller_ = data;
    temperature_controller_status_.rx_count++;
    temperature_controller_status_.last_data_time_us = nowUs();
    emit temperatureControllerDataUpdated(latest_temperature_controller_);
}

void SkyDeviceManager::handleAi8TemperatureControllerData(const Ai8TemperatureControllerProtocol::LiveData& data)
{
    latest_ai8_temperature_controller_ = data;
    ai8_temperature_controller_status_.rx_count++;
    ai8_temperature_controller_status_.last_data_time_us = nowUs();
    emit ai8TemperatureControllerDataUpdated(latest_ai8_temperature_controller_);
}

bool SkyDeviceManager::connectWaveTcp(CommandErrorCode *errorCode)
{
    if (!config_.wave_tcp.enabled)
    {
        setState(SkyDeviceId::WaveTcp, DeviceState::Disabled);
        if (errorCode) *errorCode = CommandErrorCode::Ok;
        return true;
    }
    const quint64 generation = wave_connection_generation_ + 1;
    QPointer<SkyDeviceManager> self(this);
    disconnectWaveTcp();
    if (!self || generation != wave_connection_generation_) return false;
    if (const auto *context = currentLogContext())
    {
        wave_connect_correlation_id_ = context->correlationId;
        wave_connect_session_id_ = context->sessionId;
    }
    setState(SkyDeviceId::WaveTcp, DeviceState::Connecting);
    if (!self || generation != wave_connection_generation_) return false;
    QTcpSocket *socket = new QTcpSocket(this);
    wave_socket_ = socket;
    socket->setProperty("vaporview_target_host", config_.wave_tcp.host);
    socket->setProperty("vaporview_target_port", config_.wave_tcp.port);
    connect(socket, &QTcpSocket::connected, this, [this, socket]() {
        if (socket == wave_socket_)
        {
            onWaveTcpConnected();
        }
    });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
        if (socket == wave_socket_)
        {
            onWaveTcpDisconnected();
        }
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
        if (socket == wave_socket_)
        {
            onWaveTcpReadyRead();
        }
    });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (socket == wave_socket_)
        {
            onWaveTcpError(error);
        }
    });
    wave_socket_->connectToHost(config_.wave_tcp.host, static_cast<quint16>(config_.wave_tcp.port));
    if (errorCode) *errorCode = CommandErrorCode::Ok;
    return true;
}

void SkyDeviceManager::disconnectWaveTcp()
{
    ++wave_connection_generation_;
    QTcpSocket *socket = wave_socket_;
    wave_socket_ = nullptr;
    wave_buffer_.clear();
    latest_raw_waveform_.clear();
    latest_raw_waveform_payload_.clear();
    latest_raw_waveform_encoding_ = TcpFloatEncoding::Unknown;
    latest_raw_waveform_dirty_ = false;
    if (socket)
    {
        socket->disconnectFromHost();
        socket->deleteLater();
    }
    finishWaveTcpConnect(QStringLiteral("wave_tcp_connect_cancelled"), true);
}

void SkyDeviceManager::finishWaveTcpConnect(const QString& event, bool failed, QVariantMap details)
{
    if (wave_connect_correlation_id_.isEmpty())
    {
        wave_connect_session_id_.clear();
        return;
    }
    const LogContext context{std::move(wave_connect_correlation_id_), std::move(wave_connect_session_id_)};
    wave_connect_correlation_id_.clear();
    wave_connect_session_id_.clear();
    ScopedLogContext scope(context);
    if (wave_socket_) {
        details.insert(QStringLiteral("host"), wave_socket_->property("vaporview_target_host"));
        details.insert(QStringLiteral("port"), wave_socket_->property("vaporview_target_port"));
    }
    details.insert(QStringLiteral("event"), event);
    details.insert(QStringLiteral("reason_code"), failed ? QStringLiteral("WAVE_TCP_CONNECT_FAILED") : QStringLiteral("WAVE_TCP_CONNECTED"));
    publishDeviceLog(failed ? LogLevel::Warning : LogLevel::Info,
                     QStringLiteral("device.wave_tcp"), event,
                     failed ? QStringLiteral("Wave TCP 连接失败或已取消。") : QStringLiteral("Wave TCP 已连接。"),
                     details);
}

void SkyDeviceManager::processWaveTcpBuffer()
{
    const auto generation = wave_connection_generation_;
    const QPointer<SkyDeviceManager> self(this);
    qsizetype consumedBytes = 0;
    while (wave_buffer_.size() - consumedBytes >= kWaveTcpHeaderSize)
    {
        const qsizetype available = wave_buffer_.size() - consumedBytes;
        const char* unread = wave_buffer_.constData() + consumedBytes;
        bool foundCandidate = false;
        bool frameComplete = false;
        int frameOffset = 0;
        quint32 rawSize = 0;
        quint32 harmonicSize = 0;
        WaveTcpHeaderOrder headerOrder = WaveTcpHeaderOrder::LittleEndian;

        const WaveTcpHeaderOrder orders[] = {
            WaveTcpHeaderOrder::LittleEndian,
            WaveTcpHeaderOrder::BigEndian,
        };
        for (int offset = 0; offset <= available - kWaveTcpHeaderSize && !foundCandidate; ++offset)
        {
            for (WaveTcpHeaderOrder order : orders)
            {
                const quint32 candidateRawSize = decodeWaveTcpHeader(unread + offset, order);
                if (!isValidWaveTcpPayloadSize(candidateRawSize))
                {
                    continue;
                }

                const qsizetype secondHeaderOffset =
                    static_cast<qsizetype>(offset) + kWaveTcpHeaderSize + static_cast<qsizetype>(candidateRawSize);
                if (secondHeaderOffset + kWaveTcpHeaderSize > available)
                {
                    foundCandidate = true;
                    frameOffset = offset;
                    rawSize = candidateRawSize;
                    headerOrder = order;
                    break;
                }

                const quint32 candidateHarmonicSize = decodeWaveTcpHeader(unread + secondHeaderOffset, order);
                if (!isValidWaveTcpPayloadSize(candidateHarmonicSize))
                {
                    continue;
                }

                const qsizetype frameSize =
                    secondHeaderOffset + kWaveTcpHeaderSize + static_cast<qsizetype>(candidateHarmonicSize);
                foundCandidate = true;
                frameComplete = frameSize <= available;
                frameOffset = offset;
                rawSize = candidateRawSize;
                harmonicSize = candidateHarmonicSize;
                headerOrder = order;
                break;
            }
        }

        if (!foundCandidate)
        {
            const int bytesToDrop = static_cast<int>(
                std::max<qsizetype>(0, available - (kWaveTcpHeaderSize - 1)));
            if (bytesToDrop > 0)
            {
                consumedBytes += bytesToDrop;
                publishDeviceLog(LogLevel::Warning,
                                 QStringLiteral("device.wave_tcp"),
                                 QStringLiteral("wave_tcp_resync_discarded_bytes"),
                                 QStringLiteral("Wave TCP 重新同步时已丢弃部分字节。"),
                                 {{QStringLiteral("reason_code"), QStringLiteral("WAVE_TCP_FRAME_HEADER_NOT_FOUND")},
                                  {QStringLiteral("dropped_bytes"), bytesToDrop}});
            }
            break;
        }

        if (frameOffset > 0)
        {
            consumedBytes += frameOffset;
            publishDeviceLog(LogLevel::Warning,
                             QStringLiteral("device.wave_tcp"),
                             QStringLiteral("wave_tcp_resync_skipped_bytes"),
                             QStringLiteral("Wave TCP 重新同步时已跳过部分字节。"),
                             {{QStringLiteral("reason_code"), QStringLiteral("WAVE_TCP_FRAME_OFFSET")},
                              {QStringLiteral("skipped_bytes"), frameOffset},
                              {QStringLiteral("header_order"), waveTcpHeaderOrderText(headerOrder)}});
            if (!self || wave_connection_generation_ != generation) return;
        }

        if (!frameComplete)
        {
            break;
        }

        const int rawPayloadSize = static_cast<int>(rawSize);
        const int harmonicPayloadSize = static_cast<int>(harmonicSize);
        const int rawPayloadOffset = kWaveTcpHeaderSize;
        const int harmonicHeaderOffset = kWaveTcpHeaderSize + rawPayloadSize;
        const int harmonicPayloadOffset = harmonicHeaderOffset + kWaveTcpHeaderSize;
        const int totalFrameSize = harmonicPayloadOffset + harmonicPayloadSize;
        const QByteArray rawPayload = wave_buffer_.mid(consumedBytes + rawPayloadOffset, rawPayloadSize);
        const QByteArray harmonicPayload = wave_buffer_.mid(consumedBytes + harmonicPayloadOffset, harmonicPayloadSize);
        consumedBytes += totalFrameSize;
        if (wave_float_encoding_ == TcpFloatEncoding::Unknown)
        {
            const QByteArray& payloadForDetection = harmonicPayload.isEmpty() ? rawPayload : harmonicPayload;
            wave_float_encoding_ = autoDetectTcpFloatEncoding(payloadForDetection);
            publishDeviceLog(LogLevel::Info,
                             QStringLiteral("device.wave_tcp"),
                             QStringLiteral("wave_tcp_payload_format_locked"),
                             QStringLiteral("Wave TCP 载荷格式已锁定。"),
                             {{QStringLiteral("header_order"), waveTcpHeaderOrderText(headerOrder)},
                              {QStringLiteral("float_encoding"),
                               tcpFloatEncodingLabel(false, wave_float_encoding_)}});
            if (!self || wave_connection_generation_ != generation) return;
        }
        const quint64 timestampUs = nowUs();
        emit tcpRawWaveFrameReceived(timestampUs, rawPayload, harmonicPayload, wave_float_encoding_);
        if (!self || wave_connection_generation_ != generation) return;
        if (wave_tcp_status_.state == DeviceState::Connected) {
            latest_raw_waveform_payload_ = rawPayload;
            latest_raw_waveform_encoding_ = wave_float_encoding_;
            latest_raw_waveform_dirty_ = true;
            publishWaveform(decodeTcpFloatPayload(harmonicPayload, wave_float_encoding_));
            if (!self || wave_connection_generation_ != generation) return;
        }
        wave_tcp_status_.rx_count++;
        wave_tcp_status_.last_data_time_us = timestampUs;
    }
    if (self && consumedBytes && wave_connection_generation_ == generation)
        wave_buffer_.remove(0, consumedBytes);
}

void SkyDeviceManager::publishWaveform(const QVector<float>& harmonic)
{
    if (wave_tcp_status_.state != DeviceState::Connected)
    {
        return;
    }
    const quint64 now = nowUs();
    latest_waveform_ = harmonic;
    if (harmonic.isEmpty())
    {
        return;
    }
    ++wave_frame_count_;
    recordWaveTcpFrameTime(now);
    emit waveformUpdated(now, harmonic);

    const double targetRateHz = config_.telemetry.feature_rate_hz;
    if (!(targetRateHz > 0.0) || !std::isfinite(targetRateHz))
    {
        return;
    }
    const quint64 minIntervalUs = static_cast<quint64>(std::max(1.0, 1'000'000.0 / targetRateHz));
    if (last_feature_compute_time_us_ != 0ULL && now - last_feature_compute_time_us_ < minIntervalUs)
    {
        return;
    }

    const int sampleCount = harmonic.size();
    const int searchStart = std::clamp(config_.wave_tcp.peak_search_start_index, 0, sampleCount);
    const int searchEnd = config_.wave_tcp.peak_search_end_index <= 0
        ? sampleCount
        : std::clamp(config_.wave_tcp.peak_search_end_index, 0, sampleCount);

    double sum = 0.0;
    double sq = 0.0;
    float minValue = std::numeric_limits<float>::infinity();
    float maxValue = -std::numeric_limits<float>::infinity();
    bool hasSearchPeak = false;
    float searchPeak = -std::numeric_limits<float>::infinity();
    int peakIndex = -1;
    int finiteCount = 0;
    for (int i = 0; i < harmonic.size(); ++i)
    {
        const float value = harmonic.at(i);
        if (!std::isfinite(value))
        {
            continue;
        }
        ++finiteCount;
        sum += value;
        sq += static_cast<double>(value) * value;
        if (value < minValue) minValue = value;
        if (value > maxValue) maxValue = value;
        if (i >= searchStart && i < searchEnd && value > searchPeak)
        {
            hasSearchPeak = true;
            searchPeak = value;
            peakIndex = i;
        }
    }
    if (finiteCount <= 0 || !std::isfinite(minValue) || !std::isfinite(maxValue) || searchStart >= searchEnd || !hasSearchPeak)
    {
        latest_feature_ = WaveformFeature();
        latest_feature_.host_time_us = now;
        latest_feature_.epsilon_time_us = latest_epsilon_.device_timestamp_us;
        latest_feature_.original_point_count = static_cast<quint32>(sampleCount);
        latest_feature_.search_start_index = static_cast<quint32>(searchStart);
        latest_feature_.search_end_index = static_cast<quint32>(searchEnd);
        latest_feature_.channel_id = 4;
        latest_feature_.quality_flags = 1u;
        last_feature_compute_time_us_ = now;
        emit waveformFeatureUpdated(latest_feature_);
        return;
    }
    latest_feature_.host_time_us = now;
    latest_feature_.epsilon_time_us = latest_epsilon_.device_timestamp_us;
    latest_feature_.original_point_count = static_cast<quint32>(sampleCount);
    latest_feature_.search_start_index = static_cast<quint32>(searchStart);
    latest_feature_.search_end_index = static_cast<quint32>(searchEnd);
    latest_feature_.channel_id = 4;
    latest_feature_.peak = searchPeak;
    latest_feature_.mean = static_cast<float>(sum / finiteCount);
    latest_feature_.rms = static_cast<float>(std::sqrt(sq / finiteCount));
    latest_feature_.peak_index = static_cast<float>(peakIndex);
    latest_feature_.peak_x = static_cast<float>(peakIndex);
    latest_feature_.min_value = minValue;
    latest_feature_.max_value = maxValue;
    latest_feature_.quality_flags = 0;
    ++feature_frame_count_;
    last_feature_compute_time_us_ = now;
    emit waveformFeatureUpdated(latest_feature_);
}

void SkyDeviceManager::recordWaveTcpFrameTime(quint64 timestampUs)
{
    wave_frame_time_samples_us_.push_back(timestampUs);
    while (!wave_frame_time_samples_us_.isEmpty() &&
           timestampUs >= wave_frame_time_samples_us_.front() &&
           timestampUs - wave_frame_time_samples_us_.front() > 5'000'000ULL)
    {
        wave_frame_time_samples_us_.removeFirst();
    }
    while (wave_frame_time_samples_us_.size() > 2048)
    {
        wave_frame_time_samples_us_.removeFirst();
    }
}

void SkyDeviceManager::invalidateDeviceData(SkyDeviceId id)
{
    switch (id)
    {
    case SkyDeviceId::Epsilon:
        latest_epsilon_ = EpsilonData();
        fpga_display_position_.reset();
        epsilon_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::Ptb:
        latest_ptb_ = PtbData();
        ptb_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::Hc2a:
        latest_hc2a_ = Hc2aData();
        hc2a_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::Lidar:
        latest_lidar_ = LidarData();
        lidar_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::Tec103Remote:
    case SkyDeviceId::Tec103InSitu:
    case SkyDeviceId::TemperatureController: {
        const int index = id == SkyDeviceId::Tec103Remote;
        tec_samples_[index] = {};
        if (config_.sensor_transport_path == SensorTransportPath::FpgaRelay)
            latest_temperature_controller_ = {};
        else if (latest_temperature_controller_.endpoints[index].valid) {
            latest_temperature_controller_.updateTec103(index, {});
            emit temperatureControllerDataUpdated(latest_temperature_controller_);
        }
        mutableStatus(id).last_data_time_us = 0;
        break;
    }
    case SkyDeviceId::Ai8TemperatureController:
        latest_ai8_temperature_controller_ = Ai8TemperatureControllerProtocol::LiveData();
        ai8_temperature_controller_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::WaveTcp:
        latest_raw_waveform_.clear();
        latest_raw_waveform_payload_.clear();
        latest_raw_waveform_encoding_ = TcpFloatEncoding::Unknown;
        latest_raw_waveform_dirty_ = false;
        latest_waveform_.clear();
        latest_feature_ = WaveformFeature();
        wave_float_encoding_ = TcpFloatEncoding::Unknown;
        wave_frame_count_ = 0;
        feature_frame_count_ = 0;
        last_feature_compute_time_us_ = 0;
        wave_frame_time_samples_us_.clear();
        wave_tcp_status_.last_data_time_us = 0;
        break;
    case SkyDeviceId::All:
        invalidateDeviceData(SkyDeviceId::Epsilon);
        invalidateDeviceData(SkyDeviceId::Ptb);
        invalidateDeviceData(SkyDeviceId::Hc2a);
        invalidateDeviceData(SkyDeviceId::Lidar);
        invalidateDeviceData(SkyDeviceId::TemperatureController);
        invalidateDeviceData(SkyDeviceId::Tec103Remote);
        invalidateDeviceData(SkyDeviceId::Ai8TemperatureController);
        invalidateDeviceData(SkyDeviceId::WaveTcp);
        break;
    }
}

}  // namespace VaporView




