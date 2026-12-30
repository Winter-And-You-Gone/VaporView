#include "first_frame_layout.h"
#include "ground/wave/FpgaTrendPeak.h"
#include "test_settings_sandbox.h"
#include "plot_axis_checks.h"
#include "ground/devices/LocalConnectionCoordinator.h"
#include "ground/wave/TcpWavePanel.h"
#include "ground/wave/WaterProfileAccumulator.h"
#include <cmath>
#include "shared/theme/AppTheme.h"
#include "shared/theme/TopLevelCardStyle.h"
#include <QScrollArea>
#include <QScrollBar>
#include <QWheelEvent>
#include <QMouseEvent>
#include "ground/widgets/SegmentedSwitchButton.h"
#include "LogService.h"
#include "shared/theme/SingleLevelPopupMenu.h"
#include "shared/theme/SingleLevelPopupComboBox.h"

#include <QAbstractButton>
#include <QApplication>
#include <QAction>
#include <QComboBox>
#include <QByteArray>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QHostAddress>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QLayout>
#include <QPointer>
#include <QPushButton>
#include <QPixmap>
#include <QSettings>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QVector>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <vector>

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

template <typename Predicate>
bool waitUntil(Predicate predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (predicate())
        {
            return true;
        }
    }
    return predicate();
}

QByteArray encodeValues(const std::vector<float>& values, VaporView::TcpFloatEncoding encoding)
{
    QByteArray payload;
    payload.reserve(static_cast<int>(values.size() * sizeof(float)));
    for (float value : values)
    {
        quint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const char little[4] = {
            static_cast<char>(bits & 0xFFu),
            static_cast<char>((bits >> 8) & 0xFFu),
            static_cast<char>((bits >> 16) & 0xFFu),
            static_cast<char>((bits >> 24) & 0xFFu),
        };
        const char big[4] = {little[3], little[2], little[1], little[0]};
        const char wordSwapped[4] = {little[0], little[1], little[3], little[2]};
        switch (encoding)
        {
        case VaporView::TcpFloatEncoding::LittleEndian:
            payload.append(little, sizeof(little));
            break;
        case VaporView::TcpFloatEncoding::BigEndian:
            payload.append(big, sizeof(big));
            break;
        case VaporView::TcpFloatEncoding::WordSwappedLittleEndian:
            payload.append(wordSwapped, sizeof(wordSwapped));
            break;
        case VaporView::TcpFloatEncoding::Unknown:
        default:
            payload.append(little, sizeof(little));
            break;
        }
    }
    return payload;
}

std::vector<float> sawtoothRawValues(int count)
{
    std::vector<float> values;
    values.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
    {
        const int phase = i % 80;
        values.push_back(static_cast<float>((static_cast<double>(phase) / 79.0) * 2.0 - 1.0));
    }
    return values;
}

std::vector<float> smoothHarmonicValues(int count)
{
    std::vector<float> values;
    values.reserve(static_cast<size_t>(count));
    const double center = count * 0.45;
    const double width = count * 0.08;
    for (int i = 0; i < count; ++i)
    {
        const double x = static_cast<double>(i) / std::max(1, count - 1);
        const double distance = (static_cast<double>(i) - center) / width;
        const double peak = std::exp(-distance * distance);
        values.push_back(static_cast<float>(0.08 * std::sin(2.0 * 3.14159265358979323846 * x) + peak));
    }
    return values;
}

QByteArray lengthPrefixedFrame(const QByteArray& payload)
{
    QByteArray frame(4, '\0');
    qToLittleEndian<qint32>(payload.size(), reinterpret_cast<uchar*>(frame.data()));
    frame.append(payload);
    return frame;
}

const VaporView::LogRecord *findRecord(const std::vector<VaporView::LogRecord>& records,
                                       const QString& event)
{
    for (const VaporView::LogRecord& record : records)
    {
        if (record.fields.value(QStringLiteral("event")).toString() == event)
        {
            return &record;
        }
    }
    return nullptr;
}

void requireTcpLog(const VaporView::LogRecord *record,
                   VaporView::LogLevel level,
                   const QString& event,
                   const QString& visibility)
{
    require(record != nullptr, "expected structured TCP wave log record");
    require(record->level == level, "TCP wave log level");
    require(record->source == QStringLiteral("Ground"), "TCP wave log source");
    require(record->category == QStringLiteral("telemetry.wave.tcp"), "TCP wave log category");
    require(record->fields.value(QStringLiteral("event")).toString() == event, "TCP wave log event");
    require(record->fields.value(QStringLiteral("ui_visibility")).toString() == visibility,
            "TCP wave log ui visibility");
    const bool containsChineseText =
        std::any_of(record->message.cbegin(), record->message.cend(), [](QChar ch) {
            return ch.unicode() > 0x7f;
        });
    require(!record->message.isEmpty() && containsChineseText,
            "TCP wave log message is Chinese");
}

void testInvalidPortPublishesStructuredWarning()
{
    QTemporaryDir logDir;
    require(logDir.isValid(), "invalid-port log directory");
    VaporView::LogService service(QStringLiteral("TcpWavePanelInvalidPortTest"), nullptr, logDir.path());
    std::vector<VaporView::LogRecord> records;
    QObject::connect(&service, &VaporView::LogService::recordPublished,
                     &service,
                     [&](const VaporView::LogRecord& record) { records.push_back(record); },
                     Qt::DirectConnection);

    TcpWavePanel panel;
    panel.testSetConnectionEndpoint(QStringLiteral("127.0.0.1"), QStringLiteral("70000"));
    panel.toggleConnection();

    const VaporView::LogRecord *record =
        findRecord(records, QStringLiteral("tcp_wave_connection_rejected_invalid_port"));
    requireTcpLog(record,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("tcp_wave_connection_rejected_invalid_port"),
                  QStringLiteral("attention"));
    require(record->fields.value(QStringLiteral("reason_code")).toString() == QStringLiteral("INVALID_PORT"),
            "invalid port reason_code");
    require(record->fields.value(QStringLiteral("input_value")).toString() == QStringLiteral("70000"),
            "invalid port preserves input value");
}

void testSocketLifecyclePublishesStructuredLogs()
{
    QTemporaryDir logDir;
    require(logDir.isValid(), "socket log directory");
    VaporView::LogService service(QStringLiteral("TcpWavePanelSocketTest"), nullptr, logDir.path());
    std::vector<VaporView::LogRecord> records;
    QObject::connect(&service, &VaporView::LogService::recordPublished,
                     &service,
                     [&](const VaporView::LogRecord& record) { records.push_back(record); },
                     Qt::DirectConnection);

    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "test server listen");
    TcpWavePanel panel;
    panel.testSetConnectionEndpoint(QStringLiteral("127.0.0.1"), QString::number(server.serverPort()));
    panel.toggleConnection();
    require(waitUntil([&]() { return server.hasPendingConnections(); }), "test server accepts TCP wave client");
    QTcpSocket *accepted = server.nextPendingConnection();
    require(accepted != nullptr, "accepted socket");
    require(waitUntil([&]() {
        return findRecord(records, QStringLiteral("tcp_wave_connected")) != nullptr;
    }), "connect success log observed");

    requireTcpLog(findRecord(records, QStringLiteral("tcp_wave_connection_started")),
                  VaporView::LogLevel::Info,
                  QStringLiteral("tcp_wave_connection_started"),
                  QStringLiteral("details"));
    requireTcpLog(findRecord(records, QStringLiteral("tcp_wave_connected")),
                  VaporView::LogLevel::Info,
                  QStringLiteral("tcp_wave_connected"),
                  QStringLiteral("details"));

    QByteArray backlogBytes(5 * 1024 * 1024, '\0');
    qToLittleEndian<qint32>(8 * 1024 * 1024,
                            reinterpret_cast<uchar*>(backlogBytes.data()));
    panel.testFeedReadyReadBytes(backlogBytes);
    require(findRecord(records, QStringLiteral("tcp_wave_receive_backlog")) != nullptr,
            "receive backlog warning log observed");
    const VaporView::LogRecord *backlog =
        findRecord(records, QStringLiteral("tcp_wave_receive_backlog"));
    requireTcpLog(backlog,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("tcp_wave_receive_backlog"),
                  QStringLiteral("attention"));
    require(backlog->fields.value(QStringLiteral("ui_dedupe_key")).toString() ==
                QStringLiteral("tcp_wave:receive_backlog"),
            "receive backlog has stable ui_dedupe_key");

    accepted->disconnectFromHost();
    require(waitUntil([&]() {
        return findRecord(records, QStringLiteral("tcp_wave_disconnected_unexpectedly")) != nullptr;
    }, 5000), "unexpected disconnect log observed");
    const VaporView::LogRecord *disconnect =
        findRecord(records, QStringLiteral("tcp_wave_disconnected_unexpectedly"));
    requireTcpLog(disconnect,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("tcp_wave_disconnected_unexpectedly"),
                  QStringLiteral("attention"));
    require(disconnect->fields.value(QStringLiteral("reason_code")).toString() ==
                QStringLiteral("REMOTE_DISCONNECTED"),
            "unexpected disconnect reason_code");
}

void testConnectionButtonAfterModeSwitch()
{
    QTcpServer cancelledTarget;
    QTcpServer replacementTarget;
    require(cancelledTarget.listen(QHostAddress::LocalHost, 0) && replacementTarget.listen(QHostAddress::LocalHost, 0),
            "listen for cancelled and replacement connections");

    for (bool remote : {false, true}) {
        TcpWavePanel panel;
        panel.setEnglish(true);
        auto *button = panel.findChild<QPushButton *>("compactTcpStartButton");
        auto *host = panel.findChild<QLineEdit *>("tcpWaveHostEdit");
        auto *port = panel.findChild<QLineEdit *>("tcpWavePortEdit");
        require(button && host && port, "find TCP connection controls");
        panel.testSetConnectionEndpoint("127.0.0.1", QString::number(cancelledTarget.serverPort()));
        button->click();
        require(panel.isConnecting() && !button->isEnabled(), "connection attempt disables the button before the event loop runs");
        if (remote) {
            panel.setRemoteSkyMode(true);
            panel.setRemoteSkyMode(false);
        } else {
            panel.setFpgaMode(true);
            panel.setFpgaMode(false);
        }
        require(!panel.isConnecting() && button->isEnabled() && button->text() == "Connect" &&
                host->isEnabled() && port->isEnabled(), "mode switch restores the controls after cancelling a connection attempt");
        port->setText(QString::number(replacementTarget.serverPort()));
        button->click();
        require(waitUntil([&] { return panel.isConnected() && replacementTarget.hasPendingConnections(); }),
                "clicking the re-enabled button opens a replacement connection");
        replacementTarget.nextPendingConnection()->deleteLater();
    }
}

void testPeerDisconnectDrainsCompleteFrames()
{
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "listen for peer EOF test");
    TcpWavePanel panel;
    panel.testSetConnectionEndpoint("127.0.0.1", QString::number(server.serverPort()));
    const auto raw = encodeValues(sawtoothRawValues(256), VaporView::TcpFloatEncoding::LittleEndian);
    const auto harmonic = encodeValues(smoothHarmonicValues(256), VaporView::TcpFloatEncoding::LittleEndian);
    const auto frame = lengthPrefixedFrame(raw) + lengthPrefixedFrame(harmonic);
    constexpr int frameCount = 80;
    int receivedFrames = 0;
    int framesAtDisconnect = -1;
    QObject::connect(&panel, &TcpWavePanel::rawWaveFrameReady, &panel,
                     [&](quint64, const QByteArray& rawPayload, const QByteArray& harmonicPayload) {
        require(rawPayload == raw && harmonicPayload == harmonic, "received the full raw and harmonic payloads");
        ++receivedFrames;
    });
    QObject::connect(&panel, &TcpWavePanel::connectionStateChanged, &panel, [&](bool connected) {
        if (!connected) {
            require(framesAtDisconnect == -1, "peer EOF reports the disconnect once");
            framesAtDisconnect = receivedFrames;
        }
    });

    panel.toggleConnection();
    require(waitUntil([&] { return panel.isConnected() && server.hasPendingConnections(); }),
            "connect to EOF test peer");
    auto *peer = server.nextPendingConnection();
    constexpr int prequeuedFrameCount = 72;
    panel.testFeedReadyReadBytes(frame.repeated(prequeuedFrameCount));
    require(receivedFrames > 0 && receivedFrames <= 32 &&
                panel.testBufferedByteCount() == (prequeuedFrameCount - receivedFrames) * frame.size() &&
                panel.testBufferedByteCount() > 32 * frame.size(),
            "the first receive pass leaves more than 32 complete pairs buffered before EOF");
    const auto burst = frame.repeated(frameCount - prequeuedFrameCount) +
        lengthPrefixedFrame(raw) + lengthPrefixedFrame(harmonic).first(19);
    require(peer->write(burst) == burst.size(), "queue a burst of complete pairs followed by an incomplete pair");
    peer->disconnectFromHost();
    while (peer->bytesToWrite() > 0) {
        require(peer->waitForBytesWritten(3000), "send the queued burst before waiting for EOF");
    }
    QTcpSocket *client = nullptr;
    for (auto *socket : panel.findChildren<QTcpSocket *>(QString(), Qt::FindDirectChildrenOnly)) {
        if (socket->state() == QAbstractSocket::ConnectedState) {
            client = socket;
            break;
        }
    }
    require(client, "find the active EOF test socket");
    // Drive socket I/O through EOF before the event loop can run the deferred receive timer.
    require(client->waitForDisconnected(3000), "observe peer EOF before deferred receive processing");
    require(framesAtDisconnect == frameCount && receivedFrames == frameCount,
            "peer EOF delivers every complete waveform pair before reporting the disconnect");
    require(panel.testBufferedByteCount() == 0, "peer EOF clears the incomplete trailing payload");
}

