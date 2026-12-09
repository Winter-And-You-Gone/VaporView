#include "H300RadioLinkMonitor.h"
#include <QDateTime>
#include <QGuiApplication>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QRandomGenerator>

H300RadioLinkMonitor::H300RadioLinkMonitor(QObject *parent) : QObject(parent)
{
    connect(&socket_, &QUdpSocket::readyRead, this, &H300RadioLinkMonitor::read);
    connect(&pollTimer_, &QTimer::timeout, this, &H300RadioLinkMonitor::poll);
    connect(&sendTimer_, &QTimer::timeout, this, [this] {
        if (!pending_.isEmpty())
            socket_.writeDatagram(pending_.dequeue(), destination_, port_);
        if (pending_.isEmpty()) sendTimer_.stop();
    });
}

void H300RadioLinkMonitor::setTarget(bool remoteMode, const QString &host)
{
    QHostAddress remote(host.trimmed());
    bool enabled = remoteMode && remote.protocol() == QAbstractSocket::IPv4Protocol &&
        !remote.isLoopback() && remote.toIPv4Address() && !remote.isMulticast() &&
        remote != QHostAddress::Broadcast && !qEnvironmentVariableIsSet("VAPORVIEW_DISABLE_H300_PROBE") &&
        QGuiApplication::platformName() != "offscreen";
    QString target = enabled ? remote.toString() : QString();
    if (target_ == target && (!enabled || current_.active ||
        (bindAttempt_.isValid() && bindAttempt_.elapsed() < 10000))) return;
    bindAttempt_.start();
    target_ = target;
    pollTimer_.stop();
    sendTimer_.stop();
    pending_.clear();
    socket_.close();
    nodes_.clear();
    current_ = {};
    cycle_ = 0;
    if (enabled) {
        for (const auto &iface : QNetworkInterface::allInterfaces()) {
            auto flags = iface.flags();
            if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
                flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
            for (const auto &entry : iface.addressEntries()) {
                if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol && entry.prefixLength() > 0 &&
                    remote.isInSubnet(entry.ip(), entry.prefixLength())) {
                    start(entry.ip(), port_);
                    if (current_.active) return;
                }
            }
        }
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
    for (const auto &node : nodes_) {
        queueQueries(node);
    }
    sendTimer_.start(70);
}

void H300RadioLinkMonitor::queueQueries(const H300RadioNodeStatus &node)
{
    if (node.role == H300RadioRole::Unknown)
        pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+MODE?"));
    pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+CONN_STATE"));
    pending_.enqueue(H300NetAt::query(cookie_, node.mac, "AT+RSSI"));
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
            const auto mode = H300NetAt::role(response->payload);
            if (mode != H300RadioRole::Unknown) node.role = mode;
            if (auto state = H300NetAt::connected(response->payload)) {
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
