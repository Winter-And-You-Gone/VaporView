#include "H300RadioLinkMonitor.h"
#include <QDateTime>
#include <QGuiApplication>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <algorithm>
#include <QUuid>

H300RadioLinkMonitor::H300RadioLinkMonitor(QObject *parent) : QObject(parent)
{
    connect(&socket_, &QUdpSocket::readyRead, this, &H300RadioLinkMonitor::read);
    interfaceTimer_.setInterval(10000);
    connect(&interfaceTimer_, &QTimer::timeout, this, [this] {
        bindAttempt_.invalidate();
        setTarget(true, target_);
    });
    connect(&pollTimer_, &QTimer::timeout, this, &H300RadioLinkMonitor::poll);
    connect(&sendTimer_, &QTimer::timeout, this, &H300RadioLinkMonitor::sendNext);
}

QHostAddress H300RadioLinkMonitor::selectCandidate(const QList<QHostAddress> &candidates,
                                                    const QHostAddress &previous, bool responsive)
{
    if (candidates.isEmpty()) return {};
    const auto index = candidates.indexOf(previous);
    if (index < 0) return candidates.first();
    return responsive ? previous : candidates[(index + 1) % candidates.size()];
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
        QList<QPair<int, QHostAddress>> ranked;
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
                if (priority) ranked.append({priority, entry.ip()});
            }
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        QList<QHostAddress> candidates;
        for (const auto &entry : ranked)
            if (!candidates.contains(entry.second)) candidates.append(entry.second);
        local = selectCandidate(candidates, previousCandidate_, current_.active && !nodes_.isEmpty());
        previousCandidate_ = local;
        if (current_.active && socket_.localAddress() == local) return;
    } else {
        previousCandidate_.clear();
        interfaceTimer_.stop();
        bindAttempt_.invalidate();
    }
    pollTimer_.stop();
    sendTimer_.stop();
    pending_.clear();
    if (!writes_.isEmpty() || awaitingApplyReadback_) {
        writes_.clear();
        awaitingWrite_ = false;
        applyReadback_.clear();
        applyReadbackValid_ = true;
        awaitingApplyReadback_ = false;
        emit applyFinished(false, "Interface changed");
    }
    socket_.close();
    nodes_.clear();
    parameterQueue_.clear();
    activeQuery_.reset();
    fragments_.clear();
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
        if ((!writes_.isEmpty() || awaitingApplyReadback_) &&
            (it.key() == transactionSta_ || it.key() == transactionAp_)) {
            ++it;
            continue;
        }
        auto age = now - it->lastSeenMs;
        if (age > 20000) {
            if (activeQuery_ && activeQuery_->mac == it.key()) activeQuery_.reset();
            parameterQueue_.removeIf([&](const auto &query) { return query.mac == it.key(); });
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
        for (auto field : {Field::Bandwidth, Field::Power, Field::Mcs, Field::Ack, Field::Channels})
            parameterQueue_.enqueue({node.mac, field});
        node.lastParameterQueryMs = now;
    }
}

void H300RadioLinkMonitor::refreshParameters(Target target)
{
    for (auto &node : nodes_) {
        if ((node.role == H300RadioRole::Ap && target != Target::Sta) ||
            (node.role == H300RadioRole::Sta && target != Target::Ap)) {
            parameterQueue_.removeIf([&](const auto &item) { return item.mac == node.mac; });
            node.lastParameterQueryMs = 0;
            queueQueries(node);
        }
    }
    if (current_.active) sendTimer_.start(70);
}

