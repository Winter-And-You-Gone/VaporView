#pragma once

#include "TelemetryCodec.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>

namespace VaporViewTest {

// Captures the actual InspectStorage command and lets a test delay or alter its response.
class RemoteWaveTestPeer : public QTcpServer {
public:
    RemoteWaveTestPeer()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            auto *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, decoder = VaporView::TelemetryCodec()]() mutable {
                for (const auto& frame : decoder.feedBytes(socket->readAll())) {
                    VaporView::CommandMessage command;
                    VaporView::DeviceOperationRequest request;
                    if (frame.type != VaporView::MsgType::Command || !VaporView::TelemetryCodec::parseCommand(frame.payload, command) ||
                        command.command_id != VaporView::CommandId::DeviceOperation ||
                        !VaporView::TelemetryCodec::parseDeviceOperationRequest(command.payload, request) ||
                        request.operation != VaporView::DeviceOperation::InspectStorage) continue;
                    socket_ = socket;
                    request_ = request;
                    args = QJsonDocument::fromJson(request.payload).object();
                    ++requests;
                }
            });
        });
    }

    void reply(QJsonArray samples, int points, QJsonObject overrides = {})
    {
        QJsonObject page{{"ok", true}, {"frame", args["wave_frame"]}, {"cycle", 101 + args["wave_frame"].toInt()},
                         {"first", args["first"]}, {"points", points}, {"more_frames", true},
                         {"component", args["component"].toString().isEmpty() ? "H1" : args["component"].toString()},
                         {"channels", QJsonArray{"H1", "Q2"}}, {"samples", samples}};
        for (auto it = overrides.begin(); it != overrides.end(); ++it) page[it.key()] = it.value();
        VaporView::DeviceOperationResponse response;
        response.request_id = request_.request_id;
        response.device_id = request_.device_id;
        response.operation = request_.operation;
        response.payload = QJsonDocument(page).toJson(QJsonDocument::Compact);
        socket_->write(VaporView::TelemetryCodec().encodeFrame(VaporView::MsgType::DeviceOperationResponse,
                       VaporView::TelemetryCodec::serializeDeviceOperationResponse(response), 1, 0));
    }

    int requests = 0;
    QJsonObject args;

private:
    QPointer<QTcpSocket> socket_;
    VaporView::DeviceOperationRequest request_;
};

} // namespace VaporViewTest