void testAsyncSocketDisconnectAndReplacement()
{
    using namespace VaporView::Ground::Devices;
    QTcpServer server;
    QTcpServer replacementServer;
    require(server.listen(QHostAddress::LocalHost, 0) && replacementServer.listen(QHostAddress::LocalHost, 0),
            "listen for async disconnect and reconnection");
    auto panel = std::make_unique<TcpWavePanel>();
    panel->setEnglish(true);
    panel->testSetConnectionEndpoint(QStringLiteral("127.0.0.1"), QString::number(server.serverPort()));
    auto *button = panel->findChild<QPushButton *>("compactTcpStartButton");
    require(button, "find TCP connection button");
    std::vector<bool> states;
    int receivedFrames = 0;
    std::vector<LocalConnectionResult> connectionResults;
    LocalConnectionCoordinator coordinator;
    LocalConnectionCoordinatorHooks hooks;
    hooks.startSerial = [](LocalConnectionRequest) { return true; };
    hooks.waveformAvailable = [] { return true; };
    hooks.waveformConnected = [&] { return panel->isConnected(); };
    hooks.startWaveform = [&] {
        panel->toggleConnection();
        return panel->isConnecting() || panel->isConnected();
    };
    hooks.finished = [&](const LocalConnectionResult& result) { connectionResults.push_back(result); };
    coordinator.setHooks(std::move(hooks));
    QObject::connect(panel.get(), &TcpWavePanel::connectionStateChanged, panel.get(),
                     [&](bool connected) {
        states.push_back(connected);
        coordinator.waveformStateChanged(connected);
    });
    QObject::connect(panel.get(), &TcpWavePanel::rawWaveFrameReady, panel.get(), [&] { ++receivedFrames; });

    const auto connectPeer = [&] {
        panel->toggleConnection();
        require(waitUntil([&] { return panel->isConnected() && server.hasPendingConnections(); }), "connect to local TCP peer");
        auto *peer = server.nextPendingConnection();
        peer->setReadBufferSize(1);
        for (auto *client : panel->findChildren<QTcpSocket *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (client->state() == QAbstractSocket::ConnectedState) return client;
        }
        return static_cast<QTcpSocket *>(nullptr);
    };
    const QByteArray queuedBytes(8 * 1024 * 1024, '\0');
    const auto backUpSocket = [&](QTcpSocket *client) {
        require(client, "find the active TCP socket");
        client->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 4096);
        require(client->write(queuedBytes) == queuedBytes.size() && client->bytesToWrite() > 0,
                "queue more data than a non-reading peer can receive");
        return QPointer<QTcpSocket>(client);
    };
    const auto waitForDeletion = [&](const QPointer<QTcpSocket>& retired) {
        require(waitUntil([&] {
            if (retired) QCoreApplication::sendPostedEvents(retired.data(), QEvent::DeferredDelete);
            return retired.isNull();
        }), "retired socket finishes or times out and is deleted independently");
    };

    auto old = backUpSocket(connectPeer());
    const auto raw = lengthPrefixedFrame(encodeValues(sawtoothRawValues(256), VaporView::TcpFloatEncoding::LittleEndian));
    const auto harmonic = lengthPrefixedFrame(encodeValues(smoothHarmonicValues(256), VaporView::TcpFloatEncoding::LittleEndian));
    panel->testFeedReadyReadBytes(raw + harmonic.first(20));
    require(panel->testBufferedByteCount() > 0 && receivedFrames == 0, "old connection holds a partial waveform pair");
    QElapsedTimer elapsed;
    elapsed.start();
    button->click();
    require(elapsed.elapsed() < 350 && old && old->parent() != panel.get() &&
            old->state() == QAbstractSocket::ClosingState && !panel->isConnected() &&
            button->isEnabled() && button->text() == "Connect" && panel->testBufferedByteCount() == 0,
            "manual disconnect discards the half-frame and leaves the closing socket independently owned");
    require(states == std::vector<bool>{true, false}, "manual disconnect reports false before the old socket closes");
    waitForDeletion(old);
    require(button->isEnabled() && button->text() == "Connect" && receivedFrames == 0 &&
            states == std::vector<bool>{true, false}, "retired socket emits no late disconnect or partial waveform");

    old = backUpSocket(connectPeer());
    panel->testFeedReadyReadBytes(raw + harmonic);
    panel->testFeedReadyReadBytes((raw + harmonic).repeated(96));
    require(panel->testBufferedByteCount() > 0, "a burst leaves receive work queued for a later event-loop turn");
    const auto beforeDisconnect = receivedFrames;
    const auto beforeDisconnectStates = states.size();
    button->click();
    require(old && old->state() == QAbstractSocket::ClosingState && panel->testBufferedByteCount() == 0,
            "closing cancels deferred waveform processing");
    require(states.size() == beforeDisconnectStates + 1 && !states.back(),
            "disconnect reports false synchronously while the old peer is still open");
    panel->testSetConnectionEndpoint("127.0.0.1", QString::number(replacementServer.serverPort()));
    require(coordinator.begin({}), "begin a coordinated local connection while the old socket is closing");
    coordinator.serialFinished(false);
    require(waitUntil([&] {
        return !connectionResults.empty() && panel->isConnected() && replacementServer.hasPendingConnections();
    }), "coordinated connection opens the replacement server");
    require(connectionResults.size() == 1 && connectionResults.front().outcome == LocalConnectionOutcome::Completed &&
            connectionResults.front().waveformConnected, "the coordinator completes the new waveform connection");
    waitForDeletion(old);
    require(panel->isConnected() && button->text() == "Disconnect" && receivedFrames == beforeDisconnect &&
            states.size() == beforeDisconnectStates + 2 && states.back(),
            "old socket produces no late status or buffered waveform after reconnection");
    auto *replacementPeer = replacementServer.nextPendingConnection();
    require(replacementPeer->write(raw + harmonic) == raw.size() + harmonic.size() &&
            waitUntil([&] { return receivedFrames > beforeDisconnect; }) && receivedFrames == beforeDisconnect + 1,
            "replacement server starts with a clean parser and emits its first waveform");
    button->click();
    require(waitUntil([&] { return !panel->isConnected(); }), "disconnect the new server before testing mode switches");
    panel->testSetConnectionEndpoint("127.0.0.1", QString::number(server.serverPort()));

    QTcpSocket *newSocket = nullptr;
    for (const bool remote : {true, false}) {
        old = backUpSocket(connectPeer());
        elapsed.restart();
        if (remote) panel->setRemoteSkyMode(true);
        else panel->setFpgaMode(true);
        require(elapsed.elapsed() < 350 && old && old->parent() != panel.get() && !panel->isConnected(),
                "changing waveform mode retires the busy socket without waiting");
        if (remote) panel->setRemoteSkyMode(false);
        else panel->setFpgaMode(false);
        newSocket = connectPeer();
        require(newSocket && newSocket != old.data(), "local reconnection uses a new socket");
        const auto stateCount = states.size();
        waitForDeletion(old);
        require(panel->isConnected() && button->isEnabled() && button->text() == "Disconnect" && states.size() == stateCount,
                "retired socket cannot overwrite the new connection state or button");
        if (remote) {
            panel->toggleConnection();
            require(waitUntil([&] { return !panel->isConnected(); }), "disconnect the replacement before testing FPGA mode");
        }
    }

    old = backUpSocket(newSocket);
    elapsed.restart();
    panel.reset();
    require(elapsed.elapsed() < 350 && old, "panel destruction leaves the closing socket safely owned");
    waitForDeletion(old);
}

void testPeakFilterHistoryRebuild()
{
    TcpWavePanel panel;
    panel.setEnglish(true);
    quint64 timestamp = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()) * 1000;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (float peak : {4.0f, 1.0f, nan, 100.0f, 2.0f, 3.0f, 5.0f}) {
        VaporView::WaveformFeature feature{};
        feature.host_time_us = timestamp += 1000;
        feature.peak = peak;
        panel.injectRemoteWaveformFeature(feature);
    }

    const auto checkHistory = [&](const QVector<float>& expected) {
        const auto actual = panel.testPeakValues();
        require(actual.size() == expected.size(), "peak filtering preserves timestamps and sample count");
        for (qsizetype i = 0; i < actual.size(); ++i)
            require(std::isnan(expected[i]) ? std::isnan(actual[i]) : actual[i] == expected[i],
                    "peak rebuild keeps or masks each value in original time order");
    };
    const auto selectFilter = [&](const QString& name, const QString& minimum, const QString& maximum) {
        QTimer::singleShot(0, &panel, [=] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            require(dialog, "open peak configuration dialog");
            auto *mode = dialog->findChild<QComboBox *>();
            require(mode && mode->findText(name) >= 0, "find requested peak filter mode");
            mode->setCurrentText(name);
            auto *form = mode->parentWidget();
            const auto fields = form->findChildren<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly);
            require(fields.size() == 2, "find peak filter range fields");
            fields[0]->setText(minimum);
            fields[1]->setText(maximum);
            dialog->accept();
        });
        require(QMetaObject::invokeMethod(&panel, "onConfigurePeakFilterClicked"), "invoke peak filter configuration");
    };

    checkHistory({4, 1, nan, 100, 2, 3, 5});
    selectFilter("IQR Outlier Filter", "0", "0");
    checkHistory({4, 1, nan, nan, 2, 3, 5});
    selectFilter("Keep Range", "4", "2");
    checkHistory({4, nan, nan, nan, 2, 3, nan});
    selectFilter("Exclude Range", "2", "4");
    checkHistory({nan, 1, nan, 100, nan, nan, 5});
    selectFilter("Off", "0", "0");
    checkHistory({4, 1, nan, 100, 2, 3, 5});
}

void testSocketErrorPublishesStructuredError()
{
    QTemporaryDir logDir;
    require(logDir.isValid(), "socket-error log directory");
    VaporView::LogService service(QStringLiteral("TcpWavePanelSocketErrorTest"), nullptr, logDir.path());
    std::vector<VaporView::LogRecord> records;
    QObject::connect(&service, &VaporView::LogService::recordPublished,
                     &service,
                     [&](const VaporView::LogRecord& record) { records.push_back(record); },
                     Qt::DirectConnection);

    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "reserve socket error port");
    const quint16 port = server.serverPort();
    server.close();

    TcpWavePanel panel;
    panel.testSetConnectionEndpoint(QStringLiteral("127.0.0.1"), QString::number(port));
    panel.toggleConnection();
    require(waitUntil([&]() {
        return findRecord(records, QStringLiteral("tcp_wave_socket_error")) != nullptr;
    }, 5000), "socket error log observed");
    const VaporView::LogRecord *record = findRecord(records, QStringLiteral("tcp_wave_socket_error"));
    requireTcpLog(record,
                  VaporView::LogLevel::Error,
                  QStringLiteral("tcp_wave_socket_error"),
                  QStringLiteral("attention"));
    require(record->fields.value(QStringLiteral("error_code")).toString() == QStringLiteral("SOCKET_ERROR"),
            "socket error_code");
    require(record->fields.contains(QStringLiteral("system_error")), "socket error preserves system_error");
    require(record->fields.contains(QStringLiteral("socket_error_code")), "socket error preserves socket_error_code");
}

void testInvalidStreamAndPayloadCorrectionPublishStructuredLogs()
{
    QTemporaryDir logDir;
    require(logDir.isValid(), "parser log directory");
    VaporView::LogService service(QStringLiteral("TcpWavePanelParserTest"), nullptr, logDir.path());
    std::vector<VaporView::LogRecord> records;
    QObject::connect(&service, &VaporView::LogService::recordPublished,
                     &service,
                     [&](const VaporView::LogRecord& record) { records.push_back(record); },
                     Qt::DirectConnection);

    TcpWavePanel panel;
    const QByteArray invalidChunk(8192, static_cast<char>(0x7f));
    for (int i = 0; i < 1024; ++i)
    {
        panel.testFeedSocketBytes(invalidChunk);
    }
    const VaporView::LogRecord *resync = findRecord(records, QStringLiteral("tcp_wave_resynchronized"));
    requireTcpLog(resync,
                  VaporView::LogLevel::Debug,
                  QStringLiteral("tcp_wave_resynchronized"),
                  QStringLiteral("hidden"));
    require(resync->fields.value(QStringLiteral("ui_dedupe_key")).toString() ==
                QStringLiteral("tcp_wave:resynchronized"),
            "resync has stable ui_dedupe_key");
    const VaporView::LogRecord *invalid =
        findRecord(records, QStringLiteral("tcp_wave_invalid_stream_disconnected"));
    requireTcpLog(invalid,
                  VaporView::LogLevel::Error,
                  QStringLiteral("tcp_wave_invalid_stream_disconnected"),
                  QStringLiteral("attention"));
    require(invalid->fields.value(QStringLiteral("error_code")).toString() ==
                QStringLiteral("INVALID_WAVE_STREAM"),
            "invalid stream error_code");
    require(panel.testBufferedByteCount() <= 3, "invalid TCP stream backlog should stay bounded");

    records.clear();
    const QByteArray rawPayload =
        encodeValues(sawtoothRawValues(2000), VaporView::TcpFloatEncoding::LittleEndian);
    const QByteArray harmonicPayload =
        encodeValues(smoothHarmonicValues(1800), VaporView::TcpFloatEncoding::LittleEndian);
    panel.testFeedSocketBytes(lengthPrefixedFrame(harmonicPayload) + lengthPrefixedFrame(rawPayload));
    const VaporView::LogRecord *correction =
        findRecord(records, QStringLiteral("tcp_wave_payload_order_corrected"));
    requireTcpLog(correction,
                  VaporView::LogLevel::Info,
                  QStringLiteral("tcp_wave_payload_order_corrected"),
                  QStringLiteral("details"));
    require(correction->fields.value(QStringLiteral("confidence")).toDouble() >= 10.0,
            "payload correction preserves confidence");
}

void testInvalidTcpStreamDoesNotGrowBacklog()
{
    TcpWavePanel panel;
    panel.setEnglish(true);

    const QByteArray invalidChunk(8192, static_cast<char>(0x7f));
    for (int i = 0; i < 1024; ++i)
    {
        panel.testFeedSocketBytes(invalidChunk);
    }

    require(panel.testBufferedByteCount() <= 3, "invalid TCP stream backlog should stay bounded");
}

