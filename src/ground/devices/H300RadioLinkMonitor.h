#pragma once

#include "H300NetAtProtocol.h"
#include <QMap>
#include <QElapsedTimer>
#include <QTimer>
#include <QDeadlineTimer>
#include <QUdpSocket>
#include <QQueue>
#include <QSet>


struct H300RadioNodeStatus {
    QString mac;
    H300RadioRole role = H300RadioRole::Unknown;
    bool connected = false;
    bool connStateKnown = false;
    bool rssiValid = false;
    int rssiDbm = 0;
    qint64 lastSeenMs = 0;
    H300RadioParameters parameters;
    qint64 lastParameterQueryMs = 0;
};
struct H300RadioLinkSnapshot {
    bool active = false;
    QString boundLocalIp;
    bool hasAp = false;
    H300RadioNodeStatus ap;
    bool hasSta = false;
    H300RadioNodeStatus sta;
    QList<H300RadioNodeStatus> allNodes;
    qint64 updatedAtMs = 0;
};
Q_DECLARE_METATYPE(H300RadioLinkSnapshot)

class H300RadioLinkMonitor : public QObject {
    Q_OBJECT
public:
    explicit H300RadioLinkMonitor(QObject *parent = nullptr);
    enum class Target { Ap, Sta, Both };
    void refreshParameters(Target target);
    void applyParameters(Target target, const H300RadioParameters &parameters);
    void setTarget(bool enabled, const QString &host);
    void setOverrideSnapshot(const H300RadioLinkSnapshot &snapshot);
    void clearOverrideSnapshot();
    H300RadioLinkSnapshot snapshot() const { return override_.value_or(current_); }
signals:
    void applyFinished(bool success, QString detail);
    void snapshotChanged(H300RadioLinkSnapshot snapshot);
private:
    friend class H300RadioLinkTest;
    void start(const QHostAddress &local, quint16 localPort);
    void poll();
    void read();
    void publish();
    void expire(qint64 now);
    QUdpSocket socket_;
    QTimer pollTimer_, sendTimer_, interfaceTimer_;
    QQueue<QByteArray> pending_;
    QMap<QString, H300RadioNodeStatus> nodes_;
    enum class Field { Bandwidth, Power, Mcs, Ack, Channels };
    struct ParameterQuery {
        QString mac;
        Field field;
    };
    struct WriteCommand {
        QString mac, role;
        QByteArray command;
    };
    QQueue<WriteCommand> writes_;
    QSet<QString> applyReadback_;
    bool applyReadbackValid_ = true, awaitingApplyReadback_ = false;
    Target writeTarget_ = Target::Both;
    QString transactionSta_, transactionAp_;
    bool awaitingWrite_ = false;
    void finishWrite(bool success, const QString &detail);
    void finishApplyReadback();
    static QString readbackKey(const QString &mac, Field field);
    QQueue<ParameterQuery> parameterQueue_;
    std::optional<ParameterQuery> activeQuery_;
    QByteArray queryCookie_, fragments_;
    QDeadlineTimer queryDeadline_;
    void sendNext();
    void finishQuery(const QByteArray &payload);
    static QHostAddress selectCandidate(const QList<QHostAddress> &candidates,
                                        const QHostAddress &previous, bool responsive);
    QHostAddress previousCandidate_;
    void queueQueries(H300RadioNodeStatus &node);
    QString target_;
    QElapsedTimer bindAttempt_;
    QByteArray cookie_;
    QHostAddress destination_ = QHostAddress::Broadcast;
    quint16 port_ = H300NetAt::port;
    int cycle_ = 0;
    H300RadioLinkSnapshot current_;
    std::optional<H300RadioLinkSnapshot> override_;
};
