#include "ground/devices/RemoteSkyController.h"
#include <QtEndian>
#include "FpgaHarmonics.h"

#include "ground/devices/RemoteTelemetryDecoder.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "LogService.h"

#include <QDateTime>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <chrono>

namespace VaporView::Ground::Devices
{

RemoteSkyController::RemoteSkyController(QObject *parent)
    : QObject(parent)
{
    rtcm_clock_.start();
    next_device_operation_request_id_ = QRandomGenerator::global()->generate();
    connect(&service_, &GroundTelemetryService::linkOpenChanged,
            this, [this](bool open) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, open]() {
                    if (isCurrentEvent(generation))
                    {
                        if (open)
                        {
                            rtcm_status_.reconnect();
                            rtcm_diagnostics_need_baseline_ = true;
                        }
                        emit linkOpenChanged(open);
                    }
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::basicTelemetryUpdated,
            this, [this](const TelemetryBasic& telemetry) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, telemetry]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    updateBasicState(telemetry);
                    emit basicTelemetryUpdated(telemetry);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::waveformUpdated,
            this, [this](const DownsampledWaveform& waveform) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, waveform]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    state_.notePacket(MsgType::WaveformDownsampled, nowMs);
                    state_.noteWaveformPacket(waveform.channel_id, nowMs);
                    state_.noteDeviceData(SkyDeviceId::WaveTcp, nowMs);
                    emit waveformUpdated(waveform);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::waveformFeatureUpdated,
            this, [this](const WaveformFeature& feature) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, feature]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    state_.notePacket(MsgType::WaveformFeature, nowMs);
                    state_.noteDeviceData(SkyDeviceId::WaveTcp, nowMs);
                    emit waveformFeatureUpdated(feature);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::statusUpdated,
            this, [this](const TelemetryStatus& status) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, status]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    updateStatusState(status);
                    emit statusUpdated(status);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::temperatureControllerStatusUpdated,
            this, [this](const TemperatureControllerData& data) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, data = data]() mutable {
                    if (!isCurrentOpenEvent(generation)) return;
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    state_.notePacket(MsgType::TemperatureControllerStatus, nowMs);
                    if (data.direct) {
                        for (int i = 0; i < 2; ++i) {
                            const auto id = i ? SkyDeviceId::Tec103Remote : SkyDeviceId::Tec103InSitu;
                            const auto sample = data.channels[i].sample_time_us;
                            if (!data.endpoints[i].valid) {
                                state_.clearDeviceData(id);
                                last_tec_status_.updateTec103(i, {});
                            } else if (sample && sample <= last_tec_status_.channels[i].sample_time_us) {
                                data.endpoints[i] = last_tec_status_.endpoints[i];
                                data.channels[i] = last_tec_status_.channels[i];
                                if (!state_.deviceDataFresh(id, nowMs, 3000))
                                    data.updateTec103(i, {});
                            } else {
                                data.endpoints[i].timestamp = std::chrono::steady_clock::now();
                                state_.noteDeviceData(id, nowMs);
                                last_tec_status_.channels[i] = data.channels[i];
                                last_tec_status_.endpoints[i] = data.endpoints[i];
                            }
                        }
                        data.selectTec103(data.endpoints[0].valid ? 0 : 1);
                    } else state_.noteDeviceData(SkyDeviceId::TemperatureController, nowMs);
                    emit temperatureControllerStatusUpdated(data);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::ai8TemperatureControllerStatusUpdated,
            this, [this](const Ai8TemperatureControllerProtocol::LiveData& data) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, data]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                    state_.notePacket(MsgType::Ai8TemperatureControllerStatus, nowMs);
                    if (data.valid || data.mainStatusValid || data.alarmStatusValid || data.detailedChannel ||
                        std::any_of(data.controlStates.cbegin(), data.controlStates.cend(), [](auto state) {
                            return state != Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
                        }))
                        state_.noteDeviceData(SkyDeviceId::Ai8TemperatureController, nowMs);
                    else
                        state_.clearDeviceData(SkyDeviceId::Ai8TemperatureController);
                    emit ai8TemperatureControllerStatusUpdated(data);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::fpgaStatusUpdated, this, [this](const QJsonObject& status) {
        const auto generation = service_.linkGeneration();
        QMetaObject::invokeMethod(this, [this, generation, status] {
            if (!isCurrentOpenEvent(generation)) return;
            state_.notePacket(MsgType::FpgaStatus, QDateTime::currentMSecsSinceEpoch());
            state_.setDeviceState(SkyDeviceId::Fpga, status.value("connected").toBool() ? DeviceState::Connected : DeviceState::Disconnected);
            emit fpgaStatusUpdated(status);
        }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::epsilonObservationEpochReceived, this, [this](const QByteArray& bytes) {
        const auto generation = service_.linkGeneration();
        QMetaObject::invokeMethod(this, [this, generation, bytes] {
            if (isCurrentOpenEvent(generation)) emit epsilonObservationEpochReceived(bytes);
        }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::fpgaSensorUpdated, this, [this](const FpgaSensor::Reading& reading) {
        const auto generation = service_.linkGeneration();
        QMetaObject::invokeMethod(this, [this, generation, reading] {
            if (!isCurrentOpenEvent(generation)) return;
            const auto now = QDateTime::currentMSecsSinceEpoch();
            state_.notePacket(MsgType::FpgaSensor, now);
            const bool valid = reading.validity.structure && reading.validity.crc &&
                reading.validity.deviceOnline && (reading.source == 0x46 || reading.validity.measurement);
            SkyDeviceId device = SkyDeviceId::All;
            switch (reading.source) {
            case 0x40: device = SkyDeviceId::Ptb; break;
            case 0x41: device = SkyDeviceId::Hc2a; break;
            case 0x42: device = SkyDeviceId::Epsilon; break;
            case 0x43: device = SkyDeviceId::Bmp390; break;
            case 0x44: device = SkyDeviceId::Sht45; break;
            case 0x45: device = SkyDeviceId::Lidar; break;
            case 0x46: device = SkyDeviceId::Ai8TemperatureController; break;
            case 0x4a: device = SkyDeviceId::TemperatureController; break;
            default: break;
            }
            if (valid) state_.noteDeviceData(SkyDeviceId::Fpga, now);
            if (device != SkyDeviceId::All) {
                if (valid) state_.noteDeviceData(device, now);
                // AI-8 scan frames describe one channel. Aggregate status owns device loss.
                else if (reading.source != 0x46) state_.clearDeviceData(device);
            }
            emit fpgaSensorUpdated(reading);
        }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
    connect(&service_,&GroundTelemetryService::internalEnvironmentUpdated,this,[this](const FpgaSensor::Reading& reading) {
        const auto generation=service_.linkGeneration();
        QMetaObject::invokeMethod(this,[this,generation,reading] {
            if(!isCurrentOpenEvent(generation))return;
            const auto now=QDateTime::currentMSecsSinceEpoch();
            state_.notePacket(MsgType::InternalEnvironment,now);
            const auto device = reading.source == 0x43 ? SkyDeviceId::Bmp390 : SkyDeviceId::Sht45;
            if (reading.validity.structure && reading.validity.crc && reading.validity.deviceOnline && reading.validity.measurement)
                state_.noteDeviceData(device, now);
            else state_.clearDeviceData(device);
            emit internalEnvironmentUpdated(reading);
        },Qt::QueuedConnection);
    },Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::fpgaWaveformUpdated, this, [this, last = QHash<quint16, QString>{}](const FpgaWave::CompletedStream& stream) mutable {
        const auto generation = service_.linkGeneration();
        const QString identity = QStringLiteral("%1/%2/%3").arg(generation).arg(stream.cycleId).arg(stream.timestamp);
        const bool newPreview = last.value(stream.source) != identity;
        last[stream.source] = identity;
        QMetaObject::invokeMethod(this, [this, generation, stream, newPreview] {
            if (!isCurrentOpenEvent(generation)) return;
            const auto now = QDateTime::currentMSecsSinceEpoch();
            state_.notePacket(MsgType::FpgaWaveformPreview, now);
            if (stream.complete) {
                state_.noteDeviceData(SkyDeviceId::Fpga, now);
                state_.noteDeviceData(SkyDeviceId::WaveTcp, now);
                // DLIA0 + DLIA1 totals; ADC previews are excluded.
                if (newPreview && (stream.source == 0x30 || stream.source == 0x31) && !stream.partial &&
                    !stream.overflow && !stream.continuityError && !stream.dliaPoints.isEmpty()) {
                    state_.noteWaveformPacket(1, now);
                    for (const auto& point : stream.dliaPoints) {
                        const double h1 = stream.format == 1 ? std::hypot(double(point.i1), double(point.q1)) : double(point.h1);
                        const double h2 = stream.format == 1 ? std::hypot(double(point.i2), double(point.q2)) : double(point.h2);
                        if (std::isfinite(FpgaWave::normalizedSecondHarmonic(h1, h2))) {
                            state_.noteWaveformPacket(4, now);
                            break;
                        }
                    }
                }
            }
            emit fpgaWaveformUpdated(stream);
        }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::fpgaCycleFeatureUpdated, this,
        [this](quint64, const FpgaWave::CompletedStream& stream) {
            const auto generation = service_.linkGeneration();
            QMetaObject::invokeMethod(this, [this, generation, source = stream.source] {
                if (isCurrentOpenEvent(generation))
                    state_.noteCycleFeature(source, QDateTime::currentMSecsSinceEpoch());
            }, Qt::QueuedConnection);
        }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::deviceOperationResponseReceived,
            this, [this](const DeviceOperationResponse& response) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, response]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    if (device_operation_support_ != DeviceOperationSupport::Supported)
                    {
                        device_operation_support_ = DeviceOperationSupport::Supported;
                        emit deviceOperationSupportChanged(device_operation_support_);
                    }
                    const auto operation = device_operation_types_.value(response.request_id);
                    const bool epsilonOperation = response.device_id == SkyDeviceId::Epsilon ||
                        (static_cast<quint8>(response.operation) >= 10 && static_cast<quint8>(response.operation) <= 23) ||
                        (static_cast<quint8>(operation) >= 10 && static_cast<quint8>(operation) <= 23);
                    if ((response.operation == DeviceOperation::FpgaControl || operation == DeviceOperation::FpgaControl) &&
                        (response.device_id != SkyDeviceId::Fpga || !device_operation_types_.contains(response.request_id) || response.operation != operation)) return;
                    // Other devices historically forward their typed failure after an error ACK
                    // has removed the request. EPSILON progress requires a still-active match.
                    if (epsilonOperation && (response.device_id != SkyDeviceId::Epsilon ||
                        !device_operation_types_.contains(response.request_id) || response.operation != operation)) return;
                    if (operation == DeviceOperation::CalibrateEpsilonMagnetic2D || operation == DeviceOperation::CalibrateEpsilonMagnetic3D)
                    {
                        EpsilonMaintenanceResult progress;
                        if (!(response.payload.isEmpty() && response.error_code != CommandErrorCode::Ok) && (response.device_id != SkyDeviceId::Epsilon ||
                            !TelemetryCodec::parseEpsilonMaintenanceResult(response.payload, progress) ||
                            progress.action != (operation == DeviceOperation::CalibrateEpsilonMagnetic2D ? EpsilonMaintenanceAction::Magnetic2D : EpsilonMaintenanceAction::Magnetic3D))) return;
                        if (progress.status == EpsilonMaintenanceStatus::Running)
                        {
                            if (response.error_code == CommandErrorCode::Ok) emit deviceOperationResponseReceived(response);
                            return;
                        }
                    }
                    device_operation_types_.remove(response.request_id);
                    if (operation == DeviceOperation::ReadEpsilonSettings || operation == DeviceOperation::ApplyEpsilonSettings)
                    {
                        EpsilonSettingsSnapshot snapshot;
                        const bool valid = response.device_id == SkyDeviceId::Epsilon && response.operation == operation &&
                            TelemetryCodec::parseEpsilonSettingsSnapshot(response.payload, snapshot) && !snapshot.values.empty();
                        const auto support = valid && response.error_code == CommandErrorCode::Ok ? DeviceOperationSupport::Supported :
                            (response.error_code == CommandErrorCode::UnknownCommand || response.error_code == CommandErrorCode::InvalidPayload ?
                             DeviceOperationSupport::Unsupported : epsilon_settings_support_);
                        if (support != epsilon_settings_support_)
                        {
                            epsilon_settings_support_ = support;
                            emit epsilonSettingsSupportChanged(support);
                        }
                    }
                    const quint16 sequence = device_operation_commands_.take(response.request_id);
                    if (sequence != 0)
                    {
                        device_operation_requests_.remove(sequence);
                    }
                    emit deviceOperationResponseReceived(response);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    const auto queueConfig = [this](auto signal, const QJsonObject& result, quint16 sequence, const QString& correlationId) {
        const auto generation = service_.linkGeneration();
        QMetaObject::invokeMethod(this, [this, signal, generation, result, sequence, correlationId] {
            if (isCurrentOpenEvent(generation)) emit (this->*signal)(result, sequence, correlationId);
        }, Qt::QueuedConnection);
    };
    connect(&service_, &GroundTelemetryService::skyConfigReceived, this, [queueConfig](const QJsonObject& config) {
        queueConfig(&RemoteSkyController::skyConfigReceived, config, 0, {});
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::skyConfigContextReceived, this,
            [queueConfig](const QJsonObject& config, quint16 sequence, const QString& correlationId) {
        queueConfig(&RemoteSkyController::skyConfigReceived, config, sequence, correlationId);
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::skyConfigApplyResultReceived,
            this, [queueConfig](const QJsonObject& result) {
        queueConfig(&RemoteSkyController::skyConfigApplyResultReceived, result, 0, {});
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::skyConfigApplyResultContextReceived, this,
            [queueConfig](const QJsonObject& result, quint16 sequence, const QString& correlationId) {
        queueConfig(&RemoteSkyController::skyConfigApplyResultReceived, result, sequence, correlationId);
    }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::commandAckReceived,
            this, [this](const CommandAck& ack) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, ack]() {
                    if (!isCurrentOpenEvent(generation)) return;
                    if (ack.command_id == CommandId::DeviceOperation && ack.error_code != CommandErrorCode::Ok)
                    {
                        const auto requestOperation = device_operation_types_.value(device_operation_requests_.value(ack.command_seq));
                        const bool relayEpsilon = service_.remoteFpgaRelay() &&
                            requestOperation >= DeviceOperation::ConfigureEpsilonPacketRates &&
                            requestOperation <= DeviceOperation::CancelEpsilonMagneticCalibration;
                        const bool settingsOperation = relayEpsilon || requestOperation == DeviceOperation::FpgaControl || requestOperation == DeviceOperation::ReadEpsilonSettings ||
                            requestOperation == DeviceOperation::ApplyEpsilonSettings || requestOperation == DeviceOperation::RestartEpsilonDevice ||
                            requestOperation == DeviceOperation::CalibrateEpsilonLevel || requestOperation == DeviceOperation::CalibrateEpsilonAccelerometer ||
                            requestOperation == DeviceOperation::CalibrateEpsilonGyroscope ||
                            requestOperation == DeviceOperation::ReadEpsilonDgnss || requestOperation == DeviceOperation::ApplyEpsilonDgnss ||
                            requestOperation == DeviceOperation::CalibrateEpsilonMagnetic2D || requestOperation == DeviceOperation::CalibrateEpsilonMagnetic3D ||
                            requestOperation == DeviceOperation::CancelEpsilonMagneticCalibration;
                        if (ack.error_code == CommandErrorCode::UnknownCommand && !settingsOperation &&
                            device_operation_support_ != DeviceOperationSupport::Unsupported)
                        {
                            device_operation_support_ = DeviceOperationSupport::Unsupported;
                            emit deviceOperationSupportChanged(device_operation_support_);
                        }
                        // New Sky sends a typed failure after its ACK, carrying partial writes
                        // and restart risk. Allow that response before falling back for old peers.
                        const quint32 acknowledgedRequest = device_operation_requests_.value(ack.command_seq);
                        if (settingsOperation && acknowledgedRequest != 0 &&
                            (relayEpsilon || (ack.error_code != CommandErrorCode::UnknownCommand &&
                                              ack.error_code != CommandErrorCode::InvalidPayload)) &&
                            ack.error_code != CommandErrorCode::DeviceOperationBusy)
                        {
                            QTimer::singleShot(30000, this, [this, generation, acknowledgedRequest, ack]() {
                                if (!isCurrentOpenEvent(generation) ||
                                    device_operation_requests_.value(ack.command_seq) != acknowledgedRequest) return;
                                device_operation_requests_.remove(ack.command_seq);
                                device_operation_commands_.remove(acknowledgedRequest);
                                device_operation_types_.remove(acknowledgedRequest);
                                emit deviceOperationRejected(acknowledgedRequest, ack);
                            });
                            emit commandAckReceived(ack);
                            return;
                        }
                        const quint32 requestId = device_operation_requests_.take(ack.command_seq);
                        if (requestId != 0)
                        {
                            device_operation_commands_.remove(requestId);
                            const auto operation = device_operation_types_.take(requestId);
                            CommandAck rejection = ack;
                            if ((operation == DeviceOperation::ReadEpsilonSettings || operation == DeviceOperation::ApplyEpsilonSettings) &&
                                (ack.error_code == CommandErrorCode::UnknownCommand || ack.error_code == CommandErrorCode::InvalidPayload))
                            {
                                epsilon_settings_support_ = DeviceOperationSupport::Unsupported;
                                emit epsilonSettingsSupportChanged(epsilon_settings_support_);
                                rejection.error_code = CommandErrorCode::UnknownCommand;
                            }
                            emit deviceOperationRejected(requestId, rejection);
                        }
                    }
                    emit commandAckReceived(ack);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(&service_, &GroundTelemetryService::commandTimedOut,
            this, [this](CommandId command, quint16 sequence) {
                const quint64 generation = service_.linkGeneration();
                QMetaObject::invokeMethod(this, [this, generation, command, sequence]() {
                    if (!isCurrentEvent(generation)) return;
                    if (command == CommandId::DeviceOperation)
                    {
                        const quint32 requestId = device_operation_requests_.take(sequence);
                        if (requestId != 0)
                        {
                            device_operation_commands_.remove(requestId);
                            device_operation_types_.remove(requestId);
                            emit deviceOperationTimedOut(requestId);
                        }
                    }
                    emit commandTimedOut(command, sequence);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
}

bool RemoteSkyController::openSerial(const QString& port, int baud)
{
    if (VaporView::settingsWritesSuspended()) return false;
    return service_.open(port, baud);
}

bool RemoteSkyController::openTcp(const QString& host, quint16 port)
{
    if (VaporView::settingsWritesSuspended()) return false;
    return service_.openTcp(host, port);
}

void RemoteSkyController::close()
{
    service_.close();
}

bool RemoteSkyController::openTcpAsync(const QString& host, quint16 port)
{
    if (VaporView::settingsWritesSuspended()) return false;
    return service_.openTcpAsync(host, port);
}

bool RemoteSkyController::isOpen() const
{
    return service_.isOpen();
}

quint64 RemoteSkyController::linkGeneration() const
{
    return service_.linkGeneration();
}

double RemoteSkyController::receiveBitsPerSecond() const
{
    return service_.receiveBitsPerSecond();
}

double RemoteSkyController::transmitBitsPerSecond() const
{
    return service_.transmitBitsPerSecond();
}

quint16 RemoteSkyController::sendCommand(CommandId command, const QByteArray& payload, QString *correlationId)
{
    if (VaporView::settingsWritesSuspended()) {
        if (correlationId) correlationId->clear();
        return 0;
    }
    return service_.sendCommand(command, payload, correlationId);
}

quint32 RemoteSkyController::readAi8Page(Ai8TemperatureControllerProtocol::Page page,
                                         const Ai8TemperatureControllerProtocol::Selection& selection)
{
    Ai8TemperatureControllerProtocol::PageData data;
    data.page = page;
    data.selection = selection;
    return sendAi8Operation(DeviceOperation::ReadParameters, data);
}

quint32 RemoteSkyController::writeAi8Page(const Ai8TemperatureControllerProtocol::PageData& data)
{
    return sendAi8Operation(data.writeFields ? DeviceOperation::WriteAi8ParameterChanges
                                             : DeviceOperation::WriteParameters, data);
}

quint32 RemoteSkyController::restoreAi8FactoryDefaults(
    Ai8TemperatureControllerProtocol::Page page,
    const Ai8TemperatureControllerProtocol::Selection& selection)
{
    Ai8TemperatureControllerProtocol::PageData data;
    data.page = page;
    data.selection = selection;
    return sendAi8Operation(DeviceOperation::FactoryReset, data);
}

quint32 RemoteSkyController::configureEpsilonPacketRates(
    const EpsilonPacketRatesOperation& operation)
{
    return sendDeviceOperation(
        SkyDeviceId::Epsilon,
        DeviceOperation::ConfigureEpsilonPacketRates,
        TelemetryCodec::serializeEpsilonPacketRatesOperation(operation));
}

quint32 RemoteSkyController::configureEpsilonMainAntennaLeverArm(
    const EpsilonMainAntennaLeverArmOperation& operation)
{
    return sendDeviceOperation(
        SkyDeviceId::Epsilon,
        DeviceOperation::ConfigureEpsilonMainAntennaLeverArm,
        TelemetryCodec::serializeEpsilonMainAntennaLeverArmOperation(operation));
}

quint32 RemoteSkyController::configureEpsilonRtcmInput(
    const EpsilonRtcmInputOperation& operation)
{
    return sendDeviceOperation(
        SkyDeviceId::Epsilon,
        DeviceOperation::ConfigureEpsilonRtcmInput,
        TelemetryCodec::serializeEpsilonRtcmInputOperation(operation));
}

bool RemoteSkyController::sendRtcmCorrectionData(const QByteArray& data)
{
    if (VaporView::settingsWritesSuspended())
    {
        return false;
    }
    return service_.sendRtcmCorrectionData(data);
}

quint16 RemoteSkyController::sendDeviceCommand(CommandId command, SkyDeviceId device)
{
    if (VaporView::settingsWritesSuspended()) return 0;
    return service_.sendDeviceCommand(command, device);
}

quint16 RemoteSkyController::sendRateCommand(CommandId command, quint16 rateHz)
{
    if (VaporView::settingsWritesSuspended()) return 0;
    return service_.sendRateCommand(command, rateHz);
}

quint16 RemoteSkyController::sendPeakSearchRangeCommand(quint32 startIndex, quint32 endIndex)
{
    if (VaporView::settingsWritesSuspended()) return 0;
    return service_.sendPeakSearchRangeCommand(startIndex, endIndex);
}

quint16 RemoteSkyController::requestSkyConfig(QString *correlationId)
{
    return sendCommand(CommandId::GetSkyConfig, {}, correlationId);
}

GroundTelemetryService *RemoteSkyController::telemetryService()
{
    return &service_;
}

void RemoteSkyController::resetState()
{
    state_.reset();
    last_tec_status_ = {};
    rtcm_status_.reset();
    rtcm_diagnostics_need_baseline_ = true;
    device_operation_requests_.clear();
    device_operation_commands_.clear();
    device_operation_support_ = DeviceOperationSupport::Unknown;
    epsilon_settings_support_ = DeviceOperationSupport::Unknown;
    device_operation_types_.clear();
    emit epsilonSettingsSupportChanged(epsilon_settings_support_);
}

void RemoteSkyController::markLinkClosed()
{
    state_.markLinkClosed();
    last_tec_status_ = {};
    device_operation_requests_.clear();
    device_operation_commands_.clear();
    device_operation_support_ = DeviceOperationSupport::Unknown;
    epsilon_settings_support_ = DeviceOperationSupport::Unknown;
    device_operation_types_.clear();
    emit epsilonSettingsSupportChanged(epsilon_settings_support_);
}

quint32 RemoteSkyController::readEpsilonSettings(EpsilonSettingsGroup group)
{
    if (!isValidEpsilonSettingsGroup(group) || epsilon_settings_support_ == DeviceOperationSupport::Unsupported) return 0;
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::ReadEpsilonSettings,
                               TelemetryCodec::serializeEpsilonSettingsRead(group));
}

quint32 RemoteSkyController::applyEpsilonSettings(const EpsilonSettingsOperation& operation)
{
    std::string error;
    if (!validateEpsilonSettings(operation, error) || epsilon_settings_support_ != DeviceOperationSupport::Supported) return 0;
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::ApplyEpsilonSettings,
                               TelemetryCodec::serializeEpsilonSettingsOperation(operation));
}

quint32 RemoteSkyController::calibrateEpsilon(EpsilonMaintenanceAction action)
{
    if (!validEpsilonMaintenanceAction(action)) return 0;
    const auto operation = action == EpsilonMaintenanceAction::Level ? DeviceOperation::CalibrateEpsilonLevel :
        action == EpsilonMaintenanceAction::Accelerometer ? DeviceOperation::CalibrateEpsilonAccelerometer :
        action == EpsilonMaintenanceAction::Gyroscope ? DeviceOperation::CalibrateEpsilonGyroscope :
        action == EpsilonMaintenanceAction::Magnetic2D ? DeviceOperation::CalibrateEpsilonMagnetic2D : DeviceOperation::CalibrateEpsilonMagnetic3D;
    return sendDeviceOperation(SkyDeviceId::Epsilon, operation, TelemetryCodec::serializeEpsilonMaintenanceAction(action));
}

quint32 RemoteSkyController::readEpsilonDgnss()
{
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::ReadEpsilonDgnss, {});
}

quint32 RemoteSkyController::applyEpsilonDgnss(const EpsilonDgnssOperation& operation)
{
    std::string error;
    if (!validateEpsilonDgnss(operation, error)) return 0;
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::ApplyEpsilonDgnss,
                               TelemetryCodec::serializeEpsilonDgnssOperation(operation));
}

quint32 RemoteSkyController::cancelEpsilonMagneticCalibration(quint32 requestId)
{
    if (!requestId) return 0;
    QByteArray payload(4, '\0');
    qToLittleEndian<quint32>(requestId, reinterpret_cast<uchar*>(payload.data()));
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::CancelEpsilonMagneticCalibration, payload);
}

quint32 RemoteSkyController::restartEpsilonDevice()
{
    if (epsilon_settings_support_ != DeviceOperationSupport::Supported) return 0;
    return sendDeviceOperation(SkyDeviceId::Epsilon, DeviceOperation::RestartEpsilonDevice, QByteArray());
}

DeviceOperationSupport RemoteSkyController::epsilonSettingsSupport() const
{
    return epsilon_settings_support_;
}

DeviceOperationSupport RemoteSkyController::deviceOperationSupport() const
{
    return device_operation_support_;
}

void RemoteSkyController::setDeviceState(SkyDeviceId device, DeviceState state)
{
    state_.setDeviceState(device, state);
}

void RemoteSkyController::noteDeviceData(SkyDeviceId device, qint64 nowMs)
{
    state_.noteDeviceData(device, nowMs);
}

void RemoteSkyController::clearDeviceData(SkyDeviceId device)
{
    state_.clearDeviceData(device);
    if (device == SkyDeviceId::Tec103InSitu || device == SkyDeviceId::Tec103Remote)
        last_tec_status_.updateTec103(device == SkyDeviceId::Tec103Remote, {});
}

void RemoteSkyController::noteStatus(qint64 nowMs)
{
    state_.noteStatus(nowMs);
}

void RemoteSkyController::notePacket(MsgType type, qint64 nowMs)
{
    state_.notePacket(type, nowMs);
}

void RemoteSkyController::noteWaveformPacket(quint16 channelId, qint64 nowMs)
{
    state_.noteWaveformPacket(channelId, nowMs);
}

DeviceState RemoteSkyController::deviceState(SkyDeviceId device) const
{
    return state_.deviceState(device);
}

bool RemoteSkyController::statusFresh(qint64 nowMs, qint64 timeoutMs) const
{
    return state_.statusFresh(nowMs, timeoutMs);
}

qint64 RemoteSkyController::lastStatusMs() const
{
    return state_.lastStatusMs();
}

bool RemoteSkyController::deviceDataFresh(SkyDeviceId device,
                                          qint64 nowMs,
                                          qint64 timeoutMs) const
{
    return state_.deviceDataFresh(device, nowMs, timeoutMs);
}

qint64 RemoteSkyController::lastDeviceDataMs(SkyDeviceId device) const
{
    return state_.lastDeviceDataMs(device);
}

double RemoteSkyController::packetRate(MsgType type, bool requireFresh) const
{
    return state_.packetRate(type, requireFresh ? QDateTime::currentMSecsSinceEpoch() : 0);
}

double RemoteSkyController::cycleFeatureRate(quint16 source) const
{
    return state_.cycleFeatureRate(source, QDateTime::currentMSecsSinceEpoch());
}

double RemoteSkyController::waveformPacketRate(quint16 channelId, bool requireFresh) const
{
    return state_.waveformPacketRate(channelId, requireFresh ? QDateTime::currentMSecsSinceEpoch() : 0);
}

bool RemoteSkyController::isCurrentEvent(quint64 generation) const
{
    return service_.linkGeneration() == generation;
}

bool RemoteSkyController::isCurrentOpenEvent(quint64 generation) const
{
    return isCurrentEvent(generation) && service_.isOpen();
}

void RemoteSkyController::updateBasicState(const TelemetryBasic& telemetry)
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    state_.notePacket(MsgType::TelemetryBasic, nowMs);
    const auto hasFlag = [&telemetry](quint32 flag) {
        return (telemetry.validity_flags & flag) != 0;
    };
    const auto epsilon = Ground::decodeRemoteEpsilonTelemetry(
        telemetry,
        std::chrono::steady_clock::now());
    epsilon.available
        ? state_.noteDeviceData(SkyDeviceId::Epsilon, nowMs)
        : state_.clearDeviceData(SkyDeviceId::Epsilon);
    hasFlag(BasicHasLidar)
        ? state_.noteDeviceData(SkyDeviceId::Lidar, nowMs)
        : state_.clearDeviceData(SkyDeviceId::Lidar);
    (hasFlag(BasicHasTemperature) && hasFlag(BasicHasHumidity))
        ? state_.noteDeviceData(SkyDeviceId::Hc2a, nowMs)
        : state_.clearDeviceData(SkyDeviceId::Hc2a);
    hasFlag(BasicHasPressure)
        ? state_.noteDeviceData(SkyDeviceId::Ptb, nowMs)
        : state_.clearDeviceData(SkyDeviceId::Ptb);
}

void RemoteSkyController::updateStatusState(const TelemetryStatus& status)
{
    if (rtcm_diagnostics_need_baseline_ || status.rtcm_boot_id != last_rtcm_boot_id_)
    {
        last_rtcm_drop_logged_ = status.rtcm_correction_dropped_chunks;
        rtcm_loss_warning_logged_ = false;
        rtcm_diagnostics_need_baseline_ = false;
    }
    last_rtcm_boot_id_ = status.rtcm_boot_id;
    rtcm_status_.receiveStatus(status, rtcm_clock_.elapsed());
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    state_.notePacket(MsgType::TelemetryStatus, nowMs);
    state_.noteStatus(nowMs);
    for (const DeviceStatusItem& item : status.devices)
    {
        state_.setDeviceState(item.device_id, item.state);
        // FPGA previews and confirmed AI8 fault diagnostics have independent
        // packet freshness even when their measurement status is not Connected.
        const bool ai8Fault = item.device_id == SkyDeviceId::Ai8TemperatureController &&
            item.state == DeviceState::Error;
        if (item.state != DeviceState::Connected && item.device_id != SkyDeviceId::WaveTcp && !ai8Fault)
        {
            clearDeviceData(item.device_id);
        }
    }
}

RtcmStatusSnapshot RemoteSkyController::rtcmStatus(bool remote, bool rtkRunning)
{
    rtcm_status_.setContext(remote, rtkRunning);
    const RtcmStatusSnapshot snapshot = rtcm_status_.snapshot(isOpen(), rtcm_clock_.elapsed());
    const bool interrupted = snapshot.health == RtcmHealth::Interrupted ||
        snapshot.health == RtcmHealth::LinkDisconnected;
    const bool wasInterrupted = last_rtcm_health_ == RtcmHealth::Interrupted ||
        last_rtcm_health_ == RtcmHealth::LinkDisconnected;
    if ((interrupted && !wasInterrupted && remote && rtkRunning) ||
        (wasInterrupted && (snapshot.health == RtcmHealth::Normal || snapshot.health == RtcmHealth::Warning)))
    {
        LogService::withCurrentInstance([&](LogService& logs) {
            if (interrupted)
                logs.publish(LogLevel::Warning, QStringLiteral("Ground"), QStringLiteral("telemetry.rtcm"),
                    QStringLiteral("天空端 RTCM 数据已中断。"),
                    {{QStringLiteral("event"), QStringLiteral("rtcm_stream_interrupted")},
                     {QStringLiteral("age_ms"), snapshot.ageMs}});
            else
                logs.publish(LogLevel::Info, QStringLiteral("Ground"), QStringLiteral("telemetry.rtcm"),
                    QStringLiteral("天空端 RTCM 数据已恢复。"),
                    {{QStringLiteral("event"), QStringLiteral("rtcm_stream_recovered")},
                     {QStringLiteral("age_ms"), snapshot.ageMs}});
        });
    }
    if (!remote || !rtkRunning || !snapshot.available || snapshot.droppedChunks < last_rtcm_drop_logged_)
        last_rtcm_drop_logged_ = snapshot.droppedChunks;
    if (!snapshot.lossWarning) rtcm_loss_warning_logged_ = false;
    const qint64 nowMs = rtcm_clock_.elapsed();
    if (remote && rtkRunning && snapshot.available && nowMs - last_rtcm_diagnostic_ms_ >= 10000)
    {
        if (snapshot.droppedChunks - last_rtcm_drop_logged_ >= 10)
        {
            LogService::withCurrentInstance([&](LogService& logs) {
                logs.publish(LogLevel::Warning, QStringLiteral("Ground"), QStringLiteral("telemetry.rtcm"),
                    QStringLiteral("天空端 RTCM 本地丢弃明显增加。"),
                    {{QStringLiteral("event"), QStringLiteral("rtcm_sky_drops_increased")},
                     {QStringLiteral("dropped_chunks"), snapshot.droppedChunks},
                     {QStringLiteral("delta_chunks"), snapshot.droppedChunks - last_rtcm_drop_logged_}});
            });
            last_rtcm_drop_logged_ = snapshot.droppedChunks;
            last_rtcm_diagnostic_ms_ = nowMs;
        }
        if (snapshot.lossWarning && !rtcm_loss_warning_logged_)
        {
            LogService::withCurrentInstance([&](LogService& logs) {
                logs.publish(LogLevel::Warning, QStringLiteral("Ground"), QStringLiteral("telemetry.rtcm"),
                    QStringLiteral("RTCM 天地链路丢失率升高。"),
                    {{QStringLiteral("event"), QStringLiteral("rtcm_link_loss_increased")},
                     {QStringLiteral("loss_percent"), snapshot.lossPercent}});
            });
            rtcm_loss_warning_logged_ = true;
            last_rtcm_diagnostic_ms_ = nowMs;
        }
    }
    last_rtcm_health_ = snapshot.health;
    return snapshot;
}

quint32 RemoteSkyController::sendDeviceOperation(
    SkyDeviceId device,
    DeviceOperation operation,
    const QByteArray& payload)
{
    if (VaporView::settingsWritesSuspended() || !service_.isOpen() ||
        device_operation_support_ == DeviceOperationSupport::Unsupported)
    {
        return 0;
    }
    DeviceOperationRequest request;
    request.request_id = next_device_operation_request_id_++;
    if (request.request_id == 0)
    {
        request.request_id = next_device_operation_request_id_++;
    }
    request.device_id = device;
    request.operation = operation;
    request.payload = payload;
    const quint16 commandSequence = service_.sendDeviceOperation(request);
    if (commandSequence == 0)
    {
        return 0;
    }
    device_operation_requests_.insert(commandSequence, request.request_id);
    device_operation_commands_.insert(request.request_id, commandSequence);
    device_operation_types_.insert(request.request_id, operation);
    return request.request_id;
}

quint32 RemoteSkyController::sendAi8Operation(
    DeviceOperation operation,
    const Ai8TemperatureControllerProtocol::PageData& data)
{
    return sendDeviceOperation(SkyDeviceId::Ai8TemperatureController,
                               operation,
                               TelemetryCodec::serializeAi8PageData(data));
}

}  // namespace VaporView::Ground::Devices

quint32 VaporView::Ground::Devices::RemoteSkyController::sendFpgaControl(const QJsonObject& control)
{
    const auto payload = FpgaRemote::encodeControl(control);
    if (payload.isEmpty()) return 0;
    return sendDeviceOperation(SkyDeviceId::Fpga, DeviceOperation::FpgaControl, payload);
}
