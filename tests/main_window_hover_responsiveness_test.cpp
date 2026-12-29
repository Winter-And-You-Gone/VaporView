#include "test_settings_sandbox.h"
#include "ground/main/GroundMainWindowSupport.h"
#include "ground/main/MainWindow.h"
#include "shared/diagnostics/UiStallTracer.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCursor>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEventLoop>
#include <QMenu>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QScreen>
#include <QToolButton>
#include <cstdio>
#include <stdexcept>

namespace
{
using namespace VaporView::Ground::MainSupport;
using VaporView::Diagnostics::UiStallTracer;

void require(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Predicate>
void waitFor(Predicate ready, const char *message)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 2000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    require(ready(), message);
}

void sendEventOfType(QObject *receiver, QEvent::Type type)
{
    QEvent event(type);
    QCoreApplication::sendEvent(receiver, &event);
}

void sendPointer(QWidget& target, const QPoint& global, bool enter = false)
{
    const QPoint local = target.mapFromGlobal(global);
    const QPoint scene = target.window()->mapFromGlobal(global);
    if (enter)
    {
        QEnterEvent event(local, scene, global);
        QCoreApplication::sendEvent(&target, &event);
        return;
    }
    QMouseEvent event(QEvent::MouseMove, local, scene, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &event);
}

QPoint placeCursor(QWidget& target, const QPoint& local)
{
    const QPoint requested = target.mapToGlobal(local);
    QCursor::setPos(requested);
    const QPoint actual = QCursor::pos();
    // A private Windows desktop may deny cursor warps. Align the real window with
    // its stationary pointer so queued callbacks still use the actual desktop hit.
    if (actual != requested)
        target.window()->move(target.window()->pos() + actual - requested);
    require(target.mapToGlobal(local) == QCursor::pos(), "could not align window and cursor");
    return QCursor::pos();
}

void flushHover(MainWindow& main)
{
    QCoreApplication::sendPostedEvents(&main, QEvent::MetaCall);
}

class PaintProbe : public QWidget
{
public:
    int paints = 0;
    int updates = 0;
protected:
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::Paint) ++paints;
        if (event->type() == QEvent::UpdateRequest) ++updates;
        return QWidget::event(event);
    }
};

void checkUnchangedProperty()
{
    PaintProbe probe;
    probe.show();
    waitFor([&] { return probe.paints > 0; }, "paint probe was never exposed");
    for (bool enabled : {true, false})
    {
        const int before = probe.paints;
        setWidgetBooleanProperty(&probe, kTitleBarHoverProperty, enabled);
        QCoreApplication::sendPostedEvents(&probe, QEvent::UpdateRequest);
        require(probe.paints > before, "a changed property must repaint the visible probe");
        const int paints = probe.paints;
        const int updates = probe.updates;
        setWidgetBooleanProperty(&probe, kTitleBarHoverProperty, enabled);
        QCoreApplication::sendPostedEvents(&probe, QEvent::UpdateRequest);
        require(probe.paints == paints && probe.updates == updates, "unchanged property requested a repaint");
    }
}

void checkInputTiming(QWidget& title, const QPoint& point)
{
    UiStallTracer::enable(qApp, VaporViewTest::SettingsSandbox::directory->filePath("hover.json"));
    const auto cleanup = qScopeGuard([] { UiStallTracer::disableAndFlush(); });
    sendEventOfType(&title, QEvent::Leave);
    UiStallTracer::resetMetrics();
    sendPointer(title, point, true); // A measured change.
    sendPointer(title, point);       // Already highlighted.
    setWidgetBooleanProperty(&title, kTitleBarHoverProperty, false); // No input caused this change.
    sendEventOfType(&title, QEvent::Leave); // Already clear.
    setWidgetBooleanProperty(&title, kTitleBarHoverProperty, true);
    sendEventOfType(&title, QEvent::Leave); // The second measured change.
    const auto buckets = UiStallTracer::flushAndBuildSummary().value("buckets").toObject();
    const auto hover = buckets.value("map_closed").toObject().value("hover").toObject();
    require(hover.value("input_to_prop_ms").toObject().value("count").toInt(-1) == 2,
            "redundant move/leave supplied a timestamp to a later property change");
}

