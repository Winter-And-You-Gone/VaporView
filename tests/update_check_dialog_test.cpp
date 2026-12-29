#include "ground/main/MainWindow.h"
#include "test_ui_helpers.h"
#include "ground/widgets/CustomTitleBar.h"

#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QToolButton>
#include <QFormLayout>
#include <QSpinBox>

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QHostAddress>
#include <QLabel>
#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <cstdlib>
#include <iostream>
#include <memory>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void serveManifest(QTcpServer& server, QByteArray manifest, bool& requestReceived, const bool& holdResponse)
{
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, manifest, &requestReceived, &holdResponse]() {
        while (server.hasPendingConnections())
        {
            QTcpSocket *socket = server.nextPendingConnection();
            socket->setParent(&server);
            auto requestBuffer = std::make_shared<QByteArray>();
            const auto handleRequest = [socket, requestBuffer, manifest, &requestReceived, &holdResponse]() {
                if (socket->property("vaporViewManifestResponseSent").toBool())
                {
                    return;
                }
                requestBuffer->append(socket->readAll());
                if (!requestBuffer->contains("\r\n\r\n"))
                {
                    return;
                }

                requestReceived = requestBuffer->contains("GET /repository/Updates.xml ");
                if (holdResponse)
                    return;
                const QByteArray response =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/xml\r\n"
                    "Content-Length: " + QByteArray::number(manifest.size()) + "\r\n"
                    "Connection: close\r\n"
                    "\r\n" +
                    manifest;
                socket->write(response);
                socket->setProperty("vaporViewManifestResponseSent", true);
                socket->flush();
                QTimer::singleShot(1000, socket, &QTcpSocket::disconnectFromHost);
            };
            QObject::connect(socket, &QTcpSocket::readyRead, socket, handleRequest);
            handleRequest();
        }
    });
}

}  // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("VaporView"));
    app.setApplicationVersion(QStringLiteral("1.0.5"));
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);

    VaporView::installDialogTitleBarFilter();
    QFileDialog picker;
    picker.ensurePolished();
    require(!picker.windowFlags().testFlag(Qt::FramelessWindowHint), "file picker keeps platform chrome");
    QTimer::singleShot(0, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        require(box && box->windowFlags().testFlag(Qt::FramelessWindowHint), "standard question has custom frame");
        auto *bar = box->layout()->menuBar();
        auto *label = box->findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
        require(bar && bar->isVisible() && label && bar->geometry().bottom() < label->geometry().top() &&
                box->rect().contains(box->button(QMessageBox::Yes)->mapTo(box, QPoint(0, 0))),
                "question text and buttons remain below the visible title");
        box->button(QMessageBox::Yes)->click();
    });
    require(QMessageBox::question(nullptr, "Close", "Confirm?") == QMessageBox::Yes, "standard button result preserved");
    QTimer::singleShot(0, [] {
        auto *input = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        require(input && input->layout()->menuBar(), "integer input has custom frame");
        input->findChild<QSpinBox *>()->setValue(7);
        input->accept();
    });
    bool accepted = false;
    require(QInputDialog::getInt(nullptr, "Range", "End", 1, 0, 10, 1, &accepted) == 7 && accepted,
            "input returns the edited value");
    QDialog form;
    QFormLayout fields(&form);
    fields.addRow("Value", new QSpinBox(&form));
    QTimer::singleShot(0, [&] {
        auto *close = form.findChild<QToolButton *>(QStringLiteral("windowCloseButton"));
        require(close && fields.menuBar() && fields.rowCount() == 1, "custom form retains its layout");
        close->click();
    });
    require(form.exec() == QDialog::Rejected, "title-bar close cancels a modal form");

    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0),
            "local update manifest server starts");

    bool requestReceived = false;
    bool holdResponse = true;
    serveManifest(server,
                  QByteArrayLiteral("<Updates><PackageUpdate><Name>com.vaporview.core</Name><Version>9.9.9</Version></PackageUpdate></Updates>"),
                  requestReceived, holdResponse);

    const QByteArray repositoryUrl =
        QByteArrayLiteral("http://127.0.0.1:") +
        QByteArray::number(server.serverPort()) +
        QByteArrayLiteral("/repository/");
    qputenv("VAPORVIEW_IMPROVE_IFW_REPOSITORY_URL", repositoryUrl);

    MainWindow window;
    window.resize(1180, 760);
    window.show();
    require(VaporViewTest::waitForWindowExposed(&window),
            "main window is exposed before invoking update check");

    QAction *checkUpdatesAction = window.findChild<QAction *>(QStringLiteral("checkUpdatesAction"));
    require(checkUpdatesAction != nullptr, "check updates action exists");

    QTimer cancelInspector;
    bool requestCanceled = false;
    QObject::connect(&cancelInspector, &QTimer::timeout, &window, [&]() {
        if (!requestReceived)
            return;
        auto *dialog = window.findChild<QDialog *>(QStringLiteral("updateCheckDialog"));
        auto *reply = dialog ? dialog->findChild<QNetworkReply *>() : nullptr;
        require(reply && !reply->isFinished(), "manifest request is still pending when Cancel is clicked");
        QObject::connect(reply, &QNetworkReply::errorOccurred, &window, [&](QNetworkReply::NetworkError error) {
            requestCanceled = error == QNetworkReply::OperationCanceledError;
        });
        auto *cancel = dialog->findChild<QPushButton *>(QStringLiteral("updateCheckCloseButton"));
        require(cancel && cancel->isEnabled(), "pending check offers Cancel");
        cancelInspector.stop();
        cancel->click();
    });
    QTimer cancelDeadline;
    cancelDeadline.setSingleShot(true);
    QObject::connect(&cancelDeadline, &QTimer::timeout, &window, [] { require(false, "timed out waiting to cancel the pending request"); });
    cancelDeadline.start(5000);
    cancelInspector.start(20);
    checkUpdatesAction->trigger();
    cancelDeadline.stop();
    require(requestCanceled && !window.findChild<QDialog *>(QStringLiteral("updateCheckDialog")),
            "closing during a check cancels the request and dismisses the dialog");

    holdResponse = false;
    requestReceived = false;
    bool closedAfterRelease = false;
    bool sawDialog = false;
    bool sawAvailable = false;
    bool sawDevelopmentBuildDetail = false;
    bool updateButtonHidden = false;
    bool maintenanceProgressHidden = false;
    QString lastStatusText;
    QString lastDetailText;
    bool lastUpdateButtonVisible = false;
    QElapsedTimer elapsed;
    elapsed.start();

    QTimer inspector;
    QObject::connect(&inspector, &QTimer::timeout, &window, [&]() {
        QDialog *dialog = window.findChild<QDialog *>(QStringLiteral("updateCheckDialog"));
        if (!dialog)
        {
            return;
        }

        sawDialog = true;
        auto *statusLabel = dialog->findChild<QLabel *>(QStringLiteral("updateCheckStatusLabel"));
        auto *detailLabel = dialog->findChild<QLabel *>(QStringLiteral("updateCheckDetailLabel"));
        auto *updateButton = dialog->findChild<QPushButton *>(QStringLiteral("updateCheckUpdateButton"));
        auto *maintenanceProgress =
            dialog->findChild<QProgressBar *>(QStringLiteral("updateCheckMaintenanceProgress"));
        lastStatusText = statusLabel ? statusLabel->text() : QStringLiteral("<missing status>");
        lastDetailText = detailLabel ? detailLabel->text() : QStringLiteral("<missing detail>");
        lastUpdateButtonVisible = updateButton && updateButton->isVisible();

        sawAvailable = statusLabel &&
            (statusLabel->text().contains(QStringLiteral("发现可用更新")) ||
             statusLabel->text().contains(QStringLiteral("Updates are available")));
        sawDevelopmentBuildDetail = detailLabel &&
            detailLabel->text().contains(QStringLiteral("9.9.9")) &&
            (detailLabel->text().contains(QStringLiteral("开发构建")) ||
             detailLabel->text().contains(QStringLiteral("development build"), Qt::CaseInsensitive));
        updateButtonHidden = updateButton && !updateButton->isVisible();
        maintenanceProgressHidden = maintenanceProgress && !maintenanceProgress->isVisible();

        if (sawAvailable && sawDevelopmentBuildDetail && updateButtonHidden &&
            maintenanceProgressHidden && !dialog->findChild<QNetworkReply *>())
        {
            auto *close = dialog->findChild<QPushButton *>(QStringLiteral("updateCheckCloseButton"));
            require(close && close->isEnabled(), "completed check offers Close after reply destruction");
            closedAfterRelease = true;
            close->click();
        }
        else if (elapsed.elapsed() > 4500)
        {
            dialog->reject();
        }
    });
    inspector.start(20);

    QTimer::singleShot(0, checkUpdatesAction, &QAction::trigger);
    const bool matchedExpectedState = VaporViewTest::processEventsUntil(5000, [&]() {
        return closedAfterRelease && !window.findChild<QDialog *>(QStringLiteral("updateCheckDialog"));
    });
    if (!matchedExpectedState)
    {
        std::cerr << "FAIL: development build update check did not report expected state\n"
                  << "sawDialog=" << sawDialog
                  << " sawAvailable=" << sawAvailable
                  << " sawDevelopmentBuildDetail=" << sawDevelopmentBuildDetail
                  << " updateButtonHidden=" << updateButtonHidden
                  << " maintenanceProgressHidden=" << maintenanceProgressHidden
                  << " requestReceived=" << requestReceived
                  << " lastUpdateButtonVisible=" << lastUpdateButtonVisible
                  << "\nstatus=" << lastStatusText.toLocal8Bit().constData()
                  << "\ndetail=" << lastDetailText.toLocal8Bit().constData()
                  << "\n";
        return 1;
    }

    inspector.stop();
    require(sawDialog, "update dialog opened");
    require(requestReceived, "update check requested repository Updates.xml");

    window.close();
    VaporViewTest::processEventsFor(50);
    std::cout << "update_check_dialog_test passed\n";
    return 0;
}