bool isClockTimeLabel(const QString& label)
{
    return label.size() == 8 &&
        label.at(2) == QLatin1Char(':') &&
        label.at(5) == QLatin1Char(':') &&
        label.at(0).isDigit() && label.at(1).isDigit() &&
        label.at(3).isDigit() && label.at(4).isDigit() &&
        label.at(6).isDigit() && label.at(7).isDigit();
}

void requireTimeXAxis(QWidget *plot, const char *message)
{
    require(plot != nullptr, message);
    require(plot->property("xAxisTimeMode").toBool(), message);
    require(plot->property("xAxisTimeLabelFormat").toString() == QStringLiteral("hh:mm:ss"), message);
    const QStringList labels = plot->property("xAxisTickLabels").toStringList();
    require(labels.size() >= 2, message);
    for (const QString& label : labels)
    {
        require(isClockTimeLabel(label), message);
    }
}

void testWavePlotXAxisLabelsUseClockTime()
{
    TcpWavePanel panel;

    const QVector<float> samples(512, 0.25f);
    constexpr quint64 baseTimestampUs = 1'700'000'000'000'000ULL;
    panel.injectRemoteRawSignalFrame(baseTimestampUs, samples);
    panel.injectRemoteSecondHarmonicFrame(baseTimestampUs + 500'000ULL, samples);
    for (int frame = 0; frame < 11; ++frame)
    {
        VaporView::WaveformFeature feature;
        feature.host_time_us = baseTimestampUs + static_cast<quint64>(frame) * 1'000'000ULL;
        feature.peak = 0.5f + static_cast<float>(frame) * 0.01f;
        feature.rms = 0.1f;
        feature.quality_flags = 0;
        panel.injectRemoteWaveformFeature(feature);
    }
    panel.testFlushLiveDisplay();

    requireTimeXAxis(panel.findChild<QWidget *>(QStringLiteral("tcpWaveRawPlot")),
                     "raw waveform x-axis uses clock time");
    requireTimeXAxis(panel.findChild<QWidget *>(QStringLiteral("tcpWaveHarmonicPlot")),
                     "harmonic waveform x-axis uses clock time");
    requireTimeXAxis(panel.findChild<QWidget *>(QStringLiteral("tcpWavePeakTrendPlot")),
                     "peak trend x-axis uses clock time");
    require(isClockTimeLabel(panel.testRawXAxisLabel()),
            "raw waveform x-axis right label is hh:mm:ss");
    require(isClockTimeLabel(panel.testHarmonicXAxisLabel()),
            "harmonic waveform x-axis right label is hh:mm:ss");
    require(isClockTimeLabel(panel.testPeakXAxisStartLabel()) &&
                isClockTimeLabel(panel.testPeakXAxisEndLabel()),
            "peak trend x-axis endpoints are hh:mm:ss");
    require(panel.testRawXAxisLabel() ==
                QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(baseTimestampUs / 1000ULL))
                    .toLocalTime().toString(QStringLiteral("hh:mm:ss")),
            "raw waveform x-axis is anchored to the frame timestamp");
    require(panel.testPeakXAxisEndLabel() ==
                QDateTime::fromMSecsSinceEpoch(static_cast<qint64>((baseTimestampUs + 10'000'000ULL) / 1000ULL))
                    .toLocalTime().toString(QStringLiteral("hh:mm:ss")),
            "peak trend x-axis is anchored to the newest feature timestamp");
    require(panel.testWavePlotBottomMarginExtra() >= 8 &&
                panel.testPeakPlotBottomMarginExtra() >= 8,
            "waveform plots reserve extra bottom margin for full x-axis labels");

    auto *peakPlot = panel.findChild<QWidget *>("tcpWavePeakTrendPlot");
    peakPlot->grab();
    const auto span = peakPlot->property("xAxisTimeMaxMsecs").toLongLong()
                    - peakPlot->property("xAxisTimeMinMsecs").toLongLong();
    VaporView::WaveformFeature next{};
    next.host_time_us = baseTimestampUs + 10'000'000ULL + (span + 1000) * 1000;
    next.peak = 1.0f;
    panel.injectRemoteWaveformFeature(next);
    panel.testFlushLiveDisplay();
    peakPlot->grab();
    const auto end = static_cast<qint64>(next.host_time_us / 1000);
    require(peakPlot->property("xAxisTimeMinMsecs").toLongLong() == end - span &&
            peakPlot->property("xAxisTimeMaxMsecs").toLongLong() == end &&
            peakPlot->property("visiblePeakCount").toInt() == 1,
            "a new peak scrolls both boundaries equally and expires out-of-window history");

    panel.setEnglish(true);
    require(isClockTimeLabel(panel.testRawXAxisLabel()) &&
                isClockTimeLabel(panel.testHarmonicXAxisLabel()) &&
                isClockTimeLabel(panel.testPeakXAxisEndLabel()),
            "English mode keeps clock time x-axis labels");
}

bool hasLabelText(QWidget *root, const QString& text)
{
    if (!root)
    {
        return false;
    }
    for (QLabel *label : root->findChildren<QLabel *>())
    {
        if (label && label->text() == text)
        {
            return true;
        }
    }
    return false;
}

bool hasButtonText(QWidget *root, const QString& text)
{
    if (!root)
    {
        return false;
    }
    for (QPushButton *button : root->findChildren<QPushButton *>())
    {
        if (button && button->text() == text)
        {
            return true;
        }
    }
    return false;
}

bool endpointEditorsEnabled(QWidget *root, bool expectedEnabled)
{
    if (!root) return false;
    for (const auto* name : {"tcpWaveHostEdit", "tcpWavePortEdit"}) {
        auto* editor = root->findChild<QLineEdit*>(QString::fromLatin1(name));
        if (!editor || editor->isEnabled() != expectedEnabled) return false;
    }
    return true;
}

void testRemoteSkyModeKeepsLocalEndpointText()
{
    TcpWavePanel panel;
    panel.setEnglish(false);
    require(hasLabelText(&panel, QStringLiteral("TCP主机:")) &&
                hasLabelText(&panel, QStringLiteral("端口:")),
            "local TCP wave labels describe the local TCP endpoint");
    require(hasButtonText(&panel, QStringLiteral("连接")),
            "local TCP wave connect button uses the shared text");

    panel.setRemoteSkyMode(true);
    require(hasLabelText(&panel, QStringLiteral("TCP主机:")) &&
                hasLabelText(&panel, QStringLiteral("端口:")),
            "remote TCP wave mode keeps the shared endpoint labels");
    require(!hasLabelText(&panel, QStringLiteral("天空端波形主机:")) &&
                !hasLabelText(&panel, QStringLiteral("天空端波形端口:")),
            "remote TCP wave mode does not expose separate Sky endpoint wording");
    require(hasButtonText(&panel, QStringLiteral("连接")),
            "remote TCP wave mode keeps the shared connect text");
    require(endpointEditorsEnabled(&panel, true),
            "remote TCP wave disconnected mode keeps endpoint editors usable");

    panel.setRemoteWaveTcpState(VaporView::DeviceState::Connected);
    require(hasButtonText(&panel, QStringLiteral("断开")),
            "remote TCP wave connected state keeps the shared disconnect text");
    require(endpointEditorsEnabled(&panel, false),
            "remote TCP wave connected state locks endpoint editors like local mode");

    panel.setRemoteWaveTcpState(VaporView::DeviceState::Disconnected);
    require(endpointEditorsEnabled(&panel, true),
            "remote TCP wave disconnected state restores endpoint editing");

    panel.setEnglish(true);
    require(hasLabelText(&panel, QStringLiteral("TCP Host:")) &&
                hasLabelText(&panel, QStringLiteral("Port:")),
            "remote TCP wave mode keeps the shared English endpoint labels");
    require(!hasLabelText(&panel, QStringLiteral("Sky Wave Host:")) &&
                !hasLabelText(&panel, QStringLiteral("Sky Wave Port:")),
            "remote TCP wave mode does not expose separate English Sky endpoint wording");
    require(hasButtonText(&panel, QStringLiteral("Connect")),
            "remote TCP wave disconnected state keeps the shared English connect text");

    panel.setRemoteSkyMode(false);
    require(hasLabelText(&panel, QStringLiteral("TCP Host:")) &&
                hasLabelText(&panel, QStringLiteral("Port:")),
            "local TCP wave labels are restored when leaving remote mode");
}

void testPeakPlotModeSwitch()
{
    TcpWavePanel panel;
    panel.setFpgaMode(true);
    panel.findChild<QAction *>("tcpWaveDisplayPeakTrendMenuAction")->trigger();
    for (quint32 cycle=1;cycle<=4;++cycle)
        panel.setFpgaSecondHarmonicPeak(0x30,cycle,quint64(cycle)*100000000,cycle%2?10:30,false);
    panel.testFlushLiveDisplay();
    panel.resize(1500,900);panel.show();QApplication::processEvents();
    auto* mode=panel.findChild<VaporView::Ground::Widgets::SegmentedSwitchButton*>("tcpWavePeakPlotModeSwitch");
    auto* plot=panel.findChild<QWidget*>("tcpWavePeakTrendPlot");
    require(mode&&mode->switchChecked()&&mode->leftSegmentText()==QStringLiteral("折线")&&mode->rightSegmentText()==QStringLiteral("散点"),
            "home trend capsule shows the current scatter mode");
    auto *secondMode = panel.findChild<VaporView::Ground::Widgets::SegmentedSwitchButton *>("tcpWavePeakPlotModeSwitch1");
    auto *secondPlot = panel.findChild<QWidget *>("tcpWavePeakTrendPlot1");
    require(!secondMode && !secondPlot, "no second peak plot or mode switch");
    const auto values=panel.testPeakValues();
    const auto scatter=plot->grab().toImage();
    mode->click();QApplication::processEvents();
    require(!mode->switchChecked()&&mode->accessibleName().endsWith(QStringLiteral("折线"))&&plot->grab().toImage()!=scatter,
            "home capsule selects a visibly different polyline rendering");
    require(waitUntil([&]{return !mode->switchAnimationRunning();}),"home capsule settles on the selected segment");
    panel.setEnglish(true);
    require(!mode->switchChecked()&&mode->leftSegmentText()=="Line"&&mode->rightSegmentText()=="Scatter",
            "translation preserves the selected plot mode");
    panel.setEnglish(false);
    mode->click();QApplication::processEvents();
    require(mode->switchChecked()&&plot->grab().toImage()==scatter&&panel.testPeakValues()==values,
            "switching back restores scatter rendering without changing peak history");
    require(waitUntil([&]{return !mode->switchAnimationRunning();}),"home capsule restores its selected segment");
}

void testNormalizedWaveformGapsRender()
{
    TcpWavePanel panel;panel.setFpgaMode(true);panel.resize(1500,900);panel.show();
    panel.findChild<QAction *>("tcpWaveDisplayHarmonicMenuAction")->trigger();
    panel.setFpgaWaveform(0x30,{{1,1,1,1,1}},{"H2/mean(H1)"},"normalized",5);
    QApplication::processEvents();
    auto *plot=panel.findChild<QWidget*>("tcpWaveHarmonicPlot");
    const auto connected=plot->grab().toImage();
    const double invalid=std::numeric_limits<double>::quiet_NaN();
    panel.setFpgaWaveform(0x30,{{1,1,invalid,1,1}},{"H2/mean(H1)"},"normalized",5);
    const auto gap=plot->grab().toImage();
    const QRect center(connected.width()/2-3,0,6,connected.height());
    require(connected.copy(center)!=gap.copy(center),"invalid normalized samples visibly break the waveform instead of joining across the gap");
    panel.setFpgaWaveform(0x30,{{invalid,invalid,invalid,invalid,invalid}},{"H2/mean(H1)"},"normalized",5);
    require(plot->grab().toImage()!=gap,"all-invalid normalized waveforms render the empty state rather than a numeric trace");
    panel.setFpgaWaveform(0x30,{{invalid,1,1,1,1}},{"H2/mean(H1)"},"normalized",5);
    const QRect right(connected.width()*3/4,0,6,connected.height());
    require(plot->grab().toImage().copy(right)==connected.copy(right),"an invalid first reference does not suppress the remaining finite waveform");
}

