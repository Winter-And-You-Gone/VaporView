#include "StorageManagerDialog.h"
#include "CustomTitleBar.h"
#include "ground/devices/RemoteSkyController.h"
#include "ground/session/SessionViewerWidgets.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include <QtConcurrent>
#include <QPlainTextEdit>
#include <QUuid>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

namespace VaporView {
using Ground::Devices::RemoteSkyController;
namespace {
class RemoteCalibrationWaveDialog final : public QDialog {
public:
    RemoteCalibrationWaveDialog(RemoteSkyController* remote, QString name, bool english, QWidget* parent)
        : QDialog(parent), remote_(remote), name_(std::move(name)), english_(english)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(english ? "Sky calibration waveform" : "天空端定标原始波形");
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(name_));
        plot_ = Ground::SessionUi::createSessionWavePlotWidget(this);
        layout->addWidget(plot_);
        status_ = new QLabel;
        status_->setTextFormat(Qt::PlainText);
        layout->addWidget(status_);
        auto* controls = new QHBoxLayout;
        layout->addLayout(controls);
        channel_ = new SingleLevelPopupComboBox;
        controls->addWidget(channel_);
        connect(channel_, &QComboBox::activated, this, [this]{request(frame_,first_);});
        auto button = [&](const QString& title, auto callback) {
            auto* b = new QPushButton(title);
            controls->addWidget(b);
            connect(b,&QPushButton::clicked,this,callback);
            return b;
        };
        prevFrame_ = button(english ? "Previous cycle" : "上一周期",[this]{request(frame_-1,0);});
        nextFrame_ = button(english ? "Next cycle" : "下一周期",[this]{request(frame_+1,0);});
        prev_ = button(english ? "Previous samples" : "上一段",[this]{request(frame_,std::max(0,first_-pageSize_));});
        next_ = button(english ? "Next samples" : "下一段",[this]{request(frame_,end_);});
        retry_ = button(english ? "Retry" : "重试",[this]{request(requestFrame_,requestFirst_);});
        connect(remote,&RemoteSkyController::linkOpenChanged,this,[this](bool open){if (!open) close();});
        connect(remote,&RemoteSkyController::deviceOperationTimedOut,this,[this](quint32 id){
            if (pending_ && id==pending_) fail(english_ ? "Request timed out" : "读取超时");
        });
        connect(remote,&RemoteSkyController::deviceOperationRejected,this,[this](quint32 id,const CommandAck& ack){
            if (pending_ && id==pending_) fail(commandErrorCodeText(ack.error_code,english_));
        });
        connect(remote,&RemoteSkyController::deviceOperationResponseReceived,this,[this](const DeviceOperationResponse& r){
            if (!pending_ || r.request_id!=pending_ || r.device_id!=SkyDeviceId::All || r.operation!=DeviceOperation::InspectStorage) return;
            const auto page = QJsonDocument::fromJson(r.payload).object();
            const auto samples = page["samples"].toArray();
            if (r.error_code!=CommandErrorCode::Ok || !page["ok"].toBool() || samples.isEmpty()) {
                fail(!r.error_message.isEmpty() ? r.error_message : page["error"].toString(english_ ? "Unable to read waveform" : "无法读取波形"));
                return;
            }
            pending_ = 0;
            frame_ = page["frame"].toInt();
            first_ = page["first"].toInt();
            end_ = first_ + samples.size();
            if (!first_) pageSize_ = samples.size();
            QVector<float> values;
            for (const auto& v : samples) values.append(v.toDouble(std::numeric_limits<double>::quiet_NaN()));
            plot_->setSamples(values,first_);
            channel_->clear();
            for (const auto& c : page["channels"].toArray()) channel_->addItem(c.toString());
            channel_->setCurrentText(page["component"].toString());
            channel_->setEnabled(channel_->count()>1);
            status_->setText(QString(english_ ? "Cycle %1 · %2 · samples %3–%4 of %5" : "周期 %1 · %2 · 采样点 %3–%4（共 %5 点）")
                .arg(page["cycle"].toInteger()).arg(channel_->currentText()).arg(first_).arg(end_-1).arg(page["points"].toInt()));
            prevFrame_->setEnabled(frame_>0);
            nextFrame_->setEnabled(page["more_frames"].toBool());
            prev_->setEnabled(first_>0);
            next_->setEnabled(end_<page["points"].toInt());
            retry_->hide();
        });
        installCustomTitleBar(this);
        resize(800,300);
        request(0,0);
    }
private:
    void request(int frame,int first) {
        if (pending_) return;
        requestFrame_=frame;
        requestFirst_=first;
        channel_->setEnabled(false);
        for (auto* b : {prev_,next_,prevFrame_,nextFrame_,retry_}) b->setEnabled(false);
        retry_->hide();
        plot_->setSamples({});
        status_->setText(english_ ? "Reading samples from Sky…" : "正在通过数传读取采样点…");
        QJsonObject request{{"category","calibration_evidence"},{"name",name_},{"wave_frame",frame},
                            {"first",first},{"component",channel_->currentText()}};
        pending_ = remote_->inspectStorage(QJsonDocument(request).toJson(QJsonDocument::Compact));
        if (!pending_) fail(english_ ? "Send failed" : "发送失败");
    }
    void fail(const QString& message) {
        pending_=0;
        status_->setText(message);
        retry_->show();
        retry_->setEnabled(true);
    }
    RemoteSkyController* remote_;
    QString name_;
    bool english_;
    Ground::SessionUi::SessionWavePlotWidget* plot_;
    QLabel* status_;
    QComboBox* channel_;
    QPushButton *prev_, *next_, *prevFrame_, *nextFrame_, *retry_;
    quint32 pending_=0;
    int frame_=0, first_=0, end_=0, pageSize_=0, requestFrame_=0, requestFirst_=0;
};
}
static QString spaceText(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}
QString StorageManagerDialog::label(const char* zh, const char* en) const {
    return QString::fromUtf8(english_ ? en : zh);
}
StorageManagerDialog::StorageManagerDialog(StorageCatalog::Catalog local, RemoteSkyController* remote, bool english, QWidget* parent)
    : QDialog(parent), local_(std::move(local)), remote_(remote), english_(english), tabs_(new QTabWidget(this)) {
    setWindowTitle(label("存储管理", "Storage Manager"));
    resize(1040, 560);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs_);
    tabs_->setObjectName("storageManagerTabs");
    for (int i = 0; i < 2; ++i) {
        auto& p = pages_[i];
        auto* tab = new QWidget;
        tab->setObjectName(i ? "remoteStorageTab" : "localStorageTab");
        tabs_->addTab(tab, i ? label("远程（天空端）","Remote (Sky)") : label("本地（地面端）","Local (Ground)"));
        auto* column = new QVBoxLayout(tab);
        p.overview = new QLabel;
        p.overview->setWordWrap(true);
        column->addWidget(p.overview);
        auto* top = new QHBoxLayout;
        column->addLayout(top);
        p.filter = new SingleLevelPopupComboBox;
        p.filter->addItem(label("全部","All"));
        p.filter->addItem(label("飞行录制 Session","Flight sessions"),"sessions");
        p.filter->addItem(label("定标原始数据","Calibration evidence"),"calibration_evidence");
        if (!i) {
            p.filter->addItem(label("定标草稿","Calibration drafts"),"calibration_drafts");
            p.filter->addItem(label("定标归档","Calibration archive"),"calibration_archive");
        }
        top->addWidget(p.filter);
        top->addStretch();
        p.refresh = new QPushButton(label("刷新","Refresh"));
        top->addWidget(p.refresh);
        p.table = new QTableWidget(0,7);
        p.table->setObjectName(i ? "remoteStorageTable" : "localStorageTable");
        p.table->setHorizontalHeaderLabels({{},label("类型","Type"),label("名称","Name"),label("内容摘要","Summary"),label("大小","Size"),label("修改时间","Modified"),label("状态","Status")});
        p.table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        p.table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);
        p.table->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Stretch);
        p.table->setSelectionBehavior(QAbstractItemView::SelectRows);
        p.table->setSelectionMode(QAbstractItemView::SingleSelection);
        p.table->verticalHeader()->hide();
        p.table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        column->addWidget(p.table);
        p.result = new QLabel;
        p.result->setWordWrap(true);
        p.result->setTextFormat(Qt::PlainText);
        column->addWidget(p.result);
        auto* bottom = new QHBoxLayout;
        column->addLayout(bottom);
        p.all = new QPushButton(label("全选可删项","Select deletable"));
        p.none = new QPushButton(label("取消全选","Clear selection"));
        p.remove = new QPushButton(label("删除所选","Delete selected"));
        p.remove->setStyleSheet("QPushButton:enabled { color: #c43e46; }");
        p.summary = new QLabel;
        bottom->addWidget(p.all); bottom->addWidget(p.none); bottom->addStretch();
        p.details = new QPushButton(label("查看详情","View Details"));
        p.details->setObjectName(i ? "remoteStorageDetailsButton" : "localStorageDetailsButton");
        bottom->addWidget(p.details);
        connect(p.details,&QPushButton::clicked,this,[this,i]{inspectRow(i);});
        connect(p.table,&QTableWidget::itemSelectionChanged,this,[this,i]{updateButtons(i);});
        connect(p.table,&QTableWidget::cellDoubleClicked,this,[this,i](int,int column){if (column) inspectRow(i);});
        bottom->addWidget(p.summary); bottom->addWidget(p.remove);
        for (auto* button : {p.all,p.none}) connect(button,&QPushButton::clicked,this,[this,i,button] {
            auto& page = pages_[i];
            { QSignalBlocker block(page.table);
              for (int row = 0; row < page.table->rowCount(); ++row) {
                  auto* item = page.table->item(row,0);
                  if (item->flags() & Qt::ItemIsUserCheckable) item->setCheckState(button == page.all ? Qt::Checked : Qt::Unchecked);
              }
            }
            updateButtons(i);
        });
        connect(p.table,&QTableWidget::itemChanged,this,[this,i]{updateButtons(i);});
        connect(p.filter,&QComboBox::currentIndexChanged,this,[this,i]{populate(i);});
        connect(p.refresh,&QPushButton::clicked,this,[this,i]{run(i,false);});
        connect(p.remove,&QPushButton::clicked,this,[this,i]{run(i,true);});
        updateButtons(i);
    }
    auto disconnected = [this] {
        pending_ = 0; pages_[1].busy = false; pages_[1].entries = {};
        pages_[1].overview->setText(label("未连接天空端","Sky is disconnected"));
        populate(1);
    };
    disconnected();
    if (remote_) {
        connect(remote_,&RemoteSkyController::linkOpenChanged,this,[this,disconnected](bool open) {
            if (!open) disconnected(); else run(1,false);
        });
        connect(remote_,&RemoteSkyController::deviceOperationResponseReceived,this,[this](const DeviceOperationResponse& r) {
            if (!pending_ || r.request_id != pending_ || r.device_id != SkyDeviceId::All ||
                r.operation != (remoteInspect_ ? DeviceOperation::InspectStorage : remoteDelete_ ? DeviceOperation::DeleteStorage : DeviceOperation::ListStorage)) return;
            pending_ = 0;
            if (remoteInspect_ && r.error_code == CommandErrorCode::Ok) {
                pages_[1].busy = false;
                updateButtons(1);
                showDetails(1,QJsonDocument::fromJson(r.payload).object());
            } else if (r.error_code == CommandErrorCode::Ok) complete(1,remoteDelete_,QJsonDocument::fromJson(r.payload).object());
            else { pages_[1].busy = false; pages_[1].result->setText(r.error_message); updateButtons(1); }
        });
        auto failed = [this](quint32 id, const QString& reason) {
            if (id && id == pending_) {
                pending_ = 0; pages_[1].busy = false;
                pages_[1].result->setText(reason);
                updateButtons(1);
            }
        };
        connect(remote_,&RemoteSkyController::deviceOperationTimedOut,this,[this,failed](quint32 id){
            failed(id,label("等待天空端响应超时","Timed out waiting for Sky"));
        });
        connect(remote_,&RemoteSkyController::deviceOperationRejected,this,[this,failed](quint32 id,const CommandAck& ack){
            failed(id,commandErrorCodeText(ack.error_code,english_));
        });
    }
    installCustomTitleBar(this);
    tabs_->setCurrentIndex(remote_ && remote_->isOpen() ? 1 : 0);
    connect(tabs_,&QTabWidget::currentChanged,this,[this](int i){run(i,false);});
    run(tabs_->currentIndex(),false);
}
StorageManagerDialog::~StorageManagerDialog() { watcher_.waitForFinished(); }