void H300RadioLinkMonitor::applyParameters(Target target, const H300RadioParameters &p)
{
    if (!writes_.isEmpty() || awaitingApplyReadback_) return;
    const int bw = p.bandwidthMHz.value_or(-1), mcs = p.mcs.value_or(-1);
    if ((bw != 1 && bw != 2 && bw != 4 && bw != 8) ||
        !H300NetAt::outputPowerDbm(p.txPowerLevel.value_or(-1)) ||
        (mcs != 255 && (mcs < 0 || mcs > 7) && mcs != 10) || p.ackTimeoutUs.value_or(-1) < 0) {
        emit applyFinished(false, "Invalid parameters");
        return;
    }
    if (mcs == 10 && bw != 1) { emit applyFinished(false, "MCS 10: 1 MHz"); return; }
    if (override_ || !current_.active) { emit applyFinished(false, "Offline"); return; }
    if (target != Target::Ap && (!current_.hasSta || !current_.sta.connected)) {
        emit applyFinished(false, "STA offline"); return;
    }
    if (target != Target::Sta && !current_.hasAp) { emit applyFinished(false, "AP offline"); return; }
    const auto enqueue = [&](const QString &mac, const QString &role) {
        writes_.enqueue({mac, role, "AT+BSS_BW=" + QByteArray::number(bw)});
        writes_.enqueue({mac, role, "AT+TXPOWER=" + QByteArray::number(*p.txPowerLevel)});
        writes_.enqueue({mac, role, "AT+TX_MCS=" + QByteArray::number(mcs)});
        writes_.enqueue({mac, role, "AT+ACKTMO=" + QByteArray::number(*p.ackTimeoutUs)});
    };
    writeTarget_ = target;
    transactionSta_ = target == Target::Ap ? QString{} : current_.sta.mac;
    transactionAp_ = target == Target::Sta ? QString{} : current_.ap.mac;
    if (target != Target::Ap) enqueue(current_.sta.mac, "STA");
    if (target != Target::Sta) enqueue(current_.ap.mac, "AP");
    sendTimer_.start(70);
}

void H300RadioLinkMonitor::finishWrite(bool success, const QString &detail)
{
    writes_.clear();
    awaitingWrite_ = false;
    fragments_.clear();
    if (!success) {
        refreshParameters(writeTarget_);
        emit applyFinished(false, detail);
        return;
    }

    applyReadback_.clear();
    applyReadbackValid_ = true;
    awaitingApplyReadback_ = true;
    const auto queueReadback = [&](const QString &mac) {
        parameterQueue_.removeIf([&](const ParameterQuery &query) {
            return query.mac == mac && query.field != Field::Channels;
        });
        auto node = nodes_.find(mac);
        if (node == nodes_.end()) return;
        node->lastParameterQueryMs = QDateTime::currentMSecsSinceEpoch();
        for (Field field : {Field::Bandwidth, Field::Power, Field::Mcs, Field::Ack}) {
            applyReadback_.insert(readbackKey(mac, field));
            parameterQueue_.enqueue({mac, field});
        }
    };
    if (writeTarget_ != Target::Ap) queueReadback(transactionSta_);
    if (writeTarget_ != Target::Sta) queueReadback(transactionAp_);
    if (applyReadback_.isEmpty()) {
        awaitingApplyReadback_ = false;
        emit applyFinished(true, "OK; readback incomplete");
        return;
    }
    sendTimer_.start(70);
}

QString H300RadioLinkMonitor::readbackKey(const QString &mac, Field field)
{
    return mac + QLatin1Char('|') + QString::number(static_cast<int>(field));
}

void H300RadioLinkMonitor::finishApplyReadback()
{
    if (!awaitingApplyReadback_ || !applyReadback_.isEmpty()) return;
    const QString detail = applyReadbackValid_ ? QStringLiteral("OK")
                                               : QStringLiteral("OK; readback incomplete");
    applyReadbackValid_ = true;
    awaitingApplyReadback_ = false;
    emit applyFinished(true, detail);
}

