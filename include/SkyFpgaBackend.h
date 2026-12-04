#pragma once

#include "FpgaDeviceController.h"
#include "SkyConfig.h"
#include "TelemetryTypes.h"
#include "TelemetryLink.h"
#include <QThread>
#include <atomic>
#include <functional>

namespace VaporView {
// One controller and one USB receive loop, owned exclusively by SkyCore.
class SkyFpgaBackend final : public QObject {
    Q_OBJECT
public:
    using Completion = std::function<void(CommandErrorCode, QString, QJsonObject)>;
    explicit SkyFpgaBackend(std::unique_ptr<Ground::Devices::FpgaUsbTransport> transport = {},
        TelemetryTransportType telemetryTransport = TelemetryTransportType::Serial, QObject *parent = nullptr);
    ~SkyFpgaBackend() override;
    void submit(const QJsonObject& operation, Completion completion, const QString& correlationId = {}, const QString& sessionId = {}, int tec103StartupPorts = 0);
    void shutdown();
    // Allows deterministic exercise of timeout handling with simulated transports.
    void setOperationTimeoutForTesting(int timeoutMs) { operationTimeoutMs_ = timeoutMs; }
    void setConfiguration(const FpgaControlConfig& configuration);
    void setPreviewConfiguration(const SkyConfig& config);
    QJsonObject statusDocument() const { return status_; }
    static bool validateOperation(const QJsonObject& operation, QString *error = nullptr);
signals:
    void recordingRawRequested(bool required);
    void harmonicCycleReady(quint64 hostTimestampUs, const VaporView::FpgaWave::CompletedStream& stream);
    void adcCycleReady(quint64 hostTimestampUs, const VaporView::FpgaWave::CompletedStream& stream);
    void statusChanged(QJsonObject status);
    void observationEpochReceived(const QByteArray& encodedEpoch);
    void measurementUpdated(const VaporView::FpgaSensor::AdaptedMeasurements& measurement);
    void temperatureDataUpdated(const VaporView::TemperatureControllerData& data);
    void temperatureConnectionChanged(bool connected, const QString& detail);
    void tec103PortRequested(int port, bool enabled);
    void waveformUpdated(const VaporView::FpgaWave::CompletedStream& waveform);
    void rawFrame(quint64 time, QByteArray bytes);
    void rawCommand(quint64 time, QByteArray bytes);
    void rawUsbBytes(quint64 time, QByteArray bytes);
    void snapshot(quint64 time, QJsonObject document);
    void logRecord(const VaporView::LogRecord& record);
private:
    // Read and updated only on the controller thread after worker startup.
    FpgaPreviewSettings adcPreview_{10, 1.0}, dliaPreview_{10, 1.0};
    QThread worker_;
    Ground::Devices::FpgaDeviceController *controller_ = nullptr;
    QJsonObject status_{{"version",1},{"connected",false},{"ready",false},{"busy",false},{"registers",QJsonObject{}},
        {"configuration",FpgaControlConfig{}.toJson()},{"detail",QStringLiteral("FPGA disconnected")},{"archived_records",QStringLiteral("0")}};
    quint64 nextRequest_ = 1, activeRequest_ = 0;
    Completion completion_;
    std::shared_ptr<QMetaObject::Connection> operationObserver_;
    std::shared_ptr<std::atomic_bool> operationCancelled_;
    int operationTimeoutMs_ = 120000;
};
}