void StorageManagerDialog::populate(int i) {
    auto& p = pages_[i];
    QSignalBlocker guard(p.table);
    p.table->setRowCount(0);
    for (const auto& v : p.entries) {
        const auto e = v.toObject();
        const auto category = e.value("category").toString();
        if (p.filter->currentIndex() && p.filter->currentData().toString() != category) continue;
        const int row = p.table->rowCount();
        p.table->insertRow(row);
        const bool locked = e.value("locked").toBool();
        const QStringList values{{},p.filter->itemText(p.filter->findData(category)),e.value("name").toString(),
            e.value("summary").toString(), spaceText(e.value("size_bytes").toInteger()),QDateTime::fromMSecsSinceEpoch(e.value("modified_ms").toInteger()).toString("yyyy-MM-dd HH:mm"),
            locked ? e.value("lock_reason").toString() : label("可删除","Deletable")};
        for (int c = 0; c < values.size(); ++c) {
            auto* item = new QTableWidgetItem(values[c]);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            item->setToolTip(values[c]);
            if (!c) item->setData(Qt::UserRole,e);
            if (!c && !locked) {
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                item->setCheckState(Qt::Unchecked);
            }
            p.table->setItem(row,c,item);
        }
    }
    updateButtons(i);
}
QJsonArray StorageManagerDialog::selected(int i, qint64& bytes) const {
    QJsonArray items;
    auto* table = pages_[i].table;
    for (int row = 0; row < table->rowCount(); ++row) {
        auto* item = table->item(row,0);
        if (!item || item->checkState() != Qt::Checked) continue;
        auto e = item->data(Qt::UserRole).toJsonObject();
        items.append(QJsonObject{{"category",e["category"]},{"name",e["name"]}});
        bytes += e.value("size_bytes").toInteger();
    }
    return items;
}
void StorageManagerDialog::updateButtons(int i) {
    auto& p = pages_[i];
    qint64 bytes = 0;
    const int count = selected(i,bytes).size();
    const bool enabled = !p.busy && (!i || (remote_ && remote_->isOpen()));
    p.details->setEnabled(enabled && p.table->selectionModel()->hasSelection());
    p.refresh->setEnabled(enabled); p.remove->setEnabled(enabled && count);
    p.all->setEnabled(enabled); p.none->setEnabled(enabled);
    p.summary->setText(label("已选 %1 项，预计释放 %2","%1 selected, estimated %2").arg(count).arg(spaceText(bytes)));
}
void StorageManagerDialog::inspectRow(int i)
{
    auto& page = pages_[i];
    const auto rows = page.table->selectionModel()->selectedRows();
    if (page.busy || rows.isEmpty()) return;
    const auto entry = page.table->item(rows.first().row(),0)->data(Qt::UserRole).toJsonObject();
    const auto category = entry["category"].toString(), name = entry["name"].toString();
    page.result->clear();
    // SkyCore added summary to every list entry in the same version as InspectStorage.
    if (i && !entry.contains("summary")) {
        showDetails(i,entry,true);
        return;
    }
    page.busy = true;
    updateButtons(i);
    if (i) {
        remoteInspect_ = true;
        pending_ = remote_->inspectStorage(QJsonDocument(QJsonObject{{"category",category},{"name",name}}).toJson(QJsonDocument::Compact));
        if (!pending_) { page.busy = false; page.result->setText(label("发送失败","Send failed")); updateButtons(i); }
    } else {
        connect(&watcher_,&QFutureWatcher<QJsonObject>::finished,this,[this] {
            pages_[0].busy = false;
            updateButtons(0);
            showDetails(0,watcher_.result());
        },Qt::SingleShotConnection);
        watcher_.setFuture(QtConcurrent::run([catalog = local_,category,name] {
            return StorageCatalog::inspectStorageEntry(catalog,category,name);
        }));
    }
}