void H300RadioLinkMonitor::sendNext()
{
    if (activeQuery_ && queryDeadline_.hasExpired()) finishQuery({});
    if (!activeQuery_ && !writes_.isEmpty()) {
        const auto item = writes_.head();
        if (awaitingWrite_) {
            if (queryDeadline_.hasExpired()) finishWrite(false, item.role + " timeout");
            return;
        }
        if (writeTarget_ == Target::Both && !nodes_.value(transactionSta_).connected) {
            finishWrite(false, "STA offline");
            return;
        }
        if (!nodes_.contains(item.mac) || (item.role == "STA" && !nodes_.value(item.mac).connected)) {
            finishWrite(false, item.role + " offline");
            return;
        }
        queryCookie_ = QUuid::createUuid().toRfc4122().left(6);
        fragments_.clear();
        awaitingWrite_ = true;
        queryDeadline_ = QDeadlineTimer(1200);
        if (socket_.writeDatagram(H300NetAt::query(queryCookie_, item.mac, item.command), destination_, port_) < 0)
            finishWrite(false, item.role + " I/O error");
        return;
    }
    if (!pending_.isEmpty()) {
        socket_.writeDatagram(pending_.dequeue(), destination_, port_);
    } else if (!activeQuery_ && !parameterQueue_.isEmpty()) {
        activeQuery_ = parameterQueue_.dequeue();
        // Each static request gets its own reply cookie, including bare ERROR and continuation packets.
        do {
            queryCookie_.resize(6);
            for (auto &byte : queryCookie_) byte = char(QRandomGenerator::global()->generate());
        } while (queryCookie_ == cookie_);
        fragments_.clear();
        queryDeadline_ = QDeadlineTimer(1200);
        constexpr const char *commands[] = {"AT+BSS_BW?", "AT+TXPOWER?", "AT+TX_MCS?", "AT+ACKTMO?", "AT+CHAN_LIST?"};
        socket_.writeDatagram(H300NetAt::query(queryCookie_, activeQuery_->mac, commands[int(activeQuery_->field)]),
                              destination_, port_);
    } else if (!activeQuery_) {
        sendTimer_.stop();
    }
}

void H300RadioLinkMonitor::finishQuery(const QByteArray &payload)
{
    const ParameterQuery query = *activeQuery_;
    H300RadioParameters result;
    H300NetAt::updateParameters(result, payload);
    auto node = nodes_.find(query.mac);
    bool fieldValid = false;
    if (node != nodes_.end()) {
        switch (query.field) {
        case Field::Bandwidth: node->parameters.bandwidthMHz = result.bandwidthMHz; fieldValid = result.bandwidthMHz.has_value(); break;
        case Field::Power: node->parameters.txPowerLevel = result.txPowerLevel; fieldValid = result.txPowerLevel.has_value(); break;
        case Field::Mcs: node->parameters.mcs = result.mcs; fieldValid = result.mcs.has_value(); break;
        case Field::Ack: node->parameters.ackTimeoutUs = result.ackTimeoutUs; fieldValid = result.ackTimeoutUs.has_value(); break;
        case Field::Channels: node->parameters.channelsTenthsMHz = result.channelsTenthsMHz; fieldValid = !result.channelsTenthsMHz.isEmpty(); break;
        }
    }
    activeQuery_.reset();
    fragments_.clear();
    const QString key = readbackKey(query.mac, query.field);
    if (applyReadback_.remove(key)) applyReadbackValid_ = applyReadbackValid_ && fieldValid;
    publish();
    finishApplyReadback();
}

void H300RadioLinkMonitor::read()
{
    while (socket_.hasPendingDatagrams()) {
        const auto packet = socket_.receiveDatagram().data();
        if (awaitingWrite_) {
            const auto reply = H300NetAt::decode(packet, queryCookie_);
            if (reply && reply->cmd == 4 && reply->mac == writes_.head().mac &&
                packet.size() == 15 + quint8(packet[1]) * 256 + quint8(packet[2])) {
                const auto role = writes_.head().role;
                auto node = nodes_.find(reply->mac);
                if (node != nodes_.end()) node->lastSeenMs = QDateTime::currentMSecsSinceEpoch();
                fragments_ += reply->payload;
                if (queryDeadline_.hasExpired()) finishWrite(false, role + " timeout");
                else if (fragments_.trimmed() == "OK") {
                    awaitingWrite_ = false;
                    writes_.dequeue();
                    if (writes_.isEmpty()) finishWrite(true, "OK");
                } else if (fragments_.contains("ERROR") || fragments_.size() > 256)
                    finishWrite(false, role + " ERROR");
                continue;
            }
        }
        if (activeQuery_) {
            const auto param = H300NetAt::decode(packet, queryCookie_);
            if (param && param->cmd == 4 && param->mac == activeQuery_->mac) {
                fragments_ += param->payload;
                if (queryDeadline_.hasExpired() || fragments_.size() > 2048) finishQuery({});
                else if (fragments_.trimmed().endsWith("OK") || fragments_.trimmed().endsWith("ERROR"))
                    finishQuery(fragments_);
                continue;
            }
        }
        const auto response = H300NetAt::decode(packet, cookie_);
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
