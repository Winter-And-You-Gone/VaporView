#include "SimulatorModeOptions.h"
#include "SkyLocalIpcServer.h"
#include "SkyRuntime.h"
#include "LogService.h"
#include "SerialBaudRate.h"
#include "SkyConsoleDiagnostics.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include <QElapsedTimer>
#include <QLocalSocket>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace
{
std::atomic_bool g_shutdownRequested = false;
std::mutex g_shutdownAppMutex;
std::condition_variable g_shutdownCompleteCv;
QCoreApplication* g_shutdownApp = nullptr;
bool g_shutdownCompleted = false;

void markShutdownCompleted()
{
    std::lock_guard lock(g_shutdownAppMutex);
    g_shutdownApp = nullptr;
    g_shutdownCompleted = true;
    g_shutdownCompleteCv.notify_all();
}

void quitIfRequested()
{
    if (g_shutdownRequested.exchange(false, std::memory_order_relaxed))
    {
        QTextStream(stdout) << "已收到 SkyCore 停止请求。\n";
        QCoreApplication::quit();
    }
}

void requestShutdown()
{
    g_shutdownRequested.store(true, std::memory_order_relaxed);
    std::lock_guard lock(g_shutdownAppMutex);
    if (g_shutdownApp)
        QMetaObject::invokeMethod(g_shutdownApp, quitIfRequested, Qt::QueuedConnection);
}

void configureConsoleEncoding()
{
#ifdef Q_OS_WIN
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

void handleProcessSignal(int)
{
    g_shutdownRequested.store(true, std::memory_order_relaxed);
}

bool isShutdownInput(std::string line)
{
    line.erase(line.begin(), std::find_if(line.begin(), line.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    }));
    line.erase(std::find_if(line.rbegin(), line.rend(), [](unsigned char ch) {
        return !std::isspace(ch);
    }).base(), line.end());
    std::transform(line.begin(), line.end(), line.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return line == "quit" ||
           line == "exit" ||
           line == "stop" ||
           line == "/quit" ||
           line == "/exit";
}

void startStdinShutdownWatcher()
{
    std::thread([]() {
        std::string line;
        while (std::getline(std::cin, line))
        {
            if (isShutdownInput(line))
            {
                requestShutdown();
                return;
            }
        }
    }).detach();
}

#ifdef Q_OS_WIN
BOOL WINAPI handleConsoleControl(DWORD controlType)
{
    switch (controlType)
    {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        requestShutdown();
        return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
    {
        requestShutdown();
        std::unique_lock lock(g_shutdownAppMutex);
        g_shutdownCompleteCv.wait_for(lock, std::chrono::milliseconds(4500), [] {
            return g_shutdownCompleted;
        });
        return TRUE;
    }
    default:
        return FALSE;
    }
}
#endif

void registerTelemetryMetaTypes()
{
    qRegisterMetaType<VaporView::TelemetryBasic>("VaporView::TelemetryBasic");
    qRegisterMetaType<VaporView::DownsampledWaveform>("VaporView::DownsampledWaveform");
    qRegisterMetaType<VaporView::WaveformFeature>("VaporView::WaveformFeature");
    qRegisterMetaType<VaporView::DeviceStatusItem>("VaporView::DeviceStatusItem");
    qRegisterMetaType<VaporView::TelemetryStatus>("VaporView::TelemetryStatus");
    qRegisterMetaType<VaporView::CommandAck>("VaporView::CommandAck");
    qRegisterMetaType<VaporView::CommandId>("VaporView::CommandId");
    qRegisterMetaType<VaporView::SkyDeviceId>("VaporView::SkyDeviceId");
}

}  // namespace

int main(int argc, char *argv[])
{
    configureConsoleEncoding();
#ifndef VAPORVIEW_FPGA_SIMULATOR
    VaporView::preferPerformanceCoresForCurrentThread();
#endif

    QCoreApplication app(argc, argv);
    {
        std::lock_guard lock(g_shutdownAppMutex);
        g_shutdownApp = &app;
    }
    const auto shutdownAppGuard = qScopeGuard([] {
        markShutdownCompleted();
#ifdef Q_OS_WIN
        SetConsoleCtrlHandler(handleConsoleControl, FALSE);
#endif
    });
    std::signal(SIGINT, handleProcessSignal);
    std::signal(SIGTERM, handleProcessSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, handleProcessSignal);
#endif
#ifdef Q_OS_WIN
    SetConsoleCtrlHandler(handleConsoleControl, TRUE);
#endif

#ifdef VAPORVIEW_FPGA_SIMULATOR
    app.setApplicationName("VaporViewFpgaSimulator");
#else
    app.setApplicationName("VaporViewSkyCore");
#endif
    app.setApplicationVersion("1.0.23");
    app.setOrganizationName("VaporViewImprove");
    VaporView::LogService logService(app.applicationName());
    logService.installQtMessageHandler();
    registerTelemetryMetaTypes();

    QCommandLineParser parser;
    parser.setApplicationDescription("VaporView SkyCore");

    QCommandLineOption helpOption(QStringList{QStringLiteral("h"), QStringLiteral("help")}, QStringLiteral("Displays help on commandline options."));
    QCommandLineOption versionOption(QStringLiteral("version"), QStringLiteral("Displays version information."));
    QCommandLineOption telemetryPortOption(QStringLiteral("telemetry-port"), QStringLiteral("Telemetry serial port"), QStringLiteral("port"));
    QCommandLineOption telemetryBaudOption(QStringLiteral("telemetry-baud"), QStringLiteral("Telemetry serial baud"), QStringLiteral("baud"), QStringLiteral("921600"));
    QCommandLineOption telemetryTransportOption(QStringLiteral("telemetry-transport"), QStringLiteral("Telemetry transport: tcp or serial"), QStringLiteral("transport"), QStringLiteral("tcp"));
    QCommandLineOption telemetryHostOption(QStringLiteral("telemetry-host"), QStringLiteral("Telemetry TCP listen host"), QStringLiteral("host"), QStringLiteral("0.0.0.0"));
    QCommandLineOption telemetryTcpPortOption(QStringLiteral("telemetry-tcp-port"), QStringLiteral("Telemetry TCP listen port"), QStringLiteral("port"), QStringLiteral("39100"));
    QCommandLineOption skyConfigOption(QStringLiteral("sky-config"), QStringLiteral("Sky config JSON path"), QStringLiteral("path"));
    QCommandLineOption recordingDirOption(QStringLiteral("recording-dir"), QStringLiteral("Recording directory"), QStringLiteral("path"));
    QCommandLineOption skySimulateOption(QStringLiteral("sky-simulate-data"), QStringLiteral("Generate simulated sky data"));
    QCommandLineOption fpgaSimulateOption({QStringLiteral("simulate"), QStringLiteral("fpga-simulate-data")},
        QStringLiteral("Simulate FPGA or direct devices according to the selected sensor path (starts in FPGA mode)"));
    QCommandLineOption skyWaveHostOption(QStringLiteral("sky-wave-host"), QStringLiteral("Sky TCP wave host"), QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    QCommandLineOption skyWavePortOption(QStringLiteral("sky-wave-port"), QStringLiteral("Sky TCP wave port"), QStringLiteral("port"), QStringLiteral("8888"));
    QCommandLineOption ipcHostOption(QStringLiteral("ipc-host"), QStringLiteral("Local IPC host"), QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    QCommandLineOption ipcPortOption(QStringLiteral("ipc-port"), QStringLiteral("Local IPC port"), QStringLiteral("port"), QStringLiteral("39001"));
    QCommandLineOption profileOption(QStringLiteral("profile"), QStringLiteral("Runtime profile: flight or debug"), QStringLiteral("profile"), QStringLiteral("debug"));
    QCommandLineOption noIpcOption(QStringLiteral("no-ipc"), QStringLiteral("Disable local IPC server"));
    parser.addOptions({helpOption, versionOption, telemetryPortOption, telemetryBaudOption,
                       telemetryTransportOption, telemetryHostOption, telemetryTcpPortOption,
                       skyConfigOption, recordingDirOption, skySimulateOption, fpgaSimulateOption,
                       skyWaveHostOption, skyWavePortOption, ipcHostOption, ipcPortOption,
                       profileOption, noIpcOption});
    VaporView::addSimulatorModeOptions(parser);
    parser.process(app);

    if (parser.isSet(helpOption))
    {
        QTextStream(stdout) << parser.helpText();
        return 0;
    }
    if (parser.isSet(versionOption))
    {
        QTextStream(stdout) << app.applicationName() << " " << app.applicationVersion() << "\n";
        return 0;
    }

    VaporView::SkyRuntimeOptions options;
    VaporView::TelemetryTransportType transport = VaporView::TelemetryTransportType::Tcp;
    if (!VaporView::parseTelemetryTransport(parser.value(telemetryTransportOption), transport))
    {
        QTextStream(stderr) << "--telemetry-transport 必须为 tcp 或 serial。\n";
        return 2;
    }
    if (!parser.isSet(telemetryTransportOption) && parser.isSet(telemetryPortOption))
    {
        transport = VaporView::TelemetryTransportType::Serial;
        QTextStream(stdout) << "兼容模式：未指定 --telemetry-transport 时，--telemetry-port 将选择串口数传。\n";
    }
    options.telemetry_transport = transport;
    options.telemetry_host = parser.value(telemetryHostOption);
    options.telemetry_tcp_port = parser.value(telemetryTcpPortOption).toInt();
    options.telemetry_port = parser.value(telemetryPortOption);
    const auto telemetryBaud = VaporView::parseSerialBaudRate(
        parser.value(telemetryBaudOption));
    if (!telemetryBaud)
    {
        QTextStream(stderr) << "--telemetry-baud 必须为正整数。\n";
        return 2;
    }
    options.telemetry_baud = *telemetryBaud;
    options.config_path = parser.value(skyConfigOption);
    options.recording_directory = parser.value(recordingDirOption);
    options.simulate_data = parser.isSet(skySimulateOption);
    if (!VaporView::readSimulatorMode(parser, options.simulate_mode)) return 2;
    options.simulate_fpga = parser.isSet(fpgaSimulateOption);
#ifdef VAPORVIEW_FPGA_SIMULATOR
    options.simulate_fpga = true;
#endif
    if (options.simulate_fpga || options.simulate_data) VaporView::printSimulatorMode(options.simulate_mode);
    if (options.simulate_fpga)
    {
        if (options.config_path.isEmpty())
        {
            if (!parser.isSet(recordingDirOption))
                options.recording_directory = VaporView::SkyRuntime::defaultRecordingDirectory();
            const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                + QStringLiteral("/fpga_simulator");
            QDir().mkpath(directory);
            options.config_path = QDir(directory).filePath(QStringLiteral("sky_config.json"));
        }
        QTextStream(stdout) << "SkyCore 模拟服务：初始为 FPGA 中转，可在 VaporView 切换到传感器直连。\n配置："
                            << options.config_path << "\n";
    }
    options.wave_host = parser.value(skyWaveHostOption);
    options.wave_port = parser.value(skyWavePortOption).toInt();

    if (options.telemetry_transport == VaporView::TelemetryTransportType::Serial &&
        options.telemetry_port.trimmed().isEmpty())
    {
        QTextStream(stderr) << "串口数传必须指定 --telemetry-port。\n";
        return 2;
    }
    if (options.telemetry_transport == VaporView::TelemetryTransportType::Tcp &&
        (options.telemetry_tcp_port <= 0 || options.telemetry_tcp_port > 65535))
    {
        QTextStream(stderr) << "--telemetry-tcp-port 必须为 1 到 65535。\n";
        return 2;
    }

    QTimer shutdownTimer;
    shutdownTimer.setInterval(500);
    shutdownTimer.setTimerType(Qt::CoarseTimer);
    QObject::connect(&shutdownTimer, &QTimer::timeout, &app, quitIfRequested);
    shutdownTimer.start();
    startStdinShutdownWatcher();

    VaporView::SkyConsoleDiagnostics consoleDiagnostics;
    QElapsedTimer consoleClock;
    consoleClock.start();
    const auto printLines = [](const QStringList& lines) {
        for (const auto &line : lines) QTextStream(stdout) << line << "\n";
    };
    QTimer consoleFlush;
    consoleFlush.setInterval(1000);
    // Runtime shutdown may emit diagnostics, including after startup failure.
    VaporView::SkyRuntime runtime(options);
    QTextStream(stdout) << QStringLiteral("记录目录：") << runtime.recordingDirectory() << Qt::endl;
    QObject::connect(&consoleFlush, &QTimer::timeout, &app, [&] {
        printLines(consoleDiagnostics.flush(consoleClock.elapsed()));
    });
    consoleFlush.start();
    QObject::connect(&runtime, &VaporView::SkyRuntime::logRecord, &app, [&](const VaporView::LogRecord& record) {
        printLines(consoleDiagnostics.accept(record, consoleClock.elapsed()));
    });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        QTextStream(stdout) << "正在停止 SkyCore 运行时。\n";
        runtime.stop();
        printLines(consoleDiagnostics.flush(consoleClock.elapsed(), true));
        QTextStream(stdout) << "SkyCore 运行时已停止。\n";
    });

    VaporView::SkyLocalIpcServer ipcServer(&runtime);
    QObject::connect(&ipcServer, &VaporView::SkyLocalIpcServer::logRecordGenerated,
                     [](const VaporView::LogRecord& record) {
        QTextStream(stdout) << record.message << "\n";
    });

    if (!parser.isSet(noIpcOption))
    {
        if (!ipcServer.listen(parser.value(ipcHostOption), static_cast<quint16>(parser.value(ipcPortOption).toUShort())))
        {
            return 4;
        }
    }

    QTextStream(stdout) << "SkyCore 运行配置：" << parser.value(profileOption) << "\n";
    QTextStream(stdout) << "SkyCore 退出方式：按 Ctrl+C/Ctrl+Break、输入 quit，或从 SkyTui 发送 /core stop。\n";
    if (!runtime.start())
    {
        return 3;
    }

    QLocalSocket simulationOwner;
    const QString owner = qEnvironmentVariable("VAPORVIEW_SIMULATION_OWNER");
    if (options.simulate_fpga && !owner.isEmpty()) {
        QObject::connect(&simulationOwner, &QLocalSocket::disconnected, &app, &QCoreApplication::quit);
        simulationOwner.connectToServer(owner);
        if (!simulationOwner.waitForConnected(3000)) {
            runtime.stop();
            return 5;
        }
    }
    const int result = app.exec();
    markShutdownCompleted();
    return result;
}
