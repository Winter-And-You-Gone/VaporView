#ifndef VaporView_TCP_TELEMETRY_LINK_H_
#define VaporView_TCP_TELEMETRY_LINK_H_

#include "TelemetryLink.h"
#include "LogService.h"

#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QVariantMap>
#include <QTimer>

namespace VaporView
{

class TcpTelemetryLink : public TelemetryLink
{
    Q_OBJECT

public:
    enum class Role
    {
        Server,
        Client,
    };

    explicit TcpTelemetryLink(QObject *parent = nullptr);

    bool listen(const QString& host, quint16 port);
    bool connectToHost(const QString& host, quint16 port);
    bool connectToHostAsync(const QString& host, quint16 port);
    bool isConnecting() const;
    void close() override;
    bool isOpen() const override;
    QString endpointDescription() const override;
    quint16 localPort() const;
    qint64 pendingBytes() const;
    qint64 writeBytes(const QByteArray& bytes) override;

private slots:
    void onNewConnection();
    void onReadyRead();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);

private:
    void emitTcpLog(LogLevel level,
                    const QString& event,
                    const QString& message,
                    QVariantMap fields = {},
                    const char *file = VAPORVIEW_LOG_FILE,
                    const char *function = VAPORVIEW_LOG_FUNCTION,
                    int line = VAPORVIEW_LOG_LINE);
    void attachSocket(QTcpSocket *socket);
    void closeSocket();
    static QHostAddress addressFromString(const QString& host);

    QTcpServer server_;
    QTcpSocket *socket_ = nullptr;
    Role role_ = Role::Client;
    QString host_;
    quint16 port_ = 0;
    bool open_emitted_ = false;
    QTimer connect_timer_;
};

}  // namespace VaporView

#endif
