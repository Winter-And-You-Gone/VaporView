#include "SkyTuiController.h"

#include <QCoreApplication>
#include <cstdlib>
#include <iostream>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

bool hasPaletteCommand(const QList<VaporView::SkyTuiCommandItem>& items, const QString& command)
{
    for (const VaporView::SkyTuiCommandItem& item : items)
    {
        if (item.command == command)
        {
            return true;
        }
    }
    return false;
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    VaporView::SkyTuiOptions options;
    VaporView::SkyTuiController controller(nullptr, options);

    VaporView::SkyDeviceId id = VaporView::SkyDeviceId::All;
    require(controller.parseDeviceNameForTest(QStringLiteral("rd105"), id) &&
                id == VaporView::SkyDeviceId::TemperatureController,
            "TUI parses RD105 device alias");
    require(controller.parseDeviceNameForTest(QStringLiteral("temperature_controller"), id) &&
                id == VaporView::SkyDeviceId::TemperatureController,
            "TUI parses temperature_controller alias");
    require(controller.parseDeviceNameForTest(QStringLiteral("tec103"), id) &&
                id == VaporView::SkyDeviceId::TemperatureController,
            "TUI addresses the single TEC103");
    for (const auto& name : {QStringLiteral("BT982-K2"), QStringLiteral("epsilon")})
        require(controller.parseDeviceNameForTest(name, id) && id == VaporView::SkyDeviceId::Epsilon,
                "navigation aliases use the configured navigation device");

    const auto palette = controller.commandPalette();
    const auto help = controller.helpLines().join(QLatin1Char(' ')).toLower();
    require(hasPaletteCommand(palette, QStringLiteral("/connect tec103")) &&
                hasPaletteCommand(palette, QStringLiteral("/connect bt982-k2")) &&
                hasPaletteCommand(palette, QStringLiteral("/waveform once")) &&
                hasPaletteCommand(palette, QStringLiteral("/connect all")),
            "TUI keeps navigation, TEC103, batch and downlink controls");
    for (const auto& name : {QStringLiteral("ai8"), QStringLiteral("ai-8"), QStringLiteral("ai8288"),
                             QStringLiteral("ai-8288"), QStringLiteral("ai8_temperature_controller"),
                             QStringLiteral("lidar"), QStringLiteral("sdfm300"), QStringLiteral("tec103_remote"),
                             QStringLiteral("lc1"), QStringLiteral("dm422"), QStringLiteral("816")})
    {
        require(!controller.parseDeviceNameForTest(name, id) && !help.contains(name),
                "retired device is unavailable in commands and help");
        for (const auto& item : palette)
            require(!item.command.contains(name, Qt::CaseInsensitive) && !item.description.contains(name, Qt::CaseInsensitive),
                    "retired device is absent from palette");
    }

    std::cout << "sky_tui_controller_device_test passed\n";
    return 0;
}
