#include "test_settings_sandbox.h"
#include "ground/main/MainWindow.h"
#include "ground/motion/HomeMotionPanel.h"
#include "ground/motion/MotionControlPage.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/theme/SingleLevelPopupMenu.h"
#include <QMouseEvent>
#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QLibrary>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSpinBox>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QMessageBox>
#include <limits>
#include <QTemporaryDir>
#include <QSettings>
#include <QVBoxLayout>
#include <atomic>
#include <functional>
#include <iostream>

using namespace VaporView::Ground::Motion;
std::atomic<int> titleBarSizeWarnings{0};
QtMessageHandler previousMessageHandler = nullptr;
void captureTitleBarSizeWarnings(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg && message.contains(QStringLiteral("QWidget::setMaximumSize")) &&
        message.contains(QStringLiteral("sectionTitleBar")))
        ++titleBarSizeWarnings;
    if (previousMessageHandler) previousMessageHandler(type, context, message);
}
void check(bool ok, const char *message) { if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); } }
template<typename T> T *find(QWidget& root, const char *name)
{
    auto *result = root.findChild<T*>(QString::fromLatin1(name)); check(result != nullptr, name); return result;
}
void until(const char *message, const std::function<bool()>& ready)
{
    QElapsedTimer timer; timer.start();
    while (!ready() && timer.elapsed() < 6000) { QApplication::processEvents(); QThread::msleep(10); }
    check(ready(), message);
}
void checkCardGeometry(QWidget& scope)
{
    check(!scope.findChild<QWidget *>(QStringLiteral("sectionTitleBar")), "embedded controls have no nested title");
    for (auto *action : scope.findChildren<QPushButton *>()) {
        if (!action->isVisibleTo(&scope)) continue;
        const QRect bounds(action->mapTo(&scope, QPoint()), action->size());
        check(scope.rect().contains(bounds), "visible motion actions fit within the panel");
    }
}
int main(int argc, char **argv)
{
    QApplication app(argc, argv); check(argc == 2, "fake SDK directory supplied");
    previousMessageHandler = qInstallMessageHandler(captureTitleBarSizeWarnings);
    qputenv("VAPORVIEW_EMFWC3_SDK_DIR", QByteArray(argv[1]));
    // Own the directory: this motion-only test never starts a recording and must
    // not depend on, or remove, the repository's shared default data directory.
    QTemporaryDir recordingDirectory;
    check(recordingDirectory.isValid(), "create isolated test recording directory");
    {
        QSettings settings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
        settings.setValue(QStringLiteral("recording_directory"), recordingDirectory.path());
        settings.setValue(QStringLiteral("font_scale_percent"), 100);
        settings.setValue(QStringLiteral("developer_options_enabled"), true);
    }
    const auto cleanup = qScopeGuard([&] {
        // rmdir deliberately rejects unexpected files and unreleased handles.
        const bool removed = QDir().rmdir(recordingDirectory.path());
        if (!removed)
            std::cerr << "Recording directory cleanup failed: "
                      << recordingDirectory.path().toStdString() << '\n';
        check(removed, "remove empty test data directory");
        check(!QFileInfo::exists(recordingDirectory.path()), "test recording directory is removed");
    });
    QLibrary fake(QString::fromLocal8Bit(argv[1]) + QStringLiteral("/LB_Control_Library_x64")); check(fake.load(), qPrintable(fake.errorString()));
    const auto reset = reinterpret_cast<void(*)()>(fake.resolve("testReset"));
    const auto motions = reinterpret_cast<int(*)()>(fake.resolve("testMotionCount")); check(reset && motions, "test SDK symbols exist"); reset();
    const auto cemFpmCount = reinterpret_cast<int(*)()>(fake.resolve("testCemFpmCount")); check(cemFpmCount, "motor type counter exists");
    {
        QSettings settings(QStringLiteral("VaporView"), QStringLiteral("EmFwc3"));
        for (int i = 0; i < 3; ++i) settings.setValue(QStringLiteral("motor_type_%1").arg(i), QStringLiteral("EM-FPM"));
    }
    {
        MainWindow window; window.resize(1280, 850); window.show();
        auto *page = find<MotionControlPage>(window, "emFwc3ConnectionPanel");
        auto *homeMotion = find<HomeMotionPanel>(window, "homeMotionPanel");
        auto *homeStop = find<QPushButton>(*homeMotion, "homeMotionStopAll");
        auto *homeConnection = find<QLabel>(window, "homeMotionConnectionState");
        auto *homeSelector = find<QComboBox>(window, "homeMotionChannelCombo");
        auto *homePosition = find<QLabel>(*homeMotion, "homeMotionPosition");
        auto *homeTarget = find<QDoubleSpinBox>(*homeMotion, "homeMotionTarget");
        auto *homeGo = find<QPushButton>(*homeMotion, "homeMotionGo");
        auto *configMinus = find<QPushButton>(*page, "emFwc3Minus2");
        auto *configPlus = find<QPushButton>(*page, "emFwc3Plus2");
        auto *homeCard = find<QWidget>(window, "homeMotionCard");
        auto *homeEmCard = find<QWidget>(*homeCard, "homeEmMotorCard");
        auto *homeStepper = find<QWidget>(*homeCard, "homeStepperMotorCard");
        auto *homeEmBody = find<QWidget>(*homeEmCard, "homeEmMotorBody");
        check(homeEmCard->isAncestorOf(homeMotion) && homeEmCard->isVisible() && homeStepper->isVisible() &&
              homeEmCard->mapTo(homeCard, QPoint(0, homeEmCard->height())).y() <= homeStepper->mapTo(homeCard, QPoint()).y(),
              "Home stacks separate EM-FWC3 and stepper cards in the motion card");
        for (auto *subcard : {homeEmCard, homeStepper}) {
            auto *title = find<QLabel>(*subcard, "epsilonSectionLabel");
            check(subcard->property("epsilonSubcard").toBool() && title->text().contains(QLatin1Char('\n')) &&
                  title->geometry().left() < subcard->width() / 2,
                  "motion subcards use the navigation card treatment with multiline titles on the left");
        }
        check(!find<QPushButton>(*homeStepper, "fpgaMotorMoveIn")->isEnabled() &&
              !find<QPushButton>(*homeStepper, "fpgaMotorMoveOut")->isEnabled() &&
              !homeStepper->findChild<QDoubleSpinBox *>(), "offline home presets are disabled and have no inputs");
        auto *homeStepperBody = find<QWidget>(*homeStepper, "homeStepperMotorBody");
        auto *moveOut = find<QPushButton>(*homeStepperBody, "fpgaMotorMoveOut");
        auto *stepperConfigure = find<QPushButton>(*homeStepperBody, "homeStepperConfigure");
        check(stepperConfigure->isEnabled() && stepperConfigure->text() == QStringLiteral("设备配置") &&
              stepperConfigure->geometry().left() > moveOut->geometry().right() &&
              stepperConfigure->geometry().center().y() == moveOut->geometry().center().y(),
              "stepper settings remains available offline and sits directly to the right of Move out");
        auto *homeStepperStatus = find<QLabel>(*homeStepperBody, "fpgaMotorSafetyStatus");
        auto *homeStepperState = find<QLabel>(*homeStepperBody, "homeStepperMotorState");
        check(homeStepperState->isVisible() && homeStepperState->text() == QStringLiteral("未连接") &&
              homeStepperStatus->geometry().top() == homeStepperState->geometry().top() &&
              homeStepperStatus->geometry().right() < homeStepperState->geometry().left() &&
              !find<QLabel>(*homeStepperBody, "fpgaMotorProgress")->isVisible(),
              "offline state sits at the right of the safety status without reserving a progress row");
        auto titleText = find<QLabel>(*homeEmCard, "epsilonSectionLabel")->text();
        check(titleText.remove(QLatin1Char('\n')) == QStringLiteral("衰减片电机"), "the EM subcard uses the attenuator motor title");
        auto *homePort = find<QComboBox>(*homeCard, "homeMotionPort");
        {
            auto *editor = find<QComboBox>(*page, "emFwc3Port");
            page->setUiTestMode(true);
            page->session()->disconnectDevice();
            const QString simulated = page->portName();
            auto refreshAll = [&] {
                check(QMetaObject::invokeMethod(&window, "onRefreshPortsClicked"), "global refresh is available");
            };
            editor->addItem("STALE", "STALE");
            editor->setEditText("STALE");
            editor->setEditText(simulated);
            check(homePort->findData("STALE") >= 0, "home initially mirrors stale port");
            refreshAll();
            check(editor->count() == 1 && homePort->count() == 1 && homePort->currentText() == simulated,
                  "global refresh synchronizes motor ports on both pages");
            const QPersistentModelIndex stable(homePort->model()->index(0, 0));
            const QPersistentModelIndex stableEditor(editor->model()->index(0, 0));
            refreshAll();
            check(stable.isValid() && stableEditor.isValid(), "unchanged refresh preserves both models");
            auto *menu = homePort->findChild<VaporView::SingleLevelPopupMenu *>();
            check(menu, "home motor popup exists");
            auto *scroll = find<QScrollArea>(window, "mainCardsScrollArea");
            QApplication::processEvents();
            scroll->ensureWidgetVisible(homePort, 20, 150);
            QApplication::processEvents();
            const auto click = [&](QWidget *target) {
                const QPoint global = homePort->mapToGlobal(homePort->rect().center());
                for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                    QMouseEvent event(type, target->mapFromGlobal(global), global, Qt::LeftButton,
                                      type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(target, &event);
                }
                QApplication::processEvents();
            };
            for (int i = 0; i < 3; ++i) {
                editor->addItem("STALE", "STALE");
                click(homePort);
                check(menu->isVisible() && menu->rows().size() == 1 && menu->rows().first()->isChecked() &&
                      editor->count() == 1, "home click refreshes and opens one checked motor port");
                const int bottom = homePort->mapToGlobal(QPoint(0, homePort->height())).y();
                check(menu->rows().first()->mapToGlobal(QPoint()).y() >= bottom,
                      "single port opens below the control");
                click(menu);
                check(!menu->isVisible(), "clicking the trigger closes the menu");
            }
            click(homePort);
            page->setUiTestMode(false);
            refreshAll();
            check(menu->isVisible() && homePort->currentText() == simulated && homePort->count() == 1,
                  "background refresh leaves the visible menu intact");
            click(menu);
            until("closing the popup mirrors the refreshed list", [&] {
                return homePort->findData(simulated) < 0 && homePort->currentData().toString() == page->portName();
            });
        }
        auto *homeAction = find<QToolButton>(*homeCard, "homeMotionActionButton");
        auto *overview = find<QWidget>(window, "homeOverviewDeviceGrid");
        QToolButton *overviewMotionAction = nullptr;
        for (auto *button : overview->findChildren<QToolButton *>(QStringLiteral("homeDeviceActionButton")))
            if (button->property("motionDeviceAction").toBool()) overviewMotionAction = button;
        check(overviewMotionAction, "device overview includes the local motor action");
        QLabel *overviewMotionStatus = nullptr;
        for (auto *label : overview->findChildren<QLabel *>(QStringLiteral("homeDeviceStatusCapsule")))
            if (label->text() == QStringLiteral("EM-FWC3电机")) overviewMotionStatus = label;
        check(overviewMotionStatus, "device overview includes EM-FWC3 status");
        auto *homeHome = find<QPushButton>(*homeMotion, "homeMotionHome");
        auto *configForward = find<QPushButton>(*page, "emFwc3Forward1");
        auto *configReverse = find<QPushButton>(*page, "emFwc3Reverse1");
        check(homeEmBody->isAncestorOf(homePort) && homeEmBody->isAncestorOf(homeAction) &&
              homeEmBody->isAncestorOf(homeConnection), "home serial, connection action and status belong to the card body");
        check(!homeCard->findChild<QToolButton *>(QStringLiteral("homeMotionConnect")) &&
              !homeCard->findChild<QToolButton *>(QStringLiteral("homeMotionDisconnect")),
              "home card exposes only one connection action");
        auto *ai8Port = find<QComboBox>(window, "ai8TitlePortCombo");
        check(!homePort->isEditable() && homePort->property("usesSingleLevelPopupMenu").toBool() &&
              homePort->font().weight() == ai8Port->font().weight() && homePort->height() == ai8Port->height(),
              "home serial selector reuses the AI-8 title dropdown presentation");
        for (auto *button : {homeAction, overviewMotionAction})
            check(button->text().isEmpty() && !button->icon().isNull() && !button->toolTip().isEmpty() &&
                  !button->accessibleName().isEmpty(), "home connection actions use labeled accessible icons without visible text");
        for (const char *removed : {"homeMotionForward", "homeMotionReverse", "homeMotionStep", "homeMotionMinus", "homeMotionPlus"})
            check(!homeMotion->findChild<QWidget *>(QString::fromLatin1(removed)), "home card omits continuous and step controls");
        check(homeEmBody->isAncestorOf(homeSelector) && homeSelector->isHidden(),
              "home channel selector stays hidden without removing its routing code");
        check(homeSelector->count() == 3 && homeSelector->currentIndex() == 0,
              "home controls default to channel one and retain internal multi-channel support");
        check(!homeStop->isEnabled(), "home stop is disabled while disconnected");
        check(!homeGo->isEnabled() && !configMinus->isEnabled() && !configPlus->isEnabled(),
              "home motion actions are disabled while disconnected");
        check(homePosition->text() == QStringLiteral("—"), "home position is empty while disconnected");
        auto *pages = find<QStackedWidget>(window, "mainPageStack");
        auto *configuration = find<QWidget>(window, "deviceConfigPage");
        auto *homePage = pages->currentWidget();
        stepperConfigure->click();
        check(pages->currentWidget() == configuration, "stepper settings opens device configuration");
        pages->setCurrentWidget(homePage);
        int configurationRequests = 0;
        QObject::connect(homeMotion, &HomeMotionPanel::openConfigurationRequested, &window, [&] { ++configurationRequests; });
        find<QPushButton>(*homeMotion, "homeMotionConfigure")->click();
        check(configurationRequests == 1, "home configuration action emits one navigation request");
        check(pages->currentWidget() == configuration, "home configuration action opens device configuration");
        auto *panel = find<QWidget>(window, "emFwc3ConnectionPanel");
        auto *emTab = find<QPushButton>(window, "deviceAttenuatorTab");
        auto *stepperTab = find<QPushButton>(window, "deviceStepperTab");
        pages->setCurrentWidget(homePage);
        find<QPushButton>(window, "homeStepperConfigure")->click();
        check(pages->currentWidget() == configuration && stepperTab->isChecked() && !panel->isVisible(),
              "home stepper configuration opens the FPGA page");
        pages->setCurrentWidget(homePage);
        find<QPushButton>(*homeMotion, "homeMotionConfigure")->click();
        check(pages->currentWidget() == configuration && emTab->isChecked() && panel->isVisible(),
              "home attenuator configuration restores the EM-FWC3 page");
        window.resize(1920, 900);
        until("wide configuration card settles", [&] {
            auto *serial = configuration->findChild<QWidget *>(QStringLiteral("deviceEpsilonPortCombo"));
            return serial && panel->isVisible() && panel->mapTo(configuration, QPoint()).x() > serial->mapTo(configuration, QPoint(serial->width(), 0)).x();
        });

        check(panel->rect().contains(QRect(find<QPushButton>(*panel, "emFwc3Forward1")->mapTo(panel, QPoint()),
                                            find<QPushButton>(*panel, "emFwc3Forward1")->size())),
              "compact card keeps motion controls inside its boundaries");
        window.resize(1280, 850); QApplication::processEvents();
        auto *connect = find<QPushButton>(*panel, "emFwc3Connect");
        for (auto *action : panel->findChildren<QPushButton*>())
            check(action->focusPolicy() == Qt::TabFocus && !action->accessibleName().isEmpty(), "independent device actions follow keyboard-focus and accessibility conventions");
        auto *port = find<QComboBox>(*panel, "emFwc3Port");
        port->addItem(QStringLiteral("FAKE-COM"), QStringLiteral("FAKE-COM")); port->setEditText(QStringLiteral("FAKE-COM"));
        check(homePort->currentText() == port->currentText(), "configuration port selection updates the home card");
        homePort->setCurrentIndex(-1);
        check(!homeAction->isEnabled() && !overviewMotionAction->isEnabled() && !connect->isEnabled(),
              "empty home COM selection disables all connect actions");
        homePort->setCurrentIndex(homePort->findData(QStringLiteral("FAKE-COM")));
        check(port->currentText() == QStringLiteral("FAKE-COM") && homeAction->isEnabled(),
              "home COM selection updates configuration and enables connection");
        check(find<QLabel>(*panel, "emFwc3ConnectionState")->text().contains(QStringLiteral("CEM-FPM")),
              "motor model is shown in the compact connection state");
        check(!page->session()->state().connected && !find<QPushButton>(*page, "emFwc3Go1")->isEnabled(), "startup never connects or enables motion");
        check(!panel->findChild<QCheckBox*>(QStringLiteral("emFwc3ConfirmTypes")) && connect->isEnabled(),
              "connection needs only a COM port with no model-confirmation checkbox");
        homeAction->click();
        check(homeAction->property("state") == QStringLiteral("connecting") &&
              overviewMotionAction->property("state") == QStringLiteral("connecting") && !homeAction->isEnabled(),
              "both motor connection icons enter the shared transition");
        QElapsedTimer transitionTimer; transitionTimer.start();
        const QRect actionGeometry = homeAction->geometry();
        const QRect overviewGeometry = overviewMotionAction->geometry();
        while (transitionTimer.elapsed() < 150) { QApplication::processEvents(); QThread::msleep(10); }
        check(homeAction->property("state") == QStringLiteral("connecting") && !homeAction->isEnabled() &&
              homeAction->geometry() == actionGeometry && overviewMotionAction->geometry() == overviewGeometry,
              "fast SDK responses retain a visible transition without moving either action");
        until("connect completes", [&] { return page->session()->state().connected && !page->session()->state().busy && homeAction->isEnabled(); });
        check(homeAction->property("state") == QStringLiteral("connected") && overviewMotionAction->isEnabled() && !homePort->isEnabled(),
              "home connection uses the same session and locks port editing");
        check(overviewMotionStatus->property("connected").toBool(), "overview follows the same connected USB session");
        pages->setCurrentIndex(0); QApplication::processEvents();
        const auto homeBounds = [homeCard](QWidget *widget) {
            return QRect(widget->mapTo(homeCard, QPoint()), widget->size());
        };
        const auto sameHomeRow = [&](QWidget *left, QWidget *right) {
            const QRect a = homeBounds(left), b = homeBounds(right);
            return a.top() <= b.bottom() && b.top() <= a.bottom() && !a.intersects(b);
        };
        check(sameHomeRow(homePosition, homeTarget), "current and target angles share a row");
        auto *homeConfigure = find<QPushButton>(*homeMotion, "homeMotionConfigure");
        for (auto *button : {homeHome, homeStop, homeConfigure}) {
            check(homeCard->rect().contains(homeBounds(button)), "motion action fits within the home card");
            check(sameHomeRow(homeGo, button), "motion actions share one row");
        }
        check(sameHomeRow(homeTarget, homeGo) || homeBounds(homeGo).top() > homeBounds(homeTarget).bottom(),
              "motion actions either follow the fields or wrap below them");
        const QSize homeWindowSize = window.size();
        window.resize(3000, 850);
        until("wide motion controls return to one row", [&] { return sameHomeRow(homeTarget, homeGo); });
        {
            auto *epsilonPanel = find<QWidget>(window, "epsilonPanel");
            auto *epsilonGroup = epsilonPanel->parentWidget();
            const auto epsilonSubcards = epsilonPanel->findChildren<QFrame *>(QStringLiteral("epsilonSectionCard"));
            check(!epsilonSubcards.isEmpty(), "epsilon navigation card has section subcards");
            int epsTop = (std::numeric_limits<int>::max)(), epsBottom = 0;
            for (auto *card : epsilonSubcards) {
                const QRect r(card->mapTo(epsilonGroup, QPoint()), card->size());
                epsTop = std::min(epsTop, r.top());
                epsBottom = std::max(epsBottom, r.bottom());
            }
            const QRect emRect = homeBounds(homeEmCard);
            const QRect stepperRect = homeBounds(homeStepper);
            const int epsInnerHeight = epsBottom - epsTop + 1;
            const int motionInnerHeight = stepperRect.bottom() - emRect.top() + 1;
            check(std::abs(epsInnerHeight - motionInnerHeight) <= 4 &&
                  std::abs(emRect.top() - epsTop) <= 2 &&
                  homeCard->height() - stepperRect.bottom() <= 8 &&
                  epsilonGroup->height() - epsBottom <= 8,
                  "navigation and motion subcards align in total height with no excess bottom whitespace");
        }
        window.resize(homeWindowSize);
        QApplication::processEvents();
        auto *homeTitle = find<QLabel>(*homeEmCard, "epsilonSectionLabel");
        check(homeBounds(homeTitle).right() < homeBounds(homePort).left() &&
              homeBounds(homePort).right() < homeBounds(homeAction).left() &&
              homeBounds(homeAction).right() < homeBounds(homeConnection).left() &&
              homeConnection->alignment().testFlag(Qt::AlignRight),
              "vertical title precedes the body, with connection status on the right");
        check(cemFpmCount() == 3, "SDK always receives fixed CEM-FPM types while retaining its three-channel interface");
        check(homeStop->isEnabled() && homeConnection->text().contains(QStringLiteral("已连接")),
              "home panel follows the device page's connected session");
        check(motions() == 0, "connecting from configuration never causes motion");
        check(find<QSpinBox>(*page, "emFwc3Speed")->value() == 100, "speed editor starts from the actual device readback");
        auto *transport = find<QComboBox>(window, "deviceSensorTransportPathCombo");
        transport->setCurrentIndex(transport->findData(QStringLiteral("fpga_relay")));
        QApplication::processEvents();
        auto *body = overview->parentWidget();
        auto *summary = find<QWidget>(*body, "homeTelemetrySummaryContainer");
        const auto columns = overview->findChildren<QWidget *>(QStringLiteral("homeDeviceColumn"), Qt::FindDirectChildrenOnly);
        check(columns.size() == 2, "overview has two device columns");
        until("relay motor occupies the last row on the left and fits above both rate sections", [&] {
            return overviewMotionStatus->parentWidget() == columns.first() &&
                   overviewMotionAction->parentWidget() == columns.first() &&
                   overviewMotionStatus->mapTo(overview, QPoint()).y() >= columns.last()->geometry().bottom() &&
                   overviewMotionStatus->mapTo(body, overviewMotionStatus->rect().bottomLeft()).y() < summary->y() &&
                   summary->geometry().bottom() < body->height() &&
                   summary->mapTo(body->parentWidget(), summary->rect().bottomLeft()).y() < body->parentWidget()->contentsRect().bottom();
        });
        check(page->session()->state().connected && find<QPushButton>(*panel, "emFwc3Disconnect")->isEnabled(), "USB session stays available in FPGA mode");
        transport->setCurrentIndex(transport->findData(QStringLiteral("direct_devices")));
        QApplication::processEvents(); check(page->session()->state().connected, "returning to Direct preserves USB connection");
        check(overviewMotionStatus->parentWidget() == columns.first() && overviewMotionAction->parentWidget() == columns.first(),
              "direct mode places the eleventh device in the left column");
        window.resize(1600, 850);
        pages->setCurrentWidget(configuration); QApplication::processEvents();
        check(configuration->isAncestorOf(panel) && pages->indexOf(page) == -1 && pages->count() == 7,
              "motion controls belong to device configuration without a separate navigation page");
        check(port->parentWidget() == connect->parentWidget() &&
              port->parentWidget() == find<QPushButton>(*panel, "emFwc3Disconnect")->parentWidget(),
              "connection controls share the serial panel");
        auto *selector = find<QComboBox>(*page, "emFwc3ChannelSelector");
        check(selector->isHidden() && selector->currentIndex() == 0 && selector->count() == 3,
              "configuration hides channel selection and defaults to channel one");
        for (int i = 1; i <= 3; ++i) {
            selector->setCurrentIndex(i - 1); QApplication::processEvents();
            for (int j = 1; j <= 3; ++j)
                check(page->findChild<QWidget*>(QStringLiteral("emFwc3Channel%1").arg(j))->isVisibleTo(page) == (i == j), "only the selected channel is visible");
            auto *target = page->findChild<QDoubleSpinBox*>(QStringLiteral("emFwc3Target%1").arg(i));
            auto *step = page->findChild<QDoubleSpinBox*>(QStringLiteral("emFwc3Step%1").arg(i));
            auto *position = page->findChild<QLabel*>(QStringLiteral("emFwc3Position%1").arg(i));
            target->setValue(i * 10.0); step->setValue(i * 0.5);
            page->findChild<QPushButton*>(QStringLiteral("emFwc3Go%1").arg(i))->click();
            until("absolute position reaches selected channel", [&] { return position->text() == QString::number(i * 10.0, 'f', 3) + QStringLiteral("°") && !page->session()->state().busy; });
            page->findChild<QPushButton*>(QStringLiteral("emFwc3Plus%1").arg(i))->click();
            until("positive step reaches selected channel", [&] { return position->text() == QString::number(i * 10.5, 'f', 3) + QStringLiteral("°") && !page->session()->state().busy; });
            page->findChild<QPushButton*>(QStringLiteral("emFwc3Minus%1").arg(i))->click();
            until("negative step reaches selected channel", [&] { return position->text() == QString::number(i * 10.0, 'f', 3) + QStringLiteral("°") && !page->session()->state().busy; });
            const int motionCountBeforeSelection = motions();
            homeSelector->setCurrentIndex(i - 1); QApplication::processEvents();
            check(homePosition->text() == position->text(), "home position follows the selected device channel");
            check(motions() == motionCountBeforeSelection, "selecting a home channel does not send motion commands");
            for (const char *prefix : {"emFwc3Home", "emFwc3Stop", "emFwc3Reverse", "emFwc3Forward"})
                check(page->findChild<QPushButton*>(QString::fromLatin1(prefix) + QString::number(i)) != nullptr, "all per-channel actions remain available");
        }
        check(motions() == 9, "absolute and both relative commands route to each selected SDK channel");
        for (int i = 1; i <= 3; ++i) {
            homeSelector->setCurrentIndex(i - 1); QApplication::processEvents();
            check(homePosition->text() == QString::number(i * 10.0, 'f', 3) + QStringLiteral("°"),
                  "switching the home selector immediately shows the selected channel readback");
            check(homeTarget->value() == i * 10.0,
                  "home editors follow the selected channel settings from the device page");
        }
        homeSelector->setCurrentIndex(1);
        homeTarget->setValue(24.0); QApplication::processEvents();
        check(find<QDoubleSpinBox>(*page, "emFwc3Target2")->value() == 24.0,
              "home edits update the corresponding device page channel");
        homeSelector->setCurrentIndex(0); QApplication::processEvents();
        check(homeTarget->value() == 10.0,
              "switching channels preserves independent target and step values");
        homeSelector->setCurrentIndex(1); QApplication::processEvents();
        check(homeTarget->value() == 24.0,
              "returning to a channel restores its target and step");
        find<QDoubleSpinBox>(*page, "emFwc3Target2")->setValue(25.0);
        find<QDoubleSpinBox>(*page, "emFwc3Step2")->setValue(1.25);
        QApplication::processEvents();
        check(homeTarget->value() == 25.0,
              "device page edits immediately update the selected home channel");
        check(homeGo->isEnabled() && configMinus->isEnabled() && configPlus->isEnabled(),
              "home motion actions are enabled for a connected idle device");
        homeGo->click();
        check(page->session()->state().busy && !homeGo->isEnabled() && !configMinus->isEnabled() &&
                  !configPlus->isEnabled() && homeStop->isEnabled(),
              "busy home motion disables movement while retaining the stop action");
        until("home absolute move reaches selected channel exactly once", [&] {
            return motions() == 10 && homePosition->text() == QStringLiteral("25.000°") && !page->session()->state().busy;
        });
        configPlus->click();
        until("home positive step reaches selected channel exactly once", [&] {
            return motions() == 11 && homePosition->text() == QStringLiteral("26.250°") && !page->session()->state().busy;
        });
        configMinus->click();
        until("home negative step reaches selected channel exactly once", [&] {
            return motions() == 12 && homePosition->text() == QStringLiteral("25.000°") && !page->session()->state().busy;
        });
        homeSelector->setCurrentIndex(0); QApplication::processEvents();
        check(homePosition->text() == QStringLiteral("10.000°"), "home motion does not affect other channels");
        selector->setCurrentIndex(0); QApplication::processEvents();
        check(find<QDoubleSpinBox>(*page, "emFwc3Target1")->value() == 10 && find<QDoubleSpinBox>(*page, "emFwc3Step1")->value() == 0.5,
              "switching channels preserves each channel's inputs");
        const auto stops = reinterpret_cast<int(*)(int)>(fake.resolve("testStops")); check(stops, "stop counters exist");
        find<QPushButton>(*page, "emFwc3StopAll")->click();
        until("stop all reaches three channels", [&] { return stops(0) == 1 && stops(1) == 1 && stops(2) == 1 && !page->session()->state().busy; });
        homeStop->click();
        until("home stop reaches each channel once", [&] { return stops(0) == 2 && stops(1) == 2 && stops(2) == 2 && !page->session()->state().busy; });
        find<QSpinBox>(*page, "emFwc3Speed")->setValue(80);
        find<QPushButton>(*page, "emFwc3ApplySpeed")->click();
        until("speed is applied and read back", [&] { return page->session()->state().speed == 80 && !page->session()->state().busy; });
        const auto saves = reinterpret_cast<int(*)()>(fake.resolve("testSaves")); check(saves, "save counter exists");
        QTimer::singleShot(0, [] { auto *box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); check(box, "save confirmation appears"); box->button(QMessageBox::Yes)->click(); });
        find<QPushButton>(*page, "emFwc3SavePosition")->click();
        until("confirmed position save reaches SDK", [&] { return saves() == 1 && !page->session()->state().busy; });
        checkCardGeometry(*panel);
        VaporView::setSettingsWritesSuspended(true);
        find<QPushButton>(*page, "emFwc3Go3")->click(); QApplication::processEvents();
        homeGo->click(); configPlus->click(); configMinus->click(); QApplication::processEvents();
        check(motions() == 12, "UI test write barrier blocks device and home motion commands");
        homeStop->click(); QApplication::processEvents();
        check(stops(0) == 2 && stops(1) == 2 && stops(2) == 2, "write barrier also blocks home stop");
        VaporView::setSettingsWritesSuspended(false);
        QTimer::singleShot(0, [] { auto *box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); check(box, "continuous confirmation appears"); box->button(QMessageBox::Yes)->click(); });
        find<QPushButton>(*page, "emFwc3Forward1")->click();
        until("continuous motion starts", [&] { return page->session()->state().continuousMotion && !page->session()->state().busy; });
        check(homePosition->text() == QStringLiteral("读取已暂停") &&
              find<QLabel>(*page, "emFwc3Position1")->text() == QStringLiteral("读取已暂停"),
              "both panels explain why angle feedback pauses during continuous motion");
        check(!homeGo->isEnabled() && !configPlus->isEnabled() && homeStop->isEnabled() &&
              !find<QPushButton>(*page, "emFwc3ApplySpeed")->isEnabled() &&
              find<QPushButton>(*page, "emFwc3Stop1")->isEnabled(),
              "continuous motion keeps stop controls available and blocks interrupting commands");
        homeStop->click();
        until("stopping restores feedback and controls", [&] {
            return !page->session()->state().continuousMotion && !page->session()->state().busy &&
                   homePosition->text() == QStringLiteral("10.000°") && homeGo->isEnabled();
        });
        QTimer::singleShot(0, [] { auto *box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); check(box, "home homing confirmation appears"); box->button(QMessageBox::Yes)->click(); });
        homeHome->click();
        until("home card homing reaches the selected channel", [&] { return homePosition->text() == QStringLiteral("0.000°") && !page->session()->state().busy; });
        QTimer::singleShot(0, [] { auto *box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()); check(box, "home continuous confirmation appears"); box->button(QMessageBox::Yes)->click(); });
        configReverse->click();
        until("home reverse continuous motion starts", [&] { return page->session()->state().continuousMotion && !page->session()->state().busy; });
        check(!configForward->isEnabled() && !homeHome->isEnabled() && homeStop->isEnabled() && homeAction->isEnabled(),
              "home continuous motion retains stop and disconnect without enabling other motion");
        homeStop->click();
        until("home stop ends continuous motion", [&] { return !page->session()->state().continuousMotion && !page->session()->state().busy; });
        homeAction->click();
        check(homeAction->property("state") == QStringLiteral("connecting") && !overviewMotionAction->isEnabled(),
              "disconnect also animates both motor actions");
        until("disconnect completes", [&] { return !page->session()->state().connected && !page->session()->state().busy && homeAction->isEnabled(); });
        check(homeAction->property("state") == QStringLiteral("disconnected") && homePort->isEnabled() &&
              !overviewMotionStatus->property("connected").toBool(), "home disconnect restores shared connection controls");
        check(find<QLabel>(*page, "emFwc3Position3")->text() == QStringLiteral("—"), "disconnection clears position readbacks");
        check(!homeStop->isEnabled() && homeConnection->text() == QStringLiteral("未连接"), "disconnection updates home status and disables stop");
        check(!homeGo->isEnabled() && !configMinus->isEnabled() && !configPlus->isEnabled(),
              "disconnection disables home motion actions");
        for (int i = 0; i < 3; ++i) {
            homeSelector->setCurrentIndex(i); QApplication::processEvents();
            check(homePosition->text() == QStringLiteral("—"), "disconnection clears every selected channel readback");
        }
        overviewMotionAction->click();
        until("overview action connects the motor", [&] { return page->session()->state().connected && homeAction->isEnabled(); });
        const auto closeDelay = reinterpret_cast<void(*)(int)>(fake.resolve("testCloseDelay"));
        check(closeDelay, "SDK close delay control exists"); closeDelay(1800);
        find<QPushButton>(*page, "emFwc3Disconnect")->click();
        check(homeAction->property("state") == QStringLiteral("connecting"), "configuration action shares the home transition");
        transitionTimer.restart();
        while (transitionTimer.elapsed() < 1200) { QApplication::processEvents(); QThread::msleep(10); }
        check(page->session()->state().busy && !homeAction->isEnabled() &&
              homeAction->property("state") == QStringLiteral("connecting") &&
              overviewMotionAction->property("state") == QStringLiteral("connecting"),
              "slow disconnect keeps both icons animating after the minimum transition time");
        until("configuration disconnect updates both home actions", [&] { return !page->session()->state().connected && homeAction->isEnabled() && overviewMotionAction->isEnabled(); });
        closeDelay(0);
        homeSelector->setCurrentIndex(0); selector->setCurrentIndex(0);
        page->setTargetAngle(0, 17.25); page->setStepAngle(0, 2.5);
        const QString originalPort = page->portName();
        const int originalSpeed = find<QSpinBox>(*page, "emFwc3Speed")->value();
        auto *uiMode = window.findChild<QAction *>(QStringLiteral("uiTestModeAction"));
        check(uiMode, "application UI test mode action exists");
        reset();
        uiMode->trigger(); QApplication::processEvents();
        check(page->session()->isUiTestMode() && page->session()->state().connected &&
              homeConnection->text().contains(QStringLiteral("模拟")) && homeGo->isEnabled(),
              "application UI test mode populates and enables both motor panels");
        homeTarget->setValue(72.5); homeGo->click();
        check(page->session()->state().positions[0] == 72.5, "home positioning works in simulation");
        const int targetLeft = homeTarget->x();
        const int positionWidth = homePosition->width();
        for (double angle : {-1000000.0, 0.0, 999999.999}) {
            homeTarget->setValue(angle); homeGo->click(); QApplication::processEvents();
            check(homeTarget->x() == targetLeft && homePosition->width() == positionWidth,
                  "angle changes preserve reserved feedback width and following field positions");
        }
        homeHome->click();
        check(page->session()->state().positions[0] == 0, "home simulation resets its angle without a hardware confirmation");
        find<QPushButton>(*page, "emFwc3Plus1")->click();
        check(page->session()->state().positions[0] == 2.5, "configuration relative motion is simulated");
        configForward->click();
        until("simulated continuous motion advances", [&] { return page->session()->state().positions[0] > 2.5; });
        homeStop->click();
        check(!page->session()->state().continuousMotion, "home stop halts simulated continuous motion");
        find<QSpinBox>(*page, "emFwc3Speed")->setValue(75);
        find<QPushButton>(*page, "emFwc3ApplySpeed")->click();
        check(page->session()->state().speed == 75, "simulation applies and reads back speed");
        page->session()->setUiTestScenario(true, false);
        check(!page->session()->state().valid[0], "failure simulation invalidates motor feedback");
        page->session()->setUiTestScenario(false, false);
        find<QPushButton>(*page, "emFwc3Disconnect")->click();
        check(!page->session()->state().connected, "simulation disconnect does not use the SDK");
        connect->click();
        check(page->session()->state().connected, "simulation reconnect restores motor controls");
        check(motions() == 0 && cemFpmCount() == 0 && stops(0) == 0 && saves() == 0,
              "UI test operations never reach the SDK double");
        uiMode->trigger(); QApplication::processEvents();
        check(!page->session()->isUiTestMode() && !page->session()->state().connected &&
              page->portName() == originalPort && page->targetAngle(0) == 17.25 &&
              page->stepAngle(0) == 2.5 && find<QSpinBox>(*page, "emFwc3Speed")->value() == originalSpeed,
              "leaving UI test restores motor settings and disconnects the simulated session");
        window.close();
    }
    {
        QWidget host; auto *hostLayout = new QVBoxLayout(&host);
        auto *page = new MotionControlPage(&host, QString::fromLocal8Bit(argv[1]));
        hostLayout->addWidget(page); hostLayout->addStretch(); host.resize(1200, 1100); host.show(); QApplication::processEvents();
        for (bool english : {false, true}) for (bool dark : {false, true}) for (int scale : {100, 130}) {
            QFont font = app.font(); font.setPointSizeF(10 * scale / 100.0); host.setFont(font);
            page->setTheme(dark, scale); page->setLanguage(english);
            check(find<QComboBox>(*page, "emFwc3ChannelSelector")->isHidden(), "theme and language changes never reveal the channel selector");
            for (int width : {1200, 1000, 800, 600}) {
                host.resize(width, 1100); QApplication::processEvents();
                check(host.width() >= width, "window honors the requested width or its content minimum");
                auto *port = find<QComboBox>(*page, "emFwc3Port");
                check(port->width() >= qRound(120 * scale / 100.0) && port->width() <= qRound(200 * scale / 100.0) &&
                      port->lineEdit()->contentsRect().width() >= port->fontMetrics().horizontalAdvance(QStringLiteral("未选择串口")) + 4,
                      "compact selector scales and fits the full port placeholder");
                const auto bounds = [page](QWidget *widget) {
                    return QRect(widget->mapTo(page, QPoint(0, 0)), widget->size());
                };
                const auto sameRow = [&](QWidget *a, QWidget *b) {
                    return bounds(a).top() <= bounds(b).bottom() && bounds(b).top() <= bounds(a).bottom() && !bounds(a).intersects(bounds(b));
                };
                auto *connection = find<QLabel>(*page, "emFwc3ConnectionState");
                check(connection->text().contains(QStringLiteral("CEM-FPM")) &&
                          connection->height() >= connection->fontMetrics().height(),
                      "motor model and connection state fit in the connection row");
                auto *refresh = find<QPushButton>(*page, "emFwc3RefreshPorts");
                auto *connectButton = find<QPushButton>(*page, "emFwc3Connect");
                auto *disconnectButton = find<QPushButton>(*page, "emFwc3Disconnect");
                check(sameRow(port, refresh) && bounds(port).right() < bounds(refresh).left() &&
                      bounds(port).bottom() < bounds(connectButton).top() &&
                      sameRow(connectButton, disconnectButton) && sameRow(disconnectButton, connection) &&
                      bounds(connectButton).right() < bounds(disconnectButton).left() &&
                      bounds(disconnectButton).right() < bounds(connection).left() &&
                      bounds(connection).right() > bounds(refresh).right() &&
                      refresh->width() >= refresh->sizeHint().width() && bounds(refresh).left() - bounds(port).right() <= 10,
                      "port and refresh sit above connect, disconnect and right-aligned state");
                for (int channel = 1; channel <= 3; ++channel) {
                    find<QComboBox>(*page, "emFwc3ChannelSelector")->setCurrentIndex(channel - 1);
                    {
                        QApplication::processEvents(); checkCardGeometry(*page);
                        auto *area = page->findChild<QWidget*>(QStringLiteral("emFwc3ContinuousArea%1").arg(channel));
                        auto *body = page->findChild<QWidget*>(QStringLiteral("emFwc3ContinuousBody%1").arg(channel));
                        check(!body->isHidden() && !page->findChild<QCheckBox*>(QStringLiteral("emFwc3ContinuousToggle%1").arg(channel)),
                              "continuous controls stay visible without a checkbox");
                        const auto named = [&](const QString& name) {
                            auto *widget = page->findChild<QWidget*>(name);
                            check(widget != nullptr, "motion control exists");
                            return widget;
                        };
                        const QString suffix = QString::number(channel);
                        auto *position = named(QStringLiteral("emFwc3Position") + suffix);
                        auto *target = named(QStringLiteral("emFwc3Target") + suffix);
                        auto *go = named(QStringLiteral("emFwc3Go") + suffix);
                        auto *step = named(QStringLiteral("emFwc3Step") + suffix);
                        auto *home = named(QStringLiteral("emFwc3Home") + suffix);
                        auto *speed = named(QStringLiteral("emFwc3Speed"));
                        auto *save = named(QStringLiteral("emFwc3SavePosition"));
                        for (auto *widget : {position, target, go, step, home, area, speed, save})
                            check(page->rect().contains(bounds(widget)), "motion controls stay within the card at wide and narrow widths");
                        check(sameRow(position, target) && sameRow(target, go) &&
                                  bounds(position).right() < bounds(target).left() && bounds(target).right() < bounds(go).left(),
                              "current angle, target input and move button share one row");
                        if (width == 1200 && scale == 100 && !english) {
                            auto *stop = named(QStringLiteral("emFwc3Stop") + suffix);
                            check(sameRow(home, stop) && sameRow(stop, area), "home, stop and continuous controls share a row");
                        }
                    }
                }

            }
        }
        page->setLanguage(false); page->setTheme(false, 100); host.setFont(app.font()); host.resize(1200, 1100);
        QApplication::processEvents(); host.close();
    }
    qInstallMessageHandler(previousMessageHandler);
    check(titleBarSizeWarnings == 0, "motion card title bars do not exceed Qt's maximum widget size");
    std::cout << "PASS: embedded motion card, channel selection, FPGA switching, commands and compact layout\n";
}