void testInSituTrendWindows()
{
    using namespace VaporView::FpgaWave;
    CompletedStream cycle;
    cycle.complete = true;
    cycle.totalPoints = 100;
    cycle.dliaPoints.resize(100);
    for (int i = 0; i < 100; ++i) {
        cycle.dliaPoints[i].h1 = i >= 90 ? 4 : 2;
        cycle.dliaPoints[i].h2 = 3000 - (i-50)*(i-50);
    }
    DemodSettings a, b;
    a.peak = {40,60,false};
    b.peak = {0,5000,true};
    b.reference = {0,10,false};
    b.sg = false;
    b.average = false;
    configureChannel(0,a);
    cycle.source = 0x30;
    require(std::abs(trendPeak(cycle,1).peak-750)<1e-8, "quadratic preserved; last ten reference");
    configureChannel(0,b);
    require(trendPeak(cycle,1).peak == 1499.5, "independent reference and exclusive peak end");
    configureChannel(0,a);
    cycle.dliaPoints[50].h2 += 84;
    require(std::abs(trendPeak(cycle,1).peak-757)<1e-8, "seven point SG center coefficient is one third");
    for (int i = 90; i < 100; ++i) cycle.dliaPoints[i].h1 = 0;
    require(std::isnan(trendPeak(cycle,45).peak), "zero reference rejected");
    cycle.dliaPoints.clear();
    require(std::isnan(trendPeak(cycle,45).peak), "never substitute full-cycle peak for window");
    TcpWavePanel panel;
    panel.setFpgaMode(true);
    a.periods = 2;
    configureChannel(0,a);
    QWidget owner;
    auto *page = panel.createWaveformPage(&owner);
    panel.setFpgaWaveform(0x30, {QVector<double>(100, 2), QVector<double>(100, 4)}, {"H1", "H2"}, "complete", 100);
    for (int i=1; i<=3; ++i) {
        panel.setFpgaSecondHarmonicPeak(0x30,i,i,2*i,false,qQNaN(),i,true);
        panel.setFpgaSecondHarmonicPeak(0x31,i,i,i,false,qQNaN(),i,true);
    }
    panel.testFlushLiveDisplay();
    for (const QString &row : {QStringLiteral("H2"), QStringLiteral("Trend")}) {
        auto *plot = page->findChild<QWidget *>(QStringLiteral("wavePage%1Channel0").arg(row));
        require(plot, "wave page comparison plot exists");
        auto *before = plot->parentWidget()->findChild<QAbstractButton *>("traceBefore");
        auto *after = plot->parentWidget()->findChild<QAbstractButton *>("traceAfter");
        require(before && after && !before->isHidden() && !after->isHidden(), "in-situ comparison legend is visible");
        require(!before->toolTip().isEmpty() && after->toolTip().contains(row == "H2" ? "SG" : "2"),
                "comparison swatches explain both series on hover");
        auto *home = panel.findChild<QWidget *>(row == "H2" ? "fpgaWaveH2Plot" : "tcpWavePeakTrendPlot");
        auto *peer = home->parentWidget()->findChild<QAbstractButton *>("traceBefore");
        require(peer && before->isChecked() && after->isChecked(), "both series initially visible");
        plot->resize(480, 160);
        after->click();
        const auto blue = plot->grab().toImage();
        before->click();
        const auto hidden = plot->grab().toImage();
        require(!peer->isChecked() && !after->isChecked() && blue != hidden, "hide both without losing the legend");
        after->click();
        require(plot->grab().toImage() != hidden, "restore processed series independently");
        peer->click();
        require(before->isChecked(), "home and waveform page share visibility");
    }
    require(panel.testPeakValues(0).last()==5 && panel.testPeakValues(1).isEmpty(), "foreign peaks cannot affect the moving average");
    panel.setFpgaSecondHarmonicPeak(0x30,4,4,qQNaN(),false,qQNaN(),4,true);
    panel.setFpgaSecondHarmonicPeak(0x30,5,5,8,false,qQNaN(),5,true);
    panel.testFlushLiveDisplay();
    require(panel.testPeakValues(0).last()==8, "invalid cycle resets average");
}

void testFpgaPeakHeaderStaysStable()
{
    TcpWavePanel panel; panel.setFpgaMode(true); panel.resize(2200,900); panel.show();
    panel.findChild<QAction *>("tcpWaveDisplayShowAllMenuAction")->trigger();
    auto *info=panel.findChild<QLabel*>("fpgaMonitorPeakInfo");
    auto *valueLabel=panel.findChild<QLabel*>("fpgaMonitorPeakValue");
    auto *mode=panel.findChild<QWidget*>("tcpWavePeakPlotModeSwitch");
    require(info&&valueLabel&&mode,"FPGA peak header controls exist");
    auto *titleBar=mode->parentWidget();
    auto *statusBar=info->parentWidget();
    require(titleBar&&titleBar->objectName()==QStringLiteral("sectionTitleBar")&&statusBar&&statusBar!=titleBar,
        "mode and clear controls stay in the peak trend title bar while peak readout lives below it");
    auto *titleLabel=titleBar->findChild<QLabel*>("sectionTitleLabel");
    QPushButton *clear=nullptr;
    for(auto *button:titleBar->findChildren<QPushButton*>("compactTcpButton"))
        if(!button->isHidden())clear=button;
    require(titleLabel&&clear,"FPGA peak title and clear button live in the title bar");
    quint32 cycle=0;
    const auto baseFont=panel.font();
    for(double scale:{1.0,1.3}) for(bool english:{false,true}) {
        auto font=baseFont; font.setPointSizeF(baseFont.pointSizeF()*scale); panel.setFont(font);
        panel.setEnglish(english); QApplication::processEvents();
        ++cycle; panel.setFpgaSecondHarmonicPeak(0x30,cycle,cycle,1.0,false); panel.testFlushLiveDisplay(); QApplication::processEvents();
        const auto titleRect=titleLabel->geometry(),modeRect=mode->geometry(),clearRect=clear->geometry();
        const auto infoRect=info->geometry(),valueRect=valueLabel->geometry();
        const auto captionImage=info->grab().toImage();
        require(modeRect.left()>titleRect.right()&&clearRect.left()>modeRect.right()
            &&clearRect.right()==titleBar->width()-titleBar->layout()->contentsMargins().right()-1,
            "mode switch and clear button are right-aligned inside the peak trend title bar");
        require(info->alignment().testFlag(Qt::AlignRight)&&infoRect.width()>0
            &&valueRect.left()>infoRect.right()
            &&valueRect.right()==statusBar->width()-statusBar->layout()->contentsMargins().right()-1,
            "latest FPGA peak occupies the right edge of the status bar below the title bar");
        require(valueLabel->minimumWidth()==valueLabel->maximumWidth()
            &&valueLabel->fontMetrics().horizontalAdvance("1111111")==valueLabel->fontMetrics().horizontalAdvance("8888888"),
            "latest peak reserves a fixed width with equal-width digits");
        for(double value:{1.0,0.2281666,-0.0001000001,-1.234567e-20,1.234567e30,
                          double(std::numeric_limits<float>::max()),-double(std::numeric_limits<float>::denorm_min()),
                          std::numeric_limits<double>::quiet_NaN()}) {
            ++cycle;panel.setFpgaSecondHarmonicPeak(0x30,cycle,cycle,value,false);panel.testFlushLiveDisplay(); QApplication::processEvents();
            require(mode->geometry()==modeRect&&clear->geometry()==clearRect&&info->geometry()==infoRect&&valueLabel->geometry()==valueRect,
                "short, fractional, scientific and invalid peaks never move the header buttons");
            require(info->grab().toImage()==captionImage,"changing peak values never move the rendered latest caption");
            require(valueLabel->fontMetrics().horizontalAdvance(valueLabel->text())<=valueLabel->contentsRect().width(),
                "latest peak text fits the remaining title space");
        }
        const auto renderPeak=[&](double value) {
            ++cycle; panel.setFpgaSecondHarmonicPeak(0x30,cycle,cycle,value,false);
            panel.testFlushLiveDisplay();
            QApplication::processEvents();
            return valueLabel->grab().toImage();
        };
        const QImage fractional=renderPeak(0.2336055);
        const QColor background=fractional.pixelColor(0,0);
        int firstInk=fractional.width();
        for(int x=0;x<fractional.width()&&firstInk==fractional.width();++x)
            for(int y=0;y<fractional.height();++y)
                if(fractional.pixelColor(x,y)!=background) {firstInk=x;break;}
        require(firstInk<fractional.width(),"latest peak paints its numeric text");
        const qreal dpr=fractional.devicePixelRatio();
        const int decimalX=firstInk+qRound(valueLabel->fontMetrics().horizontalAdvance("0")*dpr);
        const QRect prefix(0,0,decimalX,fractional.height());
        for(double value:{0.2,0.23,0.2336})
            require(renderPeak(value).copy(prefix)==fractional.copy(prefix),
                "shorter fractional parts never move the leading zero or decimal anchor");
        const QImage shortInteger=renderPeak(0.25);
        const QRect suffix(decimalX,0,shortInteger.width()-decimalX,shortInteger.height());
        for(double value:{10.25,-10.25,12345.25})
            require(renderPeak(value).copy(suffix)==shortInteger.copy(suffix),
                "integer digit counts and negative signs never move the decimal or fractional digits");
    }
    panel.setFont(baseFont);
    panel.setEnglish(false);
    panel.setFpgaMode(false);
    QApplication::processEvents();
    require(mode->parentWidget()==titleBar&&clear->parentWidget()==titleBar
        &&clear->geometry().left()>mode->geometry().right()
        &&clear->geometry().right()==titleBar->width()-titleBar->layout()->contentsMargins().right()-1,
        "direct mode also keeps mode switch and clear button right-aligned in the peak trend title bar");
    panel.setFpgaMode(true);
    panel.setEnglish(true);
    panel.resize(420,900);
    QApplication::processEvents();
    require(mode->geometry().top()>=titleLabel->geometry().bottom()
        &&clear->geometry().left()>mode->geometry().right()
        &&clear->geometry().right()==titleBar->width()-titleBar->layout()->contentsMargins().right()-1
        &&titleLabel->width()>=titleLabel->fontMetrics().horizontalAdvance(titleLabel->text()),
        "narrow peak trend title bar wraps controls onto a right-aligned second row without clipping the title");
    panel.resize(1500,900);
    QApplication::processEvents();
    require(mode->geometry().left()>titleLabel->geometry().right()
        &&clear->geometry().left()>mode->geometry().right()
        &&clear->geometry().right()==titleBar->width()-titleBar->layout()->contentsMargins().right()-1,
        "widening the peak trend title bar restores single-row right-aligned controls");
}

}  // namespace

static void testLiveStabilityHeaders()
{
    TcpWavePanel panel;
    QWidget owner;
    panel.setFpgaMode(true);
    QWidget *page = panel.createWaveformPage(&owner);
    panel.setWaterCalibration("rsd", "rsd.vcal", QStringLiteral("ppmv·m"), false, {});
    const auto bothShow = [&](const QString &name, const QString &text) {
        for (QWidget *view : QList<QWidget *>{&panel, page}) {
            auto *label = view->findChild<QLabel *>(name);
            if (!label || label->text() != text) return false;
        }
        return true;
    };
    // The first peak still counts after the plot evicts it at 1,000 points.
    for (int i = 0; i <= 1000; ++i)
        panel.setFpgaSecondHarmonicPeak(0x30, i, i, i == 0 ? 2 : 1, false);
    panel.setFpgaSecondHarmonicPeak(0x31, 1, 1, -1, false);
    panel.setFpgaSecondHarmonicPeak(0x31, 2, 2, 1, false);
    panel.testFlushLiveDisplay();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    panel.appendWaterSample(0, "expired", now - 31000, 1000, nan);
    panel.appendWaterSample(0, "older", now - 28700, -9, nan);
    panel.appendWaterSample(0, "newer", now - 1000, -11, nan);
    panel.appendWaterSample(0, "invalid", now, nan, nan);
    panel.appendWaterSample(1, "one", now, 42, nan, 1);
    panel.appendWaterSample(1, "two", now, 42, nan, 2);
    panel.setEnglish(true);
    require(bothShow("waterStability0", "30 s RSD 14.14%"), "water RSD uses finite samples, sample SD and absolute mean");
    require(bothShow("waterAverageStability0", "30 s RSD 14.14%"), "fixed-path conversion preserves RSD");
    require(bothShow("peakStability0", "30 s RSD 3.16%"), "RSD window retains peaks beyond the plot limit");
    require(!panel.findChild<QLabel *>("peakStability1") && !page->findChild<QLabel *>("waterStability1"), "no second-channel stability labels");
    require(waitUntil([&] { return bothShow("waterStability0", QStringLiteral("30 s RSD —")); }, 4000),
            "old points expire while idle, leaving insufficient samples");
    panel.appendWaterSample(0, "repeat", now, -11, nan);
    require(waitUntil([&] { return bothShow("waterStability0", "30 s RSD 0.00%"); }), "constant concentration is stable");
    panel.setWaterCalibration("new", "new.vcal", "ppmv", false, {});
    require(waitUntil([&] { return bothShow("waterStability0", QStringLiteral("30 s RSD —")); }),
            "changing calibration clears concentration stability");
    panel.appendWaterSample(0, "negative", now, -1, nan);
    panel.appendWaterSample(0, "positive", now, 1, nan);
    panel.setEnglish(false);
    panel.setEnglish(true);
    require(bothShow("waterStability0", QStringLiteral("30 s RSD —")), "zero mean is undefined");
}

static void testCycleTrendBatch()
{
    TcpWavePanel panel;
    panel.setFpgaMode(true);
    panel.setWaterCalibration("cal", "test.vcal", QStringLiteral("ppmv·m"), false, {});
    auto *peak = panel.findChild<QWidget *>("tcpWavePeakTrendPlot");
    auto *water = panel.findChild<QWidget *>("waterConcentrationPlot");
    const auto start = QDateTime::currentMSecsSinceEpoch() - 20000;
    for (int i = 0; i < 8; ++i) {
        const qint64 t = i == 0 ? start : start + 20000 + i;
        const double value = i == 4 ? 90 : i == 5 ? qQNaN() : 2;
        panel.setFpgaSecondHarmonicPeak(0x30, i, i, value, false, qQNaN(), t);
        panel.appendWaterSample(0, QString::number(i), t, value * 2, qQNaN());
    }
    require(peak && water && !peak->property("sampleCount").toInt() && !water->property("sampleCount").toInt(),
            "cycle arrivals do not rebuild either plot before the display tick");
    require(waitUntil([&]{return water->property("sampleCount").toInt() == 8 && peak->property("sampleCount").toInt() == 8;}),
            "one display batch retains every acquisition cycle");
    const auto values = panel.testPeakValues();
    require(values[4] == 90 && std::isnan(values[5]) && values[6] == 2, "intra-batch spike and invalid gap survive");
    for (auto *plot : {peak, water})
        require(plot->property("xAxisTimeMinMsecs").toLongLong() == start &&
                plot->property("xAxisTimeMaxMsecs").toLongLong() == start + 20007, "both FPGA trends use acquisition time");
}

