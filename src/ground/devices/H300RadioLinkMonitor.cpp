#include "H300RadioLinkMonitor.h"
#include <QDateTime>
#include <QGuiApplication>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QRandomGenerator>

H300RadioLinkMonitor::H300RadioLinkMonitor(QObject *parent) : QObject(parent)
{
    connect(&socket_, &QUdpSocket::readyRead, this, &H300RadioLinkMonitor::read);
    interfaceTimer_.setInterval(10000);
    connect(&interfaceTimer_, &QTimer::timeout, this, [this] {
        bindAttempt_.invalidate();
        setTarget(true, target_);
    });
    connect(&pollTimer_, &QTimer::timeout, this, &H300RadioLinkMonitor::poll);
    connect(&sendTimer_, &QTimer::timeout, this, [this] {
        if (!pending_.isEmpty())
            socket_.writeDatagram(pending_.dequeue(), destination_, port_);
        if (pending_.isEmpty()) sendTimer_.stop();
    });
}

void H300RadioLinkMonitor::setTarget(bool enabled, const QString &host)
{
    enabled = enabled && !qEnvironmentVariableIsSet("VAPORVIEW_DISABLE_H300_PROBE") &&
        QGuiApplication::platformName() != "offscreen";
    if (enabled && target_ == host && bindAttempt_.isValid() && bindAttempt_.elapsed() < 10000) return;
    if (!enabled && !bindAttempt_.isValid()) return;
    target_ = host;
    QHostAddress local;
    if (enabled) {
        bindAttempt_.start();
        if (!interfaceTimer_.isActive()) interfaceTimer_.start();
        const QHostAddress remote(host.trimmed());
        int bestPriority = 0;
        for (const auto &iface : QNetworkInterface::allInterfaces()) {
            const auto flags = iface.flags();
            if (!flags.testFlag(QNetworkInterface::IsRunning) || !flags.testFlag(QNetworkInterface::CanBroadcast)
                || flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
            for (const auto &entry : iface.addressEntries()) {
                if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol || entry.prefixLength() <= 0) continue;
                int priority = 0;
                if (iface.humanReadableName().contains("H300", Qt::CaseInsensitive)) priority = 3;
                else if (remote.isInSubnet(entry.ip(), entry.prefixLength())) priority = 2;
                else if (QHostAddress("192.168.137.1").isInSubnet(entry.ip(), entry.prefixLength())) priority = 1;
                if (priority > bestPriority) {
                    bestPriority = priority;
                    local = entry.ip();
                }
            }
        }
        if (current_.active && socket_.localAddress() == local) return;
    } else {
        interfaceTimer_.stop();
        bindAttempt_.invalidate();
    }
    pollTimer_.stop();
    sendTimer_.stop();
    pending_.clear();
    socket_.close();
    nodes_.clear();
    channelReplies_.clear();
    current_ = {};
    cycle_ = 0;
    if (!local.isNull()) {
        start(local, port_);
        if (current_.active) return;
    }
    publish();
}

