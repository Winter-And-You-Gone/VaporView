#pragma once

#include <QCoreApplication>
#include <QDir>

namespace VaporView::Ground::Gateway
{
inline QDir gatewayCertificateDirectory()
{
    return QDir(QCoreApplication::applicationDirPath() + QStringLiteral("/resources/gateway-tls"));
}
} // namespace VaporView::Ground::Gateway
