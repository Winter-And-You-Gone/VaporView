#include "ground/gateway/GatewayIdentity.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostInfo>
#include <QLockFile>
#include <QNetworkInterface>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dpapi.h>

static void initializeGatewayIdentityResources()
{
    Q_INIT_RESOURCE(gateway_tls);
}
#endif

namespace VaporView::Ground::Gateway
{
namespace
{
QByteArray readIdentityFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) return {};
    return file.readAll();
}

bool writeIdentityFile(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
#ifndef Q_OS_WIN
    if (!file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return false;
#endif
    return file.write(bytes) == bytes.size() && file.commit();
}

#ifdef Q_OS_WIN
QByteArray unprotectIdentity(const QByteArray& bytes)
{
    DATA_BLOB input{DWORD(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.constData()))}, output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
    QByteArray result(reinterpret_cast<const char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}
#endif

QByteArray issueIdentity(const QString& bindAddress)
{
    QStringList dns{QStringLiteral("localhost")};
    const QString host = QString::fromLatin1(QUrl::toAce(QHostInfo::localHostName()));
    static const QRegularExpression hostname(QStringLiteral(R"(\A[A-Za-z0-9][A-Za-z0-9.-]*\z)"));
    if (hostname.match(host).hasMatch() && !dns.contains(host, Qt::CaseInsensitive)) dns.append(host);
    QStringList ips{QStringLiteral("127.0.0.1"), QStringLiteral("::1")};
    auto addresses = QNetworkInterface::allAddresses();
    addresses.append(QHostAddress(bindAddress));
    for (auto address : addresses)
    {
        if (address.isNull() || address == QHostAddress::Any || address == QHostAddress::AnyIPv4 ||
            address == QHostAddress::AnyIPv6 || address.isMulticast()) continue;
        address.setScopeId({});
        if (!ips.contains(address.toString())) ips.append(address.toString());
    }
    QProcess process;
#ifdef Q_OS_WIN
    static const bool initialized = [] { initializeGatewayIdentityResources(); return true; }();
    Q_UNUSED(initialized);
    QFile script(QStringLiteral(":/gateway-tls/issue.ps1"));
    if (!script.open(QIODevice::ReadOnly)) return {};
    // The command is a fixed embedded resource. Network names are data in the child environment.
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("VAPORVIEW_CERT_DNS", dns.join(','));
    env.insert("VAPORVIEW_CERT_IP", ips.join(','));
    process.setProcessEnvironment(env);
    wchar_t systemDirectory[MAX_PATH];
    const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    const auto powershell = QString::fromWCharArray(systemDirectory, length) + "/WindowsPowerShell/v1.0/powershell.exe";
    const auto command = QString::fromUtf8(script.readAll());
    const auto encoded = QByteArray(reinterpret_cast<const char*>(command.utf16()), command.size() * 2).toBase64();
    process.start(powershell, {"-NoLogo", "-NoProfile", "-NonInteractive", "-EncodedCommand", QString::fromLatin1(encoded)});
#else
    QStringList names;
    for (const auto& name : dns) names.append("DNS:" + name);
    for (const auto& ip : ips) names.append("IP:" + ip);
    const auto today = QDateTime::currentDateTimeUtc().date();
    process.start(QStringLiteral("openssl"), {"req", "-new", "-x509", "-newkey", "rsa:3072", "-sha256", "-nodes",
        "-config", "-", "-days", QString::number(today.daysTo(today.addYears(10))), "-subj", "/CN=VaporView Gateway",
        "-keyout", "-"});
    process.write("[req]\ndistinguished_name=dn\nx509_extensions=ext\n[dn]\n[ext]\nbasicConstraints=critical,CA:FALSE\n"
                  "keyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=" +
                  names.join(',').toLatin1() + '\n');
    process.closeWriteChannel();
#endif
    if (!process.waitForFinished(30000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) return {};
#ifdef Q_OS_WIN
    return QByteArray::fromBase64(process.readAllStandardOutput());
#else
    return process.readAllStandardOutput();
#endif
}
} // namespace

QString gatewayCertificateDirectory()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("gateway/tls");
}

QString loadGatewayIdentity(const QString& directory, const QString& bindAddress,
                            QSslCertificate& certificate, QSslKey& key)
{
    const QDir dir(directory);
    if (!dir.mkpath(".")) return QStringLiteral("无法创建网关证书目录：") + directory;
    QLockFile lock(dir.filePath("identity.lock"));
    if (!lock.tryLock(5000)) return QStringLiteral("网关证书目录正被使用：") + directory;
    const auto identityPath = dir.filePath("identity.dat");
    const auto publicPath = dir.filePath("gateway.crt");
    const bool existing = QFileInfo::exists(identityPath);
    if (!existing && QFileInfo::exists(publicPath)) return QStringLiteral("网关私钥丢失，请检查证书目录：") + directory;
    const auto stored = existing ? readIdentityFile(identityPath) : issueIdentity(bindAddress);
#ifdef Q_OS_WIN
    const auto pem = unprotectIdentity(stored);
#else
    const auto& pem = stored;
#endif
    const auto split = pem.indexOf("-----BEGIN CERTIFICATE-----");
    if (split > 0)
    {
        key = QSslKey(pem.first(split), QSsl::Rsa);
        certificate = QSslCertificate(pem.sliced(split));
    }
    if (split <= 0 || certificate.isNull() || key.isNull())
        return existing ? QStringLiteral("无法读取已保存的自签证书和私钥：") + directory
                        : QStringLiteral("无法生成十年期自签证书，请检查系统签发组件和证书目录：") + directory;
    if (!existing && !writeIdentityFile(identityPath, stored)) return QStringLiteral("无法保存网关私钥：") + directory;
    const auto publicPem = certificate.toPem();
    if (readIdentityFile(publicPath) != publicPem && !writeIdentityFile(publicPath, publicPem))
        return QStringLiteral("无法保存网关公钥证书：") + publicPath;
    return {};
}
} // namespace VaporView::Ground::Gateway
