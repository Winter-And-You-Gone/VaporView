#include <QEvent>
#include <QTimer>
#include <QEventLoop>
#include "test_settings_sandbox.h"
#include "test_ui_helpers.h"
#include "plot_axis_checks.h"
#include "ground/widgets/TelemetryPanels.h"
#include "ground/widgets/TemperatureControllerWidgets.h"
#include "ground/widgets/TemperatureTrendPlotWidget.h"
#include "ground/widgets/DevicePanelCoordinator.h"
#include "shared/theme/AppTheme.h"

#include <QApplication>
#include <QColor>
#include <QDateTime>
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
    data.channels[0].measured_temperature_c = 24.7;
    data.channels[1].output_enabled = true;
    data.timestamp = std::chrono::steady_clock::now();
    panel.updateData(data, 10.0);
    auto *remoteSwitch = panel.findChild<QPushButton*>("temperatureOutputEnableSwitchChannel2");
    require(remoteSwitch && !remoteSwitch->isEnabled() && remoteSwitch->accessibleName().contains(QStringLiteral("未知")),
            "lost TEC103 telemetry shows unknown output even with a valid peer");
    data.timestamp += std::chrono::seconds(1);
    data.channels[1].measured_temperature_c = 26.9;
    panel.updateData(data, 11.0);
    require(remoteSwitch->isEnabled() && !remoteSwitch->accessibleName().contains(QStringLiteral("未知")),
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
    require(first && second && r1 && r2 && r1->isReadOnly() && r2->isReadOnly() &&
            !first->isEnabled() && !second->isEnabled(), "outputs wait for valid TEC103 samples");

    VaporView::TemperatureControllerData data;
    data.direct = data.valid = true;
    data.endpoints[0].valid = data.endpoints[1].valid = true;
    data.channels[0].output_enabled = data.channels[1].output_enabled = true;
    data.channels[0].sensor_resistance_ohm = 101.25;
    data.channels[1].sensor_resistance_ohm = 202.5;
    panel.updateData(data);
    require(first->isEnabled() && first->isChecked() && r1->text() == "101.250000" &&
            second->isEnabled() && second->isChecked() && r2->text() == "202.500000",
            "both valid TEC103s show their confirmed output and resistance");

    // Leave stale values in the payload to prove that endpoint validity takes precedence.
    data.endpoints[0].valid = false;
    panel.updateData(data);
    require(!first->isEnabled() && !first->isChecked() && r1->text() == "---" &&
            second->isEnabled() && second->isChecked() && r2->text() == "202.500000",
            "losing one TEC103 clears only its own controls");
    data.valid = data.endpoints[1].valid = false;
    panel.updateData(data);
    require(!second->isEnabled() && !second->isChecked() && r2->text() == "---",
            "losing the last TEC103 clears the output and resistance");
    data.valid = data.endpoints[1].valid = true;
    data.channels[1].sensor_resistance_ohm = 303.75;
    panel.updateData(data);
    require(second->isEnabled() && second->isChecked() && r2->text() == "303.750000" &&
            !first->isEnabled() && !first->isChecked() && r1->text() == "---",
            "recovery restores only the returning TEC103 with its new resistance");
}

