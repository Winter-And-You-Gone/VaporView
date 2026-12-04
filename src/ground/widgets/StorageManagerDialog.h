#pragma once
#include "shared/StorageCatalog.h"
#include <QDialog>
#include <QJsonArray>
#include <QFutureWatcher>
class QTabWidget;
class QComboBox;
class QTableWidget;
class QLabel;
class QPushButton;
namespace VaporView::Ground::Devices { class RemoteSkyController; }
namespace VaporView {
class StorageManagerDialog final : public QDialog {
public:
    StorageManagerDialog(StorageCatalog::Catalog local, Ground::Devices::RemoteSkyController* remote,
                         bool english, QWidget* parent = nullptr);
    ~StorageManagerDialog() override;
    std::function<bool(const QString&)> openInDataViewer;
    std::function<bool(const QString& name, const QJsonObject& entry)> openRemoteCalibrationWave;
    std::function<void()> localDeletionFinished;
private:
    struct Page {
        QLabel *overview, *summary, *result;
        QTableWidget* table;
        QComboBox* filter;
        QPushButton *refresh, *remove, *all, *none, *details;
        QJsonArray entries;
        bool busy = false;
    };
    QString label(const char* zh, const char* en) const;
    void inspectRow(int index);
    void showDetails(int index, const QJsonObject& entry, bool listOnly = false);
    void populate(int index);
    QJsonArray selected(int index, qint64& bytes) const;
    void updateButtons(int index);
    void run(int index, bool deleting);
    void complete(int index, bool deleting, const QJsonObject& response);
    StorageCatalog::Catalog local_;
    Ground::Devices::RemoteSkyController* remote_;
    bool english_;
    QTabWidget* tabs_;
    Page pages_[2]{};
    quint32 pending_ = 0;
    bool remoteInspect_ = false;
    bool remoteDelete_ = false;
    QFutureWatcher<QJsonObject> watcher_;
};
}