void StorageManagerDialog::showDetails(int i, const QJsonObject& entry, bool listOnly)
{
    if (!listOnly && !entry["ok"].toBool()) {
        pages_[i].result->setText(entry["error"].toString(label("详情读取失败","Unable to read details")));
        return;
    }
    const auto path = entry["path"].toString();
    const auto category = entry["category"].toString();
    const auto name = entry["name"].toString();
    const bool viewable = category == "sessions" || (!entry["is_dir"].toBool() &&
        (name.endsWith(".vcal",Qt::CaseInsensitive) || name.endsWith(".vcaldraft",Qt::CaseInsensitive) ||
         name.endsWith(".jsonl",Qt::CaseInsensitive) || name.endsWith(".waves",Qt::CaseInsensitive) ||
         name.endsWith(".adc.dat",Qt::CaseInsensitive)));
    if (!i && viewable && entry["viewer_safe"].toBool() && openInDataViewer && openInDataViewer(path)) return;

    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(label("存储详情","Storage Details"));
    auto* layout = new QVBoxLayout(dialog);
    QStringList lines{listOnly ? name : path, entry["summary"].toString(),
        label("大小 %1 · 文件数 %2","Size %1 · %2 files").arg(spaceText(entry["size_bytes"].toInteger())).arg(entry["file_count"].toInteger()),
        QDateTime::fromMSecsSinceEpoch(entry["modified_ms"].toInteger()).toString(Qt::ISODate),
        entry["lock_reason"].toString(), entry["details"].toString()};
    if (listOnly)
        lines << label("当前天空端仅提供列表信息。更新 SkyCore 后可查看完整详情。",
                       "This SkyCore provides list information only. Update SkyCore for full details.");
    for (const auto& value : entry["children"].toArray()) {
        const auto child = value.toObject();
        lines << QString("%1    %2").arg(child["name"].toString(),spaceText(child["size_bytes"].toInteger()));
    }
    auto* text = new QPlainTextEdit(lines.join('\n'),dialog);
    text->setReadOnly(true);
    layout->addWidget(text);
    if (i && category == "calibration_evidence" && (name.endsWith(".adc.dat") || name.endsWith(".waves"))) {
        if (entry["waveform_available"].toBool()) {
            auto* open = new QPushButton(label("通过数传查看原始波形","View waveform over telemetry"),dialog);
            layout->addWidget(open);
            connect(open,&QPushButton::clicked,dialog,[this,dialog,name]{
                if (remote_->isOpen()) (new RemoteCalibrationWaveDialog(remote_,name,english_,dialog))->show();
            });
            connect(remote_,&RemoteSkyController::linkOpenChanged,dialog,[dialog](bool connected){if (!connected) dialog->close();});
        } else if (!listOnly) {
            layout->addWidget(new QLabel(label("更新天空端 SkyCore 后可通过数传查看原始波形。",
                                               "Update SkyCore to view the waveform over telemetry.")));
        }
    }
    if (i && category == "calibration_evidence" && openInDataViewer) {
        const auto run = name.section('.',0,0);
        if (!QUuid(run).isNull()) {
            const auto local = StorageCatalog::inspectStorageEntry(local_,category,run + ".jsonl");
            if (local["viewer_safe"].toBool() && !local["is_dir"].toBool()) {
                auto* open = new QPushButton(label("在数据查看器打开本地定标记录","Open local calibration record in data viewer"),dialog);
                layout->addWidget(open);
                connect(open,&QPushButton::clicked,dialog,[this,category,run] {
                    const auto item = StorageCatalog::inspectStorageEntry(local_,category,run + ".jsonl");
                    if (item["viewer_safe"].toBool()) openInDataViewer(item["path"].toString());
                });
            }
        }
    }
    installCustomTitleBar(dialog);
    dialog->resize(680,440);
    dialog->show();
}

