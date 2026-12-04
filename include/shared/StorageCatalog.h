#pragma once

#include <QJsonObject>
#include <QMap>
#include <functional>

namespace VaporView::StorageCatalog {
struct Catalog {
    QString root;
    QMap<QString, QString> directories;
    std::function<QString(const QString&, const QString&)> lockReason;
};
QJsonObject scanStorage(const Catalog& catalog);
QJsonObject inspectStorageEntry(const Catalog& catalog, const QString& category, const QString& name);
QJsonObject deleteStorageEntries(const Catalog& catalog, const QJsonObject& request);
}
