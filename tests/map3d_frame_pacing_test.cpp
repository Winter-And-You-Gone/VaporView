#include "test_settings_sandbox.h"
#include "map3d/OsgEarthViewWidget.h"

#include <QApplication>
#include <QHideEvent>
#include <QShowEvent>
#include <QWindowStateChangeEvent>
#include <osgViewer/Viewer>
#include <cstdio>
#include <cstdlib>

namespace VaporView::Map3D {
namespace {

void require(bool ok, const char* message)
{
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(EXIT_FAILURE);
}

void checkFrameDelays()
{
    OsgEarthViewWidget::FramePacingState pacing;
    const auto frame = [&pacing](double cost) { return pacing.nextDelayMs(false, true, true, cost); };
    require(frame(5) == 16, "normal tier");
    require(frame(17) == 16 && frame(16) == 16, "isolated normal-tier spike");
    require(frame(17) == 16 && frame(17) == 33, "two moderate frames");
    require(frame(33) == 33 && frame(33) == 50, "two heavy frames");
    require(frame(10) == 50 && frame(24) == 50, "single recovery frame and strict threshold");
    for (int i = 0; i < 3; ++i) require(frame(23) == 50, "heavy recovery too early");
    require(frame(23) == 33, "four frames below 24");
    require(frame(11) == 33 && frame(12) == 33, "medium recovery streak interrupted");
    for (int i = 0; i < 3; ++i) require(frame(11) == 33, "medium recovery too early");
    require(frame(11) == 16, "four frames below 12");
    require(frame(40) == 16 && frame(40) == 50, "direct jump to heavy tier");
    require(pacing.nextDelayMs(false, true, false, 40) == 100, "active and idle");
    require(pacing.nextDelayMs(false, false, true, 1) == 100, "inactive and busy");
    require(pacing.nextDelayMs(false, false, true, 60) == 100, "inactive under heavy load");
    require(pacing.nextDelayMs(false, false, false, 1) == 250, "inactive and idle");
    require(pacing.nextDelayMs(true, true, true, 40) < 0, "paused active host");
    require(pacing.nextDelayMs(true, false, true, 40) < 0, "paused inactive host");
}

// Deliver window events through the installed event filters without mapping a
// native surface or letting the platform compositor propagate spontaneous paints.
class HeadlessHost final : public QWidget {
    bool event(QEvent* event) override
    {
        switch (event->type())
        {
        case QEvent::Hide:
        case QEvent::Show:
        case QEvent::WindowStateChange:
        case QEvent::WindowActivate:
        case QEvent::WindowDeactivate:
            return true;
        default:
            return QWidget::event(event);
        }
    }
};

} // namespace

struct Map3DFramePacingTest {
    static void checkWidget()
    {
        HeadlessHost originalHost;
        HeadlessHost host;
        OsgEarthViewWidget view(&originalHost, true);
        view.setParent(&host);
        require(view.watched_window_ == &host, "reparent installs the new host filter");
        // Exercise the running widget's scheduling paths without initializing OSG or GL.
        view.setUpdatesEnabled(false);
        view.setAttribute(Qt::WA_WState_Visible);
        host.setAttribute(Qt::WA_WState_Visible);
        checkPausedPaint(view);
        view.rendering_started_ = true;
        QShowEvent show;
        QApplication::sendEvent(&host, &show);
        require(!view.isRenderPaused() && view.currentFrameTimerIntervalMs() == 0, "initial wake");

        QHideEvent hide;
        QApplication::sendEvent(&originalHost, &hide);
        require(view.currentFrameTimerIntervalMs() == 0, "old host cannot stop timer");
        view.frame_pending_presentation_ = true;
        host.setAttribute(Qt::WA_WState_Visible, false);
        QApplication::sendEvent(&host, &hide);
        checkPausedPaint(view);

        std::vector<Geo::NavSample> samples(50);
        int index = 0;
        for (auto& sample : samples)
        {
            sample.recordTimestampUs = ++index;
            sample.nedNM = static_cast<double>(index);
            sample.nedEM = 0.0;
            sample.nedDM = 0.0;
        }
        const quint64 before = view.renderUpdateRequestCount();
        const auto beforeHiddenAppend = view.last_update_clock_;
        view.appendNavigationSamples({});
        require(view.renderUpdateRequestCount() == before, "empty batch does no work");
        view.appendNavigationSamples(samples);
        require(view.sampleCount() == 50 && view.visibleSampleCount() == 50, "all 50 points retained");
        require(view.renderUpdateRequestCount() == before + 1, "one render request for 50 points");
        require(view.latestRawSample()->recordTimestampUs == 50, "last navigation fix retained");
        for (std::size_t i = 0; i < samples.size(); ++i)
            require(view.raw_samples_[i].navigation.recordTimestampUs == samples[i].recordTimestampUs,
                    "batch preserves sample order");
        require(view.pending_update_on_resume_ && view.last_update_clock_ == beforeHiddenAppend
                    && view.currentFrameTimerIntervalMs() < 0,
                "hidden append only marks pending work");

        host.setAttribute(Qt::WA_WState_Visible);
        QApplication::sendEvent(&host, &show);
        require(!view.pending_update_on_resume_ && view.currentFrameTimerIntervalMs() == 0,
                "show wakes the dirty view");
        QEvent deactivate(QEvent::WindowDeactivate);
        QApplication::sendEvent(&host, &deactivate);
        require(view.currentFrameTimerIntervalMs() == 100, "deactivation replaces short timer");
        require(!view.isHostWindowActive(), "offscreen host is inactive");
        view.frameTimer_.start(250);
        view.last_update_clock_.start();
        const auto previous = view.last_update_clock_;
        view.appendNavigationSample(samples.front());
        require(view.last_update_clock_ == previous && view.currentFrameTimerIntervalMs() > 0
                    && view.currentFrameTimerIntervalMs() <= 100,
                "a live fix shortens idle timer without posting an immediate draw");
        require(view.sampleCount() == 51, "inactive throttling retains the new fix");
        QEvent activate(QEvent::WindowActivate);
        QApplication::sendEvent(&host, &activate);
        require(view.currentFrameTimerIntervalMs() == 0, "activation wakes immediately");

        view.frame_pending_presentation_ = true;
        host.overrideWindowState(Qt::WindowMinimized);
        QWindowStateChangeEvent minimize(Qt::WindowNoState);
        QApplication::sendEvent(&host, &minimize);
        checkPausedPaint(view);
        host.overrideWindowState(Qt::WindowNoState);
        QWindowStateChangeEvent restore(Qt::WindowMinimized);
        QApplication::sendEvent(&host, &restore);
        require(!view.isRenderPaused() && view.currentFrameTimerIntervalMs() == 0,
                "restore restarts timer");
        // Count traversals without asking the headless host for an OpenGL context.
        struct CountingViewer final : osgViewer::Viewer {
            // paintGL updates the imagery between the update and render traversals.
            void renderingTraversals() override { ++frames; }
            int frames = 0;
        };
        auto viewer = std::make_unique<CountingViewer>();
        auto& counter = *viewer;
        view.viewer_ = std::move(viewer);
        view.initialized_ = true;
        require(!view.isHostWindowActive(), "restored host is inactive");
        view.paintGL();
        view.paintGL();
        require(counter.frames == 2, "both explicit paints traverse the inactive view");
        view.shutdown();
        QApplication::sendEvent(&host, &show);
        require(!view.watched_window_ && view.currentFrameTimerIntervalMs() < 0, "shutdown detaches");
        checkPausedPaint(view);
        view.setAttribute(Qt::WA_WState_Visible, false);
        host.setAttribute(Qt::WA_WState_Visible, false);
    }

    static void checkPausedPaint(OsgEarthViewWidget& view)
    {
        require(view.isRenderPaused() && !view.frame_pending_presentation_, "host pauses rendering");
        view.paintGL();
        view.frameSwapped();
        require(!view.initialized_ && !view.viewer_ && !view.frame_pending_presentation_
                    && view.currentFrameTimerIntervalMs() < 0,
                "late paint and swap cannot draw or rearm the paused timer");
    }
};

} // namespace VaporView::Map3D

int main(int argc, char** argv)
{
    qputenv("VAPORVIEW_MAP3D_HEADLESS_TEST", "1");
    QApplication app(argc, argv);
    VaporView::Map3D::checkFrameDelays();
    VaporView::Map3D::Map3DFramePacingTest::checkWidget();
    return EXIT_SUCCESS;
}