void H300RadioLinkMonitor::start(const QHostAddress &local, quint16 localPort)
{
    if (!socket_.bind(local, localPort, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) return;
    cookie_.resize(6);
    for (auto &byte : cookie_) byte = char(QRandomGenerator::global()->generate());
    current_.active = true;
    current_.boundLocalIp = local.toString();
    pollTimer_.start(2000);
    poll();
    publish();
}

void H300RadioLinkMonitor::expire(qint64 now)
{
    bool changed = false;
    for (auto it = nodes_.begin(); it != nodes_.end();) {
        auto age = now - it->lastSeenMs;
        if (age > 20000) {
            channelReplies_.remove(it.key());
            it = nodes_.erase(it);
            changed = true;
            continue;
        }
        if (age > 6000 && (it->connected || it->rssiValid || !it->connStateKnown)) {
            it->connected = it->rssiValid = false;
            it->connStateKnown = true;
            changed = true;
        }
        ++it;
    }
    if (changed) publish();
}

void H300RadioLinkMonitor::poll()
{
    expire(QDateTime::currentMSecsSinceEpoch());
    if (!pending_.isEmpty()) return;
    if (nodes_.isEmpty() || cycle_ == 0)
        pending_.enqueue(H300NetAt::scan(cookie_));
    cycle_ = (cycle_ + 1) % 5;
    for (auto &node : nodes_) {
        queueQueries(node);
    }
    sendTimer_.start(70);
}

void H300RadioLinkMonitor::queueQueries(H300RadioNodeStatus &node)
{
    if (node.role == H300RadioRole::Unknown)
        pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+MODE?"));
    pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+CONN_STATE"));
    pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+RSSI"));
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (!node.lastParameterQueryMs || now - node.lastParameterQueryMs >= 60000) {
        for (const auto command : {"AT+BSS_BW?", "AT+TXPOWER?", "AT+TX_MCS?", "AT+CHAN_LIST?"})
            pending_.enqueue(H300NetAt::query(cookie_, node.mac, command));
        node.lastParameterQueryMs = now;
    }
}

void H300RadioLinkMonitor::read()
{
    while (socket_.hasPendingDatagrams()) {
        const auto response = H300NetAt::decode(socket_.receiveDatagram().data(), cookie_);
        if (!response || (response->cmd != 2 && response->cmd != 4)) continue;
        const bool discovered = !nodes_.contains(response->mac);
        auto &node = nodes_[response->mac];
        node.mac = response->mac;
        if (discovered) {
            queueQueries(node);
            if (!sendTimer_.isActive()) sendTimer_.start(70);
        }
        node.lastSeenMs = QDateTime::currentMSecsSinceEpoch();
        if (response->cmd == 4) {
            // CHAN_LIST can arrive as one header, one datagram per frequency, then OK.
            const auto &fragment = response->payload;
            if (fragment.startsWith("+CHAN_LIST:")) channelReplies_[node.mac] = fragment;
            else if (fragment.startsWith('+')) channelReplies_.remove(node.mac);
            else if (channelReplies_.contains(node.mac)) channelReplies_[node.mac].append(fragment);
            auto pending = channelReplies_.find(node.mac);
            if (pending == channelReplies_.end()) {
                H300NetAt::updateParameters(node.parameters, fragment);
            } else if (pending->size() > 2048 || pending->trimmed().endsWith("ERROR")) {
                channelReplies_.erase(pending);
            } else if (pending->trimmed().endsWith("OK")) {
                H300NetAt::updateParameters(node.parameters, *pending);
                channelReplies_.erase(pending);
            }
            const auto mode = H300NetAt::role(response->payload);
            if (mode != H300RadioRole::Unknown) node.role = mode;
            if (auto state = H300NetAt::connected(response->payload)) {
                if (*state && node.connStateKnown && !node.connected) node.lastParameterQueryMs = 0;
                node.connStateKnown = true;
                node.connected = *state;
                if (!node.connected) node.rssiValid = false;
            }
            if (auto value = H300NetAt::rssi(response->payload); value && (!node.connStateKnown || node.connected)) {
                node.rssiValid = true;
                node.rssiDbm = *value;
            }
        }
        publish();
    }
}

void H300RadioLinkMonitor::publish()
{
    current_.hasAp = current_.hasSta = false;
    current_.ap = current_.sta = {};
    current_.allNodes = nodes_.values();
    for (const auto &node : current_.allNodes) {
        if (node.role == H300RadioRole::Ap && !current_.hasAp) {
            current_.ap = node;
            current_.hasAp = true;
        } else if (node.role == H300RadioRole::Sta && !current_.hasSta) {
            current_.sta = node;
            current_.hasSta = true;
        }
    }
    current_.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
    if (!override_) emit snapshotChanged(current_);
}

void H300RadioLinkMonitor::setOverrideSnapshot(const H300RadioLinkSnapshot &snapshot)
{
    override_ = snapshot;
    emit snapshotChanged(snapshot);
}

void H300RadioLinkMonitor::clearOverrideSnapshot()
{
    if (!override_) return;
    override_.reset();
    emit snapshotChanged(current_);
}