static void testLiveWaterCards()
{
    QSettings legacy("VaporViewImprove", "TcpWavePanel");
    legacy.setValue("fpgaTrend/periods1", 811);
    TcpWavePanel panel;
    legacy.remove("fpgaTrend/periods1");
    require(VaporView::FpgaWave::settingsFor(0).periods != 811, "legacy CH1 settings cannot override CH0");
    QWidget owner;
    panel.setFpgaMode(true);
    QWidget *page = panel.createWaveformPage(&owner);
    auto *combo = page->findChild<QComboBox *>("waterCalibrationComboBox1368");
    auto *settings = page->findChild<QPushButton *>("wavePageDetailedSettingsButton");
    require(combo && !page->findChild<QComboBox *>("waterCalibrationComboBox816") &&
            page->findChildren<QWidget *>("waveformChannelHeader").size() == 1, "only the in-situ header and calibration selector exist");
    for (auto *view : QList<QWidget *>{&panel, page}) {
        int windows = 0;
        for (auto *button : view->findChildren<QPushButton *>()) {
            if (!button->property("trendChannel").isValid()) continue;
            require(button->property("trendChannel").toInt() == 0, "demodulation settings only target CH0");
            ++windows;
        }
        require(windows == 2, "only the in-situ reference and peak windows exist");
    }
    require(settings && settings->text() == QStringLiteral("详细设置"), "wave page provides detailed settings");
    require(settings->height() == 28, "standalone waveform toolbar uses compact actions");
    auto *resolution = page->findChild<QComboBox *>("waterProfileResolution0");
    auto *homeResolution = panel.findChild<QComboBox *>("waterProfileResolution0");
    require(resolution && resolution->height() == 24 && homeResolution && homeResolution->height() == 36,
            "only the waveform page reduces profile control height");
    panel.setEnglish(true);
    require(settings->text() == QStringLiteral("Detailed Settings"), "detailed settings follows UI language");
    panel.setEnglish(false);
    int requests = 0;
    QObject::connect(&panel, &TcpWavePanel::fpgaSamplingSettingsRequested, settings, [&]{ ++requests; });
    settings->click();
    require(requests == 1, "detailed settings requests FPGA sampling settings once");
    const auto label = [](QWidget *view, int channel) {
        auto *reading = view->findChild<QLabel *>(QStringLiteral("waterConcentrationReading%1").arg(channel));
        require(reading, "each water concentration card has a reading");
        return reading->text();
    };
    const auto hasTitle = [](QWidget *view, const QString &text) {
        for (auto *title : view->findChildren<QLabel *>("sectionTitleLabel"))
            if (title->text() == text) return true;
        return false;
    };
    const QList<QWidget *> views{&panel, page};
    panel.setEnglish(false);
    require(hasTitle(&panel, QStringLiteral("CH0 · 1368 nm 原位 · DAC0 / ADC0 / DLIA0")), "home channel heading in Chinese");
    for (auto *view : views) {
        require(label(view, 0) == QStringLiteral("未选择定标文件") && !view->findChild<QLabel *>("waterConcentrationReading1"), "no calibration status on CH0 only");
        require(hasTitle(view, QStringLiteral("积分浓度 · CH0 · 1368 nm 原位")) &&
                hasTitle(view, QStringLiteral("原位水汽廓线 · CH0 · 1368 nm 原位")) && hasTitle(view, QStringLiteral("平均浓度 (ppmv) · CH0 · 1368 nm 原位")),
                "both views identify in-situ measurements in Chinese");
    }
    panel.setWaterCalibration("small", "small.vcal", "mol/mol", false, {});
    require(label(&panel, 0).contains(QStringLiteral("等待有效浓度")), "selected file initially waits for a valid reading");
    panel.setEnglish(true);
    const qint64 time = 1700000000000LL;
    const double missing = std::numeric_limits<double>::quiet_NaN();
    panel.appendWaterSample(0, "in-situ", time, 0.00125, missing);
    panel.appendWaterSample(1, "column", time + 1000, 0.000123, missing);
    panel.testFlushLiveDisplay();
    require(hasTitle(&panel, "CH0 · 1368 nm in-situ · DAC0 / ADC0 / DLIA0") &&
            !hasTitle(&panel, "CH1 · 816 nm remote · DAC1 / ADC1 / DLIA1"), "home channel headings in English");
    for (auto *view : views) {
        require(hasTitle(view, "Integrated Concentration (mol/mol) · CH0 · 1368 nm in-situ") &&
                hasTitle(view, "In-situ Water Vapor Profile · CH0 · 1368 nm in-situ") && hasTitle(view, "Path-average Concentration (ppmv) · CH0 · 1368 nm in-situ"),
                "both views identify channel assignments and the calibration unit in English");
        const auto reading = label(view, 0);
        require(reading.contains("0.00125 mol/mol") && reading.contains(QDateTime::fromMSecsSinceEpoch(time).toString("HH:mm:ss")),
                "foreign samples cannot replace the in-situ reading or its time");
        auto *series = view->findChild<QWidget *>("waterConcentrationPlot");
        auto *profile = view->findChild<QWidget *>("waterProfilePlot");
        require(series && series->property("sampleCount").toInt() == 1 && profile && profile->property("sampleCount").toInt() == 0,
                "concentration updates without a height");
    }
    panel.appendWaterSample(1, "column", time + 1000, 0.000123, 25.0);
    panel.appendWaterSample(0, "invalid", time + 2000, missing, 30.0);
    panel.testFlushLiveDisplay();
    for (auto *view : views) {
        auto *profile = view->findChild<QWidget *>("waterProfilePlot1");
        require(!profile, "816 nm has no altitude profile");
        const auto reading = label(view, 0);
        require(reading.contains("Invalid sample") && reading.contains("0.00125 mol/mol") && !reading.contains("nan", Qt::CaseInsensitive),
                "invalid samples identify the last valid value without printing NaN");
    }
    for (auto *view : views)
        require(!view->findChild<QWidget *>("legacyIntegratedColumn") && !view->findChild<QWidget *>("legacyDisplayCellPathM"),
                "measurement views have no legacy path conversion controls");
    panel.setWaterCalibration("native", "native.vcal", QStringLiteral("ppmv·m"), false, {});
    panel.appendWaterSample(1, "column", time + 5000, 100000, missing);
    panel.appendWaterSample(0, "in-situ", time + 5000, 1000, missing);
    panel.testFlushLiveDisplay();
    require(label(page, 0).contains("1000.00 ppmv·m") &&
            label(&panel, 0).contains("1000.00 ppmv·m"), "native column is shown once, independent of the in-situ unit");
    for (auto *view : views) {
        require(view->findChild<QLabel *>("waterAverageReading0")->text().contains("10000.00 ppmv"), "1368 uses the fixed 0.10 m path");
        require(!view->findChild<QLabel *>("waterAverageReading1"), "no range-based average");
    }
    panel.appendWaterSample(1, "ranged", time + 5100, 100000, missing, 50);
    panel.testFlushLiveDisplay();
    for (auto *view : views)
        require(view->findChild<QLabel *>("waterAverageReading0")->text().contains("10000.00 ppmv"), "foreign range has no effect");
    const QString reason = QStringLiteral("没有有效的完整周期峰值");
    panel.appendWaterSample(0, "gap", time + 10000, missing, missing, missing, reason);
    panel.testFlushLiveDisplay();
    for (auto *view : views) {
        require(label(view, 0).contains(reason) && label(view, 0).contains("Last valid") &&
                view->findChild<QLabel *>("waterAverageReading0")->text() == reason,
                "both readings explain the rejected cycle");
    }
    panel.appendWaterSample(0, "recovered", time + 15000, 1000, missing);
    panel.testFlushLiveDisplay();
    for (const auto *name : {"waterConcentrationPlot", "waterAveragePlot"}) {
        auto *plot = page->findChild<QWidget *>(name);
        plot->setFixedSize(500, 160);
        const auto image = plot->grab().toImage();
        const QColor orange = VaporView::appThemeColor(VaporView::AppThemeColor::PlotSeriesWaveOrange, false);
        const auto hasMarkerAt = [&](qint64 t) {
            const auto min = plot->property("xAxisTimeMinMsecs").toLongLong();
            const auto max = plot->property("xAxisTimeMaxMsecs").toLongLong();
            const double left = plot->property("plotAreaLeft").toDouble();
            const double right = plot->property("plotAreaRight").toDouble();
            const int x = qRound((left + (right - left) * (t - min) / (max - min)) * image.devicePixelRatio());
            for (int y = 0; y < image.height(); ++y)
                for (int col = std::max(0, x - 2); col <= std::min(image.width() - 1, x + 2); ++col)
                    if (image.pixelColor(col, y) == orange) return true;
            return false;
        };
        require(hasMarkerAt(time + 5000) && !hasMarkerAt(time + 10000) && hasMarkerAt(time + 15000),
                "isolated readings render on both sides of a real gap without interpolating it");
    }
    auto *profile = page->findChild<QWidget *>("waterProfilePlot");
    profile->setFixedSize(560, 200);
    const auto baseFont = profile->font();
    int frame = 0;
    qreal previousAxisLeft = 0;
    for (int scale : {100, 130}) {
        profile->setFont(PlotAxisChecks::scaledFont(*profile, scale));
        qreal left = 0;
        for (const auto& [low, high] : PlotAxisChecks::ranges) {
            panel.setWaterCalibration(QString::number(++frame), "axis.vcal", "ppmv", false, {});
            panel.appendWaterSample(0, "low", time, 1, low);
            panel.appendWaterSample(0, "high", time + 1000, 2, high);
            panel.testFlushLiveDisplay();
            PlotAxisChecks::verify(profile, left, profile->font(), 6);
        }
        PlotAxisChecks::checkScale(previousAxisLeft, left);
        fprintf(stderr, "TCP profile axis %d %g\n", scale, left);
        profile->setFont(baseFont);
    }
    panel.setWaterCalibration("mixed", "mixed.vcal", QStringLiteral("ppmv·m"), false, {}, "ppmv");
    panel.appendWaterSample(0, "legacy in-situ", time + 6000, 1000, missing);
    panel.testFlushLiveDisplay();
    require(label(page, 0).contains("1000.00 ppmv") && !label(page, 0).contains("ppmv·m"), "legacy in-situ retains its recorded unit");
    panel.setWaterCalibration({}, {}, {}, false, {});
    require(label(page, 0) == "Select a calibration file" && label(&panel, 0) == label(page, 0), "removing calibration restores the prompt");
}

