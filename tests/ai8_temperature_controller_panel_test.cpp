#include <QEvent>
#include "test_settings_sandbox.h"
#include "ground/widgets/Ai8TemperatureControllerPanel.h"
#include "ground/widgets/TemperatureTrendPlotWidget.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/SingleLevelPopupMenu.h"

#include <QApplication>
#include <QComboBox>
#include <QColor>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QDateTime>
#include <QFrame>
#include <QGridLayout>
#include <QImage>
#include <QLabel>
#include <QMetaObject>
#include <QLineEdit>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QSpinBox>
#include <QStackedWidget>
#include <QThread>
#include <QTimer>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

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

void waitForAutoApply(int milliseconds = 1200)
{
    QEventLoop loop;
    QTimer::singleShot(milliseconds, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

} // namespace

int main(int argc, char **argv)
{
    require(VaporViewTest::SettingsSandbox::initialized, "isolated native/INI application settings");
    QApplication app(argc, argv);

    {
        using namespace VaporView::Ai8TemperatureControllerProtocol;
        using Panel = VaporView::Ground::Widgets::Ai8TemperatureControllerPanel;
        Panel panel;
        QVector<PageData> writes;
        QObject::connect(&panel, &Panel::writePageRequested, [&](const PageData& data) { writes.append(data); });
        auto *entry = panel.findChild<QPushButton *>("ai8CalibrationAssistantButton");
        require(entry && !entry->isEnabled() && entry->text() == QStringLiteral("单点校准"), "offline calibration entry");
        panel.resize(1180, 700);
        panel.show();
        const QFont baseFont = panel.font();
        for (int percent : {100, 130}) {
            QFont scaled = baseFont;
            if (baseFont.pixelSize() > 0)
                scaled.setPixelSize(qRound(baseFont.pixelSize() * percent / 100.0));
            else
                scaled.setPointSizeF(baseFont.pointSizeF() * percent / 100.0);
            panel.setFont(scaled);
            QApplication::processEvents();
            const auto *row = panel.findChild<QWidget *>("ai8ProtocolStatusRow");
            const auto *nav = panel.findChild<QWidget *>("ai8NavigationBar");
            const int left = row->mapTo(&panel, QPoint()).x();
            require(left > nav->mapTo(&panel, QPoint(nav->width() - 1, 0)).x() &&
                    left + row->width() <= panel.width(), "calibration row fits at 100 and 130 percent");
        }
        panel.setFont(baseFont);
        panel.setEnglish(true);
        panel.setBackendConnected(true);
        panel.setPageCommandsEnabled(false);
        require(!entry->isEnabled() && entry->text() == "1-Point Cal", "busy calibration entry in English");
        panel.setPageCommandsEnabled(true);
        require(entry->isEnabled(), "connected calibration entry");
        panel.findChild<QSpinBox *>("ai8ChannelSpin")->setValue(2);
        entry->click();
        auto *dialog = panel.findChild<QDialog *>("ai8CalibrationAssistantDialog");
        require(dialog && dialog->isModal(), "calibration dialog opens");
        auto *apply = dialog->findChild<QPushButton *>("ai8CalibrationApplyButton");
        auto *reference = dialog->findChild<QDoubleSpinBox *>("ai8CalibrationReferenceSpin");
        auto *preview = dialog->findChild<QLabel *>("ai8CalibrationPreviewLabel");
        require(!apply->isEnabled() && reference->value() == 25 && preview->text().contains("Read Page"),
                "unknown Sc prompts for readback");
        panel.applyMeasurementOffsetReadback(2, 1.2);
        require(!apply->isEnabled() && preview->text().contains("PV unavailable"), "invalid PV blocks compensation");
        require(panel.currentPageData().page == Page::Channel &&
                panel.findChild<QLineEdit *>("ai8ChannelMeasurementOffsetEdit")->text() == QStringLiteral("1.2 °C") &&
                panel.findChild<QDoubleSpinBox *>("ai8MeasurementOffsetSpin")->value() == 1.2,
                "confirmed offset updates both fields on channel page");
        waitForAutoApply();
        require(writes.isEmpty(), "readback never queues auto-apply");
        LiveData live;
        live.valid = true;
        live.measuredC[1] = 20.04;
        panel.applyLiveData(live);
        reference->setValue(-999);
        require(!apply->isEnabled() && preview->text().contains("out of range"), "offset range enforced");
        reference->setValue(22.3);
        require(apply->isEnabled() && preview->text().contains("3.5"), "preview rounds accumulated offset");
        apply->click();
        require(writes.size() == 1 && writes.back().page == Page::InputGroup &&
                writes.back().selection.channel == 2 && writes.back().input.measurementOffset == 3.5 &&
                writes.back().writeFields == writeFieldBit(WriteField::MeasurementOffset), "single-field offset write");
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        entry->click();
        auto *reset = panel.findChild<QPushButton *>("ai8CalibrationResetButton");
        require(reset && reset->isEnabled(), "confirmed nonzero offset enables reset");
        reset->click();
        require(writes.size() == 2 && writes.back().input.measurementOffset == 0 &&
                writes.back().writeFields == writeFieldBit(WriteField::MeasurementOffset), "reset writes zero");
    }

    {
        using namespace VaporView::Ai8TemperatureControllerProtocol;
        VaporView::Ground::Widgets::Ai8TemperatureControllerPanel panel;
        QVector<PageData> writes;
        QObject::connect(&panel, &VaporView::Ground::Widgets::Ai8TemperatureControllerPanel::writePageRequested,
                         [&](const PageData& changes) {
            writes.append(changes);
            panel.setPageCommandsEnabled(false, {}, true);
        });
        panel.setBackendConnected(true);
        auto *p = panel.findChild<QDoubleSpinBox *>("ai8ProportionalBandSpin");
        auto *i = panel.findChild<QDoubleSpinBox *>("ai8IntegralTimeSpin");
        auto *channel = panel.findChild<QSpinBox *>("ai8ChannelSpin");
        PageData readback;
        readback.channel.proportionalBand = 21;
        panel.applyPageData(readback);
        QMetaObject::invokeMethod(p, "editingFinished");
        waitForAutoApply();
        require(writes.isEmpty(), "Readback and unchanged editor completion do not write");
        p->setValue(25.0);
        QMetaObject::invokeMethod(p, "editingFinished");
        i->setValue(10.0);
        QMetaObject::invokeMethod(i, "editingFinished");
        p->setValue(30.0);
        QMetaObject::invokeMethod(p, "editingFinished");
        panel.applyPageData(readback);
        require(p->value() == 30.0 && writes.isEmpty(), "Readback preserves a pending edit during debounce");
        waitForAutoApply(600);
        require(writes.isEmpty(), "Auto apply keeps edits queued within the one-second debounce");
        waitForAutoApply(600);
        require(writes.size() == 1 && writes[0].channel.proportionalBand == 30 &&
                writes[0].channel.integralTimeS == 10 && writes[0].selection.channel == 1 &&
                writes[0].writeFields == (writeFieldBit(WriteField::ProportionalBand) | writeFieldBit(WriteField::IntegralTime)),
                "One request contains only the last committed value of each changed field");
        channel->setValue(2);
        p->setValue(35.0);
        QMetaObject::invokeMethod(p, "editingFinished");
        channel->setValue(3);
        waitForAutoApply();
        require(writes.size() == 1, "A second batch must wait for the first readback");
        panel.setPageCommandsEnabled(true);
        waitForAutoApply(200);
        require(writes.size() == 1, "The post-operation gap limits back-to-back bursts");
        waitForAutoApply();
        require(writes.size() == 2 && writes[1].selection.channel == 2 && writes[1].channel.proportionalBand == 35,
                "A queued batch keeps its original target after channel navigation");
        panel.setPageCommandsEnabled(true);
        p->setValue(40.0);
        QMetaObject::invokeMethod(p, "editingFinished");
        panel.setBackendConnected(false);
        panel.setBackendConnected(true);
        waitForAutoApply();
        require(writes.size() == 2, "A reconnect never sends an old queued edit");
    }
    if (app.arguments().contains(QStringLiteral("--auto-apply-only"))) return 0;


    for (bool relay : {false, true}) {
        using VaporView::Ground::Widgets::Ai8TemperatureControllerPanel;
        Ai8TemperatureControllerPanel panel;
        auto *channel = panel.findChild<QSpinBox *>("ai8ChannelSpin");
        auto *pages = panel.findChild<QStackedWidget *>("ai8ParameterStack");
        require(channel && pages && channel->wrapping(), "channel selector wraps");
        channel->stepDown();
        require(channel->value() == 6, "channel 1 steps down to 6");
        const auto selected = panel.currentPageData();
        for (int hidden : {7, 8}) {
            auto stale = selected;
            stale.selection.channel = hidden;
            stale.channel.setpointC = 123.4;
            panel.applyPageData(stale);
            require(channel->value() == 6 && panel.currentPageData().channel.setpointC == selected.channel.setpointC,
                    "an old channel readback cannot overwrite channel six");
        }
        channel->stepUp();
        require(channel->value() == 1, "channel 6 steps up to 1");
        panel.setFpgaSetpointMode(relay);
        panel.setBackendConnected(true);
        QVector<int> reads;
        QObject::connect(&panel, &Ai8TemperatureControllerPanel::readPageRequested, [&] {
            reads.append(channel->value());
        });
        channel->stepUp();
        waitForAutoApply(75);
        channel->stepUp();
        waitForAutoApply(75);
        channel->stepUp();
        waitForAutoApply(500);
        require(reads.isEmpty(), "rapid channel changes defer even a queued connection read");
        waitForAutoApply(650);
        require(reads == QVector<int>{4}, "one read targets the final channel");
        channel->stepUp();
        pages->setCurrentIndex(1);
        pages->setCurrentIndex(0);
        QApplication::processEvents();
        reads.clear();
        waitForAutoApply(1100);
        require(reads.isEmpty(), "leaving and returning cancels the pending channel read");
        channel->stepUp();
        panel.setBackendConnected(false);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        reads.clear();
        waitForAutoApply(1100);
        require(reads.isEmpty(), "reconnect cancels the previous channel timer");
    }

    {
        using VaporView::Ground::Widgets::Ai8TemperatureControllerPanel;
        using VaporView::Ai8TemperatureControllerProtocol::PageData;
        Ai8TemperatureControllerPanel panel;
        QVector<PageData> reads;
        QObject::connect(&panel, &Ai8TemperatureControllerPanel::readPageRequested, [&] {
            reads.append(panel.currentPageData());
            panel.setPageCommandsEnabled(false);
        });
        panel.setFpgaSetpointMode(true);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads.size() == 1, "initial FPGA read starts");
        auto *channel = panel.findChild<QSpinBox *>("ai8ChannelSpin");
        auto *input = panel.findChild<QSpinBox *>("ai8InputGroupSpin");
        auto *output = panel.findChild<QSpinBox *>("ai8OutputGroupSpin");
        auto *pages = panel.findChild<QStackedWidget *>("ai8ParameterStack");
        channel->setValue(2);
        channel->setValue(3);
        QApplication::processEvents();
        require(reads.size() == 1, "selection changes wait for the active transaction");
        waitForAutoApply(1100);
        require(reads.size() == 1, "debounced FPGA read waits while busy");
        panel.applyPageData(reads.front());
        require(channel->value() == 3, "late channel response cannot restore the old selection");
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 2 && reads.back().selection.channel == 3,
                "queued read uses only the latest selected channel");
        pages->setCurrentIndex(1);
        input->setValue(2);
        panel.applyPageData(reads.back());
        require(pages->currentIndex() == 1 && input->value() == 2,
                "late page response cannot overwrite the new page selection");
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 3 && int(reads.back().page) == 1 && reads.back().selection.inputGroup == 2,
                "input page and group changes trigger one current read");
        panel.applyPageData(reads.back());
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 3, "applying readback does not start a read loop");
        input->setValue(3);
        QApplication::processEvents();
        require(reads.size() == 4 && reads.back().selection.inputGroup == 3,
                "changing input group on the same page reads its parameters");
        pages->setCurrentIndex(2);
        output->setValue(2);
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 5 && int(reads.back().page) == 2 && reads.back().selection.outputGroup == 2,
                "output page reads the selected output group");
        output->setValue(3);
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 6 && reads.back().selection.outputGroup == 3,
                "changing output group triggers a fresh read");
        pages->setCurrentIndex(3);
        panel.setPageCommandsEnabled(true);
        QApplication::processEvents();
        require(reads.size() == 7 && int(reads.back().page) == 3, "global page is read on entry");
    }

    {
        using VaporView::Ground::Widgets::Ai8TemperatureControllerPanel;
        Ai8TemperatureControllerPanel panel;
        int reads = 0;
        QObject::connect(&panel, &Ai8TemperatureControllerPanel::readPageRequested, [&] { ++reads; });
        panel.setPageCommandsEnabled(false);
        panel.setFpgaSetpointMode(true);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads == 0, "FPGA auto read waits for parameter capability");
        panel.setPageCommandsEnabled(true);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads == 1, "FPGA connection reads current page once");
        panel.setPageCommandsEnabled(false);
        panel.setPageCommandsEnabled(true);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads == 1, "polling and operation completion do not repeat auto read");
        panel.setBackendConnected(false);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads == 2, "FPGA reconnection refreshes the page");
        panel.setBackendConnected(false);
        panel.setBackendConnected(true);
        panel.setBackendConnected(false);
        QApplication::processEvents();
        require(reads == 2, "disconnect cancels deferred auto read");
        panel.setFpgaSetpointMode(false);
        panel.setBackendConnected(true);
        QApplication::processEvents();
        require(reads == 2, "local connection retains its existing read lifecycle");
    }

    {
        using VaporView::Ground::Widgets::Ai8TemperatureControllerPanel;
        Ai8TemperatureControllerPanel relay;
        relay.setFpgaSetpointMode(true);
        relay.setPageCommandsEnabled(true);
        relay.setBackendConnected(true);
        auto *ch = relay.findChild<QSpinBox*>("ai8ChannelSpin");
        auto *sp = relay.findChild<QDoubleSpinBox*>("ai8SetpointSpin");
        require(!relay.findChild<QPushButton*>("ai8FpgaApplySetpoint"), "duplicate SP button removed");
        require(!relay.findChild<QPushButton*>("ai8WriteParametersButton"), "Page write button replaced by auto apply");
        ch->setValue(5);
        VaporView::Ai8TemperatureControllerProtocol::LiveData live;
        live.valid = true; live.detailedChannel = 5; live.setpointC = 100;
        relay.applyLiveData(live);
        require(sp->value() == 100, "relay displays channel 5 device SP");
        sp->setValue(25);
        relay.applyLiveData(live);
        require(sp->value() == 25, "polling preserves unsent draft");
        ch->setValue(6);
        live.detailedChannel = 6; live.setpointC = 60;
        relay.applyLiveData(live);
        require(sp->value() == 60, "channel switch does not inherit another channel draft");
        ch->setValue(5);
        require(sp->value() == 25, "channel draft restored");
        QVector<VaporView::Ai8TemperatureControllerProtocol::PageData> writes;
        QObject::connect(&relay, &Ai8TemperatureControllerPanel::writePageRequested,
                         [&](const auto& changes) { writes.append(changes); });
        sp->setValue(26);
        QMetaObject::invokeMethod(sp, "editingFinished");
        waitForAutoApply();
        require(writes.size() == 1 && writes.front().selection.channel == 5 && writes.front().channel.setpointC == 26,
                "auto apply captures channel 5 SP draft");
        const auto requested = writes.front();
        relay.setOperationStatus(QStringLiteral("timeout"), false);
        relay.applyLiveData(live);
        require(sp->value() == 26, "failed page write preserves draft");
        auto confirmed = requested;
        relay.applyPageData(confirmed);
        live.detailedChannel = 5; live.setpointC = 100;
        relay.applyLiveData(live);
        require(sp->value() == 26, "old telemetry does not undo page readback");
        live.setpointC = 26; relay.applyLiveData(live);
        live.setpointC = 27; relay.applyLiveData(live);
        require(sp->value() == 27, "matching telemetry retires page draft");
        using namespace VaporView::Ai8TemperatureControllerProtocol;
        auto *mode = dynamic_cast<VaporView::SingleLevelPopupComboBox *>(relay.findChild<QComboBox *>("ai8WorkModeCombo"));
        int activated = 0, textActivated = 0;
        QObject::connect(mode, &QComboBox::activated, [&](int index) { require(index == mode->currentIndex(), "activated index"); ++activated; });
        QObject::connect(mode, &QComboBox::textActivated, [&](const QString& text) { require(text == mode->currentText(), "activated text"); ++textActivated; });
        mode->showPopup();
        const int targetMode = mode->findData(3);
        require(targetMode >= 0, "manual work mode is selectable");
        for (auto *action : mode->popupMenu()->actions())
            if (action->data().isValid() && action->data().toInt() == targetMode) action->trigger();
        mode->hidePopup();
        waitForAutoApply();
        require(activated == 1 && textActivated == 1 && writes.size() == 2 &&
                writes.last().writeFields == writeFieldBit(WriteField::WorkMode) && writes.last().channel.workMode == 3,
                "one popup selection auto-writes only the work mode");
        confirmed.channel.workMode = 3;
        relay.applyPageData(confirmed);
        relay.setOperationStatus(QStringLiteral("参数已写入并回读确认。"), true);
        sp->stepUp();
        const auto stepped = sp->value();
        relay.applyLiveData(live);
        waitForAutoApply();
        require(writes.size() == 3 && writes.last().writeFields == writeFieldBit(WriteField::Setpoint) &&
                writes.last().channel.setpointC == stepped, "second SP step auto-writes across a telemetry tick without focus loss");
        confirmed.channel.setpointC = stepped;
        relay.applyPageData(confirmed);
        require(sp->value() == stepped && relay.findChild<QLabel*>("ai8FpgaSetpointStatus")->text().isEmpty(),
                "second readback leaves clean setpoint status");
        sp->setValue(26);
        relay.setBackendConnected(false);
        auto *spStatus = relay.findChild<QLabel*>("ai8FpgaSetpointStatus");
        require(!sp->isEnabled() && spStatus && !spStatus->text().isEmpty(), "page write disabled and disconnect status shown while disconnected");
        relay.setBackendConnected(true);
        require(sp->value() == 26 && sp->isEnabled() && writes.size() == 3 && spStatus->text().isEmpty(),
                "reconnect retains draft without writing and clears stale disconnect status");
        relay.setPageCommandsEnabled(false);
        require(!sp->isEnabled(), "SP requires page write capability");
        require(!relay.findChild<QDoubleSpinBox*>("ai8ProportionalBandSpin")->isEnabled(), "unsupported parameter disabled");
        relay.setFpgaSetpointMode(false);
        require(relay.findChild<QDoubleSpinBox*>("ai8ProportionalBandSpin")->isEnabled(), "direct serial editing restored");
    }

    {
        VaporView::Ground::Widgets::Ai8TemperatureControllerPanel panel;
        panel.resize(1400, 700);
        panel.show();
        auto *toggle = panel.findChild<QToolButton*>("ai8PlotViewToggle");
        auto *multi = panel.findChild<QWidget*>("ai8MultiChannelPlots");
        auto *parameters = panel.findChild<QStackedWidget*>("ai8ParameterStack");
        require(toggle && !toggle->icon().isNull() && multi->isHidden(), "Lucide toggle defaults to single view");
        const QVariant previousTheme = qApp->property(VaporView::kAppDarkThemeProperty);
        QEvent paletteChange(QEvent::PaletteChange);
        for (bool dark : {false, true}) {
            qApp->setProperty(VaporView::kAppDarkThemeProperty, dark);
            QApplication::sendEvent(&panel, &paletteChange);
            require(hasPrimaryIcon(toggle, dark), "plot toggle uses the active theme primary color");
        }
        qApp->setProperty(VaporView::kAppDarkThemeProperty, previousTheme);
        QApplication::sendEvent(&panel, &paletteChange);
        QApplication::processEvents();
        toggle->clearFocus();
        toggle->setAttribute(Qt::WA_UnderMouse, false);
        const QColor idle = toggle->grab().toImage().pixelColor(4, 16);
        toggle->setAttribute(Qt::WA_UnderMouse, true);
        const QColor hovered = toggle->grab().toImage().pixelColor(4, 16);
        toggle->setAttribute(Qt::WA_UnderMouse, false);
        require(hovered != idle && std::abs(hovered.red() - hovered.blue()) < 6,
                "Temperature plot view toggle paints a gray hover background");
        std::cout << "AI-8 plot toggle appearance checks passed" << std::endl;
        VaporView::Ai8TemperatureControllerProtocol::LiveData data;
        data.valid = true;
        data.setpointsValid = true;
        data.sampleTicksValid = true;
        for (int i = 0; i < 8; ++i) {
            data.measuredC[i] = 20 + i;
            data.setpointsC[i] = 30 + i;
            data.sampleTicks[i] = 100 + i;
        }
        panel.applyLiveData(data);
        QApplication::processEvents();
        auto *plotStack = panel.findChild<QStackedWidget*>("ai8PlotViewStack");
        const QRect plotBounds = plotStack->geometry();
        const QRect parameterBounds = parameters->geometry();
        const QSize cardSize = plotStack->parentWidget()->size();
        const QSize panelSize = panel.size();
        toggle->click();
        QApplication::processEvents();
        require(multi->isVisible() && parameters->isVisible(), "multi view preserves parameter editors");
        require(plotStack->geometry() == plotBounds && parameters->geometry() == parameterBounds &&
                    plotStack->parentWidget()->size() == cardSize && panel.size() == panelSize,
                "view switch preserves plot area, parameter geometry and card size");
        auto *grid = qobject_cast<QGridLayout*>(multi->layout());
        require(grid && grid->count() == 6 && !panel.findChild<QWidget*>("ai8ChannelPlot7") &&
                    !panel.findChild<QWidget*>("ai8ChannelPlot8"), "only six channel cells exist");
        require(grid->horizontalSpacing() <= 2, "multi-view columns use a compact gap");
        for (int i = 0; i < 6; ++i) {
            int row, col, rows, cols;
            grid->getItemPosition(i, &row, &col, &rows, &cols);
            require(row == i / 3 && col == i % 3, "channel order is two rows of three");
            auto *plot = panel.findChild<QWidget*>(QStringLiteral("ai8ChannelPlot%1").arg(i + 1));
            require(plot && plot->property("sampleCount").toInt() == 1, "each channel retains its own samples");
        require(plot->property("channelBadge").toInt() == i + 1, "channel label is inside the plot");
            require(!plot->grab().isNull(), "each channel plot renders");
            require(plot->width() - plot->property("plotAreaRight").toDouble() <= 8.0,
                    "each multi-view plot uses its right edge");
            const int ticks = plot->property("xAxisTickCount").toInt();
            require(ticks >= 2 && ticks <= 5 &&
                        plot->property("xAxisTimeTickLabels").toStringList().size() == ticks,
                    "six-channel plots adapt time ticks to the available width");
        }
        auto *narrow = panel.findChild<QWidget*>("ai8ChannelPlot1");
        narrow->resize(150, narrow->height());
        require(!narrow->grab().isNull() && narrow->property("xAxisTickCount").toInt() < 5 &&
                    narrow->property("xAxisTickCount").toInt() >= 2 &&
                    narrow->property("xAxisTimeSpanSeconds").toDouble() == 4.0,
                "a narrow plot thins labels without losing the four-second time window");
        toggle->click();
        QApplication::processEvents();
        require(multi->isHidden() && parameters->isVisible(), "single view restores parameter editors");
        toggle->click();
        require(panel.findChild<QWidget*>("ai8ChannelPlot6")->property("sampleCount").toInt() == 1,
                "view switches retain sample history");
        panel.applyLiveData(data);
        require(panel.findChild<QWidget*>("ai8ChannelPlot6")->property("sampleCount").toInt()==1,
                "cached scan does not create a new temperature sample");
        ++data.sampleTicks[4];panel.applyLiveData(data);
        require(panel.findChild<QWidget*>("ai8ChannelPlot5")->property("sampleCount").toInt()==2 &&
                panel.findChild<QWidget*>("ai8ChannelPlot6")->property("sampleCount").toInt()==1,
                "only the newly sampled channel receives a history point");
        panel.close();
    }

    TemperatureTrendPlotWidget windowedPlot;
    windowedPlot.setCompactMode(true);
    windowedPlot.resize(600, 190);
    windowedPlot.setTimeAxisEnabled(true);
    windowedPlot.setTargetTemperature(25.0);
    const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    windowedPlot.setSamples({23.0, 25.0, 25.1});
    windowedPlot.setSampleTimes({now - 120.0, now - 60.0, now - 0.1});
    require(!windowedPlot.grab().isNull() &&
                windowedPlot.property("yAxisMinC").toDouble() == 24.0 &&
                windowedPlot.property("yAxisMaxC").toDouble() == 26.0,
            "Time plot recenters after old extrema leave the visible window");
    require(windowedPlot.property("xAxisTimeMaxSeconds").toDouble() >= now &&
                windowedPlot.property("latestSampleX").toDouble() < windowedPlot.property("plotAreaRight").toDouble(),
            "Time plot shows actual sample age against the moving clock");
    const int paintCount = windowedPlot.property("paintCount").toInt();
    windowedPlot.show();
    QEventLoop paintWait;
    QTimer::singleShot(250, &paintWait, &QEventLoop::quit);
    paintWait.exec();
    require(windowedPlot.property("paintCount").toInt() > paintCount,
            "visible clock-based plot repaints between telemetry samples");
    windowedPlot.hide();
    const double anchoredLatestSampleX = windowedPlot.property("latestSampleX").toDouble();
    QThread::msleep(60);
    windowedPlot.grab();
    require(windowedPlot.property("latestSampleX").toDouble() < anchoredLatestSampleX - 0.5,
            "Time plot scrolls existing samples between telemetry arrivals");
    require(windowedPlot.property("sampleCount").toInt()==3,
            "Clock repaint does not fabricate temperature samples");
    windowedPlot.setSampleTimes({now - 2.0, now - 1.0, now - 0.1});
    windowedPlot.grab();
    require(windowedPlot.property("yAxisMinC").toDouble() == 22.0,
            "Time plot still expands for a visible low temperature");
    windowedPlot.setSamples({0.0, 25.0, 25.1});
    windowedPlot.setSampleTimes({now - 120.0, now - 1.0, now - 0.1});
    windowedPlot.grab();
    require(windowedPlot.property("yAxisMinC").toDouble() > 0.0 &&
                windowedPlot.property("yAxisMinC").toDouble() < 24.0,
            "Time plot includes the clipped line at the left window edge without the old extreme");
    windowedPlot.setSampleTimes({now - 120.0, now - 110.0, now - 100.0});
    windowedPlot.grab();
    require(windowedPlot.property("xAxisTimeMaxSeconds").toDouble()>=now,
            "Stale telemetry never rewinds the visible clock");
    windowedPlot.setProperty("temperatureOverviewPlot", true);
    windowedPlot.setSamples({53.81, 53.82});
    windowedPlot.setSampleTimes({now - 1.0, now - 0.1});
    windowedPlot.grab();
    require(windowedPlot.property("yAxisMinC").toDouble() <= 25.0 &&
                windowedPlot.property("yAxisMaxC").toDouble() >= 53.82 && windowedPlot.property("targetGuideLineVisible").toBool(),
            "Laser overview keeps both a distant setpoint and the measured temperature visible");
    windowedPlot.setProperty("temperatureOverviewPlot", false);
    windowedPlot.setSamples({});
    windowedPlot.setSampleTimes({});
    windowedPlot.grab();
    require(windowedPlot.property("yAxisMinC").toDouble() == 24.0 &&
                windowedPlot.property("yAxisMaxC").toDouble() == 26.0,
            "An empty temperature plot restores the target-centered range");
    windowedPlot.setSamples({0.0, 25.0, 25.1});
    windowedPlot.setTimeAxisEnabled(false);
    require(windowedPlot.property("yAxisMinC").toDouble() == -1.0,
            "Sample-index plots retain full-history scaling");

    VaporView::Ground::Widgets::Ai8TemperatureControllerPanel panel;
    QLabel protocolStatusLabel;
    panel.setProtocolStatusLabel(&protocolStatusLabel);
    panel.resize(1180, 560);
    panel.show();
    QApplication::processEvents();

    VaporView::Ground::Widgets::Ai8TemperatureOverviewPanel overview;
    overview.resize(480, 100);
    overview.show();
    QApplication::processEvents();
    const QList<QLabel *> overviewChannelLabels =
        overview.findChildren<QLabel *>(QStringLiteral("ai8TemperatureOverviewChannelLabel"));
    const QList<QLabel *> overviewValueLabels =
        overview.findChildren<QLabel *>(QStringLiteral("ai8TemperatureOverviewValueLabel"));
    const auto overviewTargets = overview.findChildren<QLabel *>(QStringLiteral("ai8TemperatureOverviewTargetLabel"));
    const QList<QFrame *> overviewCells =
        overview.findChildren<QFrame *>(QStringLiteral("ai8TemperatureOverviewCell"));
    auto *overviewLayout = qobject_cast<QGridLayout *>(overview.layout());
    require(overviewChannelLabels.size() == 6 && overviewValueLabels.size() == 6 && overviewTargets.size() == 6,
            "AI-8288 overview exposes target and current temperatures for all six channels");
    require(overviewCells.size() == 6,
            "AI-8288 overview wraps each channel in its own capsule frame");
    for (QFrame *cell : overviewCells)
    {
        require(cell->frameShape() == QFrame::NoFrame &&
                    cell->testAttribute(Qt::WA_StyledBackground) &&
                    cell->height() >= 36 && cell->width() >= 100 &&
                    qobject_cast<QGridLayout *>(cell->layout()) != nullptr,
                "AI-8288 overview channel capsules use a stable styled frame");
    }
    require(overviewLayout != nullptr && overviewLayout->rowCount() == 2 &&
                overviewLayout->columnCount() == 3 &&
                overviewLayout->contentsMargins().top() == 1 &&
                overviewLayout->contentsMargins().bottom() == 1,
            "AI-8288 overview widens all six channels across two rows of three");
    overview.resize(480, 180);
    QApplication::processEvents();
    for (QFrame *cell : overviewCells)
    {
        const int index = cell->property("channelIndex").toInt();
        require(overviewLayout->itemAtPosition(index / 3, index % 3)->widget() == cell &&
                    cell->height() > 36 &&
                    cell->geometry().bottom() >= (index < 3 ? 80 : 175),
                "both rows expand into the available height and keep channels in order");
    }
    for (QLabel *channelLabel : overviewChannelLabels)
    {
        const int index = channelLabel->property("channelIndex").toInt();
        require(channelLabel->text() == QStringLiteral("通\n道\n%1").arg(index + 1),
                "AI-8288 overview identifies each capsule with its channel number");
        auto *cell = qobject_cast<QFrame *>(channelLabel->parentWidget());
        auto *cellLayout = cell ? qobject_cast<QGridLayout *>(cell->layout()) : nullptr;
        auto *valueLabel = cell ? cell->findChild<QLabel *>(
                                     QStringLiteral("ai8TemperatureOverviewValueLabel"))
                                : nullptr;
        auto *target = cell->findChild<QLabel *>(QStringLiteral("ai8TemperatureOverviewTargetLabel"));
        auto *divider = cell->findChild<QFrame *>(QStringLiteral("ai8TemperatureOverviewDivider"));
        require(cellLayout && target && valueLabel && divider &&
                    channelLabel->geometry().right() < divider->geometry().left() &&
                    divider->geometry().right() < target->geometry().left() &&
                    target->geometry().bottom() < valueLabel->geometry().top() &&
                    channelLabel->height() >= channelLabel->sizeHint().height(),
                "vertical channel rail is separated from the two temperature rows without clipping");
    }
    VaporView::Ai8TemperatureControllerProtocol::LiveData overviewLiveData;
    overviewLiveData.valid = true;
    overviewLiveData.setpointsValid = true;
    for (int index = 0; index < VaporView::Ai8TemperatureControllerProtocol::kChannelCount; ++index)
    {
        overviewLiveData.measuredC[static_cast<size_t>(index)] = 20.0 + index * 0.25;
        overviewLiveData.setpointsC[static_cast<size_t>(index)] = index ? 25.0 + index : -3276.8;
    }
    overview.applyLiveData(overviewLiveData);
    QApplication::processEvents();
    for (QLabel *valueLabel : overviewValueLabels)
    {
        const int index = valueLabel->property("channelIndex").toInt();
        require(index >= 0 && index < VaporView::Ai8TemperatureControllerProtocol::kChannelCount &&
                    valueLabel->text() == QString::number(20.0 + index * 0.25, 'f', 1) +
                        QStringLiteral(" °C") &&
                    valueLabel->accessibleName() ==
                        QStringLiteral("通道 %1 当前温度 %2")
                            .arg(index + 1)
                            .arg(valueLabel->text()),
                "AI-8288 overview formats each live channel temperature and exposes it to accessibility tools");
    }
    for (QLabel *target : overviewTargets)
    {
        const int index = target->property("channelIndex").toInt();
        require(target->text() == QString::number(index ? 25.0 + index : -3276.8, 'f', 1) + QStringLiteral(" °C") &&
                    target->width() >= target->fontMetrics().horizontalAdvance(target->text()),
                "each channel displays its own target including a full-width negative temperature");
    }
    const double thresholdValues[] = {40.0, 40.1, 60.0, 60.1, -5.0,
        std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(), 25.0};
    const char *expectedStates[] = {"normal", "warm", "warm", "hot", "normal",
        "unavailable", "unavailable", "normal"};
    for (int index = 0; index < 8; ++index)
        overviewLiveData.measuredC[static_cast<size_t>(index)] = thresholdValues[index];
    overview.applyLiveData(overviewLiveData);
    for (QLabel *valueLabel : overviewValueLabels)
    {
        const int index = valueLabel->property("channelIndex").toInt();
        require(valueLabel->property("temperatureState").toString() ==
                    QString::fromLatin1(expectedStates[index]) &&
                    valueLabel->parentWidget()->property("available").toBool() ==
                        std::isfinite(thresholdValues[index]),
                "Overview colors follow strict temperature thresholds and finite data availability");
    }
    overviewLiveData.measuredC.fill(25.0);
    overviewLiveData.controlStatesValid = false;
    overviewLiveData.alarmStatusValid = false;
    overviewLiveData.detailedChannel = 1;
    overviewLiveData.controlRaw = 1;
    overviewLiveData.alarmRaw = 0;
    overview.applyLiveData(overviewLiveData);
    overviewLiveData.detailedChannel = 2;
    overviewLiveData.controlRaw = 2;
    overviewLiveData.alarmRaw = 4;
    overview.applyLiveData(overviewLiveData);
    const auto statuses = overview.findChildren<QLabel *>(QStringLiteral("ai8TemperatureOverviewStatusLabel"));
    require(statuses.size() == 6 && statuses[0]->text() == QStringLiteral("APID调节") &&
        statuses[1]->text() == QStringLiteral("告警") && statuses[2]->text() == QStringLiteral("—"),
        "FPGA scans retain each channel state without leaking it to other channels");
    overviewLiveData.controlRaw = 1;
    overviewLiveData.alarmRaw = 0x20;
    overview.applyLiveData(overviewLiveData);
    require(statuses[1]->text() == QStringLiteral("APID调节") && statuses[1]->toolTip().contains("0x20"),
            "reserved status bit alone preserves running state and raw diagnostic byte");
    overviewLiveData.alarmRaw = 0x21;
    overview.applyLiveData(overviewLiveData);
    require(statuses[1]->text() == QStringLiteral("输入错误"), "reserved bit cannot hide an input fault");
    overviewLiveData.measuredC[0] = std::numeric_limits<double>::quiet_NaN();
    overview.applyLiveData(overviewLiveData);
    require(statuses[0]->text() == QStringLiteral("—"), "Missing FPGA channel clears its cached status");
    overviewLiveData.controlStatesValid = true;
    overviewLiveData.alarmStatusValid = true;
    overviewLiveData.detailedChannel = 0;
    overviewLiveData.measuredC.fill(25.0);
    overviewLiveData.controlStates.fill(VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::AutoTuning);
    overviewLiveData.alarmStatusRegisters.fill(0);
    overview.applyLiveData(overviewLiveData);
    require(statuses[5]->text() == QStringLiteral("自整定"), "Direct all-channel states are shown");
    overview.setEnglish(true);
    require(statuses[5]->text() == QStringLiteral("Auto tuning"), "Channel states follow the selected language");
    for (QLabel *channelLabel : overviewChannelLabels)
    {
        const int index = channelLabel->property("channelIndex").toInt();
        require(channelLabel->text() == QStringLiteral("CH\n%1").arg(index + 1),
                "AI-8288 overview localizes the compact vertical channel rail");
    }
    overviewLiveData.setpointsValid = false;
    overviewLiveData.detailedChannel = 3;
    overviewLiveData.setpointC = -15.5;
    overview.applyLiveData(overviewLiveData);
    for (QLabel *target : overviewTargets)
        require(target->text() == (target->property("channelIndex").toInt() == 2
                    ? QStringLiteral("-15.5 °C") : QStringLiteral("---")),
                "legacy single-channel details cannot leak a target into another channel");
    overview.applyLiveData({});
    for (QLabel *status : statuses) require(status->text() == QStringLiteral("—"), "Disconnect clears all channel statuses");
    for (QLabel *target : overviewTargets)
        require(target->text() == QStringLiteral("---"), "unavailable data clears target temperatures");
    for (QLabel *valueLabel : overviewValueLabels)
    {
        require(valueLabel->text() == QStringLiteral("---") &&
                    valueLabel->property("temperatureState").toString() == QStringLiteral("unavailable") &&
                    !valueLabel->parentWidget()->property("available").toBool(),
                "AI-8288 overview clears stale temperatures when live data is unavailable");
    }

    VaporView::Ai8TemperatureControllerProtocol::LiveData inputFault;
    inputFault.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    inputFault.detailedChannel = 1;
    inputFault.controlRaw = 1;
    inputFault.alarmRaw = 1;
    inputFault.setpointC = 25.0;
    inputFault.mainStatusValid = true;
    inputFault.mainStatusRaw = 0x200;
    overview.applyLiveData(inputFault);
    require(statuses[0]->text() == QStringLiteral("Input error") &&
                statuses[0]->toolTip().contains(QStringLiteral("0x01")) &&
                statuses[0]->toolTip().contains(QStringLiteral("global alarm")) &&
                overviewValueLabels[0]->text() == QStringLiteral("---") &&
                overviewTargets[0]->text() == QStringLiteral("25.0 °C"),
            "An invalid input preserves its channel alarm and target without displaying its PV");

    VaporView::Ai8TemperatureControllerProtocol::LiveData scanned;
    scanned.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    scanned.valid = true;
    scanned.mainStatusValid = true;
    scanned.mainStatusRaw = 0x200;
    for (int index = 0; index < 8; ++index)
    {
        scanned.detailedChannel = index + 1;
        scanned.controlRaw = 1;
        scanned.alarmRaw = index < 2 ? 0 : 1;
        scanned.controlStates[static_cast<size_t>(index)] =
            VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput;
        if (index < 2)
            scanned.measuredC[static_cast<size_t>(index)] = 22.0 + index;
        else
            scanned.alarmStatusRegisters[static_cast<size_t>(index / 2)] |=
                quint16(1) << (index % 2 == 0 ? 8 : 0);
        overview.applyLiveData(scanned);
        for (int cached = 0; cached <= index && cached < 6; ++cached)
        {
            require(statuses[cached]->text() == (cached < 2 ? QStringLiteral("APID control")
                        : QStringLiteral("Input error")) &&
                        overviewValueLabels[cached]->text() == (cached < 2
                            ? QString::number(22.0 + cached, 'f', 1) + QStringLiteral(" °C")
                            : QStringLiteral("---")),
                    "Partial eight-channel scans retain healthy PVs and each known input alarm");
        }
    }
    require(!scanned.controlStatesValid && !scanned.alarmStatusValid &&
                statuses[0]->styleSheet().contains(VaporView::appThemeColor(
                    VaporView::AppThemeColor::Text, VaporView::isDarkThemeEnabled()).name()) &&
                overview.toolTip().contains(QStringLiteral("global alarm")),
            "A global alarm does not mark the two healthy channels as input faults");
    scanned.detailedChannel = 0;
    overview.applyLiveData(scanned);
    require(statuses[0]->text() == QStringLiteral("APID control") &&
                statuses[5]->text() == QStringLiteral("Input error"),
            "Cached per-channel metadata survives a scan with no detailed channel");
    scanned.controlStates[2] = VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::Unknown;
    scanned.alarmStatusRegisters[1] &= 0x00ff;
    overview.applyLiveData(scanned);
    require(statuses[2]->text() == QStringLiteral("—") &&
                statuses[3]->text() == QStringLiteral("Input error"),
            "An expired channel loses its status without clearing other cached channel alarms");
    scanned.valid = false;
    scanned.mainStatusRaw = 0x100;
    overview.applyLiveData(scanned);
    require(statuses[0]->text() == QStringLiteral("System fault") &&
                overviewValueLabels[0]->text() == QStringLiteral("---") &&
                statuses[0]->toolTip().contains(QStringLiteral("instrument system fault")),
            "An instrument system fault has a separate status and hides cached measurements");
    overview.applyLiveData({});
    for (QLabel *status : statuses)
        require(status->text() == QStringLiteral("—"), "Disconnect clears cached input and system faults");

    auto *stack = panel.findChild<QStackedWidget *>(QStringLiteral("ai8ParameterStack"));
    require(stack != nullptr && stack->count() == 4 && stack->currentIndex() == 0,
            "AI-8 panel starts on one of four documented parameter groups");
    auto *detailStack = panel.findChild<QStackedWidget *>(QStringLiteral("ai8DetailParametersStack"));
    auto *mainContentCard = panel.findChild<QFrame *>(QStringLiteral("ai8MainContentCard"));
    auto *temperaturePlot = panel.findChild<QWidget *>(QStringLiteral("ai8TemperatureTrendPlot"));
    auto *navigationBar = panel.findChild<QFrame *>(QStringLiteral("ai8NavigationBar"));
    auto *statusRow = panel.findChild<QWidget *>(QStringLiteral("ai8ProtocolStatusRow"));
    require(detailStack != nullptr && detailStack->count() == 4 && detailStack->currentIndex() == 0 &&
                mainContentCard != nullptr && temperaturePlot != nullptr &&
                navigationBar != nullptr && statusRow != nullptr,
            "AI-8 panel builds the side-by-side common-parameter and plot layout");
    require(!temperaturePlot->property("forceWhiteBackground").toBool(),
            "AI-8 temperature plot follows the active theme background");
    qApp->setProperty(VaporView::kAppDarkThemeProperty, true);
    temperaturePlot->repaint();
    const QImage darkPlotSnapshot =
        temperaturePlot->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    require(!darkPlotSnapshot.isNull() &&
                darkPlotSnapshot.pixelColor(1, 1) ==
                    VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceRaised, true),
            "AI-8 temperature plot uses the raised dark surface instead of a white panel");
    qApp->setProperty(VaporView::kAppDarkThemeProperty, false);
    temperaturePlot->update();
    QApplication::processEvents();
    require(temperaturePlot->property("xAxisTimeMode").toBool(),
            "AI-8 temperature plot uses a clock-time x axis");
    require(temperaturePlot->testAttribute(Qt::WA_OpaquePaintEvent) &&
                temperaturePlot->minimumHeight() == temperaturePlot->maximumHeight(),
            "AI-8 temperature plot has a stable opaque paint area");
    auto *manualOutputSpin = panel.findChild<QDoubleSpinBox *>(QStringLiteral("ai8ManualOutputSpin"));
    require(manualOutputSpin != nullptr, "AI-8 channel page exposes the bottom-row manual output editor");
    const int plotBottom =
        temperaturePlot->mapTo(&panel, QPoint(0, 0)).y() + temperaturePlot->height();
    const int manualOutputBottom =
        manualOutputSpin->mapTo(&panel, QPoint(0, 0)).y() + manualOutputSpin->height();
    if (std::abs(plotBottom - manualOutputBottom) > 2)
    {
        std::cerr << "PLOT_BOTTOM=" << plotBottom
                  << " MANUAL_BOTTOM=" << manualOutputBottom
                  << " PLOT_HEIGHT=" << temperaturePlot->height()
                  << " STACK_HEIGHT=" << stack->height()
                  << '\n';
    }
    require(std::abs(plotBottom - manualOutputBottom) <= 2,
            "AI-8 temperature plot bottom aligns with the bottom-row channel editor");

    auto *globalButton = panel.findChild<QPushButton *>(QStringLiteral("ai8PageSelectorButton4"));
    auto *outputButton = panel.findChild<QPushButton *>(QStringLiteral("ai8PageSelectorButton3"));
    auto *channelButton = panel.findChild<QPushButton *>(QStringLiteral("ai8PageSelectorButton1"));
    require(globalButton != nullptr && outputButton != nullptr &&
                channelButton != nullptr && channelButton->isChecked(),
            "AI-8 parameter page selectors exist and channel is selected");
    globalButton->click();
    QApplication::processEvents();
    require(stack->currentIndex() == 3 && detailStack->currentIndex() == 3 && globalButton->isChecked(),
            "AI-8 global page selector changes the visible page");
    channelButton->click();
    QApplication::processEvents();
    require(stack->currentIndex() == 0 && detailStack->currentIndex() == 0 && channelButton->isChecked(),
            "AI-8 channel page selector restores the visible page");

    auto *channelSpin = panel.findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    auto *setpointSpin = panel.findChild<QDoubleSpinBox *>(QStringLiteral("ai8SetpointSpin"));
    auto *addressSpin = panel.findChild<QSpinBox *>(QStringLiteral("ai8DeviceAddressSpin"));
    auto *baudCombo = panel.findChild<QComboBox *>(QStringLiteral("ai8BaudCombo"));
    require(channelSpin != nullptr && channelSpin->minimum() == 1 && channelSpin->maximum() == 6 &&
                setpointSpin != nullptr,
            "AI-8288 channel range and setpoint control are available");

    auto *channelDetailToggle =
        panel.findChild<QToolButton *>(QStringLiteral("ai8ChannelDetailParametersToggle"));
    auto *inputDetailToggle =
        panel.findChild<QToolButton *>(QStringLiteral("ai8InputDetailParametersToggle"));
    auto *outputDetailToggle =
        panel.findChild<QToolButton *>(QStringLiteral("ai8OutputDetailParametersToggle"));
    auto *globalDetailToggle =
        panel.findChild<QToolButton *>(QStringLiteral("ai8GlobalDetailParametersToggle"));
    auto *channelDetailContent =
        panel.findChild<QWidget *>(QStringLiteral("ai8ChannelDetailParametersContent"));
    auto *globalDetailContent =
        panel.findChild<QWidget *>(QStringLiteral("ai8GlobalDetailParametersContent"));
    auto *channelCommonLayout =
        panel.findChild<QGridLayout *>(QStringLiteral("ai8ChannelCommonParametersLayout"));
    auto *inputCommonLayout =
        panel.findChild<QGridLayout *>(QStringLiteral("ai8InputCommonParametersLayout"));
    auto *outputCommonLayout =
        panel.findChild<QGridLayout *>(QStringLiteral("ai8OutputCommonParametersLayout"));
    auto *globalCommonLayout =
        panel.findChild<QGridLayout *>(QStringLiteral("ai8GlobalCommonParametersLayout"));
    auto *channelInputGroupEdit =
        panel.findChild<QLineEdit *>(QStringLiteral("ai8ChannelInputGroupEdit"));
    auto *channelAlarmStatusEdit =
        panel.findChild<QLineEdit *>(QStringLiteral("ai8ChannelAlarmStatusEdit"));
    auto *correctionEntrySpin =
        panel.findChild<QSpinBox *>(QStringLiteral("ai8CorrectionEntrySpin"));
    require(channelDetailToggle != nullptr && inputDetailToggle == nullptr &&
                outputDetailToggle != nullptr && globalDetailToggle != nullptr &&
                channelDetailContent != nullptr && globalDetailContent != nullptr &&
                channelInputGroupEdit != nullptr &&
                channelAlarmStatusEdit != nullptr && !channelInputGroupEdit->isVisible() &&
                channelCommonLayout != nullptr && channelCommonLayout->count() == 8 &&
                channelCommonLayout->columnCount() == 2 &&
                inputCommonLayout != nullptr && inputCommonLayout->count() == 8 &&
                inputCommonLayout->columnCount() == 2 &&
                correctionEntrySpin != nullptr &&
                inputCommonLayout->indexOf(correctionEntrySpin->parentWidget()) >= 0 &&
                detailStack->widget(1)->findChild<QSpinBox *>(
                    QStringLiteral("ai8CorrectionEntrySpin")) == nullptr &&
                outputCommonLayout != nullptr && outputCommonLayout->count() == 8 &&
                outputCommonLayout->columnCount() == 2 &&
                globalCommonLayout != nullptr && globalCommonLayout->count() == 8 &&
                globalCommonLayout->columnCount() == 2 &&
                !channelAlarmStatusEdit->isVisible() && !channelDetailToggle->isChecked() &&
                !outputDetailToggle->isChecked() &&
                !globalDetailToggle->isChecked() && !channelDetailContent->isVisible() &&
                channelDetailToggle->arrowType() == Qt::NoArrow && !channelDetailToggle->icon().isNull() &&
                channelDetailToggle->property("ai8DetailIconName").toString() == QStringLiteral("chevron-right"),
            "AI-8 detailed parameter cards start collapsed with right arrows");
    const QRect commonStackRect(stack->mapTo(&panel, QPoint(0, 0)), stack->size());
    const QRect plotRect(temperaturePlot->mapTo(&panel, QPoint(0, 0)), temperaturePlot->size());
    const QRect detailStackRect(detailStack->mapTo(&panel, QPoint(0, 0)), detailStack->size());
    const QRect navigationRect(navigationBar->mapTo(&panel, QPoint(0, 0)), navigationBar->size());
    const QRect statusRect(statusRow->mapTo(&panel, QPoint(0, 0)), statusRow->size());
    const QRect mainContentRect(mainContentCard->mapTo(&panel, QPoint(0, 0)), mainContentCard->size());
    require(commonStackRect.left() < plotRect.left() &&
                commonStackRect.right() < plotRect.left() &&
                plotRect.width() > commonStackRect.width() &&
                std::abs(commonStackRect.top() - plotRect.top()) <= 2 &&
                detailStackRect.top() > plotRect.bottom(),
            "AI-8 common parameters sit left of a wider plot and details expand below");
    require(statusRect.left() > navigationRect.right() &&
                statusRect.right() <= panel.rect().right() &&
                statusRect.bottom() < commonStackRect.top(),
            "AI-8 page actions sit right of the page selectors");
    constexpr int kSerialConfigComboSpacingPx = 6;
    QWidget *channelField = channelSpin->parentWidget();
    QWidget *setpointField = setpointSpin->parentWidget();
    require(channelField != nullptr && setpointField != nullptr &&
                channelField->property("ai8CompactCommonField").toBool() &&
                setpointField->property("ai8CompactCommonField").toBool() &&
                channelField->maximumWidth() == channelSpin->minimumWidth() &&
                setpointField->maximumWidth() == setpointSpin->minimumWidth(),
            "AI-8 common parameter fields shrink to the editor width");
    QList<QWidget *> channelCommonFields;
    for (int itemIndex = 0; itemIndex < channelCommonLayout->count(); ++itemIndex)
    {
        if (auto *item = channelCommonLayout->itemAt(itemIndex))
        {
            if (auto *field = item->widget())
            {
                channelCommonFields.append(field);
            }
        }
    }
    require(channelCommonFields.size() == 8, "AI-8 channel common page has eight field frames");
    const int commonFieldHeight = channelCommonFields.first()->height();
    for (QWidget *field : channelCommonFields)
    {
        auto *label = field->findChild<QLabel *>(QStringLiteral("fieldLabel"),
                                                Qt::FindDirectChildrenOnly);
        require(field->height() == commonFieldHeight &&
                    label != nullptr &&
                    label->alignment().testFlag(Qt::AlignVCenter) &&
                    label->height() >= label->fontMetrics().height() + 2,
                "AI-8 common parameter rows share one height and center field labels");
    }
    auto *row0Field = channelCommonLayout->itemAtPosition(0, 0)->widget();
    auto *row1Field = channelCommonLayout->itemAtPosition(1, 0)->widget();
    auto *row2Field = channelCommonLayout->itemAtPosition(2, 0)->widget();
    auto *row3Field = channelCommonLayout->itemAtPosition(3, 0)->widget();
    const int firstRowPitch = row1Field->y() - row0Field->y();
    require(firstRowPitch == row2Field->y() - row1Field->y() &&
                firstRowPitch == row3Field->y() - row2Field->y(),
            "AI-8 channel common parameter row pitch stays even");
    const QRect channelControlRect(channelSpin->mapTo(mainContentCard, QPoint(0, 0)),
                                   channelSpin->size());
    const QRect setpointControlRect(setpointSpin->mapTo(mainContentCard, QPoint(0, 0)),
                                    setpointSpin->size());
    const QRect plotRectInMainContent(temperaturePlot->mapTo(mainContentCard, QPoint(0, 0)),
                                      temperaturePlot->size());
    require(channelControlRect.left() == kSerialConfigComboSpacingPx &&
                setpointControlRect.left() -
                    (channelControlRect.left() + channelControlRect.width()) ==
                    kSerialConfigComboSpacingPx &&
                plotRectInMainContent.left() -
                    (setpointControlRect.left() + setpointControlRect.width()) ==
                    kSerialConfigComboSpacingPx &&
                commonStackRect.width() ==
                    channelSpin->minimumWidth() + setpointSpin->minimumWidth() +
                        kSerialConfigComboSpacingPx,
            "AI-8 common controls use the serial config's 6px left, middle, and right spacing");
    globalButton->click();
    QApplication::processEvents();
    auto *lockCombo = panel.findChild<QComboBox *>(QStringLiteral("ai8ParameterLockCombo"));
    auto *singleLevelLockCombo =
        dynamic_cast<VaporView::SingleLevelPopupComboBox *>(lockCombo);
    require(lockCombo != nullptr && singleLevelLockCombo != nullptr,
            "AI-8 parameter lock uses the shared single-level combo");
    const QString lockGroupText = QStringLiteral("锁定组参数");
    lockCombo->setCurrentIndex(lockCombo->findText(lockGroupText));
    require(lockCombo->currentText() == lockGroupText &&
                lockCombo->width() >=
                    lockCombo->fontMetrics().horizontalAdvance(lockGroupText) + 44,
            "AI-8 parameter lock display text fits the compact combo width");
    singleLevelLockCombo->showPopup();
    QApplication::processEvents();
    const auto lockRows = singleLevelLockCombo->popupMenu()->rows();
    require(lockRows.size() >= 2 && lockRows.at(1)->textLabel() != nullptr,
            "AI-8 parameter lock popup exposes the lock row label");
    require(lockRows.at(1)->font() == lockCombo->font() &&
                lockRows.at(1)->textLabel()->font() == lockCombo->font(),
            "AI-8 parameter lock popup row uses the combo font");
    require(lockRows.at(1)->textLabel()->width() >=
                lockRows.at(1)->textLabel()->fontMetrics().horizontalAdvance(lockGroupText),
            "AI-8 parameter lock popup row fits the lock text");
    singleLevelLockCombo->hidePopup();
    channelButton->click();
    QApplication::processEvents();
    panel.resize(1180, 820);
    QApplication::processEvents();
    const int mainContentHeightBeforeDetailExpand = mainContentCard->height();
    channelDetailToggle->click();
    QApplication::processEvents();
    require(channelDetailToggle->isChecked() && channelDetailContent->isVisible() &&
                channelInputGroupEdit->isVisible() && channelAlarmStatusEdit->isVisible() &&
                channelDetailContent->property("ai8DetailContent").toBool() &&
                channelDetailContent->testAttribute(Qt::WA_StyledBackground) &&
                channelDetailToggle->arrowType() == Qt::NoArrow && !channelDetailToggle->icon().isNull() &&
                channelDetailToggle->property("ai8DetailIconName").toString() == QStringLiteral("chevron-down") &&
                channelDetailContent->geometry().top() > channelDetailToggle->geometry().bottom(),
            "AI-8 detailed parameters expand below the toggle card header");
    require(mainContentCard->height() >= mainContentHeightBeforeDetailExpand,
            "AI-8 detail expansion keeps the main parameter and trend area from shrinking");
    const QList<QFrame *> channelDetailFields =
        channelDetailContent->findChildren<QFrame *>(QStringLiteral("ai8ParameterField"));
    auto *channelDetailLayout = qobject_cast<QGridLayout *>(channelDetailContent->layout());
    require(channelDetailFields.size() == 8,
            "AI-8 channel detail page exposes its eight detail field frames");
    require(channelDetailLayout != nullptr &&
                channelDetailLayout->columnCount() == 4 &&
                channelDetailLayout->rowCount() == 2,
            "AI-8 channel detail page uses four compact columns instead of leaving the middle empty");
    for (QFrame *field : channelDetailFields)
    {
        QWidget *editor = nullptr;
        const QList<QWidget *> directChildren =
            field->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget *child : directChildren)
        {
            if (child && child->objectName() != QStringLiteral("fieldLabel"))
            {
                editor = child;
                break;
            }
        }
        require(field->property("ai8CompactParameterField").toBool() &&
                    field->property("ai8CompactCommonField").toBool() &&
                    field->maximumWidth() == channelField->maximumWidth() &&
                    editor != nullptr &&
                    editor->minimumWidth() == channelSpin->minimumWidth() &&
                    editor->maximumWidth() == channelSpin->maximumWidth(),
                "AI-8 detail fields use the same compact width as common parameters");
    }
    for (int column = 0; column < 4; ++column)
    {
        require(channelDetailLayout->itemAtPosition(0, column) != nullptr &&
                    channelDetailLayout->itemAtPosition(1, column) != nullptr,
                "AI-8 channel detail fields fill each compact detail column");
    }
    const int channelExpandedDetailHeight = detailStack->height();
    require(channelDetailToggle->isChecked() && outputDetailToggle->isChecked() &&
                globalDetailToggle->isChecked(),
            "AI-8 detail expansion is shared by every page with detail parameters");
    globalButton->click();
    QApplication::processEvents();
    QApplication::processEvents();
    const int globalExpandedDetailHeight = detailStack->height();
    require(detailStack->currentIndex() == 3 && globalDetailToggle->isChecked() &&
                globalDetailContent->isVisible() &&
                globalExpandedDetailHeight > channelExpandedDetailHeight,
            "AI-8 switching pages preserves the shared expanded detail state and current-page height");
    const int mainContentTopBeforeCollapse = mainContentCard->y();
    globalDetailToggle->click();
    require(mainContentCard->y() == mainContentTopBeforeCollapse,
            "AI-8 collapse keeps main content anchored before the parent resizes");
    QApplication::processEvents();
    require(mainContentCard->y() == mainContentTopBeforeCollapse,
            "AI-8 collapse keeps main content anchored after layout events");
    QApplication::processEvents();
    require(!globalDetailToggle->isChecked() && !channelDetailToggle->isChecked() &&
                !outputDetailToggle->isChecked() &&
                !globalDetailContent->isVisible(),
            "AI-8 collapsing one detail page collapses every parameter page");
    channelButton->click();
    QApplication::processEvents();
    QApplication::processEvents();
    auto *firstTopDetailField = qobject_cast<QFrame *>(
        channelDetailLayout->itemAtPosition(0, 0)->widget());
    auto *firstBottomDetailField = qobject_cast<QFrame *>(
        channelDetailLayout->itemAtPosition(1, 0)->widget());
    require(detailStack->currentIndex() == 0 &&
                !channelDetailToggle->isChecked() &&
                !channelDetailContent->isVisible() &&
                detailStack->height() < channelExpandedDetailHeight &&
                firstTopDetailField != nullptr &&
                firstBottomDetailField != nullptr &&
                firstBottomDetailField->y() - firstTopDetailField->y() <=
                    firstTopDetailField->height() + 16,
            "AI-8 switching pages preserves the shared collapsed detail state without vertical blank space");
    channelDetailToggle->click();
    QApplication::processEvents();
    channelDetailToggle->click();
    QApplication::processEvents();
    require(!channelDetailToggle->isChecked() && !channelDetailContent->isVisible() &&
                !outputDetailToggle->isChecked() &&
                !globalDetailToggle->isChecked() &&
                channelDetailToggle->arrowType() == Qt::NoArrow && !channelDetailToggle->icon().isNull() &&
                channelDetailToggle->property("ai8DetailIconName").toString() == QStringLiteral("chevron-right"),
            "AI-8 detailed parameters collapse without changing their values");

    require(addressSpin != nullptr && addressSpin->minimum() == 1 && addressSpin->maximum() == 88 &&
                addressSpin->value() == 1,
            "AI-8 address range and default match the register table");
    require(baudCombo != nullptr && !baudCombo->isEditable() &&
                baudCombo->count() == static_cast<int>(
                    VaporView::Ai8TemperatureControllerProtocol::kSupportedBaudRates.size()) &&
                baudCombo->currentData().toInt() == 19200,
            "AI-8 baud rate defaults to the protocol fixed baud list");
    for (int baud : VaporView::Ai8TemperatureControllerProtocol::kSupportedBaudRates)
    {
        require(baudCombo->findData(baud) >= 0,
                "AI-8 parameter page uses the shared protocol-supported baud source");
    }
    auto *channelOutputGroupSpin = panel.findChild<QSpinBox *>(QStringLiteral("ai8ChannelOutputGroupSpin"));
    auto *programNumberSpin = panel.findChild<QSpinBox *>(QStringLiteral("ai8ProgramNumberSpin"));
    auto *highAlarmSpin = panel.findChild<QDoubleSpinBox *>(QStringLiteral("ai8HighAlarmSpin"));
    auto *deviationHighSpin = panel.findChild<QDoubleSpinBox *>(QStringLiteral("ai8DeviationHighAlarmSpin"));
    auto *setpointHighLimitSpin = panel.findChild<QDoubleSpinBox *>(QStringLiteral("ai8SetpointHighLimitSpin"));
    auto *modelFeatureEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8ModelFeatureEdit"));
    auto *serialNumberEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8SerialNumberEdit"));
    auto *outputStartChannelEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8OutputStartChannelEdit"));
    auto *atFunctionEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8AtFunctionEdit"));
    auto *p1tiOpsnEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8P1tiOpsnEdit"));
    require(channelOutputGroupSpin != nullptr && channelOutputGroupSpin->minimum() == 0 &&
                channelOutputGroupSpin->maximum() == 4 &&
                programNumberSpin != nullptr && programNumberSpin->maximum() == 9999 &&
                highAlarmSpin != nullptr,
            "AI-8288 extended channel parameters are visible");
    require(deviationHighSpin != nullptr && setpointHighLimitSpin != nullptr &&
                modelFeatureEdit != nullptr && serialNumberEdit != nullptr &&
                outputStartChannelEdit != nullptr && atFunctionEdit != nullptr &&
                p1tiOpsnEdit != nullptr,
            "AI-8288 output and global diagnostic parameters are visible");

    VaporView::Ai8TemperatureControllerProtocol::PageData channelData;
    channelData.page = VaporView::Ai8TemperatureControllerProtocol::Page::Channel;
    channelData.selection.channel = 1;
    channelData.channel.setpointC = 31.0;
    channelData.channel.measuredC = std::numeric_limits<double>::quiet_NaN();
    channelData.channel.channelInputGroup = 2;
    channelData.channel.correctionEntry = 11;
    channelData.channel.measurementOffset = -1.2;
    channelData.channel.channelOutputGroupRaw = 3;
    channelData.channel.programNumber = 4321;
    channelData.channel.highAlarmC = 320.0;
    channelData.channel.lowAlarmC = -20.0;
    channelData.channel.displayedSetpointC = 30.5;
    channelData.channel.alarmStatusRaw = 0x02;
    channelData.channel.alarmStatusValid = true;
    panel.applyPageData(channelData);
    QApplication::processEvents();
    require(channelOutputGroupSpin->value() == 3 &&
                programNumberSpin->value() == 4321 &&
                highAlarmSpin->value() == 320.0 &&
                panel.findChild<QLineEdit *>(QStringLiteral("ai8ChannelInputGroupEdit"))->text().contains(QStringLiteral("entry 11")) &&
                panel.findChild<QLineEdit *>(QStringLiteral("ai8ChannelAlarmStatusEdit"))->text().contains(QStringLiteral("0x02")),
            "AI-8288 channel read-back fills extended channel controls");
    auto channelRequest = panel.currentPageData();
    require(channelRequest.channel.channelOutputGroupRaw == 3 &&
                channelRequest.channel.programNumber == 4321 &&
                channelRequest.channel.highAlarmC == 320.0 &&
                channelRequest.channel.lowAlarmC == -20.0,
            "AI-8288 channel write request includes extended channel controls");
    outputButton->click();
    QApplication::processEvents();
    deviationHighSpin->setValue(35.0);
    setpointHighLimitSpin->setValue(280.0);
    auto outputRequest = panel.currentPageData();
    require(outputRequest.page == VaporView::Ai8TemperatureControllerProtocol::Page::OutputGroup &&
                outputRequest.output.deviationHighAlarm == 35.0 &&
                outputRequest.output.setpointHighLimit == 280.0,
            "AI-8288 output write request includes extended output controls");
    channelButton->click();
    QApplication::processEvents();

    auto *runCombo = panel.findChild<QComboBox *>(QStringLiteral("ai8RunModeCombo"));
    require(runCombo != nullptr && runCombo->count() == 3 &&
                runCombo->objectName() == QStringLiteral("ai8RunModeCombo") &&
                runCombo->accessibleName() == QStringLiteral("运行状态 Srun"),
            "AI-8 Srun selector exposes the documented choices and an accessible name");
    VaporView::Ai8TemperatureControllerProtocol::PageData unknownRunState;
    unknownRunState.page = VaporView::Ai8TemperatureControllerProtocol::Page::Global;
    unknownRunState.global.runStateRaw = 1;
    unknownRunState.global.runStateIsDocumented = false;
    unknownRunState.global.controlCycleS = 0.4;
    unknownRunState.global.modelFeature = 0x218A;
    unknownRunState.global.serialNumber = 0x20001919u;
    unknownRunState.global.mainStatusRaw = 0x0200;
    unknownRunState.global.commonAlarmOutput = 0x0018;
    unknownRunState.global.outputStartChannel = 1;
    unknownRunState.global.highResolutionFilter = 20;
    unknownRunState.global.aif1 = 150;
    unknownRunState.global.aif2 = 15;
    unknownRunState.global.p1faAif3 = 9999;
    unknownRunState.global.difa = 2;
    unknownRunState.global.spsr = 100;
    unknownRunState.global.atFunction = 55;
    panel.applyPageData(unknownRunState);
    QApplication::processEvents();
    require(runCombo->count() == 4 && runCombo->currentData().toUInt() == 1 &&
                runCombo->currentText().contains(QStringLiteral("1")) &&
                runCombo->currentText().contains(QStringLiteral("0x0001")) &&
                !runCombo->currentText().contains(QStringLiteral("自动运行")) &&
                runCombo->itemData(3, Qt::ToolTipRole).toString().contains(QStringLiteral("不会写入 Srun")),
            "AI-8 unknown Srun raw value is displayed and documented as preserved");
    auto unknownData = panel.currentPageData();
    require(unknownData.global.runStateRaw == 1 &&
                !unknownData.global.runStateIsDocumented &&
                !unknownData.global.runStateWriteRequested &&
                unknownData.global.runStateWriteValue == 0,
            "AI-8 unknown Srun value is not converted into a write request");
    require(modelFeatureEdit->text() == QStringLiteral("0x218A") &&
                serialNumberEdit->text() == QStringLiteral("0x20001919") &&
                panel.findChild<QLineEdit *>(QStringLiteral("ai8MainStatusEdit"))->text().contains(QStringLiteral("0x0200")) &&
                panel.findChild<QLineEdit *>(QStringLiteral("ai8CommonAlarmOutputEdit"))->text().contains(QStringLiteral("0x0018")) &&
                outputStartChannelEdit->text().contains(QStringLiteral("0x0001")) &&
                atFunctionEdit->text().contains(QStringLiteral("0x0037")) &&
                p1tiOpsnEdit->text().contains(QStringLiteral("0x0000")),
            "AI-8288 global diagnostics are displayed as read-only values");

    panel.setEnglish(true);
    QApplication::processEvents();
    require(runCombo->currentText() == QStringLiteral("Keep Device Value (Unknown: 1 / 0x0001)") &&
                runCombo->itemData(3, Qt::ToolTipRole).toString().contains(QStringLiteral("does not write Srun")),
            "AI-8 unknown Srun item follows the language switch");
    require(!panel.currentPageData().global.runStateWriteRequested,
            "language switching does not create an Srun write request");
    panel.setEnglish(false);
    const int autoRunIndex = runCombo->findData(0);
    require(autoRunIndex >= 0, "AI-8 documented automatic Srun item remains addressable");
    runCombo->setCurrentIndex(autoRunIndex);
    QApplication::processEvents();
    require(!panel.currentPageData().global.runStateWriteRequested,
            "programmatic Srun selection does not create a write request");
    require(QMetaObject::invokeMethod(runCombo,
                                      "activated",
                                      Qt::DirectConnection,
                                      Q_ARG(int, autoRunIndex)),
            "AI-8 Srun user activation signal can be exercised");
    auto explicitData = panel.currentPageData();
    require(explicitData.global.runStateRaw == 1 &&
                explicitData.global.runStateWriteRequested &&
                explicitData.global.runStateWriteValue == 0,
            "only explicit user activation requests a documented Srun write");
    const int unknownIndex = runCombo->findData(1);
    require(unknownIndex >= 0 &&
                QMetaObject::invokeMethod(runCombo,
                                          "activated",
                                          Qt::DirectConnection,
                                          Q_ARG(int, unknownIndex)) &&
                !panel.currentPageData().global.runStateWriteRequested,
            "reselecting the unknown raw-value item clears the Srun write request");
    panel.applyPageData(unknownRunState);
    require(!panel.currentPageData().global.runStateWriteRequested,
            "refreshing global page data clears a pending Srun write request");
    globalButton->click();
    channelButton->click();
    globalButton->click();
    require(!panel.currentPageData().global.runStateWriteRequested,
            "page navigation does not create an Srun write request");

    auto *readButton = panel.findChild<QPushButton *>(QStringLiteral("ai8ReadParametersButton"));
    require(!panel.findChild<QPushButton *>(QStringLiteral("ai8WriteParametersButton")), "AI-8 automatically applies edits");
    auto *statusLabel = &protocolStatusLabel;
    require(readButton != nullptr && statusLabel != nullptr &&
                !readButton->isEnabled() &&
                !statusLabel->property("protocolReady").toBool(),
            "AI-8 read and write stay unavailable before connection");

    panel.setBackendConnected(true, QStringLiteral("COM8 @ 19200"));
    QApplication::processEvents();
    require(readButton->isEnabled() &&
                statusLabel->property("protocolReady").toBool(),
            "AI-8 read and write become available after connection");
    panel.setPageCommandsEnabled(false, QStringLiteral("remote-readonly"));
    QApplication::processEvents();
    require(!readButton->isEnabled() &&
                readButton->toolTip() == QStringLiteral("remote-readonly"),
            "AI-8 page read/write commands can be disabled for Remote Sky read-only data");
    panel.setPageCommandsEnabled(true);
    QApplication::processEvents();
    require(readButton->isEnabled(),
            "AI-8 page read/write commands recover after returning to local control");

    setpointSpin->setValue(23.0);
    VaporView::Ai8TemperatureControllerProtocol::LiveData liveData;
    liveData.valid = true;
    liveData.controlStatesValid = true;
    liveData.controlStates.fill(
        VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput);
    liveData.measuredC.fill(std::numeric_limits<double>::quiet_NaN());
    liveData.measuredC[0] = 23.4;
    liveData.alarmStatusValid = true;
    liveData.controlStates[4] = VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::AutoTuning;
    liveData.alarmStatusRegisters[0] = 0x0204;
    panel.applyLiveData(liveData);
    auto *pvEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8MeasuredTemperatureEdit"));
    auto *alarmStatusEdit = panel.findChild<QLineEdit *>(QStringLiteral("ai8ChannelAlarmStatusEdit"));
    require(pvEdit != nullptr && pvEdit->text().contains(QStringLiteral("23.4")),
            "AI-8 selected-channel PV is updated from live polling");
    require(alarmStatusEdit != nullptr && alarmStatusEdit->text().contains(QStringLiteral("0x02")),
            "AI-8 selected-channel alarm status is updated from live polling");
    require(temperaturePlot != nullptr && temperaturePlot->property("ai8TemperaturePlot").toBool() &&
                temperaturePlot->property("sampleCount").toInt() == 1,
            "AI-8 temperature plot receives the selected channel PV");
    require(temperaturePlot->property("yAxisMinC").toDouble() == 22.0 &&
                temperaturePlot->property("yAxisMaxC").toDouble() == 24.0,
            "AI-8 temperature plot uses a one-degree target-centered axis range");
    temperaturePlot->repaint();
    const double targetGuideLineY = temperaturePlot->property("targetGuideLineY").toDouble();
    require(temperaturePlot->property("xAxisTimeSampleCount").toInt() ==
                    temperaturePlot->property("sampleCount").toInt() &&
                temperaturePlot->property("targetGuideLineVisible").toBool() &&
                temperaturePlot->property("targetGuideLineColor").toString() ==
                    VaporView::appThemeColor(VaporView::AppThemeColor::ToolbarGreen,
                                             VaporView::isDarkThemeEnabled()).name(QColor::HexRgb) &&
                std::abs(temperaturePlot->property("targetGuideLineWidth").toDouble() - 1.0) < 0.001 &&
                std::isfinite(targetGuideLineY),
            "AI-8 temperature plot exposes timestamped samples and the bright green target guide");
    require(panel.currentOutputStatusText() == QStringLiteral("通道1：APID输出"),
            "AI-8 title status reports the selected channel output state");

    require(panel.findChild<QWidget *>("ai8ChannelPlot5")->property("cornerBadgeText").toString() == QStringLiteral("CH5 · 自整定") &&
            temperaturePlot->property("cornerBadgeText").toString() == QStringLiteral("CH1 · 告警"),
            "AI-8 plot badges show independent live states with alarm priority");
    channelButton->click();
    auto pidRead = panel.currentPageData();
    pidRead.channel.proportionalBand = 7.5;
    pidRead.channel.setpointC = 88;
    pidRead.selection.channel = 5;
    panel.applyPageData(pidRead, true);
    require(channelSpin->value() == 1, "background PID read does not change selection");
    pidRead.selection.channel = 1;
    panel.applyPageData(pidRead, true);
    require(panel.currentPageData().channel.proportionalBand == 7.5 && setpointSpin->value() == 23,
            "PID refresh leaves the setpoint unchanged");
    globalButton->click();
    liveData.measuredC[1] = 24.1;
    liveData.controlStates[1] =
        VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::Stopped;
    panel.applyLiveData(liveData);
    channelSpin->setValue(2);
    QApplication::processEvents();
    require(temperaturePlot->property("sampleCount").toInt() == 1,
            "AI-8 temperature plot follows the selected channel history");
    require(panel.currentOutputStatusText() == QStringLiteral("通道2：停止输出"),
            "AI-8 title status follows the selected channel");
    require(alarmStatusEdit->text().contains(QStringLiteral("0x04")),
            "AI-8 selected-channel alarm status follows the selected channel");
    VaporView::Ai8TemperatureControllerProtocol::LiveData selected;
    selected.valid=true;selected.measuredC.fill(std::numeric_limits<double>::quiet_NaN());selected.measuredC[0]=24.0;
    selected.detailedChannel=1;selected.setpointC=25.0;selected.displayedSetpointC=24.8;selected.outputRaw=500;selected.alarmRaw=2;
    channelSpin->setValue(1);panel.applyLiveData(selected);
    require(panel.findChild<QLineEdit*>("ai8DisplayedSetpointEdit")->text().contains("24.8") && alarmStatusEdit->text().contains("0x02"),
            "FPGA selected-channel SV and alarm details reach the common panel");
    channelSpin->setValue(2);
    require(panel.findChild<QLineEdit*>("ai8DisplayedSetpointEdit")->text()==QStringLiteral("---") && alarmStatusEdit->text()==QStringLiteral("---")
        &&panel.findChild<QLineEdit*>("ai8MeasuredTemperatureEdit")->text()==QStringLiteral("---"),
            "uncollected FPGA channels do not retain another channel's details or display NaN");
    channelSpin->setValue(1);
    const int samplesBeforeFault = temperaturePlot->property("sampleCount").toInt();
    selected.alarmRaw = 1;
    selected.measuredC[0] = 911.0;
    selected.mainStatusValid = true;
    selected.mainStatusRaw = 0x200;
    selected.controlRaw = 1;
    panel.applyLiveData(selected);
    require(pvEdit->text() == QStringLiteral("---") &&
                alarmStatusEdit->text().contains(QStringLiteral("0x01")) &&
                alarmStatusEdit->toolTip().contains(QStringLiteral("全局报警")) &&
                temperaturePlot->property("sampleCount").toInt() == samplesBeforeFault,
            "An input fault retains its alarm without displaying or plotting the 911 failure value");
    selected.alarmRaw = 0;
    selected.measuredC[0] = 24.0;
    panel.applyLiveData(selected);
    require(pvEdit->text() == QStringLiteral("24.0 °C") &&
                alarmStatusEdit->text().contains(QStringLiteral("0x00")) &&
                panel.currentOutputStatusText() == QStringLiteral("通道1：APID输出"),
            "A global alarm alone preserves a healthy selected-channel measurement and control state");
    selected.detailedChannel = 0;
    selected.controlStates[0] =
        VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput;
    selected.alarmStatusRegisters[0] = 0x0100;
    selected.measuredC[0] = std::numeric_limits<double>::quiet_NaN();
    panel.applyLiveData(selected);
    require(pvEdit->text() == QStringLiteral("---") &&
                alarmStatusEdit->text().contains(QStringLiteral("0x01")) &&
                panel.currentOutputStatusText() == QStringLiteral("通道1：APID输出"),
            "A cached input fault remains visible when the latest scan has no detailed channel");
    selected.mainStatusRaw = 0x100;
    selected.alarmStatusRegisters[0] = 0;
    selected.measuredC[0] = 24.0;
    panel.applyLiveData(selected);
    require(pvEdit->text() == QStringLiteral("---") &&
                alarmStatusEdit->toolTip().contains(QStringLiteral("仪表系统故障")),
            "The selected-channel readback explains system faults independently from input alarms");
    panel.applyLiveData(VaporView::Ai8TemperatureControllerProtocol::LiveData{});
    require(alarmStatusEdit->text()==QStringLiteral("---") && panel.findChild<QLineEdit*>("ai8DisplayedSetpointEdit")->text().isEmpty(),
            "losing FPGA details clears the previous selected-channel readback");
    panel.setEnglish(true);
    QApplication::processEvents();
    require(channelButton->text() == QStringLiteral("Channel") &&
                globalButton->text() == QStringLiteral("Global") &&
                runCombo->currentText() == QStringLiteral("Keep Device Value (Unknown: 1 / 0x0001)") &&
                statusLabel->text().contains(QStringLiteral("Modbus backend connected")) &&
                baudCombo->currentData().toInt() == 19200,
            "AI-8 panel translates labels without changing parameter values");

    const QImage snapshot = panel.grab().toImage();
    require(!snapshot.isNull() && snapshot.width() > 0 && snapshot.height() > 0,
            "AI-8 panel renders to a QWidget snapshot");

    std::cout << "ai8 temperature controller panel tests passed\n";
    return 0;
}
