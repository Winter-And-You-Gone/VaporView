#include "ground/devices/LocalDeviceConnectionController.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <vector>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

}  // namespace

int main()
{
    using namespace VaporView::Ground::Devices;

    LocalDeviceConfig config;
    config.hc2a.port = QStringLiteral("COM42");
    config.hc2a.baudText = QStringLiteral("57600");
    config.hc2a.enabled = true;
    const LocalSerialDeviceSettings requestSettings =
        makeLocalConnectionSettings(config.hc2a, true, 100, false);
    require(requestSettings.requested && requestSettings.enabled,
            "enabled model entry remains requested in connection settings");
    require(requestSettings.port == QStringLiteral("COM42") &&
                requestSettings.baudText == QStringLiteral("57600"),
            "connection settings retain a supported HC2A baud from the non-UI model");
    require(requestSettings.sampleRateHz == 100,
            "connection settings use the effective runtime sample rate");
    const std::vector<std::pair<const char *, LocalSerialDeviceSettings *>> customHostSerialSettings = {
        {"hc2a", &config.hc2a},
    };
    for (const auto& item : customHostSerialSettings)
    {
        item.second->port = QStringLiteral("COM42");
        item.second->baudText = QStringLiteral("256000");
        const LocalSerialDeviceSettings custom =
            makeLocalConnectionSettings(*item.second, true, 7, false);
        require(custom.requested && custom.enabled &&
                    custom.port == QStringLiteral("COM42") &&
                    custom.baudText == QStringLiteral("256000") &&
                    custom.sampleRateHz == 7,
                "custom-capable local host links retain a custom baud in the non-UI model");
    }
    const LocalSerialDeviceSettings skippedSettings =
        makeLocalConnectionSettings(config.epsilon, false, 100, false);
    require(!skippedSettings.requested && !skippedSettings.enabled,
            "non-requested device is disabled without changing the stored model");

    LocalDeviceConnectionController controller;
    std::mutex mutex;
    std::vector<LocalConnectionLogEntry> logs;
    bool finished = false;
    bool connected = true;
    LocalConnectionCallbacks callbacks;
    callbacks.log = [&](const LocalConnectionLogEntry& entry) {
        std::lock_guard<std::mutex> lock(mutex);
        logs.push_back(entry);
    };
    callbacks.finished = [&](bool result) {
        connected = result;
        finished = true;
    };
    controller.setCallbacks(std::move(callbacks));

    LocalConnectionRequest request;
    request.english = false;
    request.selectText = QStringLiteral("未选择");
    request.epsilon.port = request.selectText;
    request.ptb.port = request.selectText;
    request.hc2a.port = request.selectText;
    request.lidar.port = request.selectText;
    request.temperatureController.port = request.selectText;
    require(controller.connectAsync(request), "start asynchronous connection attempt");
    controller.wait();

    require(finished, "finished callback");
    require(!connected, "no selected devices is not connected");
    require(!controller.connectionInProgress(), "controller returns to idle");
    require(!controller.anyCollectorRunning(), "no collectors running");
    {
        std::lock_guard<std::mutex> lock(mutex);
        bool foundSummary = false;
        for (const LocalConnectionLogEntry& entry : logs)
        {
            foundSummary = foundSummary ||
                (entry.event == QStringLiteral("local_serial_devices_not_connected") &&
                 entry.level == VaporView::LogLevel::Warning &&
                 entry.fields.value(QStringLiteral("reason_code")).toString() == QStringLiteral("NO_DEVICE_CONNECTED"));
            require(entry.fields.value(QStringLiteral("device")).toString() != QStringLiteral("SDFM300"),
                    "no attempt to connect the removed rangefinder");
        }
        require(foundSummary, "no-port result logged as structured warning");
    }

    controller.disconnect();

    {
        std::lock_guard<std::mutex> lock(mutex);
        logs.clear();
    }
    finished = false;
    connected = true;
    LocalConnectionRequest singleDeviceRequest;
    singleDeviceRequest.english = false;
    singleDeviceRequest.selectText = QStringLiteral("未选择");
    singleDeviceRequest.epsilon.requested = false;
    singleDeviceRequest.ptb.requested = false;
    singleDeviceRequest.hc2a.port = QStringLiteral("__invalid_vaporview_port__");
    singleDeviceRequest.hc2a.baudText = QStringLiteral("57600");
    singleDeviceRequest.lidar.requested = false;
    singleDeviceRequest.temperatureController.requested = false;
    singleDeviceRequest.tecRemote.requested = false;
    singleDeviceRequest.ai8TemperatureController.requested = false;
    require(controller.connectAsync(singleDeviceRequest),
            "start single requested-device connection attempt");
    controller.wait();
    require(finished && !connected,
            "single requested-device failure completes without connected devices");
    {
        std::lock_guard<std::mutex> lock(mutex);
        bool foundHc2aAttempt = false;
        bool foundCustomHc2aBaud = false;
        bool foundUnexpectedSkippedDevice = false;
        for (const LocalConnectionLogEntry& entry : logs)
        {
            foundHc2aAttempt = foundHc2aAttempt ||
                (entry.event == QStringLiteral("local_device_connection_started") &&
                 entry.fields.value(QStringLiteral("device")).toString() == QStringLiteral("HC2A"));
            foundCustomHc2aBaud = foundCustomHc2aBaud ||
                (entry.event == QStringLiteral("local_device_connection_started") &&
                 entry.fields.value(QStringLiteral("device")).toString() == QStringLiteral("HC2A") &&
                 entry.fields.value(QStringLiteral("baud")).toString() == QStringLiteral("57600"));
            foundUnexpectedSkippedDevice = foundUnexpectedSkippedDevice ||
                (entry.event == QStringLiteral("local_device_connection_skipped") &&
                 entry.fields.value(QStringLiteral("device")).toString() != QStringLiteral("HC2A"));
        }
        require(foundHc2aAttempt, "single requested-device attempt logs the target device");
        require(foundCustomHc2aBaud,
                "single requested-device attempt passes supported HC2A baud into the serial backend");
        require(!foundUnexpectedSkippedDevice,
                "non-requested devices do not emit skipped-device noise");
    }

    controller.disconnect();
    {
        std::lock_guard<std::mutex> lock(mutex);
        logs.clear();
    }
    finished = false;
    connected = true;
    LocalConnectionRequest invalidBaudRequest = singleDeviceRequest;
    invalidBaudRequest.hc2a.baudText = QStringLiteral("0");
    require(controller.connectAsync(invalidBaudRequest),
            "start invalid-baud connection attempt");
    controller.wait();
    require(finished && !connected,
            "invalid host baud completes without connecting a device");
    {
        std::lock_guard<std::mutex> lock(mutex);
        const bool rejectedInvalidBaud = std::any_of(
            logs.cbegin(), logs.cend(), [](const LocalConnectionLogEntry& entry) {
                return entry.event == QStringLiteral("local_device_connection_rejected_invalid_baud") &&
                    entry.fields.value(QStringLiteral("device")).toString() == QStringLiteral("HC2A") &&
                    entry.fields.value(QStringLiteral("configured_baud")).toString() == QStringLiteral("0");
            });
        require(rejectedInvalidBaud,
                "connection controller rejects a non-positive host baud before opening the port");
    }

    controller.disconnect();
    {
        std::lock_guard<std::mutex> lock(mutex);
        logs.clear();
    }
    finished = false;
    connected = true;
    LocalConnectionRequest legacy;
    legacy.epsilon.requested = legacy.ptb.requested = legacy.hc2a.requested = false;
    legacy.temperatureController.requested = false;
    for (auto *device : {&legacy.lidar, &legacy.tecRemote, &legacy.ai8TemperatureController})
    {
        device->port = QStringLiteral("__invalid_vaporview_port__");
        device->requested = device->enabled = true;
    }
    require(controller.connectAsync(legacy), "legacy connection request completes asynchronously");
    controller.wait();
    require(finished && !connected, "legacy ports do not count as connected");
    const auto collectors = controller.snapshotCollectors();
    require(!collectors.lidar && !collectors.tec103_remote && !collectors.ai8_temperature_controller,
            "legacy ports cannot create collectors");
    require(std::none_of(logs.cbegin(), logs.cend(), [](const auto& entry) {
                return entry.event == QStringLiteral("local_device_connection_started");
            }), "no port opened for legacy devices");
    LocalTemperatureConnectionRequest remote;
    remote.remote = true;
    require(!controller.connectTemperatureAsync(remote, {}), "second TEC cannot be connected individually");

    LocalSampleRateConfiguration rateConfiguration;
    const LocalSampleRateApplyResult allRateResult =
        controller.applyRunningSampleRates(rateConfiguration);
    require(!allRateResult.epsilonDeviceRateAttempted,
            "epsilon device rate is not reported as attempted without a running collector");
    const LocalSampleRateApplyResult epsilonRateResult =
        controller.setEpsilonSampleRate(100, {{0x40u, 100}});
    require(!epsilonRateResult.epsilonDeviceRateAttempted,
            "single epsilon rate change is not reported as applied without a running collector");

    LocalTemperatureConnectionRequest temperatureRequest;
    temperatureRequest.english = true;
    temperatureRequest.port = QStringLiteral("__invalid_vaporview_port__");
    temperatureRequest.baudText = QStringLiteral("38400");
    temperatureRequest.baudRate = 38400;
    temperatureRequest.sampleRateHz = 2;
    bool temperatureFinished = false;
    bool temperatureConnected = true;
    QString temperatureResult;
    require(
        controller.connectTemperatureAsync(
            temperatureRequest,
            [&](bool result, const QString& message) {
                temperatureConnected = result;
                temperatureResult = message;
                temperatureFinished = true;
            }),
        "start single temperature-controller connection attempt");
    controller.wait();
    require(temperatureFinished, "single temperature completion callback");
    require(!temperatureConnected, "invalid temperature port is rejected");
    require(temperatureResult.contains(QStringLiteral("Failed to open")), "temperature failure has actionable detail");
    require(!controller.anyCollectorRunning(), "failed temperature connection leaves no collector running");

    std::cout << "local_device_connection_controller_test passed\n";
    return 0;
}
