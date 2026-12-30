#include <QEvent>
#include "test_settings_sandbox.h"
#include "plot_axis_checks.h"
#include "ground/widgets/TelemetryPanels.h"
#include "ground/widgets/TemperatureControllerWidgets.h"
#include "ground/widgets/TemperatureTrendPlotWidget.h"
#include "ground/widgets/DevicePanelCoordinator.h"
#include "shared/theme/AppTheme.h"

#include <QApplication>
#include <QColor>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QStackedWidget>
#include <QToolButton>
#include <QWidget>
#include <QDynamicPropertyChangeEvent>

#include <cmath>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>

namespace
{

bool hasPrimaryIcon(QAbstractButton *button, bool dark)
{
    const auto image = button->icon().pixmap(button->iconSize()).toImage();
    const auto expected = VaporView::appThemeColor(VaporView::AppThemeColor::Primary, dark).rgb();
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const auto color = image.pixelColor(x, y);
            if (color.alpha() > 200 && color.rgb() == expected) return true;
        }
    }
    return false;
}

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

class PlotPropertyEvents final : public QObject
{
public:
    QStringList names;
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::DynamicPropertyChange)
            names.append(static_cast<QDynamicPropertyChangeEvent *>(event)->propertyName());
        return false;
    }
};

QWidget *findConfigTemperaturePlot(TemperatureControllerPanel& panel)
{
    for (QWidget *plot : panel.findChildren<QWidget *>(QStringLiteral("temperatureTrendPlot")))
    {
        if (plot && plot->property("temperatureConfigPlot").toBool())
        {
            return plot;
        }
    }
    return nullptr;
}

void testTec103OutputLoss()
{
    TemperatureControllerPanel panel;
    panel.setDualTec103(true);
    VaporView::TemperatureControllerData data;
    data.valid = true;
    data.channels[1].measured_temperature_c = 24.7;
    data.channels[1].output_enabled = true;
    data.timestamp = std::chrono::steady_clock::now();
    panel.updateData(data, 10.0);
    auto *output = panel.findChild<QPushButton*>("temperatureOutputEnableSwitchChannel1");
    require(output && !output->isEnabled() && output->accessibleName().contains(QStringLiteral("未知")),
            "remote data cannot restore a lost TC1 output");
    data.timestamp += std::chrono::seconds(1);
    data.channels[0].measured_temperature_c = 26.9;
    panel.updateData(data, 11.0);
    require(output->isEnabled() && !output->accessibleName().contains(QStringLiteral("未知")),
            "fresh telemetry restores the confirmed switch");
}

void testTec103OutputValidity()
{
    TemperatureControllerPanel panel;
    panel.setDualTec103(true);
    auto *first = panel.findChild<QPushButton *>("temperatureOutputEnableSwitchChannel1");
    auto *second = panel.findChild<QPushButton *>("temperatureOutputEnableSwitchChannel2");
    auto *r1 = panel.findChild<QLineEdit *>("temperatureSensorResistanceEditChannel1");
    auto *r2 = panel.findChild<QLineEdit *>("temperatureSensorResistanceEditChannel2");
    require(first && !second && r1 && !r2 && r1->isReadOnly() && !first->isEnabled(),
            "only TC1 controls are constructed and wait for valid samples");

    VaporView::TemperatureControllerData data;
    data.direct = data.valid = true;
    data.endpoints[0].valid = data.endpoints[1].valid = true;
    data.channels[0].output_enabled = data.channels[1].output_enabled = true;
    data.channels[0].sensor_resistance_ohm = 101.25;
    data.channels[1].sensor_resistance_ohm = 202.5;
    panel.updateData(data);
    panel.setOutputEnabledControl(2, false);
    require(first->isEnabled() && first->isChecked() && r1->text() == "101.250000",
            "TC1 readback ignores legacy second-channel commands");

    // Leave stale values in the payload to prove that endpoint validity takes precedence.
    data.endpoints[0].valid = false;
    panel.updateData(data);
    require(!first->isEnabled() && !first->isChecked() && r1->text() == "---",
            "a valid remote endpoint cannot keep TC1 controls active");
    data.endpoints[0].valid = true;
    data.channels[0].sensor_resistance_ohm = 303.75;
    panel.updateData(data);
    require(first->isEnabled() && first->isChecked() && r1->text() == "303.750000",
            "TC1 recovers with the new resistance");
}

