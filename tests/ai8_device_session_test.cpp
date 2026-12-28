#include "ground/devices/Ai8DeviceSession.h"
#include "ground/devices/RemoteSkyController.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>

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

bool waitForResult(QCoreApplication& app,
                   const QVector<VaporView::Ground::Devices::Ai8SessionResult>& results,
                   int timeoutMs = 1500)
{
    QElapsedTimer timer;
    timer.start();
    while (results.isEmpty() && timer.elapsed() < timeoutMs)
    {
        app.processEvents(QEventLoop::AllEvents, 20);
    }
    return !results.isEmpty();
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using namespace VaporView;
    using namespace VaporView::Ground::Devices;
    using Page = Ai8TemperatureControllerProtocol::Page;

    auto slowRead = std::make_shared<bool>(false);
    Ai8DeviceSession::LocalAdapter adapter;
    adapter.readPage = [slowRead](Page page,
                                  const Ai8TemperatureControllerProtocol::Selection& selection) {
        if (*slowRead)
        {
            QThread::msleep(80);
        }
        LocalAi8OperationResult result;
        result.success = true;
        result.data.page = page;
        result.data.selection = selection;
        result.data.channel.setpointC = 25.0;
        result.data.channel.proportionalBand = 7.5;
        if (selection.channel == 5) result.success = false;
        result.message = QStringLiteral("local read");
        return result;
    };
    adapter.writePage = [](const Ai8TemperatureControllerProtocol::PageData& requested) {
        LocalAi8OperationResult result;
        result.success = true;
        result.data = requested;
        result.message = QStringLiteral("local write");
        return result;
    };

    Ai8DeviceSession session(std::move(adapter), nullptr);
    session.setLocalAvailable(true, QStringLiteral("simulated local AI-8"));
    QVector<Ai8SessionResult> results;
    QObject::connect(&session, &Ai8DeviceSession::operationFinished,
                     [&results](const Ai8SessionResult& result) { results.push_back(result); });

    Ai8TemperatureControllerProtocol::Selection selection;
    selection.channel = 2;
    session.setTransportSupported(false, QStringLiteral("VLP1 parameter pages unsupported"));
    require(!session.operationsAvailable(), "FPGA transport disables AI8 parameter operations");
    session.readPage(Page::Channel, selection);
    require(waitForResult(app, results) && !results.back().success() && results.back().message.contains("VLP1"),
            "unsupported AI8 transport never invokes the successful serial adapter");
    results.clear(); session.setTransportSupported(true);
    require(session.operationsAvailable(), "Direct restores AI8 parameter capability");
    const quint64 readId = session.readPage(Page::Channel, selection);
    require(readId != 0 && waitForResult(app, results),
            "local session read completes asynchronously");
    require(results.back().request_id == readId && results.back().success() &&
                std::fabs(results.back().data.channel.setpointC - 25.0) < 0.001,
            "local session read returns structured page data");
    results.clear();

    using State = Ai8TemperatureControllerProtocol::ChannelControlState;
    Ai8TemperatureControllerProtocol::LiveData live;
    live.controlStates[4] = live.controlStates[5] = State::AutoTuning;
    session.observeControlStates(live);
    session.observeControlStates({});
    require(!session.operationPending(), "unknown status does not end tuning");
    session.readPage(Page::Channel, selection);
    live.controlStates[4] = live.controlStates[5] = State::ApidOutput;
    session.observeControlStates(live);
    session.observeControlStates(live);
    require(waitForResult(app, results) && results.front().tuning.observedMs < 0,
            "manual operation finishes before queued tuning reads");
    QElapsedTimer deadline;
    deadline.start();
    while (session.operationPending() && deadline.elapsed() < 1500) app.processEvents();
    require(results.size() == 3 && results[1].requested.selection.channel == 5 && !results[1].success() &&
            results[1].tuning.observedMs >= 0 && results[2].tuning.observedMs >= 0 && results[2].success() &&
            results[2].data.selection.channel == 6 && results[2].data.channel.proportionalBand == 7.5,
            "simultaneous exits read once each and a failed channel does not block the next");
    results.clear();
    live.controlStates[4] = State::AutoTuning;
    session.observeControlStates(live);
    session.setLocalAvailable(false);
    session.setLocalAvailable(true);
    live.controlStates[4] = State::ApidOutput;
    session.observeControlStates(live);
    require(!session.operationPending(), "reconnection cannot complete a prior tuning cycle");

    live.sampleTicksValid = true;
    live.detailedChannel = 6;
    live.controlRaw = 0;
    session.observeControlStates(live);
    live.detailedChannel = 5;
    live.controlRaw = 1;
    session.observeControlStates(live);
    require(!session.operationPending(), "cached APID state is not a fresh exit");
    live.detailedChannel = 6;
    live.controlRaw = 2;
    session.observeControlStates(live);
    require(waitForResult(app, results) && results.front().tuning.stopped && results.front().data.selection.channel == 6,
            "stop is distinguished from an APID transition");
    results.clear();

    Ai8TemperatureControllerProtocol::PageData writeData = results.isEmpty()
        ? Ai8TemperatureControllerProtocol::PageData{}
        : results.back().data;
    writeData.page = Page::Channel;
    writeData.selection = selection;
    writeData.channel.setpointC = 31.5;
    const quint64 writeId = session.writePage(writeData);
    require(writeId != 0 && waitForResult(app, results) && results.back().success() &&
                std::fabs(results.back().data.channel.setpointC - 31.5) < 0.001,
            "local session write returns read-back page data");
    results.clear();

    writeData.page = Page::InputGroup;
    writeData.input.measurementOffset = -2.3;
    writeData.writeFields = Ai8TemperatureControllerProtocol::writeFieldBit(
        Ai8TemperatureControllerProtocol::WriteField::MeasurementOffset);
    require(session.writePage(writeData) && waitForResult(app, results) && results.back().success(),
            "input offset write completes");
    Ai8TemperatureControllerProtocol::PageData cached;
    auto capture = QObject::connect(&session, &Ai8DeviceSession::pageDataAvailable,
                                    [&](const auto& data) { cached = data; });
    session.activatePage(Page::Channel, selection);
    require(cached.page == Page::Channel && cached.selection.channel == 2 &&
            cached.channel.measurementOffset == -2.3 && cached.channel.setpointC == 31.5,
            "returning to channel page preserves confirmed offset and setpoint");
    QObject::disconnect(capture);
    results.clear();

    const quint64 resetId = session.restoreFactoryDefaults(Page::Channel, selection);
    require(resetId != 0 && waitForResult(app, results) &&
                results.back().outcome == Ai8OperationOutcome::Unsupported,
            "local factory reset reports explicit unsupported outcome");
    results.clear();

    session.setBackend(Ai8Backend::Remote);
    session.setRemoteAvailable(true, QStringLiteral("simulated remote AI-8"));
    const quint64 remoteId = session.readPage(Page::Channel, selection);
    require(remoteId != 0 && waitForResult(app, results) &&
                results.back().outcome == Ai8OperationOutcome::Disconnected,
            "remote session without an open controller reports disconnected");
    results.clear();

    session.setBackend(Ai8Backend::Local);
    session.setLocalAvailable(true, QStringLiteral("simulated local AI-8"));
    *slowRead = true;
    const quint64 staleId = session.readPage(Page::Channel, selection);
    require(staleId != 0, "slow local session read starts");
    session.setBackend(Ai8Backend::Remote);
    require(!results.isEmpty() && results.back().request_id == staleId &&
                results.back().outcome == Ai8OperationOutcome::Disconnected,
            "backend switch completes the active request as disconnected");
    const int resultCountAfterSwitch = results.size();
    QThread::msleep(120);
    app.processEvents(QEventLoop::AllEvents, 50);
    require(results.size() == resultCountAfterSwitch,
            "stale local completion is ignored after backend generation changes");

    QTcpServer timeoutServer;
    require(timeoutServer.listen(QHostAddress::LocalHost),
            "timeout server listens on localhost");
    QTcpSocket *timeoutSocket = nullptr;
    QObject::connect(&timeoutServer, &QTcpServer::newConnection, [&]() {
        timeoutSocket = timeoutServer.nextPendingConnection();
    });
    RemoteSkyController remoteController;
    Ai8DeviceSession remoteSession({}, &remoteController);
    remoteSession.setBackend(Ai8Backend::Remote);
    remoteSession.setRemoteAvailable(true, QStringLiteral("simulated remote AI-8"));
    QVector<Ai8SessionResult> timeoutResults;
    QObject::connect(&remoteSession, &Ai8DeviceSession::operationFinished,
                     [&timeoutResults](const Ai8SessionResult& result) {
                         timeoutResults.push_back(result);
                     });
    require(remoteController.openTcp(QStringLiteral("127.0.0.1"), timeoutServer.serverPort()),
            "remote timeout controller opens TCP link");
    QElapsedTimer linkTimer;
    linkTimer.start();
    while ((!remoteController.isOpen() || timeoutSocket == nullptr) && linkTimer.elapsed() < 3000)
    {
        app.processEvents(QEventLoop::AllEvents, 20);
    }
    require(remoteController.isOpen() && timeoutSocket != nullptr,
            "remote timeout TCP link is established");
    const quint64 timeoutId = remoteSession.readPage(Page::Channel, selection);
    require(timeoutId != 0 && waitForResult(app, timeoutResults, 5000) &&
                timeoutResults.back().request_id == timeoutId &&
                timeoutResults.back().outcome == Ai8OperationOutcome::Timeout,
            "remote operation reports timeout when Sky returns no response");
    remoteController.close();
    timeoutServer.close();
    if (timeoutSocket)
    {
        timeoutSocket->deleteLater();
    }

    std::cout << "ai8_device_session_test passed\n";
    return 0;
}
