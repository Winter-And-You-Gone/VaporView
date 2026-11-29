#pragma once

#include <QSslCertificate>
#include <QSslKey>

namespace VaporView::Ground::Gateway
{
QString gatewayCertificateDirectory();
QString loadGatewayIdentity(const QString& directory, const QString& bindAddress,
                            QSslCertificate& certificate, QSslKey& key);
} // namespace VaporView::Ground::Gateway