void testTec103PlotViews()
{
    TemperatureControllerPanel panel;
    panel.resize(1080, 540);
    panel.show();
    QApplication::processEvents();
    auto *plot = findConfigTemperaturePlot(panel);
    TemperatureTrendPlotWidget stablePlot;
    stablePlot.setSamples({20.0, 21.0, 22.0});
    stablePlot.resize(320, 200);
    stablePlot.grab();
    const int firstPaintCount = stablePlot.property("paintCount").toInt();
    PlotPropertyEvents propertyEvents;
    stablePlot.installEventFilter(&propertyEvents);
    stablePlot.grab();
    require(stablePlot.property("paintCount").toInt() > firstPaintCount,
            "each temperature plot repaint increments paintCount");
    require(!propertyEvents.names.contains(QStringLiteral("latestSampleX")) &&
                !propertyEvents.names.contains(QStringLiteral("plotAreaLeft")),
            "steady plot geometry and latest sample skip unchanged dynamic-property events");
    stablePlot.removeEventFilter(&propertyEvents);
    require(plot != nullptr, "TEC103 temperature page exposes the configuration trend plot");
    VaporView::TemperatureControllerData data;
    data.valid = true;
    data.channels[0].measured_temperature_c = 24.7;
    data.timestamp = std::chrono::steady_clock::now();
    panel.setDualTec103(true);
    auto *mode = panel.findChild<QComboBox *>("temperatureControllerModeCombo");
    require(!panel.remoteTec103Selected() && !panel.findChild<QWidget *>("tec103DeviceSwitch") &&
                !panel.findChild<QWidget *>("tec103PlotViewToggle") && !panel.findChild<QWidget *>("tec103RemoteTemperaturePlot") &&
                !panel.findChild<QWidget *>("temperatureChannelSelectorButton2") &&
                !panel.findChild<QWidget *>("temperatureChannelConfigSubStackChannel2") &&
                mode && mode->count() == 1 && mode->currentData().toInt() == 0,
            "legacy dual mode cannot create TC2 controls or linked modes");
    panel.setDualTec103(false);
    auto *grid = panel.findChild<QWidget *>("temperatureParameterGrid");
    require(grid && !panel.findChild<QStackedWidget *>() &&
                !panel.findChild<QWidget *>("temperatureCalibrationSideDrawerChannel1") &&
                !panel.findChild<QPushButton *>("temperatureCommonSettingsButton") &&
                !panel.findChild<QPushButton *>("temperatureChannelSelectorButton1"),
            "TC1 parameters use a single layout without tabs or a drawer");
    const auto cards = grid->findChildren<QFrame *>("temperatureControllerControlsCard");
    require(cards.size() == 5, "common, advanced, sensor, calibration and general sections exist");
    for (int width : {1440, 560, 1440}) {
        panel.resize(width, 760);
        QApplication::processEvents();
        for (auto *card : cards) {
            require(card->isVisible() && grid->rect().contains(card->geometry()) &&
                        !card->geometry().intersects(plot->parentWidget()->geometry()),
                    "parameter cards fit the scroll content and do not cover the trend");
            for (auto *other : cards)
                require(card == other || !card->geometry().intersects(other->geometry()), "sections do not overlap");
        }
        if (width == 1440)
            require(plot->height() > grid->height() * 0.4 && plot->height() < grid->height() * 0.6,
                    "wide trend occupies roughly half the parameter area");
        else
            require(panel.minimumSizeHint().height() > 760, "narrow panel grows vertically for page scrolling");
    }
    for (int i = 0; i < 8; ++i) {
        auto *edit = grid->findChild<QLineEdit *>(QStringLiteral("temperaturePolynomialA%1EditChannel1").arg(i));
        require(edit && edit->isVisible() && !edit->isReadOnly(), "A0-A7 are permanently expanded editors");
    }
    auto *reset = panel.findChild<QPushButton *>("temperatureFactoryResetButton");
    require(reset, "factory reset is present");
    const QVariant previousTheme = qApp->property(VaporView::kAppDarkThemeProperty);
    QEvent paletteChange(QEvent::PaletteChange);
    for (bool dark : {false, true}) {
        qApp->setProperty(VaporView::kAppDarkThemeProperty, dark);
        QApplication::sendEvent(reset, &paletteChange);
        require(hasPrimaryIcon(reset, dark), "reset icon uses the theme primary color");
    }
    qApp->setProperty(VaporView::kAppDarkThemeProperty, previousTheme);
    QApplication::sendEvent(reset, &paletteChange);
    panel.clearTemperatureHistory();
    data.channels[1].measured_temperature_c = std::numeric_limits<double>::quiet_NaN();
    panel.updateData(data, 10.0);
    data.timestamp += std::chrono::seconds(1);
    data.channels[1].measured_temperature_c = 26.9;
    panel.updateData(data, 11.0);
    QApplication::processEvents(QEventLoop::AllEvents, 100);
    require(plot->geometry() == plot->parentWidget()->contentsRect() && plot->property("sampleCount").toInt() == 2,
            "TC1 fills the configuration plot container");
    panel.clearTemperatureHistory();
    data.direct = true;
    data.endpoints[0].valid = data.endpoints[1].valid = true;
    data.channels[0].sample_time_us = 100;
    data.channels[1].sample_time_us = 200;
    panel.updateData(data, 12.0);
    data.timestamp += std::chrono::seconds(1);
    ++data.channels[0].sample_time_us;
    panel.updateData(data, 13.0);
    require(plot->property("sampleCount").toInt() == 2,
            "TC1 updates advance the trend");
    ++data.channels[1].sample_time_us;
    panel.updateData(data, 14.0);
    require(plot->property("sampleCount").toInt() == 2,
            "remote timestamps do not duplicate TC1 samples");

    std::cout << "TEC103 plot view checks passed" << std::endl;
}

} // namespace

