#include "ground/devices/FpgaControlSession.h"
#include "FpgaTelemetry.h"
#include <QStandardPaths>
#include "shared/concurrency/ThreadPowerPolicy.h"

namespace VaporView::Ground::Devices
{
FpgaControlSession::~FpgaControlSession() { shutdown(); }

void FpgaControlSession::startWorker(quint16 virtualTcpPort)
{
    if (worker_.isRunning()) return;
    controller_ = new FpgaDeviceController({}, nullptr, virtualTcpPort);
    if (!virtualTcpPort) {
        const auto dir=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!dir.isEmpty()) controller_->setLocalHandoffPath(dir+QStringLiteral("/acquisition.resume"));
    }
    controller_->moveToThread(&worker_);
    QObject::connect(&worker_, &QThread::finished, controller_, &QObject::deleteLater);
    QObject::connect(&worker_, &QThread::started, controller_, preferPerformanceCoresForCurrentThread,
                     Qt::DirectConnection);
    worker_.setObjectName(QStringLiteral("fpgaUsbWorkerThread"));
    worker_.start();
}

void FpgaControlSession::shutdown(bool localExit)
{
    if (!worker_.isRunning()) return;
    worker_.requestInterruption();
    QMetaObject::invokeMethod(controller_, [this,localExit] {controller_->disconnectForShutdown(QStringLiteral("Ground"),localExit);}, Qt::BlockingQueuedConnection);
    worker_.quit();
    worker_.wait();
    controller_ = nullptr;
}

QMap<quint32, quint32> FpgaControlSession::remoteRegisterValues() const
{
    const auto registers = remoteStatus.value("registers").toObject();
    if (registers != cachedRegisters_) {
        decodedRegisters_.clear();
        for (auto it = registers.begin(); it != registers.end(); ++it)
            decodedRegisters_.insert(it.key().toUInt(), quint32(it.value().toDouble()));
    }
    cachedRegisters_ = registers;
    return decodedRegisters_;
}

bool FpgaControlSession::remoteReady() const
{
    return remoteStatus.value("ready").toBool() &&
        std::chrono::steady_clock::now() - statusTime < std::chrono::seconds(4);
}

FpgaControlSession::Submission FpgaControlSession::submitRemote(RemoteSkyController& remote,
    const QJsonObject& request, quint64 discovery, QString *error)
{
    if (!remote.isOpen()) return Submission::NotConnected;
    const auto op = request.value("op").toString();
    const bool motorStop = op == "motor" && (request.value("action").toInt() == 2
        || (request.value("action").toInt() == 4 && request.value("value").toInt() == 0));
    if (requestId && !motorStop) return Submission::Busy;
    if (!motorStop && op != "connect" && op != "disconnect" && op != "refresh" && op != "discover" && !remoteReady())
        return Submission::NotReady;
    if (!FpgaRemote::validateControl(request, error)) return Submission::Invalid;
    operation = op;
    remoteControl = request;
    discoveryGeneration = discovery;
    linkGeneration_ = remote.linkGeneration();
    requestId = remote.sendFpgaControl(request);
    return requestId ? Submission::Accepted : Submission::NotConnected;
}

bool FpgaControlSession::matches(quint32 request, const RemoteSkyController& remote) const
{
    return requestId && request == requestId && remote.isOpen() && remote.linkGeneration() == linkGeneration_;
}

void FpgaControlSession::resetRemote()
{
    remoteStatus = {};
    statusTime = {};
    requestId = 0;
    linkGeneration_ = 0;
}

void FpgaControlSession::updateRemoteStatus(const QJsonObject& status)
{
    remoteStatus = status;
    statusTime = std::chrono::steady_clock::now();
}
} // namespace VaporView::Ground::Devices