void testEmptyEnvironmentClock()
{
    PtbPanel panel;
    auto *trend = panel.findChild<QWidget *>("environmentPressureTrendPlot");
    require(trend && !trend->grab().isNull(), "empty environment trend renders");
    const qint64 second = trend->property("xAxisTimeMaxMsecs").toLongLong() / 1000;
    require(second > 0 && VaporViewTest::processEventsUntil(1500, [second] {
        return QDateTime::currentSecsSinceEpoch() > second;
    }), "wall clock advances to the next second");
    trend->grab();
    require(trend->property("xAxisTimeMaxMsecs").toLongLong() / 1000 > second,
            "empty environment trend follows the clock on re-exposure");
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
    // A cache hit must not republish geometry, even when the diagnostic value was changed.
    stablePlot.setProperty("plotAreaLeft", -1);
    stablePlot.grab();
    require(stablePlot.property("plotAreaLeft").toInt() == -1, "steady grab reuses the plot frame");
    for (const char *input : {"forceWhiteBackground", "compactTimeTicks", "temperatureOverviewPlot"}) {
        stablePlot.setProperty("plotAreaLeft", -1);
        stablePlot.setProperty(input, true);
        stablePlot.grab();
        require(stablePlot.property("plotAreaLeft").toDouble() > 0, "rendering input invalidates the frame");
    }
    stablePlot.setTimeAxisEnabled(true);
    stablePlot.show();
    QApplication::processEvents();
    auto *clock = stablePlot.findChild<QTimer *>(QString(), Qt::FindDirectChildrenOnly);
    require(clock && clock->timerType() == Qt::CoarseTimer && clock->interval() >= 150,
            "trend clock avoids a 33 ms repaint loop");
    const int beforeTick = stablePlot.property("paintCount").toInt();
    const double beforeTime = stablePlot.property("xAxisTimeMaxSeconds").toDouble();
    require(beforeTime > 0 && VaporViewTest::processEventsUntil(250, [&] {
        return stablePlot.property("paintCount").toInt() > beforeTick &&
               stablePlot.property("xAxisTimeMaxSeconds").toDouble() > beforeTime;
    }), "visible clock advances the cached time axis within 250 ms");
    stablePlot.hide();
    require(plot != nullptr, "RD105 temperature page exposes the configuration trend plot");
    VaporView::TemperatureControllerData data;
    data.valid = true;
    data.channels[0].measured_temperature_c = 24.7;
    data.timestamp = std::chrono::steady_clock::now();
    auto *viewToggle = panel.findChild<QToolButton*>("tec103PlotViewToggle");
    auto *device = panel.findChild<QAbstractButton*>("tec103DeviceSwitch");
    auto *remotePlot = panel.findChild<QWidget*>("tec103RemoteTemperaturePlot");
    require(viewToggle && device && remotePlot && viewToggle->isHidden() && remotePlot->isHidden(),
            "RD105 hides the TEC103-specific controls");
    panel.setDualTec103(true);
    auto *reset = panel.findChild<QPushButton *>("temperatureFactoryResetButton");
    require(reset, "factory reset is present");
    const QVariant previousTheme = qApp->property(VaporView::kAppDarkThemeProperty);
    QEvent paletteChange(QEvent::PaletteChange);
    for (bool dark : {false, true}) {
        qApp->setProperty(VaporView::kAppDarkThemeProperty, dark);
        QApplication::sendEvent(viewToggle, &paletteChange);
        QApplication::sendEvent(reset, &paletteChange);
        require(hasPrimaryIcon(viewToggle, dark) && hasPrimaryIcon(reset, dark), "plot and reset icons use the theme primary color");
    }
    qApp->setProperty(VaporView::kAppDarkThemeProperty, previousTheme);
    QApplication::sendEvent(viewToggle, &paletteChange);
    QApplication::sendEvent(reset, &paletteChange);
    panel.clearTemperatureHistory();
    data.channels[1].measured_temperature_c = std::numeric_limits<double>::quiet_NaN();
    panel.updateData(data, 10.0);
    data.timestamp += std::chrono::seconds(1);
    data.channels[1].measured_temperature_c = 26.9;
    panel.updateData(data, 11.0);
    // Finish the deferred top-row reflow after switching from RD105 to dual TEC103.
    QApplication::processEvents(QEventLoop::AllEvents, 100);
    require(viewToggle->isVisible() && !viewToggle->icon().isNull() && remotePlot->isHidden() &&
                plot->property("sampleCount").toInt() == 2,
            "TEC103 defaults to the in situ device plot");
    device->click();
    QApplication::processEvents();
    QApplication::processEvents();
    const QRect singleBounds = plot->geometry();
    require(plot->property("sampleCount").toInt() == 1,
            "TEC103 single view follows the selected device");
    viewToggle->click();
    QApplication::processEvents();
    require(remotePlot->isVisible() && plot->geometry().right() < remotePlot->geometry().left() &&
                std::abs(plot->width() - remotePlot->width()) <= 1 &&
                plot->geometry().top() == remotePlot->geometry().top() &&
                plot->height() == remotePlot->height() &&
                plot->geometry().top() > singleBounds.top() && plot->geometry().bottom() == singleBounds.bottom() &&
                plot->property("sampleCount").toInt() == 2 && remotePlot->property("sampleCount").toInt() == 1,
            "TEC103 shows independent in situ (left) and remote (right) histories");
    viewToggle->click();
    QApplication::processEvents();
    require(remotePlot->isHidden() && plot->geometry() == singleBounds &&
                plot->property("sampleCount").toInt() == 1,
            "Returning to single view restores the selected TEC103 and full width");
    panel.clearTemperatureHistory();
    data.direct = true;
    data.endpoints[0].valid = data.endpoints[1].valid = true;
    data.channels[0].sample_time_us = 100;
    data.channels[1].sample_time_us = 200;
    panel.updateData(data, 12.0);
    data.timestamp += std::chrono::seconds(1);
    ++data.channels[0].sample_time_us;
    panel.updateData(data, 13.0);
    require(plot->property("sampleCount").toInt() == 1,
            "in situ updates do not duplicate the selected remote trend");
    ++data.channels[1].sample_time_us;
    panel.updateData(data, 14.0);
    require(plot->property("sampleCount").toInt() == 2,
            "remote time advances independently of the aggregate timestamp");
    panel.setDualTec103(false);
    require(viewToggle->isHidden() && remotePlot->isHidden(), "RD105 restores its single-plot layout");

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
    for (int channel : {1, 2}) {
        const QString suffix = QStringLiteral("Channel%1").arg(channel);
        auto *stack = panel.findChild<QStackedWidget *>("temperatureChannelConfigSubStack" + suffix);
        require(stack, "channel settings stack exists");
        for (QWidget *child = stack; child->parentWidget(); child = child->parentWidget()) {
            if (auto *parent = qobject_cast<QStackedWidget *>(child->parentWidget()))
                parent->setCurrentWidget(child);
        }
        stack->setCurrentIndex(1);
        QApplication::processEvents();
        auto *upper = stack->currentWidget()->findChild<QWidget *>("temperatureOvertempUpperSpin" + suffix);
        auto *delay = stack->currentWidget()->findChild<QWidget *>("temperatureStartupDelaySpin" + suffix);
        require(upper && delay && upper->height() == delay->height(), "advanced editor heights agree");
        stack->setCurrentIndex(0);
        QApplication::processEvents();
        auto *common = stack->currentWidget();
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
    testEmptyEnvironmentClock();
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
    require(plot != nullptr, "RD105 temperature page exposes the configuration trend plot");
    require(plot->property("xAxisTimeMode").toBool(),
            "RD105 configuration trend plot uses timestamped samples");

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
            "RD105 configuration trend plot exposes timestamped samples and the bright green target guide");

    auto *overviewPlot = overview->findChild<QWidget *>(QStringLiteral("temperatureTrendPlot"));
    require(overviewPlot != nullptr, "RD105 home overview exposes its temperature trend");
    const auto overviewPlots = overview->findChildren<QWidget *>(QStringLiteral("temperatureTrendPlot"));
    const auto outputs = overview->findChildren<QPushButton *>(QStringLiteral("temperatureOverviewOutputSwitch"));
    require(overviewPlots.size() == 2 && outputs.size() == 2,
            "RD105 home overview exposes two simultaneous plots and independent output switches");
    require(!overview->findChild<QWidget *>(QStringLiteral("temperatureOverviewChannelButton")) &&
                overviewPlots[0]->geometry().right() < overviewPlots[1]->geometry().left() &&
                overviewPlots[0]->geometry().top() == overviewPlots[1]->geometry().top() &&
                std::abs(overviewPlots[0]->width() - overviewPlots[1]->width()) <= 1,
            "RD105 home overview places channel 1 left of channel 2 at equal width without a selector");
    require(overview->sizeHint().height() == 164 && overview->height() == 164,
            "Both RD105 channels fit the enlarged output controls and side-by-side plots");
    for (auto *homePlot : overviewPlots)homePlot->grab();
    require(overviewPlots[0]->property("xAxisLabelsVisible").toBool() &&
                overviewPlots[1]->property("xAxisLabelsVisible").toBool(),
            "Both side-by-side RD105 plots display their time-axis labels");
    require(overviewPlots[0]->property("plotAreaLeft") == overviewPlots[1]->property("plotAreaLeft") &&
                std::abs(overviewPlots[0]->property("plotAreaRight").toDouble() -
                    overviewPlots[1]->property("plotAreaRight").toDouble()) <= 1.0 &&
                std::abs((overviewPlots[0]->property("plotAreaBottom").toDouble() - overviewPlots[0]->property("plotAreaTop").toDouble()) -
                    (overviewPlots[1]->property("plotAreaBottom").toDouble() - overviewPlots[1]->property("plotAreaTop").toDouble())) <= 2.0,
            "The two compact RD105 plotting areas align and retain balanced drawing heights");
    require(overviewPlots[0]->property("xAxisTimeSpanSeconds") == overviewPlots[1]->property("xAxisTimeSpanSeconds") &&
                overviewPlots[0]->height() == 144 && overviewPlots[1]->height() == 144,
            "The two plots retain the shared time range and original drawing height");
    overview->setDualTec103(true);
    const QStringList chineseEndpoints{QStringLiteral("原位"), QStringLiteral("遥测")};
    const QStringList englishEndpoints{QStringLiteral("In situ"), QStringLiteral("Remote")};
    for (auto *label : overview->findChildren<QLabel *>())
        require(!chineseEndpoints.contains(label->text()), "endpoint titles occupy no separate label row");
    for (bool english : {false, true})
    {
        overview->setEnglish(english);
        const auto& endpoints = english ? englishEndpoints : chineseEndpoints;
        for (int index = 0; index < 2; ++index)
        {
            auto *homePlot = overviewPlots[index];
            homePlot->grab();
            const QRectF area(QPointF(homePlot->property("plotAreaLeft").toDouble(),
                                      homePlot->property("plotAreaTop").toDouble()),
                              QPointF(homePlot->property("plotAreaRight").toDouble(),
                                      homePlot->property("plotAreaBottom").toDouble()));
            const QRectF badge = homePlot->property("cornerBadgeRect").toRectF();
            require(homePlot->property("cornerBadgeText").toString() == endpoints[index] &&
                        homePlot->height() == 144 && !badge.isEmpty() && area.contains(badge) &&
                        badge.left() >= area.center().x() && badge.bottom() <= area.center().y(),
                    "localized endpoint badge fits inside the full-height plot's upper-right quadrant");
        }
    }
    overview->setEnglish(false);
    overview->setDualTec103(false);
    for (auto *homePlot : overviewPlots)
    {
        homePlot->grab();
        require(homePlot->property("cornerBadgeText").toString().isEmpty() &&
                    homePlot->property("cornerBadgeRect").toRectF().isEmpty() && homePlot->height() == 144,
                "single-controller plots clear both endpoint badges and retain full height");
    }
    require(outputs[0]->property("temperatureChannel").toInt() == 1 && outputs[0]->isChecked() &&
                outputs[1]->property("temperatureChannel").toInt() == 2 && !outputs[1]->isChecked(),
            "Both home output switches show their own channel's confirmed state");
    auto *percent = overview->findChild<QLabel *>(QStringLiteral("temperatureOverviewOutputPercentPill"));
    require(percent && percent->text().contains(QStringLiteral("1: 32.50%")) &&
                percent->text().contains(QStringLiteral("2: -42.25%")),
            "Both output percentages are visible with their channel numbers");
    QList<QPair<quint8, bool>> outputRequests;
    auto *errorStatus = overview->titleStatusWidget()->findChild<QLabel *>(QStringLiteral("temperatureOverviewErrorStatusLabel"));
    require(errorStatus && errorStatus->text() == QStringLiteral("正常"), "Home RD105 header shows confirmed normal status");
    data.error_code = 0x12;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("0X0012")), "Home RD105 header exposes controller faults");
    data.valid = false;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("0X0012")), "A controller fault remains visible when its measurement is invalid");
    data.error_code = 0;
    coordinator.updateTemperatureData(data);
    require(errorStatus->text().contains(QStringLiteral("—")), "Missing RD105 data does not report normal status");
    data.valid = true;
    coordinator.updateTemperatureData(data);
    overview->setOutputEnabledCallback([&](quint8 channel, bool enabled) { outputRequests.append({channel, enabled}); });
    outputs[0]->click();
    outputs[1]->click();
    require(outputRequests == QList<QPair<quint8, bool>>{{1, false}, {2, true}} &&
                outputs[0]->isChecked() && !outputs[1]->isChecked(),
            "Home switches route each request independently and wait for confirmed readback");
    data.channels[0].output_enabled = false;
    data.channels[1].output_enabled = true;
    coordinator.updateTemperatureData(data);
    require(!outputs[0]->isChecked() && outputs[1]->isChecked(),
            "Readback updates each channel's switch independently");
    const double latestSampleTime = plot->property("latestSampleTimeSeconds").toDouble();
    for (int refresh = 0; refresh < 500; ++refresh)
        coordinator.updateTemperatureData(data);
    plot->grab();
    require(plot->property("sampleCount").toInt() == 2 &&
                overviewPlots[0]->property("sampleCount").toInt() == 2 &&
                overviewPlots[1]->property("sampleCount").toInt() == 2 &&
                plot->property("latestSampleTimeSeconds").toDouble() == latestSampleTime,
            "Cached RD105 refreshes cannot consume history or advance the sample time");

    data.timestamp += std::chrono::seconds(1);
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 3 &&
                overviewPlot->property("sampleCount").toInt() == 3,
            "A new timestamp records a sample even when the temperature is unchanged");
    data.valid = false;
    coordinator.updateTemperatureData(data);
    require(!outputs[0]->isEnabled() && !outputs[1]->isEnabled(),
            "Unavailable controller data disables both output switches");
    data.valid = true;
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 3 &&
                overviewPlot->property("sampleCount").toInt() == 3,
            "Invalid data and redisplaying the last sample preserve RD105 history");

    data.timestamp = {};
    coordinator.updateTemperatureData(data);
    coordinator.updateTemperatureData(data);
    require(plot->property("sampleCount").toInt() == 5 &&
                overviewPlot->property("sampleCount").toInt() == 5,
            "Untimestamped RD105 samples retain the local-clock fallback");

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
                "Both overview plots show one-second ticks ending on the latest recorded temperature sample");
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