static void testCommonEditorHeights(int scale)
{
    TemperatureControllerPanel panel;
    const auto px = [scale](int value) { return qRound(value * scale / 100.0); };
    panel.setStyleSheet(QStringLiteral("QWidget { font-size: %1px; } QComboBox, QAbstractSpinBox {"
                                       " min-height: %2px; max-height: %2px; padding: %3px 0; border: 1px solid gray; }")
                            .arg(px(14)).arg(px(26)).arg(px(4)));
    panel.resize(px(1000), px(520));
    panel.show();
    {
        const QString suffix = QStringLiteral("Channel1");
        auto *common = panel.findChild<QWidget *>("temperatureChannelCommonParamsPage" + suffix);
        auto *upper = panel.findChild<QWidget *>("temperatureOvertempUpperSpin" + suffix);
        auto *delay = panel.findChild<QWidget *>("temperatureStartupDelaySpin" + suffix);
        require(common && common->isVisible() && upper && upper->isVisible() && delay && delay->isVisible() &&
                    upper->height() == delay->height(), "common and advanced editors are shown together");
        for (const char *name : {"temperaturePidKpSpin", "temperaturePidKiSpin", "temperaturePidKdSpin",
                                 "temperatureOutputModeCombo", "temperatureTargetSpin", "temperatureMaxOutputSpin"}) {
            auto *editor = common->findChild<QWidget *>(QString::fromLatin1(name) + suffix);
            require(editor && !editor->property("temperatureCompactEditor").isValid() &&
                        std::abs(editor->height() - upper->height()) <= 1, "common editor matches advanced height");
            const int top = editor->mapTo(common, QPoint()).y();
            require(top >= 0 && top + editor->height() <= common->height(), "common editor fits vertically");
        }
    }
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    testTec103OutputLoss();
    if (app.arguments().contains("--tec103-output")) return 0;
    if (app.arguments().contains("--chart-axis")) {
        qreal previous = 0;
        for (int scale : {100, 130}) {
            TemperatureTrendPlotWidget plot;
            plot.setFont(PlotAxisChecks::scaledFont(plot, scale));
            plot.resize(600, 240);
            auto axisFont = plot.font();
            axisFont.setPointSize(std::max(8, axisFont.pointSize() - 2));
            qreal left = 0;
            for (double magnitude : {25., 1e20, 1e308, 25.}) {
                plot.setSamples({-magnitude, magnitude});
                PlotAxisChecks::verify(&plot, left, axisFont, 4);
            }
            PlotAxisChecks::checkScale(previous, left);
        }
        return 0;
    }
    testCommonEditorHeights(100);
    testCommonEditorHeights(130);
    testTec103OutputValidity();
    testTec103PlotViews();

    TemperatureControllerPanel panel;
    std::unique_ptr<VaporView::Ground::Widgets::TemperatureControllerOverviewPanel> overview(
        VaporView::Ground::Widgets::createTemperatureControllerOverviewPanel());
    VaporView::Ground::Widgets::DevicePanelBindings bindings;
    bindings.temperature = &panel;
    bindings.temperatureOverview = overview.get();
    VaporView::Ground::Widgets::DevicePanelCoordinator coordinator(bindings);
    panel.resize(1080, 540);
    panel.show();
    overview->resize(640, 148);
    overview->show();
    QApplication::processEvents();

    QWidget *plot = findConfigTemperaturePlot(panel);
    require(plot != nullptr, "TEC103 temperature page exposes the configuration trend plot");
    require(plot->property("xAxisTimeMode").toBool(),
            "TEC103 configuration trend plot uses timestamped samples");

    VaporView::TemperatureControllerData data;
    data.valid = true;
    data.internal_temperature_c = 25.0;
    data.channels[0].target_temperature_c = 25.0;
    data.channels[0].measured_temperature_c = 24.6;
    data.channels[1].target_temperature_c = 27.0;
    data.channels[1].measured_temperature_c = 26.8;
    data.channels[0].output_percent = 32.5;
    data.channels[1].output_percent = -42.25;
    data.channels[0].output_enabled = true;
    data.channels[1].output_enabled = false;
    data.timestamp = std::chrono::steady_clock::now();
    coordinator.updateTemperatureData(data);
    QApplication::processEvents();

    data.channels[0].measured_temperature_c = 24.7;
    data.channels[1].measured_temperature_c = 26.9;
    data.timestamp += std::chrono::seconds(1);
    coordinator.updateTemperatureData(data);
    QApplication::processEvents();
    plot->repaint();

    const double targetGuideLineY = plot->property("targetGuideLineY").toDouble();
    require(plot->property("sampleCount").toInt() >= 2 &&
                plot->property("xAxisTimeSampleCount").toInt() ==
                    plot->property("sampleCount").toInt() &&
                plot->property("targetGuideLineVisible").toBool() &&
                plot->property("targetGuideLineColor").toString() ==
                    VaporView::appThemeColor(VaporView::AppThemeColor::ToolbarGreen,
                                             VaporView::isDarkThemeEnabled()).name(QColor::HexRgb) &&
                std::abs(plot->property("targetGuideLineWidth").toDouble() - 1.0) < 0.001 &&
                std::isfinite(targetGuideLineY),
            "TEC103 configuration trend plot exposes timestamped samples and the bright green target guide");

    auto *overviewPlot = overview->findChild<QWidget *>(QStringLiteral("temperatureTrendPlot"));
    require(overviewPlot != nullptr, "TEC103 home overview exposes its temperature trend");
    const auto overviewPlots = overview->findChildren<QWidget *>(QStringLiteral("temperatureTrendPlot"));
    const auto outputs = overview->findChildren<QPushButton *>(QStringLiteral("temperatureOverviewOutputSwitch"));
    overview->setDualTec103(true);
    require(overviewPlots.size() == 1 && outputs.size() == 1 &&
                overviewPlot->width() > overview->width() / 2 &&
                !overview->findChild<QWidget *>(QStringLiteral("temperatureOverviewChannelButton")),
            "home exposes a single full-width TC1 trend and switch");
    require(overview->sizeHint().height() <= 130 && overview->minimumSizeHint().height() <= 130,
            "single-channel output and trend fit a compact overview");
    overview->resize(640, overview->sizeHint().height());
    QApplication::processEvents();
    require(overviewPlot->property("xAxisLabelsVisible").toBool(), "TC1 shows time-axis labels");
    for (bool english : {false, true})
    {
        overview->setEnglish(english);
        overviewPlot->grab();
        require(overviewPlot->property("cornerBadgeText").toString().isEmpty() &&
                    overviewPlot->height() >= 112 && !overview->findChild<QLabel *>("temperatureOverviewOutputChannelLabel"),
                "single TC1 needs no endpoint badge or switch prefix");
        auto *strip = overview->titleStatusWidget();
        const auto values = strip->findChildren<QLabel *>("temperatureOverviewValuePill");
        require(values.size() == 2 && strip->findChildren<QLabel *>().size() == 2 &&
                    !values[0]->wordWrap() && !values[1]->wordWrap() && values[0]->y() == values[1]->y(),
                "title contains just target and current on one line");
    }
    overview->setEnglish(false);
    overview->setDualTec103(false);
    require(outputs[0]->property("temperatureChannel").toInt() == 1 && outputs[0]->isChecked() &&
                overview->findChildren<QPushButton *>("temperatureOverviewOutputSwitch").size() == 1 &&
                overview->findChildren<QWidget *>("temperatureTrendPlot").size() == 1,
            "legacy calls preserve the confirmed TC1 output and single plot");
    auto *percent = overview->findChild<QLabel *>(QStringLiteral("temperatureOverviewOutputPercentPill"));
    require(percent && percent->text().contains(QStringLiteral("32.50%")) &&
                !percent->text().contains(QStringLiteral("原：")) &&
                !percent->text().contains(QStringLiteral("-42.25%")) && !percent->property("channel2OutputPercentText").isValid(),
            "only TC1 output percent is displayed");
    QList<QPair<quint8, bool>> outputRequests;
    auto *summary = overview->findChild<QWidget *>("temperatureOverviewSummary");
    auto *errorStatus = overview->findChild<QLabel *>("temperatureOverviewErrorStatusLabel");
    require(summary && errorStatus && errorStatus->parentWidget() == summary && errorStatus->isVisible() &&
                errorStatus->y() >= outputs[0]->mapTo(summary, QPoint(0, outputs[0]->height())).y() &&
                errorStatus->text() == QStringLiteral("正常"), "controller status sits below the output switch");
    data.error_code = 0x12;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("0X0012")), "Home TEC103 status exposes controller faults");
    data.valid = false;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("0X0012")), "A controller fault remains visible when its measurement is invalid");
    data.error_code = 0;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("—")), "Missing TEC103 data does not report normal status");
    data.valid = true;
    coordinator.updateTemperatureData(data);
    overview->setOutputEnabledCallback([&](quint8 channel, bool enabled) { outputRequests.append({channel, enabled}); });
    outputs[0]->click();
    require(outputRequests == QList<QPair<quint8, bool>>{{1, false}} && outputs[0]->isChecked(),
            "home routes requests to TC1 and waits for readback");
    data.channels[0].output_enabled = false;
    data.channels[1].output_enabled = true;
    coordinator.updateTemperatureData(data);
    require(!outputs[0]->isChecked(), "TC1 ignores the second channel output state");
    const double latestSampleTime = plot->property("latestSampleTimeSeconds").toDouble();
    for (int refresh = 0; refresh < 500; ++refresh)
        coordinator.updateTemperatureData(data);
    plot->grab();
    require(plot->property("sampleCount").toInt() == 2 &&
                overviewPlots[0]->property("sampleCount").toInt() == 2 &&
                plot->property("latestSampleTimeSeconds").toDouble() == latestSampleTime,
            "Cached TEC103 refreshes cannot consume history or advance the sample time");

    data.timestamp += std::chrono::seconds(1);
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 3 &&
                overviewPlot->property("sampleCount").toInt() == 3,
            "A new timestamp records a sample even when the temperature is unchanged");
    data.valid = false;
    coordinator.updateTemperatureData(data);
    require(!outputs[0]->isEnabled(), "Unavailable data disables the TC1 switch");
    data.valid = true;
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 3 &&
                overviewPlot->property("sampleCount").toInt() == 3,
            "Invalid data and redisplaying the last sample preserve TEC103 history");

    data.timestamp = {};
    coordinator.updateTemperatureData(data);
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 5 &&
                overviewPlot->property("sampleCount").toInt() == 5,
            "Untimestamped TEC103 samples retain the local-clock fallback");

    // Use a recorded 1 Hz stream to verify that older samples remain visible.
    overview->clearTemperatureHistory();
    data.timestamp = std::chrono::steady_clock::now();
    constexpr double recordedStart = 1672531200.0;
    constexpr int recordedIntervals = 20;
    for (int i = 0; i <= recordedIntervals; ++i)
    {
        data.timestamp += std::chrono::seconds(1);
        data.channels[0].measured_temperature_c = 24.0 + i / 10.0;
        data.channels[1].measured_temperature_c = 26.0 + i / 10.0;
        overview->updateData(data, recordedStart + i);
    }
    overview->resize(470, 148);
    QApplication::processEvents();
    TemperatureTrendPlotWidget fullClockPlot;
    fullClockPlot.setCompactMode(true);
    fullClockPlot.setTimeAxisEnabled(true);
    for (auto *homePlot : overviewPlots)
    {
        homePlot->grab();
        fullClockPlot.setFont(homePlot->font());
        fullClockPlot.resize(homePlot->size());
        fullClockPlot.grab();
        const auto ticks = homePlot->property("xAxisTimeTickLabels").toStringList();
        const double timeMin = homePlot->property("xAxisTimeMinSeconds").toDouble();
        const double timeMax = homePlot->property("xAxisTimeMaxSeconds").toDouble();
        require(ticks.size() > fullClockPlot.property("xAxisTickCount").toInt() &&
                    ticks.first().count(QLatin1Char(':')) == 2 &&
                    ticks.last().count(QLatin1Char(':')) == 1,
                "At the same compact width, the overview fits more ticks by abbreviating times after the first");
        require(timeMax == recordedStart + recordedIntervals && timeMin >= recordedStart &&
                    timeMax - timeMin == ticks.size() - 1 &&
                    std::abs(homePlot->property("latestSampleX").toDouble() -
                             homePlot->property("xAxisTimeLastTickX").toDouble()) < 0.001,
                "The overview plot shows one-second ticks ending on the latest recorded temperature sample");
    }
    const int compactTickCount = overviewPlot->property("xAxisTickCount").toInt();
    overview->resize(760, 148);
    QApplication::processEvents();
    overviewPlot->grab();
    require(overviewPlot->property("xAxisTickCount").toInt() > compactTickCount,
            "Widening the overview displays a longer span of actual temperature history");

    std::cout << "temperature controller panel tests passed\n";
    return 0;
}