void testFpgaWaveDisplaySelection()
{
    TcpWavePanel panel;
    panel.resize(1500, 900);
    panel.show();
    QApplication::processEvents();
    auto *button = panel.findChild<QToolButton *>(QStringLiteral("tcpWaveDisplayButton"));
    auto *menu = panel.findChild<VaporView::SingleLevelPopupMenu *>(QStringLiteral("waveDisplayMenu"));
    require(button && menu, "wave display menu and title-bar entry exist");
    const QStringList actions = {QStringLiteral("tcpWaveDisplayRawMenuAction"),
                                 QStringLiteral("fpgaWaveDisplayH2MenuAction"),
                                 QStringLiteral("tcpWaveDisplayHarmonicMenuAction"),
                                 QStringLiteral("tcpWaveDisplayPeakTrendMenuAction")};
    const QList<QWidget *> plots = {panel.findChild<QWidget *>("tcpWaveRawPlot"),
                                    panel.findChild<QWidget *>("fpgaWaveH2Plot"),
                                    panel.findChild<QWidget *>("tcpWaveHarmonicPlot"),
                                    panel.findChild<QWidget *>("tcpWavePeakTrendPlot"),
                                    panel.findChild<QWidget *>("waterConcentrationPlot"),
                                    panel.findChild<QWidget *>("waterProfilePlot"),
                                    panel.findChild<QWidget *>("waterAveragePlot")};
    const auto clickRow = [&](const QString &name) {
        button->click();
        require(waitUntil([&] { return menu->isVisible(); }), "wave display menu opens in either transport mode");
        auto *row = menu->findChild<VaporView::SingleLevelPopupMenuRow *>(name);
        require(row && row->isVisible(), "requested display row is available in the active mode");
        row->click();
        menu->hide();
        QApplication::processEvents();
    };
    require(!panel.findChild<QComboBox *>("fpgaMonitorChannelCombo"), "fixed CH0 has no selector");
    const auto checkGrid = [&](bool paired) {
        QList<QRect> cards;
        for (int index : {0, 1, 2, 3, 4, 6, 5}) {
            if (!plots[index]->isVisible()) continue;
            const auto *card = plots[index]->parentWidget();
            cards.append(QRect(card->mapTo(&panel, QPoint()), card->size()));
        }
        for (int i = 0; i < cards.size(); i += paired ? 2 : 1) {
            const auto &left = cards[i];
            require(left.left() == cards.first().left() && (!i || left.top() > cards[i - 1].bottom()),
                    "visible CH0 graphs start each new row below the previous pair");
            if (paired && i + 1 < cards.size()) {
                const auto &right = cards[i + 1];
                require(left.top() == right.top() && left.right() < right.left() &&
                        qAbs(left.width() - right.width()) <= 1 && left.width() > panel.width() * 0.4,
                        "consecutive visible graphs share a row at equal widths");
            } else {
                require(left.width() > panel.width() * 0.9, "odd tail or narrow graph spans both columns");
            }
        }
    };
    const auto checkPlots = [&](int mask) {
        panel.layout()->activate();
        for (int index = 0; index < 4; ++index) {
            auto *right = panel.findChild<QWidget *>(plots[index]->objectName() + QStringLiteral("1"));
            require(!right, "no display selection can recreate CH1");
        }
        for (int index = 0; index < plots.size(); ++index)
            require(plots[index] && plots[index]->isVisible() == (bool(mask & (1 << index))),
                    "selected waveform subset matches actual plot visibility");
        if (panel.isFpgaMode()) checkGrid(true);
        require(panel.hasVisibleWaveDisplay() == (mask != 0), "empty selection reports no visible plots");
        require(panel.usesExpandedPanelHeight() == (panel.isFpgaMode() ? mask != 0 : bool(mask && (mask & (mask - 1)))),
                "expanded height follows the number of selected graphs");
    };
    // Direct TCP reuses two of the FPGA widgets, but not the FPGA packing rule.
    const auto checkDirect = [&](bool compact) {
        panel.setCompactLayout(compact);
        checkPlots(13);
        const auto raw = plots[0]->parentWidget()->geometry();
        const auto normalized = plots[2]->parentWidget()->geometry();
        const auto peak = plots[3]->parentWidget()->geometry();
        require(compact ? (raw.bottom() < normalized.top() && raw.width() == normalized.width())
                        : (raw.top() == normalized.top() && raw.right() < normalized.left()),
                "Direct raw and normalized plots share a row unless compact");
        require(peak.top() > normalized.bottom() && peak.width() > panel.width() * 0.9,
                "Direct peak filter keeps a dedicated full-width row");
    };
    checkDirect(false);
    checkDirect(true);
    checkDirect(false);
    clickRow(actions[0]); // Remember a different selection for direct mode.
    panel.setFpgaMode(true);
    QApplication::processEvents();
    require(button->isVisible(), "FPGA keeps the wave display settings button visible");
    checkPlots(112);
    const int pairedHeight = panel.preferredPanelHeight();
    panel.resize(700, 900);
    QApplication::processEvents();
    checkGrid(false);
    require(panel.preferredPanelHeight() > pairedHeight, "pairing the water trends saves one row on home");
    panel.resize(900, 900);
    for (bool english : {true, false}) {
        panel.setEnglish(english);
        require(waitUntil([&] {
            for (int index : {4, 6}) {
                auto *card = plots[index]->parentWidget();
                auto *title = card->findChild<QLabel *>("sectionTitleLabel");
                auto *rsd = card->findChild<QLabel *>(index == 4 ? "waterStability0" : "waterAverageStability0");
                if (!title || !rsd || !title->wordWrap() || title->width() <= 0 ||
                    title->heightForWidth(title->width()) > title->height() ||
                    title->geometry().right() >= rsd->x() || !title->parentWidget()->rect().contains(title->geometry())) return false;
            }
            return true;
        }), "both localized home titles wrap beside RSD without clipping at 900 pixels");
        checkGrid(true);
    }
    panel.resize(1500, 900);
    QApplication::processEvents();
    checkGrid(true);
    const QString defaultView = QStringLiteral("fpgaWaveDisplayDefaultMenuAction");
    const QString showAll = QStringLiteral("tcpWaveDisplayShowAllMenuAction");
    clickRow(showAll);
    checkPlots(127);
    const int allHeight = panel.preferredPanelHeight();
    int acquisitionRequests = 0;
    QObject::connect(&panel, &TcpWavePanel::fpgaAcquisitionRequested, &panel,
                     [&](bool, bool) { ++acquisitionRequests; });
    for (int mask = 0; mask < 16; ++mask) {
        if (mask > 0) clickRow(showAll); // Restore all, then deselect all to reset the subset.
        clickRow(showAll);
        for (int index = 0; index < actions.size(); ++index)
            if (mask & (1 << index)) clickRow(actions[index]);
        for (int index = 0; index < actions.size(); ++index) {
            auto *row = menu->findChild<VaporView::SingleLevelPopupMenuRow *>(actions[index]);
            const bool checked = mask & (1 << index);
            require(row && row->isChecked() == checked && row->property("hasCheckIcon").toBool() == checked &&
                    row->checkLabel()->pixmap().isNull() == !checked,
                    "only selected curves display a check icon");
        }
        checkPlots(mask);
        if (!mask) require(panel.preferredPanelHeight() < 80, "hiding all FPGA graphs collapses to the title bar");
        if (mask == 2) {
            const int singleHeight = panel.preferredPanelHeight();
            require(singleHeight < allHeight, "H2 alone releases the unused peak-trend height");
            panel.setCompactLayout(true);
            require(panel.preferredPanelHeight() == singleHeight, "hidden FPGA plots reserve no compact-layout height");
            panel.setCompactLayout(false);
        }
    }
    clickRow(showAll);
    checkPlots(127);
    clickRow(showAll);
    checkPlots(0);
    panel.setFpgaWaveform(0x30, {{10, 20}, {40, 50}, {4, 2.5}}, {"H1", "H2", "H2/mean(H1)"}, "complete", 2);
    panel.setFpgaSecondHarmonicPeak(0x30, 1, 100, 4, false);
    panel.testFlushLiveDisplay();
    require(panel.testPeakValues() == QVector<float>({4}), "hidden trend continues collecting cycle peaks");
    clickRow(actions[2]);
    clickRow(actions[3]);
    checkPlots(12);
    require(panel.testHarmonicSamples() == QVector<float>({4, 2.5}), "reopening plots retains the latest normalized samples");
    panel.setEnglish(true);
    auto *normalizedRow = menu->findChild<VaporView::SingleLevelPopupMenuRow *>(actions[2]);
    require(normalizedRow->text() == QStringLiteral("Show Normalized Second Harmonic"), "FPGA display labels follow the language");
    checkPlots(12);
    panel.setFpgaMode(false);
    QApplication::processEvents();
    checkPlots(1);
    clickRow(actions[3]);
    checkPlots(9);
    checkGrid(false);
    clickRow(actions[3]);
    checkPlots(1);
    require(!menu->findChild<VaporView::SingleLevelPopupMenuRow *>(actions[1])->defaultAction()->isVisible(),
            "direct mode hides the FPGA-only H2 menu item");
    panel.setFpgaMode(true);
    QApplication::processEvents();
    checkPlots(12);
    clickRow(defaultView);
    checkPlots(112);
    auto *calLabel = panel.findChild<QLabel *>("waterCalibrationLabel1368");
    auto *calCombo = dynamic_cast<VaporView::SingleLevelPopupComboBox *>(panel.findChild<QComboBox *>("waterCalibrationComboBox1368"));
    require(calLabel && calCombo, "water concentration card provides a labeled calibration dropdown");
    for (auto *button : panel.findChildren<QPushButton *>())
        require(!button->property("waterCalibrationButton").toBool(), "calibration uses the dropdown only");
    panel.setEnglish(false);
    const QMap<QString, int> options{{"/tmp/a.vcal", 1368}, {"/tmp/b.vcal", 1368}, {"/tmp/c.vcal", 816}};
    panel.setWaterCalibrationFiles(options, {"/tmp/c.vcal", "/tmp/c.vcal"});
    require(calCombo->currentData().toString().isEmpty() && calCombo->findData("/tmp/c.vcal") < 0 &&
            !panel.findChild<QComboBox *>("waterCalibrationComboBox816"), "legacy selection cannot restore a foreign file");
    panel.setWaterCalibrationFiles(options, {"/tmp/a.vcal", "/tmp/c.vcal"});
    panel.setWaterCalibration("cal-a", "a.vcal", "ppmv", false, {});
    require(calLabel->text() == QStringLiteral("1368 nm") && calCombo->count() == 3 && calCombo->isEnabled() &&
            calCombo->currentText() == "a.vcal" && calCombo->currentData() == "/tmp/a.vcal", "selected calibration is displayed");
    QString selectedPath;
    const auto connection = QObject::connect(&panel, &TcpWavePanel::waterCalibrationFileSelected,
                                             [&selectedPath](int wave, const QString &path) { if (wave == 1368) selectedPath = path; });
    calCombo->showPopup();
    require(calCombo->popupMenu()->actions().size() == 3 && calCombo->findData("/tmp/c.vcal") < 0, "popup filters by wavelength");
    calCombo->popupMenu()->actions().at(2)->trigger();
    calCombo->hidePopup();
    QObject::disconnect(connection);
    require(selectedPath == "/tmp/b.vcal" && calCombo->currentText() == "b.vcal", "selection emits the full path");
    panel.setWaterCalibration("cal-b", "b.vcal", "ppmv", false, {});
    panel.setWaterCalibration("cal-b", "b.vcal", "ppmv", true, {});
    require(!calCombo->isEnabled(), "lock-only changes disable selection");
    panel.setWaterCalibration({}, {}, {}, false, {});
    panel.setWaterCalibrationFiles(options);
    require(calCombo->isEnabled() && calCombo->currentText() == QStringLiteral("未选用"), "Chinese placeholder");
    panel.setEnglish(true);
    require(calCombo->accessibleName().contains("Calibration file") && calCombo->currentText() == "Not selected", "English label and placeholder");
    panel.setWaterCalibrationFiles({});
    require(!calCombo->isEnabled(), "empty file list disables selection");
    panel.setEnglish(false);
    panel.setWaterCalibration("cal-a", "sample.vcal", "ppmv", false, {});

    // Verify sub-card title bar height and top inset stay identical across compact/default and wide/maximized sizes.
    const auto collectHeaderMetrics = [&panel]() {
        QList<std::pair<int, int>> metrics;
        for (auto *box : panel.findChildren<QGroupBox *>(QStringLiteral("sensorGroupBox"))) {
            if (!box->isVisibleTo(&panel)) continue;
            auto *bar = box->findChild<QWidget *>(QStringLiteral("sectionTitleBar"), Qt::FindDirectChildrenOnly);
            if (!bar) continue;
            metrics.append(std::make_pair(bar->geometry().top(), bar->height()));
        }
        return metrics;
    };
    panel.setCompactLayout(true);
    panel.resize(1200, 560);
    QApplication::processEvents();
    const auto compactHeaders = collectHeaderMetrics();
    panel.setCompactLayout(false);
    panel.resize(1860, 460);
    QApplication::processEvents();
    const auto wideHeaders = collectHeaderMetrics();
    require(!compactHeaders.isEmpty() && compactHeaders == wideHeaders,
            "sub-card title bar height and top position stay invariant between default and maximized sizes");
    for (const auto &entry : compactHeaders) {
        require(entry.first <= 4 && entry.second == compactHeaders.first().second,
                "every sub-card title bar stays pinned to the card top with uniform height");
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    panel.appendWaterSample(0, "one", now, 12.5, 30.0);
    panel.appendWaterSample(0, "one", now, 12.5, 30.0);
    panel.appendWaterSample(0, "two", now + 1, 13.0, std::numeric_limits<double>::quiet_NaN());
    panel.testFlushLiveDisplay();
    require(plots[4]->property("sampleCount").toInt() == 2 && plots[5]->property("sampleCount").toInt() == 1,
            "water charts deduplicate features and require a height for the profile");
    panel.appendWaterSample(0, "two", now + 1, 13.0, 35.0);
    panel.testFlushLiveDisplay();
    require(plots[4]->property("sampleCount").toInt() == 2 && plots[5]->property("sampleCount").toInt() == 2,
            "a timely later height completes the profile point without duplicating concentration");
    panel.appendWaterSample(1, "other", now + 2, 4.0, 60.0);
    panel.testFlushLiveDisplay();
    require(plots[4]->property("sampleCount").toInt() == 2 && plots[5]->property("sampleCount").toInt() == 2 &&
            !panel.findChild<QWidget *>("waterConcentrationPlot1") && !panel.findChild<QWidget *>("waterAveragePlot1"),
            "foreign water samples are ignored rather than mapped to CH0");
    auto *profile = plots[5];
    auto *summary = panel.findChild<QLabel *>("waterProfileSummary");
    auto *profileCard = profile->parentWidget();
    auto *resolution = dynamic_cast<VaporView::SingleLevelPopupComboBox *>(profileCard->findChild<QComboBox *>("waterProfileResolution0"));
    require(resolution && resolution->currentData().toInt() == 5 && resolution->count() == 6, "profile defaults to five meters");
    auto *resolutionMenu = resolution->popupMenu();
    QPushButton *clearProfile = nullptr;
    for (auto *candidate : profileCard->findChildren<QPushButton *>())
        if (candidate->text() == QStringLiteral("清空")) clearProfile = candidate;
    require(summary && resolutionMenu && clearProfile, "profile controls available");
    require(!panel.findChild<QWidget *>("waterProfileResolution1"), "only the in-situ channel has profile controls");
    const auto chooseResolution = [&](int meters) {
        resolution->showPopup();
        require(waitUntil([&] { return resolutionMenu->isVisible(); }), "resolution popup opens");
        for (auto *action : resolutionMenu->actions()) if (action->text() == QStringLiteral("%1 m").arg(meters)) {
            action->trigger();
            resolutionMenu->hide();
            require(resolution->currentData().toInt() == meters, "resolution selection updates the combo");
            return;
        }
        require(false, "resolution option exists");
    };
    chooseResolution(10);
    require(profile->property("layerCount").toInt() == 1 && profile->property("sampleCount").toInt() == 2,
            "coarser resolution combines historical layers");
    chooseResolution(5);
    for (int i = 0; i < 1501; ++i) panel.appendWaterSample(0, QString::number(i), now + 2 + i, 13, 50);
    panel.testFlushLiveDisplay();
    require(plots[4]->property("sampleCount").toInt() == 1000 && profile->property("layerCount").toInt() == 3 &&
            profile->property("sampleCount").toInt() == 1503, "1000-frame trend cannot evict profile layers");
    panel.clearWaterSamples(); // The same path used on disconnect.
    require(plots[4]->property("sampleCount").toInt() == 0 && profile->property("sampleCount").toInt() == 1503,
            "disconnect clears only the time series");
    panel.hide(); panel.show();
    require(profile->property("layerCount").toInt() == 3, "reopening retains the profile");

    // Two vertically aligned layers separated by three empty bins. Inspect the actual
    // plotted pixels and hover the lower node, without depending on private plot geometry.
    clearProfile->click();
    panel.setWaterCalibration("small", "small.vcal", "mol/mol", false, {});
    panel.appendWaterSample(0, "lower", now + 2000, 0.00125, 20);
    panel.appendWaterSample(0, "upper", now + 2001, 0.00125, 40);
    panel.setEnglish(true);
    QApplication::processEvents();
    const auto image = profile->grab().toImage();
    const QColor blue = VaporView::appThemeColor(VaporView::AppThemeColor::PlotSeriesWaveBlue, image.pixelColor(0, 0).lightness() < 128);
    int top = image.height(), bottom = -1;
    QPoint lower;
    for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) {
        if (image.pixelColor(x, y) != blue) continue;
        top = std::min(top, y);
        if (y > bottom) { bottom = y; lower = QPoint(x, y); }
    }
    require(bottom - top > 12, "both layer nodes are rendered");
    // Match blended antialiased blue too: a thin connecting line need not contain a solid pixel.
    for (int x = lower.x() - 4; x <= lower.x() + 4; ++x) {
        auto pixel = image.pixelColor(x, (top + bottom) / 2);
        require(pixel.blue() - pixel.red() < 20, "no profile line across empty bins");
    }
    QPointF local = QPointF(lower) / image.devicePixelRatio();
    QMouseEvent move(QEvent::MouseMove, local, profile->mapToGlobal(local), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(profile, &move);
    require(profile->toolTip().contains(QStringLiteral("20–25 m")) && profile->toolTip().contains("22.5 m") &&
            profile->toolTip().contains("Mean: 0.00125 (mol/mol)") && profile->toolTip().contains("Samples: 1") &&
            profile->toolTip().contains(QStringLiteral("Sample SD: —")), "hover preserves the small mean and explains the bin and uncertainty");
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(profile, &leave);
    require(profile->toolTip().startsWith("X:"), "leaving a node restores the axes tooltip");
    clearProfile->click();
    resolution->setCurrentIndex(resolution->findData(0));
    require(resolution->currentText() == "Unbinned", "English unbinned label");
    panel.setEnglish(false);
    require(resolution->currentText() == QStringLiteral("不分箱格"), "Chinese unbinned label");
    panel.setEnglish(true);
    for (int i = 0; i < 3; ++i) panel.appendWaterSample(0, QStringLiteral("sub-%1").arg(i), now + 3000 + i, 10, 10.1 + 0.4 * i);
    panel.testFlushLiveDisplay();
    require(profile->property("layerCount").toInt() == 3, "submeter points remain distinct");
    for (int meters : {1, 5, 50}) {
        resolution->setCurrentIndex(resolution->findData(meters));
        require(profile->property("layerCount").toInt() == 1 && profile->property("sampleCount").toInt() == 3, "binned submeter samples combine");
    }
    resolution->setCurrentIndex(resolution->findData(0));
    for (int i = 0; i < 200; ++i)
        panel.appendWaterSample(0, QStringLiteral("near-%1").arg(i), now + 3100 + i, 20.01 + i * 0.00004, 30.01 + i * 0.00004);
    panel.testFlushLiveDisplay();
    require(profile->property("layerCount").toInt() == 4 && profile->property("sampleCount").toInt() == 203,
            "near-identical samples occupy one fine spatial cell");
    for (int i = 0; i < 200; ++i)
        panel.appendWaterSample(0, QStringLiteral("dense-%1").arg(i), now + 3400 + i, 15, 100 + i * 0.06);
    panel.appendWaterSample(0, "high", now + 3700, 15, 2000);
    panel.testFlushLiveDisplay();
    const auto scatter = profile->grab().toImage();
    const int rendered = profile->property("renderedPointCount").toInt();
    require(profile->property("layerCount").toInt() == 205 && rendered >= 4 && rendered < 205, "scatter culls visually overlapping points");
    bool hovered = false;
    for (int y = 0; !hovered && y < scatter.height(); ++y) for (int x = 0; !hovered && x < scatter.width(); ++x) {
        if (scatter.pixelColor(x, y) != blue) continue;
        const QPointF pos = QPointF(x, y) / scatter.devicePixelRatio();
        QMouseEvent hover(QEvent::MouseMove, pos, profile->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(profile, &hover);
        hovered = profile->toolTip().startsWith("Height: ") && profile->toolTip().contains("Concentration: ") &&
                  profile->toolTip().contains("Merged samples: 200");
    }
    require(hovered, "hover reports the retained scatter point and merged count");
    clearProfile->click();
    require(profile->property("layerCount").toInt() == 0 && profile->property("sampleCount").toInt() == 0, "clear resets scatter data");
    resolution->setCurrentIndex(resolution->findData(5));
    require(profile->property("layerCount").toInt() == 0, "clear resets binned data");
    panel.setWaterCalibration("cal-b", "other.vcal", "ppmv", false, {});
    require(plots[4]->property("sampleCount").toInt() == 0 && plots[5]->property("sampleCount").toInt() == 0,
            "calibration changes clear prior measurements");
    require(acquisitionRequests == 0, "display selections do not send acquisition commands");
}

static void measureWavePageScrolling(bool stream)
{
    TcpWavePanel panel;
    panel.setFpgaMode(true);
    auto page = std::unique_ptr<QScrollArea>(qobject_cast<QScrollArea *>(panel.createWaveformPage(nullptr)));
    page->resize(1280, 720);
    page->show();
    VaporView::updateTopLevelCardShadows(page.get(), 1.0);
    panel.setWaterCalibration("test", "test", QStringLiteral("ppmv·m"), false, {});
    QVector<double> wave(4096);
    for (int i = 0; i < wave.size(); ++i)
        wave[i] = std::sin(i * 0.09) + 0.15 * std::cos(i * 0.31);
    const auto start = QDateTime::currentMSecsSinceEpoch() - 10000;
    panel.setFpgaWaveform(0x20, {wave}, {"ADC"}, {}, wave.size(), true);
    panel.setFpgaWaveform(0x30, {wave, wave, wave}, {"H1", "H2", "H2/mean(H1)"}, {}, wave.size(), true);
    for (int i = 0; i < 1000; ++i) {
        panel.setFpgaSecondHarmonicPeak(0x30, i, i, wave[i], false, qQNaN(), start + i * 10);
        panel.appendWaterSample(0, QString::number(i), start + i * 10, 2 + wave[i], i % 200, 4);
    }
    panel.testFlushLiveDisplay();
    QApplication::processEvents();
    auto *adc = page->findChild<QWidget *>("wavePageRawChannel0");
    require(adc, "scroll benchmark has a raw waveform");
    const QImage initialFrame = adc->grab().toImage();
    auto *bar = page->verticalScrollBar();
    require(bar->maximum() > 0, "wave page has a scrollable viewport");
    int delta = -120;
    QVector<double> elapsed;
    for (int i = 0; i < 200; ++i) {
        if (bar->value() == bar->maximum()) delta = 120;
        if (bar->value() == bar->minimum()) delta = -120;
        const int previous = bar->value();
        const QPoint pos = page->viewport()->rect().center();
        QWheelEvent wheel(pos, page->viewport()->mapToGlobal(pos), {}, QPoint(0, delta),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QElapsedTimer timer;
        timer.start();
        if (stream && i % 6 == 0) {
            std::rotate(wave.begin(), wave.begin() + 1, wave.end());
            panel.setFpgaWaveform(0x20, {wave}, {"ADC"}, {}, wave.size(), true);
            panel.setFpgaWaveform(0x30, {wave, wave, wave}, {"H1", "H2", "H2/mean(H1)"}, {}, wave.size(), true);
            panel.setFpgaSecondHarmonicPeak(0x30, 1000 + i, 1000 + i, wave[0], false, qQNaN(), start + 10000 + i);
            panel.testFlushLiveDisplay();
        }
        QApplication::sendEvent(page->viewport(), &wheel);
        QApplication::processEvents();
        require(bar->value() != previous, "wheel event scrolls the waveform page");
        elapsed.append(timer.nsecsElapsed() / 1e6);
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::cout << "wheel + Qt events (ms) p50=" << elapsed[99] << " p95=" << elapsed[189]
              << " max=" << elapsed.last() << '\n';
    bar->setValue(bar->minimum());
    QApplication::processEvents();
    const QImage lastFrame = adc->grab().toImage();
    require((lastFrame != initialFrame) == stream, "scrolling exposes the latest complete waveform");
    require(adc->grab().toImage() == lastFrame, "repeated exposure preserves the plotted pixels");
    panel.setFpgaWaveform(0x20, {}, {}, {}, 0);
    require(adc->grab().toImage() != lastFrame, "clearing acquisition removes the cached trace");
}

int main(int argc, char **argv)
{
    QTemporaryDir settingsDir;
    require(settingsDir.isValid(), "temporary settings directory");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDir.path());

    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("VaporViewTcpWavePanelTest"));
    app.setApplicationName(QStringLiteral("tcp_wave_panel_test"));
    if (app.arguments().contains("--scroll-benchmark")) {
        measureWavePageScrolling(app.arguments().contains("--stream"));
        return 0;
    }

    if (app.arguments().contains(QStringLiteral("--fpga-display-only"))) {
        {
        TcpWavePanel panel;
        QWidget owner;
        panel.setFpgaMode(true);
        auto *plot = panel.createWaveformPage(&owner)->findChild<QWidget *>("wavePageRawChannel0");
        require(plot, "raw ADC page plot exists");
        plot->setFixedSize(320, 140);
        QVector<double> adc(1000, 0.0);
        adc[0] = 1;
        panel.setFpgaWaveform(0x20, {adc}, {"ADC"}, "complete", 10000, false, 10);
        const auto baseline = plot->grab().toImage();
        require(plot->property("xAxisRightLabel").toString() == "9990", "ADC axis ends on the last displayed sample");
        // Even adjacent display points must both survive a narrow plot.
        for (int i : {500, 501}) {
            adc[i] = 1;
            panel.setFpgaWaveform(0x20, {adc}, {"ADC"}, "complete", 10000, false, 10);
            require(plot->grab().toImage() != baseline, "individual ADC spikes survive pixel compression");
            adc[i] = 0;
        }
    }
    testCycleTrendBatch();
    testLiveWaterCards();
        testFpgaWaveDisplaySelection();
        return 0;
    }
    WaterProfileAccumulator accumulator;
    for (int i = 0; i <= WaterProfileAccumulator::maxUnbinnedPoints; ++i)
        accumulator.append(0, QString::number(i), i, i, 10.1 + (i % 3) * 0.4);
    const auto raw = accumulator.rawPoints(0);
    quint64 represented = 0;
    for (const auto &point : raw) represented += point.sampleCount;
    const int n = WaterProfileAccumulator::maxUnbinnedPoints + 1;
    require(raw.size() <= WaterProfileAccumulator::maxUnbinnedPoints && represented == quint64(n) &&
            accumulator.rawSampleCount(0) == represented, "adaptive compaction preserves every accepted sample");
    for (int meters : {1, 5, 50}) {
        const auto layers = accumulator.layers(0, meters);
        require(layers.size() == 1 && layers[0].sampleCount == represented && layers[0].meanConcentration == (n - 1) / 2.0 &&
                std::abs(layers[0].stdDev - std::sqrt(double(n) * (n + 1) / 12)) < 1e-8, "compaction preserves exact binned moments");
    }
    testInvalidPortPublishesStructuredWarning();
    testSocketLifecyclePublishesStructuredLogs();
    testConnectionButtonAfterModeSwitch();
    testPeerDisconnectDrainsCompleteFrames();
    testAsyncSocketDisconnectAndReplacement();
    testPeakFilterHistoryRebuild();
    testSocketErrorPublishesStructuredError();
    testInvalidStreamAndPayloadCorrectionPublishStructuredLogs();
    testInvalidTcpStreamDoesNotGrowBacklog();
    testWavePlotXAxisLabelsUseClockTime();
    {
        TcpWavePanel panel;
        panel.setRemoteSkyMode(true);
        panel.setUiTestMode(true);
        panel.setRemoteWaveTcpState(VaporView::DeviceState::Disconnected);
        const QVector<float> samples{0.1f, 0.8f, 0.2f};
        VaporView::WaveformFeature feature;
        feature.host_time_us = 1'700'000'000'000'000ULL;
        feature.peak = 0.8f;
        feature.quality_flags = 0;
        panel.injectRemoteRawSignalFrame(feature.host_time_us, samples);
        panel.injectRemoteSecondHarmonicFrame(feature.host_time_us, samples);
        panel.injectRemoteWaveformFeature(feature);
        panel.testFlushLiveDisplay();
        require(isClockTimeLabel(panel.testRawXAxisLabel()) &&
                    isClockTimeLabel(panel.testHarmonicXAxisLabel()) &&
                    isClockTimeLabel(panel.testPeakXAxisLabel()),
                "all three UI-test plots receive data without a real remote connection");
        panel.setUiTestConnected(false);
        const QString previousTime = panel.testRawXAxisLabel();
        panel.injectRemoteRawSignalFrame(feature.host_time_us + 10'000'000ULL, samples);
        panel.testFlushLiveDisplay();
        require(panel.testRawXAxisLabel() == previousTime,
                "simulated disconnect stops incoming waveform frames");
        panel.setUiTestMode(false);
        require(!panel.isConnected(),
                "leaving UI test mode returns the panel to disconnected state");
    }
    testRemoteSkyModeKeepsLocalEndpointText();
    testPeakPlotModeSwitch();
    testNormalizedWaveformGapsRender();
    testInSituTrendWindows();
    testFpgaPeakHeaderStaysStable();
    {
        TcpWavePanel panel;
        panel.setFpgaMode(true);
        std::unique_ptr<QScrollArea> page(qobject_cast<QScrollArea *>(panel.createWaveformPage(nullptr)));
        page->resize(1280, 720);
        page->show();
        const auto checkPairs = [&] {
            const auto rows = page->findChildren<QWidget *>("waveformPageRow");
            require(rows.size() == 8, "all eight graphs exist");
            QList<QRect> previous;
            require(waitUntil([&] {
                QList<QRect> current;
                for (auto *row : rows) current.append(row->geometry());
                if (previous != current) {
                    previous = current;
                    return false;
                }
                if (page->horizontalScrollBar()->maximum() != 0) return false;
                for (int i = 0; i < 8; i += 2) {
                    const QRect left = current[i], right = current[i + 1];
                    if (left.top() != right.top() || left.right() >= right.left() ||
                        qAbs(left.width() - right.width()) > 1 || left.width() <= page->width() * 0.4) return false;
                    if (i && left.top() <= std::max(current[i - 2].bottom(), current[i - 1].bottom())) return false;
                }
                return true;
            }), "four stable equal-width pairs fit without overlapping the taller plot or its handle");
        };
        checkPairs();
        const int pairedHeight = page->widget()->height();
        auto *rawRow = page->findChild<QWidget *>("wavePageRawChannel0")->parentWidget()->parentWidget();
        rawRow->setFixedHeight(250);
        checkPairs();
        require(VaporViewTest::stableFirstFrame("wave headers", page->widget(),
                                                [&] { page->resize(650, 720); }, [&] {
            const auto rows = page->findChildren<QWidget *>("waveformPageRow");
            require(rows.size() == 8, "all waveform rows exist");
            require(page->findChildren<QWidget *>("waveformRowResizeHandle").size() == 8, "every row retains its resize handle");
            int bottom = -1;
            for (auto *row : rows) {
                require(row->y() > bottom && row->width() > page->width() * 0.8, "narrow plots stack without overlap");
                bottom = row->geometry().bottom();
                const auto cards = row->findChildren<QWidget *>("waveformPageCard", Qt::FindDirectChildrenOnly);
                require(cards.size() == 1 && cards.first()->width() > row->width() * 0.8, "one full-width card per row");
            }
            return VaporViewTest::cardGeometry(page.get(), {rows[5], rows[6], rows[7]});
        }), "wrapped wave rows must settle on resize");
        require(page->widget()->height() > pairedHeight && page->horizontalScrollBar()->maximum() == 0,
                "four rows shorten the scroll content relative to eight");
        panel.setEnglish(true);
        page->resize(900, 820);
        QApplication::processEvents();
        checkPairs();
        require(rawRow->height() == 250, "a custom raw plot height survives both reflows and translation");
    }
    testLiveStabilityHeaders();
    testCycleTrendBatch();
    testLiveWaterCards();
    testFpgaWaveDisplaySelection();
    {
        TcpWavePanel panel;panel.setConnectionEndpoint("127.0.0.9",9901);panel.setFpgaMode(true);
        panel.setFpgaWaveform(0x20,{{1,2,3}},{"ADC"},"ADC complete",3);
        panel.setFpgaWaveform(0x30,{{10,20,30},{40,50,60},{4,2.5,2}},{"H1","H2","H2/mean(H1)"},"DLIA complete",3);
        auto *raw=panel.findChild<QWidget*>("tcpWaveRawPlot");
        auto *dlia=panel.findChild<QWidget*>("tcpWaveHarmonicPlot");
        auto *h2=panel.findChild<QWidget*>("fpgaWaveH2Plot");
        auto *peaks=panel.findChild<QWidget*>("tcpWavePeakTrendPlot");
        panel.resize(1500,900);panel.show();QApplication::processEvents();
        // This waveform test exercises all four traces. The default shows the three water cards.
        panel.findChild<VaporView::SingleLevelPopupMenuRow *>("tcpWaveDisplayShowAllMenuAction")->click();
        require(raw->isVisible()&&h2->isVisible()&&dlia->isVisible()&&peaks->isVisible(),"FPGA monitor displays all four graphs");
        auto *rawButton=panel.findChild<QPushButton*>("fpgaMonitorRawButton");
        auto *harmonicButton=panel.findChild<QPushButton*>("fpgaMonitorHarmonicButton");
        require(rawButton&&harmonicButton&&rawButton->isVisible()&&harmonicButton->isVisible()
            &&!rawButton->isEnabled()&&!harmonicButton->isEnabled(),"relay title buttons wait for hardware readiness");
        panel.setFpgaAcquisitionState(true,false,false,false);QApplication::processEvents();
        require(rawButton->isEnabled()&&harmonicButton->isEnabled()
            &&!rawButton->geometry().intersects(harmonicButton->geometry()),"two ready controls fit the title bar without overlap");
        bool requestedRaw=false,requestedEnabled=false;int requestedCount=0;
        QObject::connect(&panel,&TcpWavePanel::fpgaAcquisitionRequested,&panel,[&](bool raw,bool enabled){
            requestedRaw=raw;requestedEnabled=enabled;++requestedCount;
        });
        rawButton->click();require(requestedRaw&&requestedEnabled&&requestedCount==1,"raw control requests stream start");
        require(rawButton->text().contains(QStringLiteral("开始")),"click does not invent confirmed acquisition state");
        panel.setFpgaAcquisitionState(true,true,false,false);rawButton->click();harmonicButton->click();
        require(requestedCount==1,"busy relay controls cannot duplicate requests");
        panel.setFpgaAcquisitionState(true,false,true,true);
        harmonicButton->click();require(!requestedRaw&&!requestedEnabled&&requestedCount==2,"harmonic control stops shared acquisition");
        panel.setEnglish(true);require(rawButton->text().contains("Stop")&&harmonicButton->text().contains("Stop"),"acquisition buttons translate with readback state");
        panel.setEnglish(false);
        QStringList titles;
        for(auto *label:panel.findChildren<QLabel*>("sectionTitleLabel"))titles.append(label->text());
        require(titles.contains("波形监控")&&titles.contains("一次谐波H1")&&titles.contains("二次谐波H2")
            &&!titles.contains("原始信号")&&titles.contains("归一化二次谐波")
            &&titles.contains("归一化二次谐波峰值趋势"),"FPGA monitor names both normalized graphs explicitly");
        require(panel.testFirstHarmonicSamples()==QVector<float>({10,20,30})
            &&panel.testSecondHarmonicSamples()==QVector<float>({40,50,60})
            &&h2->property("sampleCount").toInt()==3&&dlia->property("sampleCount").toInt()==3,
            "FPGA mode renders H1 and H2 from the same DLIA cycle instead of ADC RAW");
        panel.setFpgaWaveform(0x20,{{99,98}},{"ADC"},"ADC only",2);
        require(panel.testFirstHarmonicSamples()==QVector<float>({10,20,30}),"ADC updates cannot replace the H1 graph");
        require(!raw->property("xAxisTimeMode").toBool()&&panel.testRawXAxisLabel()=="2",
            "FPGA x axis uses sample position rather than invented wall-clock time");
        require(!panel.findChild<QComboBox*>("fpgaMonitorChannelCombo"), "only CH0 is displayed without a selector");
        require(!panel.findChild<QComboBox*>("fpgaMonitorComponentCombo")&&panel.testHarmonicSamples()==QVector<float>({4,2.5,2}),
            "FPGA displays the validated normalized samples rather than raw H2 amplitudes");
        panel.setFpgaSecondHarmonicPeak(0x30,1,100,4,false);
        panel.setFpgaSecondHarmonicPeak(0x30,1,100,4,false);
        panel.setEnglish(true);panel.setEnglish(false);
        require(panel.testPeakValues()==QVector<float>({4}),"duplicate cycles and language refresh do not add peaks");
        auto *otherH1 = panel.findChild<QWidget *>("tcpWaveRawPlot1");
        auto *otherH2 = panel.findChild<QWidget *>("fpgaWaveH2Plot1");
        auto *otherNorm = panel.findChild<QWidget *>("tcpWaveHarmonicPlot1");
        auto *otherTrend = panel.findChild<QWidget *>("tcpWavePeakTrendPlot1");
        require(!otherH1 && !otherH2 && !otherNorm && !otherTrend, "home has no second FPGA lane");
        panel.setFpgaWaveform(0x31,{{99},{98},{97}}, {"H1","H2","H2/mean(H1)"},"foreign",1);
        panel.setFpgaSecondHarmonicPeak(0x31,2,200,10,true);
        panel.testFlushLiveDisplay();
        require(panel.testFirstHarmonicSamples(1).isEmpty() && panel.testSecondHarmonicSamples(1).isEmpty() &&
                panel.testHarmonicSamples(1).isEmpty() && panel.testPeakValues(1).isEmpty() &&
                panel.testHarmonicSamples()==QVector<float>({4,2.5,2}) && panel.testPeakValues()==QVector<float>({4}),
                "foreign DLIA frames cannot populate or replace CH0");
        panel.setFpgaWaveform(0x30,{{1,2},{3,4},{5,6},{7,8},{std::hypot(5,7)/std::hypot(1,3),std::hypot(6,8)/std::hypot(2,4)}},
            {"I1","Q1","I2","Q2","H2/mean(H1)"},"IQ complete",2);
        require(panel.testHarmonicSamples().size()==2&&std::abs(panel.testHarmonicSamples().first()-std::hypot(5,7)/std::hypot(1,3))<0.0001,
            "IQ-only format displays the normalized harmonic magnitudes");
        require(panel.testFirstHarmonicSamples().size()==2&&panel.testSecondHarmonicSamples().size()==2
            &&std::abs(panel.testFirstHarmonicSamples().first()-std::hypot(1,3))<0.0001
            &&std::abs(panel.testSecondHarmonicSamples().first()-std::hypot(5,7))<0.0001,
            "IQ-only H1 and H2 graphs display magnitudes of their respective quadrature pairs");
        panel.setFpgaWaveform(0x30,{{1,2,3,4},{8,4,1,2},{2,1,0.25,0.5}},
            {"H1","H2","H2/mean(H1)"},"complete",4);
        require(panel.testFirstHarmonicSamples()==QVector<float>({1,2,3,4})
            &&panel.testSecondHarmonicSamples()==QVector<float>({8,4,1,2})
            &&panel.testHarmonicSamples()==QVector<float>({2,1,0.25,0.5}),
            "CH0 preserves the supplied scan origin even with a boundary H2 peak");
        panel.setFpgaSecondHarmonicPeak(0x30,2,200,10,true);
        panel.testFlushLiveDisplay();
        require(panel.findChild<QLabel*>("fpgaMonitorPeakInfo")->text()=="预览峰值 · 最新："
            &&panel.findChild<QLabel*>("fpgaMonitorPeakValue")->text()=="10","bounded previews show the latest peak and retain the preview label");
        panel.setFpgaWaveform(0x30,{{},{},{},{},{}},{"I1","Q1","I2","Q2","H2/mean(H1)"},"incomplete",2);
        require(raw->property("sampleCount").toInt()==0&&h2->property("sampleCount").toInt()==0
            &&dlia->property("sampleCount").toInt()==0,"invalid FPGA cycle clears all three harmonic waveforms");
        panel.setFpgaSecondHarmonicPeak(0x30,3,300,std::numeric_limits<double>::quiet_NaN(),false);
        panel.testFlushLiveDisplay();
        require(panel.testPeakValues().size()==3&&std::isnan(panel.testPeakValues().last()),"invalid cycles leave a gap in the trend");
        require(panel.findChild<QLabel*>("fpgaMonitorPeakValue")->text()==QStringLiteral("—"), "invalid latest peaks never retain the previous numeric result");
        QMetaObject::invokeMethod(&panel,"onClearPeakPlotClicked");
        panel.setEnglish(true);panel.setEnglish(false);
        panel.setFpgaSecondHarmonicPeak(0x30,3,300,4,false);
        panel.testFlushLiveDisplay();
        require(panel.testPeakValues().isEmpty(),"cleared peaks are not replayed by display refresh or a duplicate cycle");
        panel.setFpgaWaveform(0x30,{{1},{2},{2}}, {"H1","H2","H2/mean(H1)"},"complete",1);
        panel.setFpgaSecondHarmonicPeak(0x30,4,400,2,false);
        panel.testFlushLiveDisplay();
        panel.setRemoteSkyMode(true);
        require(panel.testHarmonicSamples().isEmpty()&&panel.testPeakValues().isEmpty(),"changing data hosts discards the previous FPGA waveforms and trends");
        panel.setRemoteSkyMode(false);
        panel.injectRemoteRawSignalFrame(1,{99,99});panel.testFlushLiveDisplay();
        require(raw->property("sampleCount").toInt()==0,"TCP data cannot overwrite FPGA data");
        panel.toggleConnection();require(!panel.isConnecting(),"FPGA monitor cannot open a TCP socket");
        panel.setUiTestMode(true);
        QWidget waveOwner;
        auto *wavePage = panel.createWaveformPage(&waveOwner);
        auto *adc = wavePage->findChild<QWidget *>("wavePageRawChannel0");
        panel.setFpgaWaveform(0x21,{{1,2,3}},{"ADC"},"Simulated RAW",3);
        panel.setFpgaSecondHarmonicPeak(0x31,10,1000,23,false);
        panel.testFlushLiveDisplay();
        require(adc && !adc->property("sampleCount").toInt() && !wavePage->findChild<QWidget *>("wavePageRawChannel1") &&
                panel.testPeakValues().isEmpty() && panel.testWavePageFirstHarmonicSamples(1).isEmpty(), "simulation rejects CH1");
        panel.setFpgaWaveform(0x30,{{1},{2},{2}}, {"H1","H2","H2/mean(H1)"},"simulated",1);
        panel.setFpgaSecondHarmonicPeak(0x30,10,1000,23,false);
        panel.testFlushLiveDisplay();
        panel.setUiTestMode(false);
        require(raw->property("sampleCount").toInt()==0&&peaks->property("sampleCount").toInt()==0,
            "leaving UI test mode discards simulated FPGA waveforms and peaks");
        panel.setFpgaMode(false);
        require(!h2->isVisible()&&panel.testSecondHarmonicSamples().isEmpty(),"direct mode hides and clears the FPGA H2 graph");
        require(!rawButton->isVisible()&&!harmonicButton->isVisible(),"direct mode hides FPGA acquisition controls");
        require(panel.host()=="127.0.0.9"&&panel.port()==9901&&raw->property("xAxisTimeMode").toBool(),
            "Direct restores the TCP endpoint and clock axis");
        panel.injectRemoteSecondHarmonicFrame(1000,{40,50,60});panel.testFlushLiveDisplay();
        require(panel.testHarmonicSamples()==QVector<float>({40,50,60}),"Direct TCP harmonic data is not normalized again");
    }
    std::cout << "tcp_wave_panel_test passed\n";
    return 0;
}