void checkWindow()
{
    MainWindow main;
    QToolButton edge(&main);
    edge.setProperty(kTitleBarHoverParticipantProperty, true);
    edge.setGeometry(0, 0, 40, 40);
    main.resize(main.minimumSize());
    main.move(main.screen()->availableGeometry().topLeft() + QPoint(32, 32));
    main.showNormal();
    edge.raise();
    main.raise();
    main.activateWindow();
    waitFor([&] { return main.isActiveWindow() && QApplication::applicationState() == Qt::ApplicationActive; },
            "main window did not activate");
    QCoreApplication::processEvents();

    auto *title = main.findChild<QToolButton *>("titleBarMenuButton");
    auto *logo = main.findChild<QWidget *>("customTitleLogo");
    QList<QWidget *> participants{logo};
    for (auto *button : main.findChildren<QToolButton *>())
        if (button->property(kTitleBarHoverParticipantProperty).toBool()) participants.append(button);
    QPushButton *side = nullptr;
    for (auto *button : main.findChildren<QPushButton *>("appSidebarButton"))
    {
        if (!button->property(kSidebarHoverParticipantProperty).toBool()) continue;
        participants.append(button);
        if (button->isVisible() && button->isEnabled()) side = button;
    }
    require(title && logo && side && participants.contains(title), "missing hover controls");
    auto checkOnly = [&](const QWidget *expected) {
        for (const QWidget *widget : participants)
        {
            const bool hovered = widget->property(kTitleBarHoverProperty).toBool() ||
                                 widget->property(kSidebarHoverProperty).toBool();
            require(hovered == (widget == expected), "unexpected or missing participant highlight");
        }
    };

    const QPoint initial = placeCursor(*title, title->rect().center());
    waitFor([&] { return QApplication::widgetAt(initial) == title; }, "title button is obscured");
    flushHover(main);
    main.testResetHoverSyncExecutionCount();
    for (int i = 0; i < 50; ++i)
        sendPointer(main, initial, i % 2 == 0);
    require(main.testHoverSyncExecutionCount() == 0, "anchor synchronized inline");
    flushHover(main);
    require(main.testHoverSyncExecutionCount() == 1, "50 anchor events must schedule exactly one sync");
    checkOnly(title);
    checkInputTiming(*title, initial);

    for (const QPoint local : {QPoint(7, 20), QPoint(20, 7), QPoint(8, 20), QPoint(20, 8)})
    {
        const QPoint global = placeCursor(edge, local);
        const bool interior = local.x() >= 8 && local.y() >= 8;
        sendPointer(edge, global, true);
        require(edge.property(kTitleBarHoverProperty).toBool() == interior, "incorrect direct resize-edge hit");
        sendPointer(main, global);
        flushHover(main);
        checkOnly(interior ? &edge : nullptr);
    }
    edge.hide();

    const QPoint logoPoint = placeCursor(*logo, logo->rect().center());
    sendPointer(main, logoPoint);
    flushHover(main);
    checkOnly(logo);
    sendEventOfType(&main, QEvent::ApplicationDeactivate);
    checkOnly(nullptr);
    sendEventOfType(&main, QEvent::ApplicationActivate);

    const QPoint point = placeCursor(*title, title->rect().center());
    QWidget sibling(&main);
    sibling.setGeometry(QRect(main.mapFromGlobal(point) - QPoint(10, 10), QSize(20, 20)));
    sibling.show();
    sibling.raise();
    require(QApplication::widgetAt(point) == &sibling, "sibling did not cover title button");
    sendPointer(main, point);
    flushHover(main);
    checkOnly(nullptr);
    sibling.hide();
    sendPointer(main, point);
    flushHover(main);
    checkOnly(title);
    title->click();
    auto *menu = main.findChild<QFrame *>("titleApplicationPanel");
    require(menu && menu->isVisible(), "title button did not open the application menu");
    menu->move(point - menu->rect().center());
    menu->raise();
    waitFor([&] { return QApplication::topLevelAt(point) == menu; }, "application menu did not cover button");
    flushHover(main);
    checkOnly(nullptr);
    sendPointer(*title, point, true);
    checkOnly(nullptr);
    menu->hide();

    title->click();
    auto *nested = main.findChild<QFrame *>("titleApplicationNestedPanel");
    require(nested && menu->isVisible(), "missing title menu hierarchy");
    nested->show();
    nested->activateWindow();
    waitFor([&] { return QApplication::activeWindow() == nested; }, "nested title menu did not activate");
    title->click();
    require(!menu->isVisible() && !nested->isVisible(), "title button did not close its menu hierarchy");
    waitFor([&] { return QApplication::activeWindow() == &main; }, "closing title menus lost activation");

    auto *filterMenu = main.findChild<QMenu *>("logFilterMenu");
    for (auto *button : main.findChildren<QToolButton *>("titleBarButton"))
    {
        if (button->toolTip() == QStringLiteral("日志视图") || button->toolTip() == QStringLiteral("Log view"))
        {
            button->click();
            break;
        }
    }
    require(filterMenu && filterMenu->isVisible(), "log filter popup did not open");
    filterMenu->hide();
    QCoreApplication::processEvents();
    auto *checked = side->group()->checkedButton();
    require(checked, "missing checked sidebar button");
    sendEventOfType(checked, QEvent::Leave);
    sendPointer(*checked, checked->mapToGlobal(checked->rect().center()), true);
    require(checked->property(kSidebarHoverProperty).toBool(), "sidebar enter after closing log filter was rejected");

    QWidget peer(nullptr, Qt::Window | Qt::FramelessWindowHint);
    peer.resize(40, 40);
    peer.move(point + QPoint(60, 60));
    peer.show();
    peer.raise();
    peer.activateWindow();
    waitFor([&] { return QApplication::activeWindow() == &peer && QApplication::topLevelAt(point) == &main; },
            "peer must be active with the title button uncovered");
    sendEventOfType(&main, QEvent::WindowDeactivate);
    flushHover(main);
    checkOnly(title);

    for (int i = 0; i < 100; ++i)
    {
        const QPoint target = placeCursor(*title, title->rect().center());
        sendPointer(*title, target, true);
        checkOnly(title);
        peer.move(target - peer.rect().center());
        peer.raise();
        require(QApplication::topLevelAt(target) == &peer, "peer did not cover stationary cursor");
        sendEventOfType(&main, QEvent::WindowDeactivate);
        flushHover(main);
        checkOnly(nullptr);
        sendPointer(*title, target, true);
        checkOnly(nullptr);

        peer.move(target + QPoint(60, 60));
        flushHover(main);
        checkOnly(title);
        const QPoint sidePoint = placeCursor(*side, side->rect().center());
        sendPointer(main, sidePoint);
        flushHover(main);
        checkOnly(side);
        sendPointer(main, sidePoint);
        QObject *receiver = (i % 2 == 0) ? static_cast<QObject *>(qApp) : &main;
        sendEventOfType(receiver, QEvent::ApplicationDeactivate);
        checkOnly(nullptr);
        sendPointer(*side, sidePoint, true);
        sendPointer(*logo, logo->mapToGlobal(logo->rect().center()), true);
        checkOnly(nullptr);
        const int before = main.testHoverSyncExecutionCount();
        flushHover(main);
        require(main.testHoverSyncExecutionCount() == before + 1, "missing pending sync after deactivation");
        checkOnly(nullptr);
        sendEventOfType(receiver, QEvent::ApplicationActivate);
        flushHover(main);
        checkOnly(side);
        const QPoint away = placeCursor(main, main.rect().center());
        sendPointer(main, away);
        flushHover(main);
        checkOnly(nullptr);
    }
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QSettings("VaporViewImprove", "MainWindow").setValue("font_scale_percent", 100);
    const auto restoreCursor = qScopeGuard([original = QCursor::pos()] { QCursor::setPos(original); });
    try
    {
        checkUnchangedProperty();
        checkWindow();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