void StorageManagerDialog::run(int i, bool deleting) {
    auto& p = pages_[i];
    if (p.busy || (i && (!remote_ || !remote_->isOpen()))) return;
    qint64 bytes = 0;
    const auto items = selected(i,bytes);
    if (deleting && (items.isEmpty() || QMessageBox::warning(this,windowTitle(),
        label("永久删除%1的 %2 项，预计释放 %3？","Permanently delete %2 items from %1 and free approximately %3?")
            .arg(tabs_->tabText(i)).arg(items.size()).arg(spaceText(bytes)),
        QMessageBox::Yes | QMessageBox::No,QMessageBox::No) != QMessageBox::Yes)) return;
    p.busy = true; updateButtons(i);
    const QJsonObject request{{"items",items}};
    if (i) {
        remoteInspect_ = false;
        remoteDelete_ = deleting;
        pending_ = remote_->sendStorageOperation(deleting,deleting ? QJsonDocument(request).toJson(QJsonDocument::Compact) : QByteArray());
        if (!pending_) { p.busy = false; p.result->setText(label("发送失败","Send failed")); updateButtons(i); }
    } else {
        connect(&watcher_,&QFutureWatcher<QJsonObject>::finished,this,[this,deleting]{complete(0,deleting,watcher_.result());},Qt::SingleShotConnection);
        watcher_.setFuture(QtConcurrent::run([catalog = local_,request,deleting] {
            return deleting ? StorageCatalog::deleteStorageEntries(catalog,request) : StorageCatalog::scanStorage(catalog);
        }));
    }
}
void StorageManagerDialog::complete(int i, bool deleting, const QJsonObject& response) {
    auto& p = pages_[i];
    p.busy = false;
    if (deleting) {
        auto message = label("已删除 %1 项，释放 %2","Deleted %1 items, freed %2")
            .arg(response.value("deleted").toArray().size()).arg(spaceText(response.value("freed_bytes").toInteger()));
        for (auto v : response.value("failed").toArray()) {
            const auto f = v.toObject();
            message += "\n" + f.value("name").toString() + " — " + f.value("error").toString();
        }
        p.result->setText(message);
        if (!i && localDeletionFinished) localDeletionFinished();
        run(i,false);
    } else {
        p.entries = response.value("entries").toArray();
        qint64 total = 0;
        for (auto v : p.entries) total += v.toObject().value("size_bytes").toInteger();
        p.overview->setText(label("%1  ·  剩余 %2  ·  已扫描 %3","%1  ·  %2 free  ·  %3 scanned")
            .arg(response.value("root").toString(),spaceText(response.value("disk_free_bytes").toInteger()),spaceText(total)));
        populate(i);
    }
}
}
