#include "ground/main/GroundMainWindowImplementation.h"
#include "ground/devices/DeviceRatePolicy.h"

void MainWindow::onGlobalRateChanged(const QString& text)
{
    int rate = parseRate(text);
    const bool skipPtbDeviceRate = state_->device_config_.ptb_rate_combo && isRateUnspecified(state_->device_config_.ptb_rate_combo->currentText());
    const bool skipHc2aDeviceRate = state_->device_config_.hc2a_rate_combo && isRateUnspecified(state_->device_config_.hc2a_rate_combo->currentText());
    const bool skipLidarDeviceRate = state_->device_config_.lidar_rate_combo && isRateUnspecified(state_->device_config_.lidar_rate_combo->currentText());
    const bool skipTemperatureDeviceRate = state_->device_config_.temperature_rate_combo && isRateUnspecified(state_->device_config_.temperature_rate_combo->currentText());

    state_->epsilon_sample_rate_ = std::clamp(rate, 20, 200);
    state_->ptb_sample_rate_ = skipPtbDeviceRate ? kDefaultPtbSampleRateHz : clampPtbSampleRate(rate);
    state_->hc2a_sample_rate_ = skipHc2aDeviceRate ? kDefaultHc2aSampleRateHz : rate;
    state_->lidar_sample_rate_ = skipLidarDeviceRate ? kDefaultLidarSampleRateHz : std::min(rate, 1000);
    state_->temperature_sample_rate_ = skipTemperatureDeviceRate ? kDefaultTemperatureSampleRateHz : std::min(rate, kMaxTemperatureSampleRateHz);

    if (state_->device_config_.ptb_rate_combo) state_->device_config_.ptb_rate_combo->blockSignals(true);
    if (state_->device_config_.hc2a_rate_combo) state_->device_config_.hc2a_rate_combo->blockSignals(true);
    if (state_->device_config_.lidar_rate_combo) state_->device_config_.lidar_rate_combo->blockSignals(true);
    if (state_->device_config_.temperature_rate_combo) state_->device_config_.temperature_rate_combo->blockSignals(true);

    if (state_->device_config_.ptb_rate_combo && !skipPtbDeviceRate) state_->device_config_.ptb_rate_combo->setCurrentText(QString::number(state_->ptb_sample_rate_));
    if (state_->device_config_.hc2a_rate_combo && !skipHc2aDeviceRate) state_->device_config_.hc2a_rate_combo->setCurrentText(text);
    if (state_->device_config_.lidar_rate_combo && !skipLidarDeviceRate) state_->device_config_.lidar_rate_combo->setCurrentText(QString::number(state_->lidar_sample_rate_));
    if (state_->device_config_.temperature_rate_combo && !skipTemperatureDeviceRate) state_->device_config_.temperature_rate_combo->setCurrentText(QString::number(state_->temperature_sample_rate_));

    if (state_->device_config_.ptb_rate_combo) state_->device_config_.ptb_rate_combo->blockSignals(false);
    if (state_->device_config_.hc2a_rate_combo) state_->device_config_.hc2a_rate_combo->blockSignals(false);
    if (state_->device_config_.lidar_rate_combo) state_->device_config_.lidar_rate_combo->blockSignals(false);
    if (state_->device_config_.temperature_rate_combo) state_->device_config_.temperature_rate_combo->blockSignals(false);

    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    const std::map<uint8_t, int> epsilonDesiredPacketRates =
        effectiveEpsilonPacketRates(settings);
    const int epsilonCallbackRate = epsilonPacketCallbackRate(epsilonDesiredPacketRates, state_->epsilon_sample_rate_);
    LocalSampleRateConfiguration configuration;
    configuration.epsilonCallbackRateHz = epsilonCallbackRate;
    configuration.epsilonPacketRates = epsilonDesiredPacketRates;
    configuration.ptbRateHz = state_->ptb_sample_rate_;
    configuration.applyPtbDeviceRate = !skipPtbDeviceRate;
    configuration.hc2aRateHz = state_->hc2a_sample_rate_;
    configuration.lidarRateHz = state_->lidar_sample_rate_;
    configuration.applyLidarDeviceRate = !skipLidarDeviceRate;
    configuration.temperatureRateHz = state_->temperature_sample_rate_;
    configuration.tecRemoteRateHz = state_->local_device_config_.tecRemote.sampleRateHz;
    configuration.ai8TemperatureRateHz = state_->device_config_.ai8_temperature_rate_combo
        ? effectiveRateOrDefault(state_->device_config_.ai8_temperature_rate_combo->currentText(), 5, 20)
        : 5;
    const LocalSampleRateApplyResult rateResult =
        state_->local_connection_controller_->applyRunningSampleRates(configuration);
    const bool epsilonDeviceRateFailed =
        rateResult.epsilonDeviceRateAttempted && !rateResult.epsilonDeviceRateSucceeded;
    const bool ptbDeviceRateFailed =
        rateResult.ptbDeviceRateAttempted && !rateResult.ptbDeviceRateSucceeded;
    if (epsilonDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("epsilon_output_rate_command_failed"),
                         QStringLiteral("EPSILON 输出频率下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("requested_rate_hz"), state_->epsilon_sample_rate_},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("epsilon:output_rate:command_failed")}});
    }
    if (ptbDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.pressure.command"),
                         QStringLiteral("ptb_sample_rate_command_failed"),
                         QStringLiteral("PTB210 采样频率命令下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("ptb210:sample_rate:command_failed")}});
    }

    if (epsilonDeviceRateFailed || ptbDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rate_apply_partial_failure"),
                         QStringLiteral("主机侧频率已更新，但一个或多个设备输出频率命令失败。"),
                         {{QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("epsilon_command_failed"), epsilonDeviceRateFailed},
                          {QStringLiteral("ptb_command_failed"), ptbDeviceRateFailed},
                          {QStringLiteral("reason_code"), QStringLiteral("DEPENDENCY_UNAVAILABLE")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("sample_rate:apply:partial_failure")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rates_updated"),
                         QStringLiteral("所有频率已更新。"),
                         {{QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("epsilon_rate_hz"), state_->epsilon_sample_rate_},
                          {QStringLiteral("ptb_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("hc2a_rate_hz"), state_->hc2a_sample_rate_},
                          {QStringLiteral("lidar_rate_hz"), state_->lidar_sample_rate_},
                          {QStringLiteral("temperature_rate_hz"), state_->temperature_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (skipPtbDeviceRate || skipHc2aDeviceRate || skipLidarDeviceRate || skipTemperatureDeviceRate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rate_device_commands_skipped_unspecified"),
                         QStringLiteral("已选择“不设定”的设备保持不下发输出频率命令。"),
                         {{QStringLiteral("ptb_skipped"), skipPtbDeviceRate},
                          {QStringLiteral("hc2a_skipped"), skipHc2aDeviceRate},
                          {QStringLiteral("lidar_skipped"), skipLidarDeviceRate},
                          {QStringLiteral("temperature_skipped"), skipTemperatureDeviceRate},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (!skipPtbDeviceRate && state_->ptb_sample_rate_ != rate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("ptb_sample_rate_capped"),
                         QStringLiteral("PTB210 采样频率已按设备上限限制。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("effective_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (!skipTemperatureDeviceRate && state_->temperature_sample_rate_ != rate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("temperature_polling_rate_capped"),
                         QStringLiteral("TEC103 轮询频率已按设备上限限制。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("effective_rate_hz"), state_->temperature_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::onGnssRateChanged(const QString& text)
{
    state_->epsilon_sample_rate_ = std::clamp(parseRate(text), 20, 200);
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    const std::map<uint8_t, int> epsilonDesiredPacketRates =
        effectiveEpsilonPacketRates(settings);
    const int epsilonCallbackRate = epsilonPacketCallbackRate(epsilonDesiredPacketRates, state_->epsilon_sample_rate_);
    const LocalSampleRateApplyResult rateResult =
        state_->local_connection_controller_->setEpsilonSampleRate(
        epsilonCallbackRate,
        epsilonDesiredPacketRates);
    if (rateResult.epsilonDeviceRateAttempted && !rateResult.epsilonDeviceRateSucceeded)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("epsilon_output_rate_command_failed"),
                         QStringLiteral("EPSILON 输出频率下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("requested_rate_hz"), state_->epsilon_sample_rate_},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("epsilon:output_rate:command_failed")}});
    }
    else if (!rateResult.epsilonDeviceRateAttempted)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("epsilon_output_rate_saved_deferred"),
                         QStringLiteral("EPSILON 输出频率已保存，将在下次连接时应用。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("requested_rate_hz"), state_->epsilon_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("epsilon_output_rate_updated"),
                         QStringLiteral("EPSILON 输出频率已更新。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("requested_rate_hz"), state_->epsilon_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::onImuRateChanged(const QString& text)
{
    Q_UNUSED(text);
}

void MainWindow::onPtbRateChanged(const QString& text)
{
    const bool skipDeviceRate = isRateUnspecified(text);
    const int requestedRate = parseRate(text);
    state_->ptb_sample_rate_ = skipDeviceRate ? kDefaultPtbSampleRateHz : clampPtbSampleRate(requestedRate);
    if (skipDeviceRate)
    {
        state_->local_connection_controller_->setPtbSampleRate(
            state_->ptb_sample_rate_,
            false);
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.pressure.command"),
                         QStringLiteral("ptb_sample_rate_command_disabled"),
                         QStringLiteral("已禁用 PTB210 采样频率下发，使用设备当前输出。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("apply_device_rate"), false},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
        return;
    }

    if (state_->device_config_.ptb_rate_combo && state_->device_config_.ptb_rate_combo->currentText() != QString::number(state_->ptb_sample_rate_))
    {
        QSignalBlocker blocker(state_->device_config_.ptb_rate_combo);
        state_->device_config_.ptb_rate_combo->setCurrentText(QString::number(state_->ptb_sample_rate_));
    }

    const LocalSampleRateApplyResult rateResult =
        state_->local_connection_controller_->setPtbSampleRate(
            state_->ptb_sample_rate_,
            true);
    if (rateResult.ptbDeviceRateAttempted && !rateResult.ptbDeviceRateSucceeded)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.pressure.command"),
                         QStringLiteral("ptb_sample_rate_command_failed"),
                         QStringLiteral("PTB210 采样频率命令下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("ptb210:sample_rate:command_failed")}});
        return;
    }
    if (requestedRate != state_->ptb_sample_rate_)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("ptb_sample_rate_updated_capped"),
                         QStringLiteral("PTB210 采样频率已更新，并按设备上限限制。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), requestedRate},
                          {QStringLiteral("effective_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("ptb_sample_rate_updated"),
                         QStringLiteral("PTB210 采样频率已更新。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), state_->ptb_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::onHc2aRateChanged(const QString& text)
{
    const bool skipDeviceRate = isRateUnspecified(text);
    state_->hc2a_sample_rate_ = effectiveRateOrDefault(text, kDefaultHc2aSampleRateHz);
    state_->local_connection_controller_->setHc2aSampleRate(state_->hc2a_sample_rate_);
    if (skipDeviceRate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("hc2a_polling_rate_defaulted"),
                         QStringLiteral("HC2A 轮询频率保持不设定，使用默认主机轮询频率。"),
                         {{QStringLiteral("device"), QStringLiteral("HC2A")},
                          {QStringLiteral("effective_rate_hz"), state_->hc2a_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("hc2a_sample_rate_updated"),
                         QStringLiteral("HC2A 采样频率已更新。"),
                         {{QStringLiteral("device"), QStringLiteral("HC2A")},
                          {QStringLiteral("requested_rate_hz"), state_->hc2a_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::onLidarRateChanged(const QString& text)
{
    const bool skipDeviceRate = isRateUnspecified(text);
    state_->lidar_sample_rate_ = effectiveRateOrDefault(text, kDefaultLidarSampleRateHz, 1000);
    state_->local_connection_controller_->setLidarSampleRate(
        state_->lidar_sample_rate_,
        !skipDeviceRate);
    if (skipDeviceRate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.lidar.command"),
                         QStringLiteral("lidar_output_rate_command_disabled"),
                         QStringLiteral("SDFM300 使用自动输出，主机使用默认刷新频率。"),
                         {{QStringLiteral("device"), QStringLiteral("SDFM300")},
                          {QStringLiteral("apply_device_rate"), false},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("lidar_sample_rate_updated"),
                         QStringLiteral("SDFM300 主机刷新频率已更新，设备保持自动输出。"),
                         {{QStringLiteral("device"), QStringLiteral("SDFM300")},
                          {QStringLiteral("requested_rate_hz"), state_->lidar_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::onTemperatureRateChanged(const QString& text)
{
    const bool skipDeviceRate = isRateUnspecified(text);
    state_->temperature_sample_rate_ = effectiveRateOrDefault(text, kDefaultTemperatureSampleRateHz, kMaxTemperatureSampleRateHz);
    state_->local_connection_controller_->setTemperatureSampleRate(
        state_->temperature_sample_rate_);
    if (skipDeviceRate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("temperature_polling_rate_defaulted"),
                         QStringLiteral("TEC103 轮询频率保持不设定，使用默认主机轮询频率。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("effective_rate_hz"), state_->temperature_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("temperature_polling_rate_updated"),
                         QStringLiteral("TEC103 轮询频率已更新。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("requested_rate_hz"), state_->temperature_sample_rate_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::applyAllSampleRates()
{
    const int rate = kDefaultHc2aSampleRateHz;
    const bool skipPtbDeviceRate = state_->device_config_.ptb_rate_combo && isRateUnspecified(state_->device_config_.ptb_rate_combo->currentText());
    const bool skipHc2aDeviceRate = state_->device_config_.hc2a_rate_combo && isRateUnspecified(state_->device_config_.hc2a_rate_combo->currentText());
    const bool skipLidarDeviceRate = state_->device_config_.lidar_rate_combo && isRateUnspecified(state_->device_config_.lidar_rate_combo->currentText());
    const bool skipTemperatureDeviceRate = state_->device_config_.temperature_rate_combo && isRateUnspecified(state_->device_config_.temperature_rate_combo->currentText());
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    const int epsilonRate = std::clamp(rate, 20, 200);
    const int ptbRate = skipPtbDeviceRate ? kDefaultPtbSampleRateHz : clampPtbSampleRate(rate);
    const int hc2aRate = skipHc2aDeviceRate ? kDefaultHc2aSampleRateHz : rate;
    const int lidarRate = skipLidarDeviceRate ? kDefaultLidarSampleRateHz : std::min(rate, 1000);
    const int temperatureRate = skipTemperatureDeviceRate ? kDefaultTemperatureSampleRateHz : std::min(rate, kMaxTemperatureSampleRateHz);
    const std::map<uint8_t, int> epsilonDesiredPacketRates =
        effectiveEpsilonPacketRates(settings);
    const int epsilonCallbackRate = epsilonPacketCallbackRate(epsilonDesiredPacketRates, epsilonRate);

    LocalSampleRateConfiguration configuration;
    configuration.epsilonCallbackRateHz = epsilonCallbackRate;
    configuration.epsilonPacketRates = epsilonDesiredPacketRates;
    configuration.ptbRateHz = ptbRate;
    configuration.applyPtbDeviceRate = !skipPtbDeviceRate;
    configuration.hc2aRateHz = hc2aRate;
    configuration.lidarRateHz = lidarRate;
    configuration.applyLidarDeviceRate = !skipLidarDeviceRate;
    configuration.temperatureRateHz = temperatureRate;
    configuration.tecRemoteRateHz = state_->local_device_config_.tecRemote.sampleRateHz;
    configuration.ai8TemperatureRateHz = state_->device_config_.ai8_temperature_rate_combo
        ? effectiveRateOrDefault(state_->device_config_.ai8_temperature_rate_combo->currentText(), 5, 20)
        : 5;
    const LocalSampleRateApplyResult rateResult =
        state_->local_connection_controller_->applyRunningSampleRates(configuration);
    const bool epsilonDeviceRateFailed =
        rateResult.epsilonDeviceRateAttempted && !rateResult.epsilonDeviceRateSucceeded;
    const bool ptbDeviceRateFailed =
        rateResult.ptbDeviceRateAttempted && !rateResult.ptbDeviceRateSucceeded;
    if (epsilonDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.navigation.command"),
                         QStringLiteral("epsilon_output_rate_command_failed"),
                         QStringLiteral("EPSILON 输出频率下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("requested_rate_hz"), epsilonRate},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("epsilon:output_rate:command_failed")}});
    }
    if (ptbDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Error,
                         QStringLiteral("device.pressure.command"),
                         QStringLiteral("ptb_sample_rate_command_failed"),
                         QStringLiteral("PTB210 采样频率命令下发失败。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), ptbRate},
                          {QStringLiteral("error_code"), QStringLiteral("COMMAND_VERIFY_FAILED")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("ptb210:sample_rate:command_failed")}});
    }

    if (state_->device_config_.ptb_rate_combo) state_->device_config_.ptb_rate_combo->blockSignals(true);
    if (state_->device_config_.hc2a_rate_combo) state_->device_config_.hc2a_rate_combo->blockSignals(true);
    if (state_->device_config_.lidar_rate_combo) state_->device_config_.lidar_rate_combo->blockSignals(true);
    if (state_->device_config_.temperature_rate_combo) state_->device_config_.temperature_rate_combo->blockSignals(true);

    if (state_->device_config_.ptb_rate_combo && !skipPtbDeviceRate) state_->device_config_.ptb_rate_combo->setCurrentText(QString::number(ptbRate));
    if (state_->device_config_.hc2a_rate_combo && !skipHc2aDeviceRate) state_->device_config_.hc2a_rate_combo->setCurrentText(QString::number(rate));
    if (state_->device_config_.lidar_rate_combo && !skipLidarDeviceRate) state_->device_config_.lidar_rate_combo->setCurrentText(QString::number(lidarRate));
    if (state_->device_config_.temperature_rate_combo && !skipTemperatureDeviceRate) state_->device_config_.temperature_rate_combo->setCurrentText(QString::number(temperatureRate));

    if (state_->device_config_.ptb_rate_combo) state_->device_config_.ptb_rate_combo->blockSignals(false);
    if (state_->device_config_.hc2a_rate_combo) state_->device_config_.hc2a_rate_combo->blockSignals(false);
    if (state_->device_config_.lidar_rate_combo) state_->device_config_.lidar_rate_combo->blockSignals(false);
    if (state_->device_config_.temperature_rate_combo) state_->device_config_.temperature_rate_combo->blockSignals(false);

    state_->gnss_sample_rate_ = rate;
    state_->imu_sample_rate_ = rate;
    state_->ptb_sample_rate_ = ptbRate;
    state_->hc2a_sample_rate_ = hc2aRate;
    state_->lidar_sample_rate_ = lidarRate;
    state_->temperature_sample_rate_ = temperatureRate;

    if (epsilonDeviceRateFailed || ptbDeviceRateFailed)
    {
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rate_apply_partial_failure"),
                         QStringLiteral("主机侧频率已更新，但一个或多个设备输出频率命令失败。"),
                         {{QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("epsilon_command_failed"), epsilonDeviceRateFailed},
                          {QStringLiteral("ptb_command_failed"), ptbDeviceRateFailed},
                          {QStringLiteral("reason_code"), QStringLiteral("DEPENDENCY_UNAVAILABLE")},
                          {QStringLiteral("ui_dedupe_key"), QStringLiteral("sample_rate:apply:partial_failure")}});
    }
    else
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rates_updated"),
                         QStringLiteral("所有频率已更新。"),
                         {{QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("epsilon_rate_hz"), epsilonRate},
                          {QStringLiteral("ptb_rate_hz"), ptbRate},
                          {QStringLiteral("hc2a_rate_hz"), hc2aRate},
                          {QStringLiteral("lidar_rate_hz"), lidarRate},
                          {QStringLiteral("temperature_rate_hz"), temperatureRate},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (skipPtbDeviceRate || skipHc2aDeviceRate || skipLidarDeviceRate || skipTemperatureDeviceRate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("sample_rate_device_commands_skipped_unspecified"),
                         QStringLiteral("已选择“不设定”的设备保持不下发输出频率命令。"),
                         {{QStringLiteral("ptb_skipped"), skipPtbDeviceRate},
                          {QStringLiteral("hc2a_skipped"), skipHc2aDeviceRate},
                          {QStringLiteral("lidar_skipped"), skipLidarDeviceRate},
                          {QStringLiteral("temperature_skipped"), skipTemperatureDeviceRate},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (!skipPtbDeviceRate && ptbRate != rate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("ptb_sample_rate_capped"),
                         QStringLiteral("PTB210 采样频率已按设备上限限制。"),
                         {{QStringLiteral("device"), QStringLiteral("PTB210")},
                          {QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("effective_rate_hz"), ptbRate},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    if (!skipTemperatureDeviceRate && temperatureRate != rate)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("device.rate"),
                         QStringLiteral("temperature_polling_rate_capped"),
                         QStringLiteral("TEC103 轮询频率已按设备上限限制。"),
                         {{QStringLiteral("device"), QStringLiteral("TEC103")},
                          {QStringLiteral("requested_rate_hz"), rate},
                          {QStringLiteral("effective_rate_hz"), temperatureRate},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}
