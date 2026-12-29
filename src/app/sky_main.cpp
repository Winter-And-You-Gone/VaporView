#include "SimulatorModeOptions.h"
#include "SkyLocalIpcClient.h"
#include "SkyLocalIpcServer.h"
#include "SkyRuntime.h"
#include "SerialBaudRate.h"
#include "SkyStartupScreen.h"
#include "SkyTuiApp.h"
#include "LogService.h"
#include "SkyTuiOptions.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QTextStream>

namespace
{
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
    QCoreApplication app(argc, argv);
    app.setApplicationName("VaporViewSky");
    app.setApplicationVersion("1.0.23");
    app.setOrganizationName("VaporViewImprove");
    VaporView::LogService logService(QStringLiteral("VaporViewSky"));
    logService.installQtMessageHandler();
    registerTelemetryMetaTypes();

    QCommandLineParser parser;
    parser.setApplicationDescription("VaporView Sky compatibility TUI");

    QCommandLineOption helpOption(QStringList{QStringLiteral("h"), QStringLiteral("help")}, QStringLiteral("Displays help on commandline options."));
    QCommandLineOption versionOption(QStringLiteral("version"), QStringLiteral("Displays version information."));
    QCommandLineOption telemetryPortOption(QStringLiteral("telemetry-port"), QStringLiteral("Telemetry serial port"), QStringLiteral("port"));
    QCommandLineOption telemetryBaudOption(QStringLiteral("telemetry-baud"), QStringLiteral("Telemetry serial baud"), QStringLiteral("baud"), QStringLiteral("921600"));
    QCommandLineOption telemetryTransportOption(QStringLiteral("telemetry-transport"), QStringLiteral("Telemetry transport: tcp or serial"), QStringLiteral("transport"), QStringLiteral("tcp"));
    QCommandLineOption telemetryHostOption(QStringLiteral("telemetry-host"), QStringLiteral("Telemetry TCP listen host"), QStringLiteral("host"), QStringLiteral("0.0.0.0"));
    QCommandLineOption telemetryTcpPortOption(QStringLiteral("telemetry-tcp-port"), QStringLiteral("Telemetry TCP listen port"), QStringLiteral("port"), QStringLiteral("39100"));
    QCommandLineOption skyConfigOption(QStringLiteral("sky-config"), QStringLiteral("Sky config JSON path"), QStringLiteral("path"));
    QCommandLineOption skySimulateOption(QStringLiteral("sky-simulate-data"), QStringLiteral("Generate simulated sky data"));
    QCommandLineOption skyWaveHostOption(QStringLiteral("sky-wave-host"), QStringLiteral("Sky TCP wave host"), QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    QCommandLineOption skyWavePortOption(QStringLiteral("sky-wave-port"), QStringLiteral("Sky TCP wave port"), QStringLiteral("port"), QStringLiteral("8888"));
    QCommandLineOption ipcHostOption(QStringLiteral("ipc-host"), QStringLiteral("Local IPC host"), QStringLiteral("host"), QStringLiteral("127.0.0.1"));
    QCommandLineOption ipcPortOption(QStringLiteral("ipc-port"), QStringLiteral("Local IPC port"), QStringLiteral("port"), QStringLiteral("39001"));
    parser.addOptions({helpOption, versionOption, telemetryPortOption, telemetryBaudOption,
                       telemetryTransportOption, telemetryHostOption, telemetryTcpPortOption,
                       skyConfigOption, skySimulateOption,
                       skyWaveHostOption, skyWavePortOption, ipcHostOption, ipcPortOption});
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

    VaporView::SkyRuntimeOptions runtimeOptions;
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
    runtimeOptions.telemetry_transport = transport;
    runtimeOptions.telemetry_host = parser.value(telemetryHostOption);
    runtimeOptions.telemetry_tcp_port = parser.value(telemetryTcpPortOption).toInt();
    runtimeOptions.telemetry_port = parser.value(telemetryPortOption);
    const auto telemetryBaud = VaporView::parseSerialBaudRate(
        parser.value(telemetryBaudOption));
    if (!telemetryBaud)
    {
        QTextStream(stderr) << "--telemetry-baud 必须为正整数。\n";
        return 2;
    }
    runtimeOptions.telemetry_baud = *telemetryBaud;
    runtimeOptions.config_path = parser.value(skyConfigOption);
    runtimeOptions.simulate_data = parser.isSet(skySimulateOption);
    if (!VaporView::readSimulatorMode(parser, runtimeOptions.simulate_mode)) return 2;
    if (runtimeOptions.simulate_data) VaporView::printSimulatorMode(runtimeOptions.simulate_mode);
    runtimeOptions.wave_host = parser.value(skyWaveHostOption);
    runtimeOptions.wave_port = parser.value(skyWavePortOption).toInt();

    if (runtimeOptions.telemetry_transport == VaporView::TelemetryTransportType::Serial &&
        runtimeOptions.telemetry_port.trimmed().isEmpty())
    {
        QTextStream(stderr) << "串口数传必须指定 --telemetry-port。\n";
        return 2;
    }
    if (runtimeOptions.telemetry_transport == VaporView::TelemetryTransportType::Tcp &&
        (runtimeOptions.telemetry_tcp_port <= 0 || runtimeOptions.telemetry_tcp_port > 65535))
    {
        QTextStream(stderr) << "--telemetry-tcp-port 必须为 1 到 65535。\n";
        return 2;
    }

    if (VaporView::showSkyStartupScreen() == VaporView::SkyStartupDecision::Exit)
    {
        return 0;
    }

    VaporView::SkyRuntime runtime(runtimeOptions);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&runtime]() {
        runtime.stop();
    });

    VaporView::SkyLocalIpcServer ipcServer(&runtime);
    const QString ipcHost = parser.value(ipcHostOption);
    const auto ipcPort = static_cast<quint16>(parser.value(ipcPortOption).toUShort());
    if (!ipcServer.listen(ipcHost, ipcPort))
    {
        return 4;
    }

    VaporView::SkyTuiOptions tuiOptions;
    tuiOptions.ipc_host = ipcHost;
    tuiOptions.ipc_port = ipcPort;
    tuiOptions.quit_leaves_core = false;

    VaporView::SkyLocalIpcClient client;
    client.setAutoReconnectEnabled(true);
    VaporView::SkyTuiApp tui(&client, tuiOptions);

    tui.start();
    if (!runtime.start())
    {
        tui.appendLog(QStringLiteral("天空端启动失败：数传链路未打开。TCP 模式请检查监听地址/端口，串口模式请检查端口是否存在或被占用。"));
        tui.appendLog(QStringLiteral("TUI 将保持打开，可输入 /status 查看状态，或输入 quit 退出。"));
    }
    client.connectToCore(tuiOptions.ipc_host, tuiOptions.ipc_port);

    return app.exec();
}
