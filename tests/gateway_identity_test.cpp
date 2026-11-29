#include "ground/gateway/GatewayIdentity.h"
#include "ground/gateway/GatewayService.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <iostream>
#include <stdexcept>

using namespace VaporView::Ground::Gateway;

namespace
{
void require(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Predicate> bool waitUntil(Predicate predicate, int timeout = 6000)
{
    QElapsedTimer timer;
    timer.start();
    do
    {
        QCoreApplication::processEvents();
        if (predicate()) return true;
        QThread::msleep(2);
    } while (timer.elapsed() < timeout);
    return false;
}

} // namespace

int main(int argc, char **argv)
try
{
    QCoreApplication app(argc, argv);
    require(argc == 3, "expected Python interpreter and client script");
    QStandardPaths::setTestModeEnabled(true);
    const auto parent = QFileInfo(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).dir();
    require(parent.mkpath("."), "create isolated test profile parent");
    QTemporaryDir profile(parent.filePath("gateway-test-XXXXXX"));
    require(profile.isValid(), "isolated certificate profile");
    app.setApplicationName(QFileInfo(profile.path()).fileName());
    const QDir tlsFiles(gatewayCertificateDirectory());
    require(tlsFiles.absolutePath().startsWith(profile.path() + '/'), "certificate storage is isolated");
    GatewayConfig config;
    config.deviceId = "test-ground";
    config.listener.enabled = true;
    config.listener.port = 0;
    config.listener.address = "127.0.0.1";
    GatewayService gateway;
    gateway.configure(config);
    const bool started = waitUntil([&] { return gateway.listenerPort() > 0; }, 35000);
    if (!started) std::cerr << gateway.listenerStatusText().toStdString() << "\n";
    require(started, "listener starts with automatic TLS and outbound disabled");
    const auto publicFile = tlsFiles.filePath("gateway.crt");
    const auto certs = QSslCertificate::fromPath(publicFile, QSsl::Pem);
    require(certs.size() == 1 && certs.first().isSelfSigned(), "exported certificate is self-signed");
    const auto& cert = certs.first();
    require(cert.effectiveDate().addYears(10) == cert.expiryDate(), "ten calendar years of validity");
    const auto san = cert.subjectAlternativeNames();
    require(san.values(QSsl::DnsEntry).contains("localhost"), "localhost DNS in certificate");
    const auto verifyClient = [&] {
        QProcess client;
        client.start(QCoreApplication::arguments().at(1), {QCoreApplication::arguments().at(2), publicFile,
                                                     QString::number(gateway.listenerPort())});
        require(client.waitForStarted() && client.waitForFinished(15000), "TLS client completes");
        if (client.exitCode() != 0) std::cerr << client.readAllStandardError().constData();
        require(client.exitStatus() == QProcess::NormalExit && client.exitCode() == 0, "strict TLS client");
    };
    verifyClient();
    config.listener.enabled = false;
    gateway.configure(config);
    require(waitUntil([&] { return gateway.listenerPort() == 0; }), "listener stops");
    config.listener.enabled = true;
    gateway.configure(config);
    require(waitUntil([&] { return gateway.listenerPort() > 0; }), "listener restarts");
    verifyClient();
    require(QSslCertificate::fromPath(publicFile, QSsl::Pem) == certs, "same trusted identity across restarts");
    config.listener.enabled = false;
    gateway.configure(config);
    require(waitUntil([&] { return gateway.listenerPort() == 0; }), "restarted listener stops");
    QFile identity(tlsFiles.filePath("identity.dat"));
    require(identity.open(QIODevice::WriteOnly | QIODevice::Truncate) && identity.write("invalid") == 7, "damage temporary identity");
    identity.close();
    QSslCertificate invalidCert;
    QSslKey invalidKey;
    require(!loadGatewayIdentity(tlsFiles.path(), config.listener.address, invalidCert, invalidKey).isEmpty() &&
        QSslCertificate::fromPath(publicFile, QSsl::Pem) == certs, "corrupt identity is not silently replaced");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
