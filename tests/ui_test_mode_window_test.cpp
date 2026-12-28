#include "test_settings_sandbox.h"
#include "FpgaDeviceController.h"
#include "ground/main/MainWindow.h"
#include "ground/main/GroundMainWindowState.h"

struct MainWindowRecordingTestAccess
{
    static auto temperature(MainWindow& window) { return window.state_->current_temperature_controller_; }
};

#include "ground/main/UiTestReplayWindow.h"
#include <QSlider>
#include <QElapsedTimer>
#include <QFile>
#include <QThread>
#include "ground/main/RecordingStatusView.h"
#include "ground/devices/RemoteSkyController.h"
#include "ground/main/UiLogModel.h"
#include "ground/rtk/RtkConfigDialog.h"
#include "ground/wave/TcpWavePanel.h"
#include "ground/widgets/Ai8TemperatureControllerPanel.h"
#include "ground/widgets/FpgaControlPage.h"
#include "ground/widgets/SegmentedSwitchButton.h"
#include "ground/widgets/TelemetryPanels.h"
#include "ground/widgets/TemperatureTrendPlotWidget.h"
#include "ground/navigation/CombinationNavigationPage.h"
#include "ground/navigation/EpsilonConfigPanel.h"
#include "LogService.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/theme/AppTheme.h"
#include "test_ui_helpers.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFrame>
#include <QGroupBox>
#include <QGridLayout>
#include <QHostAddress>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMap>
#include <QPointer>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QVariant>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <tuple>

namespace
{

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

VaporView::Ground::Widgets::SegmentedSwitchButton *findTitleBarSourceModeSwitch(QWidget *root)
{
    return root ? root->findChild<VaporView::Ground::Widgets::SegmentedSwitchButton *>(
                      QStringLiteral("sourceModeOverviewSwitch"))
                : nullptr;
}

QGroupBox *findHomeDeviceOverviewCard(QWidget *root)
{
    QWidget *body = root ? root->findChild<QWidget *>(QStringLiteral("homeOverviewDeviceBody"))
                         : nullptr;
    for (QWidget *ancestor = body; ancestor; ancestor = ancestor->parentWidget())
    {
        if (auto *card = qobject_cast<QGroupBox *>(ancestor))
        {
            return card;
        }
    }
    return nullptr;
}

QFrame *findDeviceConfigTelemetrySummaryCard(QWidget *root)
{
    for (QFrame *card : root
             ? root->findChildren<QFrame *>(QStringLiteral("epsilonSectionCard"))
             : QList<QFrame *>())
    {
        for (QLabel *label : card->findChildren<QLabel *>())
        {
            if (label->text().contains(QStringLiteral("数据源与天地链路")) ||
                label->text().contains(QStringLiteral("Data Source / Sky Link")))
            {
                return card;
            }
        }
    }
    return nullptr;
}

QFrame *findTelemetrySummarySourcePill(QWidget *card)
{
    QWidget *titleBar = card
        ? card->findChild<QWidget *>(QStringLiteral("sectionTitleBar"), Qt::FindDirectChildrenOnly)
        : nullptr;
    return titleBar
        ? titleBar->findChild<QFrame *>(QStringLiteral("telemetrySummarySourcePill"),
                                        Qt::FindDirectChildrenOnly)
        : nullptr;
}

QString telemetrySummarySourcePillValue(QFrame *pill)
{
    QLabel *valueLabel = pill
        ? pill->findChild<QLabel *>(QStringLiteral("telemetrySummarySourcePillValueLabel"))
        : nullptr;
    return valueLabel ? valueLabel->text() : QString();
}

QString telemetrySummarySourcePillName(QFrame *pill)
{
    QLabel *nameLabel = pill
        ? pill->findChild<QLabel *>(QStringLiteral("telemetrySummarySourcePillNameLabel"))
        : nullptr;
    return nameLabel ? nameLabel->text() : QString();
}

using SettingsSnapshot = QMap<QString, QVariant>;

SettingsSnapshot snapshot(const QString& application)
{
    QSettings settings(QStringLiteral("VaporView"), application);
    SettingsSnapshot result;
    for (const QString& key : settings.allKeys())
    {
        result.insert(key, settings.value(key));
    }
    return result;
}

QMap<QString, SettingsSnapshot> snapshotAll()
{
    QMap<QString, SettingsSnapshot> result;
    for (const QString& application : {
             QStringLiteral("MainWindow"), QStringLiteral("SerialPortHistory"),
             QStringLiteral("RtkConfig"), QStringLiteral("TcpWavePanel"),
             QStringLiteral("SessionViewer"), QStringLiteral("TrajectoryViewer"),
             QStringLiteral("Map3D")})
    {
        result.insert(application, snapshot(application));
    }
    return result;
}

bool settingsSnapshotsEqual(const QMap<QString, SettingsSnapshot>& actual,
                            const QMap<QString, SettingsSnapshot>& expected,
                            const char *message)
{
    if (actual == expected)
    {
        return true;
    }

    std::cerr << "FAILED: " << message << '\n';
    std::set<QString> applications;
    for (auto it = actual.cbegin(); it != actual.cend(); ++it)
    {
        applications.insert(it.key());
    }
    for (auto it = expected.cbegin(); it != expected.cend(); ++it)
    {
        applications.insert(it.key());
    }
    for (const QString& application : applications)
    {
        const SettingsSnapshot actualValues = actual.value(application);
        const SettingsSnapshot expectedValues = expected.value(application);
        if (actualValues == expectedValues)
        {
            continue;
        }

        std::cerr << "settings diff [" << application.toStdString() << "]\n";
        std::set<QString> keys;
        for (auto it = actualValues.cbegin(); it != actualValues.cend(); ++it)
        {
            keys.insert(it.key());
        }
        for (auto it = expectedValues.cbegin(); it != expectedValues.cend(); ++it)
        {
            keys.insert(it.key());
        }
        for (const QString& key : keys)
        {
            const QVariant actualValue = actualValues.value(key);
            const QVariant expectedValue = expectedValues.value(key);
            if (actualValue == expectedValue)
            {
                continue;
            }
            std::cerr << "  " << key.toStdString()
                      << ": expected='" << expectedValue.toString().toStdString()
                      << "' actual='" << actualValue.toString().toStdString()
                      << "'\n";
        }
    }
    return false;
}

void processEvents()
{
    QApplication::processEvents(QEventLoop::AllEvents, 100);
}

int findLogEventRow(QListView *logList, const QString& event)
{
    if (!logList || !logList->model())
    {
        return -1;
    }
    for (int row = 0; row < logList->model()->rowCount(); ++row)
    {
        const QString rowEvent = logList->model()->index(row, 0)
            .data(VaporView::Ground::Main::UiLogModel::EventRole)
            .toString();
        if (rowEvent == event)
        {
            return row;
        }
    }
    return -1;
}

bool findLogEventWithDevice(QListView *logList, const QString& event, const QString& device)
{
    if (!logList || !logList->model())
    {
        return false;
    }
    for (int row = 0; row < logList->model()->rowCount(); ++row)
    {
        const QModelIndex index = logList->model()->index(row, 0);
        const QString rowEvent = index
            .data(VaporView::Ground::Main::UiLogModel::EventRole)
            .toString();
        const QVariantMap fields = index
            .data(VaporView::Ground::Main::UiLogModel::FieldsRole)
            .toMap();
        if (rowEvent == event &&
            fields.value(QStringLiteral("device")).toString() == device)
        {
            return true;
        }
    }
    return false;
}

int findSourceLogEventRow(VaporView::Ground::Main::UiLogModel *logModel,
                          const QString& event)
{
    if (!logModel)
    {
        return -1;
    }
    for (int row = 0; row < logModel->rowCount(); ++row)
    {
        if (logModel->index(row, 0)
                .data(VaporView::Ground::Main::UiLogModel::EventRole)
                .toString() == event)
        {
            return row;
        }
    }
    return -1;
}

void dumpLogRows(QListView *logList, const char *prefix)
{
    if (!logList || !logList->model())
    {
        std::cerr << prefix << ": no log model\n";
        return;
    }
    std::cerr << prefix << ": rowCount=" << logList->model()->rowCount() << '\n';
    for (int row = 0; row < logList->model()->rowCount(); ++row)
    {
        const QModelIndex index = logList->model()->index(row, 0);
        std::cerr << "  row=" << row
                  << " event=" << index.data(VaporView::Ground::Main::UiLogModel::EventRole)
                                      .toString().toStdString()
                  << " message=" << index.data(VaporView::Ground::Main::UiLogModel::MessageRole)
                                        .toString().toStdString()
                  << '\n';
    }
}

QWidget *homeTelemetrySummaryContainer(QWidget *homeConfigCard)
{
    return homeConfigCard
        ? homeConfigCard->findChild<QWidget *>(QStringLiteral("homeTelemetrySummaryContainer"))
        : nullptr;
}

QList<QFrame *> sortedHomeTelemetrySections(QWidget *summaryContainer)
{
    if (!summaryContainer)
    {
        return {};
    }
    QList<QFrame *> sections =
        summaryContainer->findChildren<QFrame *>(QStringLiteral("homeTelemetrySectionCard"));
    std::sort(sections.begin(), sections.end(), [summaryContainer](QFrame *lhs, QFrame *rhs) {
        const QPoint lhsPos = lhs->mapTo(summaryContainer, QPoint(0, 0));
        const QPoint rhsPos = rhs->mapTo(summaryContainer, QPoint(0, 0));
        return std::make_tuple(lhsPos.y(), lhsPos.x()) < std::make_tuple(rhsPos.y(), rhsPos.x());
    });
    return sections;
}

bool homeTelemetrySummaryShowsUiTestRates(QWidget *homeConfigCard)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    const QList<QFrame *> sections = sortedHomeTelemetrySections(summaryContainer);
    if (sections.size() != 2)
    {
        return false;
    }

    auto numericPrefix = [](const QString& text) {
        bool ok = false;
        const double value = text.section(QLatin1Char(' '), 0, 0).toDouble(&ok);
        return ok ? value : -1.0;
    };

    int threeDigitHzValues = 0;
    for (QLabel *valueLabel : sections.at(0)->findChildren<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel")))
    {
        const QString text = valueLabel->text();
        if (text.endsWith(QStringLiteral("Hz")) && numericPrefix(text) >= 100.0)
        {
            ++threeDigitHzValues;
        }
    }

    int threeDigitMbpsValues = 0;
    for (QLabel *valueLabel : sections.at(1)->findChildren<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel")))
    {
        const QString text = valueLabel->text();
        const double value = numericPrefix(text);
        if (text.contains(QStringLiteral("Mbps")) && value >= 100.0 && value < 1000.0)
        {
            ++threeDigitMbpsValues;
        }
    }

    return threeDigitHzValues >= 6 && threeDigitMbpsValues == 3;
}

bool homeTelemetrySummaryHasStableCompactTextGaps(QWidget *homeConfigCard)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    const QList<QFrame *> sections = sortedHomeTelemetrySections(summaryContainer);
    if (sections.size() != 2)
    {
        return false;
    }

    for (QFrame *section : sections)
    {
        const QList<QFrame *> pills =
            section->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
        if (pills.isEmpty())
        {
            return false;
        }
        for (QFrame *pill : pills)
        {
            QLabel *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
            QLabel *valueLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
            if (!nameLabel || !valueLabel)
            {
                return false;
            }
            const int nameTextRight = nameLabel->mapTo(pill, QPoint(0, 0)).x() +
                nameLabel->fontMetrics().horizontalAdvance(nameLabel->text());
            const int valueTextLeft = valueLabel->mapTo(pill, QPoint(0, 0)).x();
            const int gap = valueTextLeft - nameTextRight;
            if (gap < 3 || gap > 10)
            {
                return false;
            }
        }
    }
    return true;
}

QList<QFrame *> sortedHomeTelemetryPills(QWidget *homeConfigCard)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    QList<QFrame *> result;
    for (QFrame *section : sortedHomeTelemetrySections(summaryContainer))
    {
        QList<QFrame *> sectionPills =
            section->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
        std::sort(sectionPills.begin(), sectionPills.end(), [section](QFrame *lhs, QFrame *rhs) {
            const QPoint lhsPos = lhs->mapTo(section, QPoint(0, 0));
            const QPoint rhsPos = rhs->mapTo(section, QPoint(0, 0));
            return std::make_tuple(lhsPos.y(), lhsPos.x()) <
                   std::make_tuple(rhsPos.y(), rhsPos.x());
        });
        result.append(sectionPills);
    }
    return result;
}

bool sameWidgetSet(const QList<QFrame *>& actual, const QList<QFrame *>& expected)
{
    if (actual.size() != expected.size())
    {
        return false;
    }
    for (QFrame *widget : expected)
    {
        if (!actual.contains(widget))
        {
            return false;
        }
    }
    return true;
}

QStringList homeTelemetryDynamicSummaryValues(QWidget *homeConfigCard)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    const QList<QFrame *> sections = sortedHomeTelemetrySections(summaryContainer);
    QStringList values;
    const int sectionCount = std::min(2, static_cast<int>(sections.size()));
    for (int sectionIndex = 0; sectionIndex < sectionCount; ++sectionIndex)
    {
        QList<QLabel *> labels =
            sections.at(sectionIndex)->findChildren<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
        std::sort(labels.begin(), labels.end(), [summaryContainer](QLabel *lhs, QLabel *rhs) {
            const QPoint lhsPos = lhs->mapTo(summaryContainer, QPoint(0, 0));
            const QPoint rhsPos = rhs->mapTo(summaryContainer, QPoint(0, 0));
            return std::make_tuple(lhsPos.y(), lhsPos.x()) <
                   std::make_tuple(rhsPos.y(), rhsPos.x());
        });
        for (QLabel *label : labels)
        {
            values << label->text();
        }
    }
    return values;
}

QFrame *homeTelemetryPill(QWidget *homeConfigCard, const QString& name)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    for (QFrame *pill : summaryContainer
             ? summaryContainer->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"))
             : QList<QFrame *>())
    {
        QLabel *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
        if (nameLabel && nameLabel->text() == name)
        {
            return pill;
        }
    }
    return nullptr;
}

void requireCompactTelemetryPillTextGap(QFrame *pill, const char *message)
{
    require(pill != nullptr, message);
    QLabel *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
    QLabel *valueLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
    require(nameLabel != nullptr && valueLabel != nullptr, message);
    require(valueLabel->alignment().testFlag(Qt::AlignRight),
            "UI-test home telemetry values anchor their units to the right");

    const int nameTextRight = nameLabel->mapTo(pill, QPoint(0, 0)).x() +
        nameLabel->fontMetrics().horizontalAdvance(nameLabel->text());
    const int valueTextLeft = valueLabel->mapTo(pill, QPoint(0, 0)).x();
    const int gap = valueTextLeft - nameTextRight;
    if (gap < 3 || gap > 10)
    {
        std::cerr << "UI-test telemetry pill text gap: name='"
                  << nameLabel->text().toStdString()
                  << "' value='" << valueLabel->text().toStdString()
                  << "' gap=" << gap << '\n';
    }
    require(gap >= 3 && gap <= 10,
            "UI-test home telemetry field/value text gap keeps a small reserved space");
}

void requireUiTestHomeTelemetryCapsulesCovered(QWidget *homeConfigCard, const char *message)
{
    QWidget *summaryContainer = homeTelemetrySummaryContainer(homeConfigCard);
    require(summaryContainer != nullptr, message);
    const QList<QFrame *> sections = sortedHomeTelemetrySections(summaryContainer);
    require(sections.size() == 2, message);

    for (QLabel *label : summaryContainer->findChildren<QLabel *>())
    {
        const QString text = label->text();
        require(!text.contains(QLatin1Char(':')) && !text.contains(QStringLiteral("：")),
                "UI-test home telemetry summary labels omit colon separators");
        if (text.isEmpty())
        {
            continue;
        }
        const int textWidth = label->fontMetrics().horizontalAdvance(text);
        if (textWidth > label->width() + 1)
        {
            std::cerr << "UI-test telemetry label clipped: object="
                      << label->objectName().toStdString()
                      << " text='" << text.toStdString()
                      << "' textWidth=" << textWidth
                      << " labelWidth=" << label->width() << '\n';
        }
        require(textWidth <= label->width() + 1,
                "UI-test home telemetry summary label text fits");
    }

    for (QFrame *section : sections)
    {
        const QList<QFrame *> sectionPills =
            section->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
        require(!sectionPills.isEmpty(), message);

        QList<QWidget *> lines;
        for (QFrame *pill : sectionPills)
        {
            const QRect pillRect(pill->mapTo(section, QPoint(0, 0)), pill->size());
            require(section->rect().adjusted(0, 0, 1, 1).contains(pillRect),
                    "UI-test home telemetry summary pill stays inside its section");
            if (QWidget *line = pill->parentWidget(); line && !lines.contains(line))
            {
                lines.append(line);
            }
            for (QLabel *pillLabel : pill->findChildren<QLabel *>())
            {
                const QRect labelRect(pillLabel->mapTo(pill, QPoint(0, 0)), pillLabel->size());
                const QRect labelBounds = pill->rect().adjusted(0, -2, 1, 2);
                if (!labelBounds.contains(labelRect))
                {
                    std::cerr << "UI-test telemetry pill label outside capsule: object="
                              << pillLabel->objectName().toStdString()
                              << " text='" << pillLabel->text().toStdString()
                              << "' pill=" << pill->rect().x() << ','
                              << pill->rect().y() << ','
                              << pill->rect().width() << 'x'
                              << pill->rect().height()
                              << " label=" << labelRect.x() << ','
                              << labelRect.y() << ','
                              << labelRect.width() << 'x'
                              << labelRect.height()
                              << " textWidth="
                              << pillLabel->fontMetrics().horizontalAdvance(pillLabel->text())
                              << '\n';
                }
                require(labelBounds.contains(labelRect),
                        "UI-test home telemetry summary pill label stays inside its capsule");
            }
            requireCompactTelemetryPillTextGap(
                pill,
                "UI-test home telemetry summary keeps compact field/value spacing");
        }

        for (QWidget *line : lines)
        {
            QLabel *titleLabel = line->findChild<QLabel *>(
                QStringLiteral("homeTelemetrySummaryTitleLabel"),
                Qt::FindDirectChildrenOnly);
            QList<QFrame *> linePills =
                line->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"),
                                             Qt::FindDirectChildrenOnly);
            std::sort(linePills.begin(), linePills.end(), [section](QFrame *lhs, QFrame *rhs) {
                return lhs->mapTo(section, QPoint(0, 0)).x() <
                       rhs->mapTo(section, QPoint(0, 0)).x();
            });
            if (titleLabel && !linePills.isEmpty())
            {
                const QRect titleRect(titleLabel->mapTo(section, QPoint(0, 0)), titleLabel->size());
                const QRect firstPillRect(linePills.first()->mapTo(section, QPoint(0, 0)),
                                          linePills.first()->size());
                require(firstPillRect.left() > titleRect.right(),
                        "UI-test home telemetry title does not overlap the first capsule");
                const int titleTextRight =
                    titleRect.left() + titleLabel->fontMetrics().horizontalAdvance(titleLabel->text());
                require(firstPillRect.left() - titleTextRight >= 6,
                        "UI-test home telemetry title keeps a visible gap before the first capsule");
            }

            QRect previousRect;
            bool hasPrevious = false;
            for (QFrame *pill : linePills)
            {
                const QRect pillRect(pill->mapTo(section, QPoint(0, 0)), pill->size());
                require(!hasPrevious || pillRect.left() > previousRect.right(),
                        "UI-test home telemetry capsules do not overlap within a row");
                previousRect = pillRect;
                hasPrevious = true;
            }
        }
    }

    const QList<QLabel *> rateValueLabels =
        sections.at(0)->findChildren<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
    require(rateValueLabels.size() >= 6, "UI-test data-stream summary keeps six rate capsules");
    for (QLabel *valueLabel : rateValueLabels)
    {
        require(valueLabel->width() >= valueLabel->fontMetrics().horizontalAdvance(QStringLiteral("999.9 Hz")),
                "UI-test data-stream rate capsule reserves the requested 999.9 Hz width");
    }

    const QList<QFrame *> linkPills =
        sections.at(1)->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
    require(linkPills.size() == 3, "UI-test link-rate summary keeps three rate capsules without a target");
    for (QFrame *pill : linkPills)
    {
        QLabel *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
        require(nameLabel != nullptr && nameLabel->text() != QStringLiteral("目标") &&
                    nameLabel->text() != QStringLiteral("Target"),
                "UI-test link-rate summary omits the target capsule");
        QLabel *valueLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
        require(valueLabel != nullptr && valueLabel->text().contains(QStringLiteral("Mbps")),
                "UI-test link-rate capsule shows representative Mbps data");
        require(valueLabel->width() >= valueLabel->fontMetrics().horizontalAdvance(QStringLiteral("999.9 Mbps")),
                "UI-test link-rate capsule reserves the requested 999.9 Mbps width");
    }
}

QMap<QString, QString> epsilonPanelFieldValues(QWidget *epsilonPanel)
{
    QMap<QString, QString> result;
    if (!epsilonPanel)
    {
        return result;
    }

    const QList<QLabel *> fieldLabels =
        epsilonPanel->findChildren<QLabel *>(QStringLiteral("fieldLabel"));
    const QList<QLabel *> valueLabels =
        epsilonPanel->findChildren<QLabel *>(QStringLiteral("valueLabel"));
    for (QLabel *fieldLabel : fieldLabels)
    {
        if (!fieldLabel)
        {
            continue;
        }
        const QRect fieldRect(fieldLabel->mapTo(epsilonPanel, QPoint(0, 0)),
                              fieldLabel->size());
        QLabel *bestValue = nullptr;
        int bestDistance = std::numeric_limits<int>::max();
        for (QLabel *valueLabel : valueLabels)
        {
            if (!valueLabel)
            {
                continue;
            }
            const QRect valueRect(valueLabel->mapTo(epsilonPanel, QPoint(0, 0)),
                                  valueLabel->size());
            if (valueRect.left() <= fieldRect.left() ||
                std::abs(valueRect.center().y() - fieldRect.center().y()) > 4)
            {
                continue;
            }
            const int distance = valueRect.left() - fieldRect.right();
            if (distance < bestDistance)
            {
                bestDistance = distance;
                bestValue = valueLabel;
            }
        }
        result.insert(fieldLabel->text(), bestValue ? bestValue->text() : QString());
    }
    return result;
}

void requireUiTestEpsilonPanelFieldsCovered(QWidget *epsilonPanel)
{
    const QMap<QString, QString> values = epsilonPanelFieldValues(epsilonPanel);
    const QStringList requiredFields{
        QStringLiteral("UTC时间:"),
        QStringLiteral("设备时间戳:"),
        QStringLiteral("原始帧/丢帧:"),
        QStringLiteral("系统状态:"),
        QStringLiteral("滤波状态:"),
        QStringLiteral("航向有效:"),
        QStringLiteral("GNSS状态:"),
        QStringLiteral("卫星数:"),
        QStringLiteral("纬度[deg]:"),
        QStringLiteral("经度[deg]:"),
        QStringLiteral("高度[m]:"),
        QStringLiteral("hAcc/vAcc:"),
        QStringLiteral("差分龄期:"),
        QStringLiteral("HDOP/VDOP:")
    };
    for (const QString& field : requiredFields)
    {
        const QString value = values.value(field);
        if (value.isEmpty() || value == QStringLiteral("--"))
        {
            std::cerr << "UI-test EPSILON field not covered: "
                      << field.toStdString()
                      << " value='" << value.toStdString() << "'\n";
        }
        require(!value.isEmpty() && value != QStringLiteral("--"),
                "UI test mode populates every EPSILON home panel field");
    }

    const QString filterStatus = values.value(QStringLiteral("滤波状态:"));
    require(filterStatus.contains(QStringLiteral("定位融合中")) &&
                !filterStatus.contains(QStringLiteral("未初始化")),
            "UI-test EPSILON filter status matches the RTK fixed sample");
}

void requireUiTestEpsilonValueColor(QWidget *epsilonPanel, bool dark, const char *message)
{
    const QList<QLabel *> valueLabels = epsilonPanel
        ? epsilonPanel->findChildren<QLabel *>(QStringLiteral("valueLabel"))
        : QList<QLabel *>();
    require(!valueLabels.isEmpty(), "UI-test EPSILON value labels exist for theme check");
    const QColor expected = VaporView::appThemeColor(VaporView::AppThemeColor::Primary, dark);
    for (const QLabel *valueLabel : valueLabels)
    {
        require(valueLabel != nullptr &&
                    valueLabel->palette().color(QPalette::WindowText) == expected,
                message);
    }
}

bool uiTestLidarDistanceUsesIntegerDigits(QWidget *root, int integerDigits)
{
    const auto *lidarPanel = root ? root->findChild<LidarPanel *>() : nullptr;
    if (!lidarPanel)
    {
        return false;
    }

    const QList<QLabel *> values =
        lidarPanel->findChildren<QLabel *>(QStringLiteral("highlightedValue"));
    for (const QLabel *value : values)
    {
        const QString text = value ? value->text().trimmed() : QString();
        if (!text.endsWith(QStringLiteral(" m")))
        {
            continue;
        }

        const QString number = text.left(text.size() - 2);
        const int expectedNumberSize = integerDigits + 1 + 2;
        if (number.size() != expectedNumberSize ||
            number.at(integerDigits) != QLatin1Char('.') ||
            number.at(0).isDigit() == false ||
            number.at(number.size() - 2).isDigit() == false ||
            number.at(number.size() - 1).isDigit() == false)
        {
            continue;
        }
        for (int index = 1; index < integerDigits; ++index)
        {
            if (!number.at(index).isDigit())
            {
                return false;
            }
        }
        return true;
    }
    return false;
}

QList<QFrame *> sortedEpsilonSectionCards(QWidget *epsilonPanel)
{
    if (!epsilonPanel)
    {
        return {};
    }

    QList<QFrame *> cards =
        epsilonPanel->findChildren<QFrame *>(QStringLiteral("epsilonSectionCard"));
    std::sort(cards.begin(), cards.end(), [epsilonPanel](QFrame *lhs, QFrame *rhs) {
        const QPoint lhsPos = lhs->mapTo(epsilonPanel, QPoint(0, 0));
        const QPoint rhsPos = rhs->mapTo(epsilonPanel, QPoint(0, 0));
        if (std::abs(lhsPos.y() - rhsPos.y()) > 4)
        {
            return lhsPos.y() < rhsPos.y();
        }
        return lhsPos.x() < rhsPos.x();
    });
    return cards;
}

void requireUiTestEpsilonPanelStatusCardsVisible(QWidget *epsilonPanel)
{
    const QList<QFrame *> cards = sortedEpsilonSectionCards(epsilonPanel);
    require(epsilonPanel != nullptr && cards.size() == 2,
            "UI-test EPSILON panel exposes two status cards");
    const QList<QLabel *> titles =
        epsilonPanel->findChildren<QLabel *>(QStringLiteral("epsilonSectionLabel"));
    require(titles.size() == 2 &&
                std::none_of(titles.cbegin(), titles.cend(), [](const QLabel *label) {
                    return label && (label->text().contains(QStringLiteral("Motion")) ||
                                     label->text().contains(QStringLiteral("姿态与运动")));
                }),
            "UI-test EPSILON panel omits the attitude and motion card title");

    const QRect first(cards.at(0)->mapTo(epsilonPanel, QPoint(0, 0)), cards.at(0)->size());
    const QRect second(cards.at(1)->mapTo(epsilonPanel, QPoint(0, 0)), cards.at(1)->size());
    const QRect bounds = epsilonPanel->contentsRect();
    const auto staysInsidePanel = [&bounds](const QRect& rect) {
        return rect.left() >= bounds.left() - 2 &&
               rect.top() >= bounds.top() - 2 &&
               rect.right() <= bounds.right() + 2 &&
               rect.bottom() <= bounds.bottom() + 2;
    };
    const int topRowJoinGap = second.left() - first.right() - 1;
    const bool fillsTopRow =
        std::abs(first.top() - second.top()) <= 4 &&
        topRowJoinGap >= 0 &&
        topRowJoinGap <= 1 &&
        first.left() <= bounds.left() + 6 &&
        second.right() >= bounds.right() - 6 &&
        staysInsidePanel(first) &&
        staysInsidePanel(second) &&
        !first.intersects(second);
    if (!fillsTopRow)
    {
        std::cerr << "UI-test EPSILON wrapped row geometry: bounds=" << bounds.width()
                  << " first=[" << first.x() << ',' << first.y() << ' '
                  << first.width() << 'x' << first.height() << ']'
                  << " second=[" << second.x() << ',' << second.y() << ' '
                  << second.width() << 'x' << second.height() << "]\n";
    }
    require(fillsTopRow,
            "UI-test EPSILON status cards fill the outer card width without a center gap");
}

bool temperatureOverviewOutputPercentShows(QLabel *pill, const QString& expectedValue)
{
    return pill &&
        pill->textFormat() == Qt::RichText &&
        pill->text().contains(QStringLiteral("<br/>")) &&
        (pill->text().contains(QStringLiteral("输出百分比")) ||
         pill->text().contains(QStringLiteral("Output Percent"))) &&
        pill->property("channel1OutputPercentText").toString() == expectedValue;
}

bool temperatureOverviewOutputPercentShowsNonZero(QLabel *pill)
{
    return pill &&
        pill->textFormat() == Qt::RichText &&
        pill->text().contains(QStringLiteral("<br/>")) &&
        (pill->text().contains(QStringLiteral("输出百分比")) ||
         pill->text().contains(QStringLiteral("Output Percent"))) &&
        pill->property("channel1OutputPercentText").toString().contains(QLatin1Char('%')) &&
        pill->property("channel1OutputPercentText").toString() != QStringLiteral("0.00%") &&
        pill->property("channel1OutputPercentText").toString() != QStringLiteral("---");
}

bool acceptOpenMessageBoxesAsYes()
{
    bool accepted = false;
    for (QWidget *widget : QApplication::topLevelWidgets())
    {
        if (auto *messageBox = qobject_cast<QMessageBox *>(widget))
        {
            if (QAbstractButton *yesButton = messageBox->button(QMessageBox::Yes))
            {
                yesButton->click();
            }
            else
            {
                messageBox->done(QMessageBox::Yes);
            }
            accepted = true;
        }
    }
    return accepted;
}

QAction *findUiTestScenarioAction(MainWindow *window,
                                  int scenario,
                                  const QStringList& labels)
{
    if (!window)
    {
        return nullptr;
    }
    for (QAction *action : window->findChildren<QAction *>())
    {
        if (action && action->isCheckable() && action->data().toInt() == scenario &&
            labels.contains(action->text()))
        {
            return action;
        }
    }
    return nullptr;
}

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir settingsDirectory;
    require(settingsDirectory.isValid(), "temporary settings directory created");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDirectory.path());
    QApplication application(argc, argv);
    const bool darkEpsilonLayoutOnly = application.arguments().contains(
        QStringLiteral("--dark-epsilon-layout-only"));

    {
        QSettings mainSettings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"));
        mainSettings.setValue(QStringLiteral("serial/epsilon_port"), QStringLiteral("NORMAL-COM7"));
        mainSettings.setValue(QStringLiteral("dark_theme_enabled"), darkEpsilonLayoutOnly);
        mainSettings.setValue(QStringLiteral("font_scale_percent"), 100);
        mainSettings.setValue(QStringLiteral("developer_options_enabled"), true);
        mainSettings.setValue(QStringLiteral("recording_directory"), settingsDirectory.filePath(QStringLiteral("business-output")));
        mainSettings.sync();
        QSettings history(QStringLiteral("VaporView"), QStringLiteral("SerialPortHistory"));
        history.setValue(QStringLiteral("ports"), QStringList{QStringLiteral("NORMAL-COM7")});
        history.sync();
        QSettings rtkSettings(QStringLiteral("VaporView"), QStringLiteral("RtkConfig"));
        rtkSettings.setValue(QStringLiteral("server"), QStringLiteral("persisted.ui-test.caster"));
        rtkSettings.setValue(QStringLiteral("port"), QStringLiteral("2201"));
        rtkSettings.setValue(QStringLiteral("username"), QStringLiteral("persisted-user"));
        rtkSettings.setValue(QStringLiteral("password"), QStringLiteral("persisted-password"));
        rtkSettings.setValue(QStringLiteral("mountpoint"), QStringLiteral("PERSISTED_MOUNTPOINT"));
        rtkSettings.setValue(QStringLiteral("mountpoint_confirmed"), true);
        rtkSettings.setValue(QStringLiteral("timeout"), QStringLiteral("8000"));
        rtkSettings.setValue(QStringLiteral("reconnect"), QStringLiteral("2000"));
        rtkSettings.sync();
    }

    auto *window = new MainWindow();
    window->show();
    processEvents();

    if (application.arguments().contains("--session-replay-only"))
    {
        auto *mode = window->findChild<QAction *>("uiTestModeAction");
        mode->trigger();
        auto *source = dynamic_cast<UiTestReplayWindow *>(window->findChild<QWidget *>("uiTestReplayWindow"));
        require(source && source->isVisible() && source->isWindow(), "floating source selector is visible");
        auto *pin = source->findChild<QToolButton *>("replayPin");
        auto *loading = source->findChild<QProgressBar *>("replayLoading");
        require(pin && loading && source->findChild<QWidget *>("customTitleBar"), "source uses the app title bar");
        const auto checkTitleBar = [source] {
            auto *bar = source->findChild<QWidget *>("customTitleBar");
            require(bar && bar->isVisible() &&
                        source->mapToGlobal(QPoint(0, 0)).y() == source->frameGeometry().top(),
                    "visible custom title bar has no native caption above it");
        };
        checkTitleBar();
        const auto position = source->pos();
        pin->click();
        checkTitleBar();
        require(source->windowFlags().testFlag(Qt::WindowStaysOnTopHint) && source->isVisible(), "pin makes source stay on top");
        pin->click();
        checkTitleBar();
        require(!source->windowFlags().testFlag(Qt::WindowStaysOnTopHint) && position == source->pos(), "unpin preserves position");
        const auto write = [&](const QString& name, const QByteArray& bytes) {
            QFile file(settingsDirectory.filePath(name));
            require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write replay fixture");
        };
        const auto makeSession = [&](const QString& name, int latitude) {
            QDir dir(settingsDirectory.path());
            require(dir.mkpath(name + "/sensors"), "create fixture package");
            write(name + "/session.json", "{\"recording_origin\":\"ground\"}");
            write(name + "/sensors/sensor_summary.csv", "record_timestamp_us,epsilon_valid,nav_lat_deg,nav_lon_deg,nav_height_m\n1000000,1,"
                + QByteArray::number(latitude) + ",120,7\n1200000,1," + QByteArray::number(latitude + 1) + ",120,8\n");
            if (latitude == 30)
                write(name + "/sensors/laser_temperature_controller.csv",
                    "host_time_us,valid,ch1_device_id,ch1_valid,ch1_internal_temperature_c,ch1_error_code,"
                    "ch2_device_id,ch2_valid,ch2_internal_temperature_c,ch2_error_code\n"
                    "1000000,true,11,true,21.25,2,12,true,33.75,17\n");
            else
                write(name + "/sensors/rd105_temperature_controller.csv",
                    "host_time_us,valid,internal_temperature_c,error_code\n1000000,true,19.5,9\n");
            require(dir.mkpath(name + "/raw"), "create waveform directory");
            namespace Raw = VaporView::SessionRawDat;
            QFile wave(dir.filePath(name + "/raw/waveform.dat"));
            require(wave.open(QIODevice::WriteOnly) && Raw::writeFileHeader(wave, Raw::kSourceWaveform),
                    "write waveform header");
            for (int i = 0; i < 2; ++i) {
                const float value = float(latitude + i);
                const QByteArray samples(reinterpret_cast<const char*>(&value), sizeof(value));
                QByteArray payload;
                require(Raw::encodeWaveformPayload({}, samples, &payload), "encode test waveform");
                Raw::RawRecordHeader header;
                header.hostTimestampUs = 1000000;
                header.sourceId = Raw::kSourceWaveform;
                header.recordType = Raw::kRecordTypeWaveformPayload;
                header.flags = Raw::kWaveformCombinedPayloadFlag |
                    VaporView::tcpFloatEncodingToRawDatFlags(VaporView::TcpFloatEncoding::LittleEndian);
                header.sequence = i;
                header.payloadSize = quint32(payload.size());
                require(Raw::writeRecord(wave, header, payload), "write coincident waveform frames");
            }
            return settingsDirectory.filePath(name);
        };
        auto *slider = source->findChild<QSlider *>();
        auto *play = source->findChild<QPushButton *>("replayPlay");
        auto *navigation = window->findChild<VaporView::Ground::Navigation::CombinationNavigationPage *>();
        auto *status = dynamic_cast<VaporView::Ground::Navigation::NavigationStatusPanel *>(
            navigation->findChild<QWidget *>("navigationStatusPanel"));
        const auto waitForLatitude = [&](int latitude) {
            QElapsedTimer timeout;
            timeout.start();
            do {
                processEvents();
                navigation->refreshStatus();
                if (status->snapshot().latitudeDeg == latitude) return true;
                QThread::msleep(5);
            } while (timeout.elapsed() < 8000);
            return false;
        };
        require(slider && play && status && !slider->isEnabled(), "initial source uses simulated data");
        const auto first = makeSession("one", 30);
        const auto second = makeSession("two", 40);
        QVector<float> delivered;
        QObject::connect(window->findChild<TcpWavePanel *>(), &TcpWavePanel::normalizedSecondHarmonicFrameReady,
            source, [&](quint64, const QVector<float>& samples) { delivered += samples; });
        source->loadSession(first);
        require(loading->isVisible() && loading->value() == 0, "folder load shows progress immediately");
        require(waitForLatitude(31) && slider->value() == slider->maximum(), "session runs through final sample");
        const auto dual = MainWindowRecordingTestAccess::temperature(*window);
        require(dual.direct && dual.endpoints[0].valid && dual.endpoints[1].valid &&
                dual.endpoints[0].internal == 21.25 && dual.endpoints[1].internal == 33.75 &&
                dual.endpoints[0].error == 2 && dual.endpoints[1].error == 17,
                "replay restores both independent TEC103 samples");
        require(!loading->isVisible(), "load completion hides loading progress");
        const auto *choose = source->findChild<QPushButton *>("replayChoose");
        require(choose && choose->isVisible() && choose->mapTo(source, QPoint()).y() + choose->height() <=
                slider->mapTo(source, QPoint()).y(), "source controls are laid out above the playback timeline");
        require(delivered == QVector<float>{30, 31}, "both waveform frames at the same timestamp reach the wave panel");
        slider->setValue(0);
        require(waitForLatitude(30), "backward seek restores recorded position");
        play->click();
        source->loadSession(second);
        require(waitForLatitude(41), "replacing a playing session delivers the new file");
        const auto legacy = MainWindowRecordingTestAccess::temperature(*window);
        require(!legacy.direct && legacy.valid && legacy.internal_temperature_c == 19.5 && legacy.error_code == 9,
                "historical RD105 replay retains its common fields without stale direct endpoints");
        source->loadSession(settingsDirectory.filePath("invalid.json"));
        auto *sourceLabel = source->findChild<QLabel *>("replaySource");
        QElapsedTimer errorTimeout;
        errorTimeout.start();
        while (!sourceLabel->text().contains("invalid.json") && errorTimeout.elapsed() < 5000) {
            processEvents();
            QThread::msleep(5);
        }
        require(sourceLabel->text().contains("invalid.json") && waitForLatitude(41),
                "bad selection reports the error and preserves the previous reading");
        source->findChild<QPushButton *>("replaySimulate")->click();
        require(!slider->isEnabled(), "simulation clears playback controls");
        source->loadSession(first);
        source->close();
        processEvents();
        require(!mode->isChecked() && !window->findChild<QWidget *>("uiTestReplayWindow"), "exit destroys popup during load");
        processEvents();
        delete window;
        return 0;
    }

    if (application.arguments().contains(QStringLiteral("--navigation-coverage-only")))
    {
        using namespace VaporView::Ground::Navigation;
        const auto before = snapshotAll();
        auto *mode = window->findChild<QAction *>(QStringLiteral("uiTestModeAction"));
        auto *navigation = window->findChild<CombinationNavigationPage *>();
        auto *mainStack = window->findChild<QStackedWidget *>(QStringLiteral("mainPageStack"));
        require(mode && navigation && mainStack, "navigation coverage finds its mode and page");
        mode->trigger();processEvents();
        auto *sourceSwitch = findTitleBarSourceModeSwitch(window);
        require(sourceSwitch != nullptr, "navigation simulation exposes its source mode switch");
        auto *transportSwitch = window->findChild<VaporView::Ground::Widgets::SegmentedSwitchButton *>(
            QStringLiteral("titleSensorTransportSwitch"));
        auto *transportCombo = window->findChild<QComboBox *>(QStringLiteral("deviceSensorTransportPathCombo"));
        require(transportSwitch && transportCombo && transportSwitch->parentWidget() == sourceSwitch->parentWidget() &&
                    transportSwitch->x() >= sourceSwitch->geometry().right() &&
                    transportSwitch->size() == sourceSwitch->size() &&
                    transportSwitch->animationDuration() == sourceSwitch->animationDuration(),
                "title sensor path capsule sits immediately after source mode with matching sizing and motion");
        if (!sourceSwitch->isChecked()) sourceSwitch->click();
        processEvents();
        transportCombo->setCurrentIndex(transportCombo->findData("direct_devices"));processEvents();
        mainStack->setCurrentWidget(navigation);
        auto *panel = navigation->epsilonConfigPanel();
        auto *read = panel->findChild<QPushButton *>(QStringLiteral("epsilonSettingsReadButton"));
        auto *save = panel->findChild<QPushButton *>(QStringLiteral("epsilonSaveButton"));
        auto *status = panel->findChild<QLabel *>(QStringLiteral("epsilonSettingsStatus"));
        auto *version = panel->findChild<QLabel *>(QStringLiteral("epsilonDeviceInfo"));
        require(read && save && status && version && version->text().contains(QStringLiteral("UI-TEST")),
                "UI test provides simulated device metadata and parameter actions");
        navigation->showStatusPage();navigation->refreshStatus();processEvents();
        auto *rtcmRate = navigation->findChild<QLabel *>(QStringLiteral("navigationStatusRtcmRateValue"));
        auto *rtcmLoss = navigation->findChild<QLabel *>(QStringLiteral("navigationStatusRtcmLinkLossValue"));
        require(rtcmRate && rtcmLoss && rtcmRate->text().contains(QStringLiteral("B/s")) &&
                    rtcmLoss->text().contains(QLatin1Char('%')),
                "status page receives simulated RTCM rates and link diagnostics");
        for (const char *name : {"combinationNavigationStatusButton",
                 "combinationNavigationDifferentialButton", "combinationNavigationSatelliteButton", "epsilonSettingsTab_0", "epsilonSettingsTab_1",
                 "epsilonSettingsTab_2", "epsilonAdvancedFeaturesButton"})
        {
            auto *button = navigation->findChild<QPushButton *>(QString::fromLatin1(name));
            require(button && button->isVisible(), "all seven navigation entries are available in UI test");
            button->click();processEvents();
            require(button->isChecked(), "each navigation entry opens its simulated page");
        }
        auto *groups = panel->findChild<QComboBox *>(QStringLiteral("epsilonAdvancedGroupCombo"));
        require(groups && groups->count() == 7, "advanced UI test includes all groups and built-in 4G");
        for (bool remote : {false, true})
        {
            if (sourceSwitch->isChecked() != remote) sourceSwitch->click();
            processEvents();
            transportCombo->setCurrentIndex(transportCombo->findData("fpga_relay"));processEvents();
            require(transportSwitch->isEnabled() == transportCombo->isEnabled() && transportSwitch->switchChecked(),
                    "local and remote sensor path capsules reflect the current FPGA fixture");
            transportSwitch->click();processEvents();
            require(!transportSwitch->switchChecked() && transportCombo->currentData().toString() == QStringLiteral("direct_devices"),
                    "title sensor path capsule updates the selected host to direct devices");
            transportCombo->setCurrentIndex(1);processEvents();
            require(transportSwitch->switchChecked(), "device configuration changes synchronize back to the title capsule");
            transportSwitch->click();transportSwitch->click();processEvents();
            require(transportSwitch->switchChecked() && transportCombo->currentData().toString() == QStringLiteral("fpga_relay"),
                    "rapid title path changes settle on the selected host's FPGA path");
            transportCombo->setCurrentIndex(transportCombo->findData("direct_devices"));processEvents();
            for (auto group : VaporView::epsilonSettingsGroups())
                for (const auto& descriptor : VaporView::epsilonParameterDescriptors(group))
            {
                auto *field = panel->findChild<QWidget *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(descriptor.name)));
                require(field && field->isEnabled() == descriptor.writable,
                        "every parameter has a simulated read value and preserves read-only protection");
                if (auto *combo = qobject_cast<QComboBox *>(field))
                    require(combo->currentIndex() >= 0, "every parameter dropdown has a simulated selection");
            }
        }
        auto *install = navigation->findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_1"));
        install->click();processEvents();
        auto *roll = panel->findChild<QDoubleSpinBox *>(QStringLiteral("epsilonParameter_BODY_TO_VEHICLE_ALGN_ROLL"));
        require(roll && roll->isEnabled(), "installation parameters are editable in UI test");
        roll->setValue(12.5);save->click();
        require(!read->isEnabled(), "simulated save shows a pending operation");
        const auto waitForOperation = [&]() {
            require(VaporViewTest::processEventsUntil(2500, [&]() { return read->isEnabled(); }),
                    "simulated operation finishes and restores the actions");
            require(status->text().contains(QStringLiteral("界面测试")), "operation feedback identifies the simulation");
        };
        waitForOperation();
        read->click();waitForOperation();
        require(roll->value() == 12.5, "simulated save survives a subsequent read");
        auto *advanced = navigation->findChild<QPushButton *>(QStringLiteral("epsilonAdvancedFeaturesButton"));
        advanced->click();groups->setCurrentIndex(6);processEvents();
        auto *domain = panel->findChild<QLineEdit *>(QStringLiteral("epsilonDgnssField_NTRIP_SVR_DOMAIN"));
        require(domain && domain->isEnabled() && domain->text() == QStringLiteral("ui-test.invalid"),
                "built-in 4G supplies simulated editable values");
        domain->setText(QStringLiteral("edited.invalid"));save->click();waitForOperation();
        read->click();waitForOperation();
        require(domain->text() == QStringLiteral("edited.invalid"), "built-in 4G changes remain in memory");
        auto *scenarioMenu = window->findChild<QMenu *>(QStringLiteral("uiTestScenarioMenu"));
        require(scenarioMenu && scenarioMenu->actions().size() == 3, "UI test exposes all three scenarios");
        scenarioMenu->actions().at(1)->trigger();processEvents();
        for (auto group : VaporView::epsilonSettingsGroups())
        {
            const auto& descriptor = VaporView::epsilonParameterDescriptors(group).back();
            auto *field = panel->findChild<QWidget *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(descriptor.name)));
            require(!field->isEnabled(), "partial failures disable unsupported simulated parameters");
        }
        scenarioMenu->actions().at(2)->trigger();processEvents();
        require(!read->isEnabled(), "data-stalled scenario disables device operations");
        scenarioMenu->actions().at(0)->trigger();processEvents();
        require(read->isEnabled(), "normal scenario restores simulated operations");
        for (int action = 0; action < 5; ++action)
        {
            panel->maintenanceRequested(static_cast<VaporView::EpsilonMaintenanceAction>(action));
            waitForOperation();
            panel->deviceRestartRequested();waitForOperation();
        }
        panel->maintenanceRequested(VaporView::EpsilonMaintenanceAction::Magnetic2D);
        panel->maintenanceCancelRequested();processEvents();
        require(read->isEnabled(), "simulated magnetic calibration can be cancelled");
        panel->settingsReadRequested(VaporView::EpsilonSettingsGroup::Installation);
        mode->trigger();processEvents();
        require(!mode->isChecked() && panel->exportSettingsJson().isEmpty(),
                "leaving UI test clears simulated read state while an operation is pending");
        VaporViewTest::processEventsFor(1700);
        require(panel->exportSettingsJson().isEmpty(), "pending simulation callbacks cannot refill the normal page");
        require(settingsSnapshotsEqual(snapshotAll(), before, "navigation UI test preserves persistent settings"),
                "all navigation simulations leave persistent settings unchanged");
        const auto sidebarButtons = window->findChildren<QPushButton *>(QStringLiteral("appSidebarButton"));
        require(sidebarButtons.size() == 7, "sidebar restoration covers all seven current navigation icons");
        const auto requireSidebarColors = [&]() {
            for (auto *button : sidebarButtons)
            {
                const QColor expected = button->isChecked() ? QColor(Qt::white)
                    : VaporView::appThemeColor(VaporView::AppThemeColor::Primary, VaporView::isDarkThemeEnabled());
                const QImage pixels = button->icon().pixmap(QSize(32, 32)).toImage();
                int opaquePixels = 0;
                for (int y = 0; y < pixels.height(); ++y)
                    for (int x = 0; x < pixels.width(); ++x)
                    {
                        const QColor pixel = pixels.pixelColor(x, y);
                        if (pixel.alpha() < 200) continue;
                        ++opaquePixels;
                        require(std::abs(pixel.red() - expected.red()) <= 2 &&
                                    std::abs(pixel.green() - expected.green()) <= 2 &&
                                    std::abs(pixel.blue() - expected.blue()) <= 2,
                                "restored sidebar icons use white for selected and theme primary color for unselected");
                    }
                require(opaquePixels > 0, "restored sidebar icon remains visible");
            }
        };
        for (bool dark : {false, true})
        {
            if (VaporView::isDarkThemeEnabled() != dark)
                QMetaObject::invokeMethod(window, "onToggleTheme", Qt::DirectConnection);
            for (int scale : {100, 130})
            {
                for (auto *action : window->findChildren<QAction *>())
                    if (action->data().toInt() == scale) { action->trigger(); break; }
                processEvents();
                require(transportSwitch->size() == sourceSwitch->size(),
                        "title sensor path and source capsules scale together");
                std::cout << "Navigation restoration: dark=" << dark << ", scale=" << scale << std::endl;
                for (int index = 0; index < sidebarButtons.size(); ++index)
                {
                    sidebarButtons[index]->click();processEvents();
                    mode->trigger();processEvents();
                    sidebarButtons[(index + 1) % sidebarButtons.size()]->click();processEvents();
                    mode->trigger();processEvents();
                    require(sidebarButtons[index]->isChecked(), "UI test exit restores the original sidebar selection");
                    requireSidebarColors();
                }
            }
        }
        for (auto *action : window->findChildren<QAction *>())
            if (action->data().toInt() == 100) { action->trigger(); break; }
        QMetaObject::invokeMethod(window, "onToggleTheme", Qt::DirectConnection);processEvents();
        QPushButton *navigationSidebar = nullptr;
        for (auto *button : sidebarButtons)
            if (button->accessibleName() == QStringLiteral("组合导航") ||
                button->accessibleName() == QStringLiteral("Combination Navigation")) navigationSidebar = button;
        require(navigationSidebar != nullptr, "combination-navigation sidebar entry is identified independently of visual order");
        navigationSidebar->click();VaporViewTest::processEventsFor(550);
        auto *navigationThumb = navigation->findChild<QFrame *>(QStringLiteral("combinationNavigationNavigationSelectionThumb"));
        auto *navigationStatusButton = navigation->findChild<QPushButton *>(QStringLiteral("combinationNavigationStatusButton"));
        require(navigationThumb && navigationStatusButton && VaporViewTest::processEventsUntil(2000, [&]() {
                    return navigationThumb->geometry() == navigationStatusButton->geometry();
                }),
                "navigation thumb follows the restored selected button after scaling a hidden page");
        window->close();delete window;
        std::cout << "ui_test_navigation_coverage_test passed\n";
        return 0;
    }

    if (darkEpsilonLayoutOnly)
    {
        require(qApp->property(VaporView::kAppDarkThemeProperty).toBool(),
                "dark EPSILON layout test starts in dark theme");
        QAction *modeAction = window->findChild<QAction *>(QStringLiteral("uiTestModeAction"));
        require(modeAction != nullptr, "dark EPSILON layout test exposes the UI-test action");
        modeAction->trigger();
        require(modeAction->isChecked(), "dark EPSILON layout test enters UI-test mode");
        auto *darkLayoutPath=window->findChild<QComboBox*>("deviceSensorTransportPathCombo");
        darkLayoutPath->setCurrentIndex(darkLayoutPath->findData("direct_devices"));processEvents();
        QWidget *epsilonPanel = window->findChild<QWidget *>(QStringLiteral("epsilonPanel"));
        require(epsilonPanel != nullptr && epsilonPanel->isVisible(),
                "dark EPSILON layout test exposes the home panel");
        require(VaporViewTest::processEventsUntil(2500, [epsilonPanel]() {
                    const QMap<QString, QString> values = epsilonPanelFieldValues(epsilonPanel);
                    return values.value(QStringLiteral("UTC时间:")) != QStringLiteral("--");
                }),
                "dark EPSILON layout test receives the populated UI-test sample");
        requireUiTestEpsilonPanelFieldsCovered(epsilonPanel);
        requireUiTestEpsilonPanelStatusCardsVisible(epsilonPanel);
        requireUiTestEpsilonValueColor(
            epsilonPanel, true, "dark UI-test EPSILON values use the orange theme color");
        const QList<QFrame *> overviewCells = window->findChildren<QFrame *>(
            QStringLiteral("ai8TemperatureOverviewCell"));
        require(overviewCells.size() == 6,
                "dark UI test mode exposes six temperature capsules");
        for (QFrame *cell : overviewCells)
        {
            auto *value = cell->findChild<QLabel *>(
                QStringLiteral("ai8TemperatureOverviewValueLabel"));
            require(value != nullptr && value->property("temperatureState").toString() ==
                        QStringLiteral("normal") &&
                        value->palette().color(QPalette::WindowText) ==
                            VaporView::appThemeColor(
                                VaporView::AppThemeColor::HomeDeviceTemperatureNormal, true),
                    "dark UI test normal temperature values use the orange theme color");
        }
        window->close();
        require(VaporViewTest::processEventsUntil(1000, [window]() {
                    return !window->isVisible();
                }),
                "dark EPSILON layout test window closes cleanly");
        delete window;
        std::cout << "dark_epsilon_layout_test passed\n";
        return 0;
    }

    QComboBox *epsilonPort = window->findChild<QComboBox *>(QStringLiteral("deviceEpsilonPortCombo"));
    QLineEdit *rtkServer = window->findChild<QLineEdit *>(QStringLiteral("rtkServerEdit"));
    QLineEdit *rtkPort = window->findChild<QLineEdit *>(QStringLiteral("rtkPortEdit"));
    QLineEdit *rtkUsername = window->findChild<QLineEdit *>(QStringLiteral("rtkUsernameEdit"));
    QLineEdit *rtkPassword = window->findChild<QLineEdit *>(QStringLiteral("rtkPasswordEdit"));
    QComboBox *rtkMountpoint = window->findChild<QComboBox *>(QStringLiteral("rtkMountpointCombo"));
    require(epsilonPort && rtkServer && rtkPort && rtkUsername && rtkPassword && rtkMountpoint,
            "main and RTK configuration controls exist");

    auto *mainPageStack = window->findChild<QStackedWidget *>(QStringLiteral("mainPageStack"));
    auto *homeScrollArea = mainPageStack
        ? qobject_cast<QScrollArea *>(mainPageStack->currentWidget())
        : nullptr;
    auto *homeBottomFade = homeScrollArea
        ? homeScrollArea->viewport()->findChild<QWidget *>(
              QStringLiteral("mainContentBottomFade"), Qt::FindDirectChildrenOnly)
        : nullptr;
    require(homeBottomFade &&
                homeBottomFade->geometry().bottom() == homeScrollArea->viewport()->rect().bottom(),
            "home bottom fade stays attached to the viewport edge above the reserved content inset");

    auto *sourceModeSwitch = findTitleBarSourceModeSwitch(window);
    require(sourceModeSwitch, "title-bar source mode switch exists");
    auto *titleBar = window->findChild<QWidget *>(QStringLiteral("customTitleBar"));
    require(titleBar && sourceModeSwitch->parentWidget() == titleBar,
            "source mode switch lives in the main title bar");
    QGroupBox *homeConfigCard = findHomeDeviceOverviewCard(window);
    require(homeConfigCard, "home device overview card exists");
    require(homeConfigCard->findChild<QPushButton *>(QStringLiteral("sourceModeOverviewSwitch")) ==
                nullptr,
            "home device overview card does not retain a source-mode switch");
    const int telemetryPillCountBeforeModeSwitch =
        homeConfigCard->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill")).size();
    require(telemetryPillCountBeforeModeSwitch > 0,
            "home telemetry summary contains persistent pills before source-mode switching");
    QFrame *homeSourcePill = findTelemetrySummarySourcePill(homeConfigCard);
    require(homeSourcePill && telemetrySummarySourcePillName(homeSourcePill) == QStringLiteral("数据源") &&
                telemetrySummarySourcePillValue(homeSourcePill) == QStringLiteral("本地"),
            "home device overview title bar shows the local data source");
    auto *recordingStatusForSourceSwitch =
        window->findChild<QWidget *>(QStringLiteral("recordingStatusView"));
    auto *recordingCardForModeSwitch =
        window->findChild<QFrame *>(QStringLiteral("recordingStatusCard"));
    require(recordingStatusForSourceSwitch != nullptr && recordingCardForModeSwitch != nullptr,
            "recording status view exists before source-mode switching");
    const QList<QLabel *> recordingStatusLabelsBeforeSourceSwitch =
        recordingStatusForSourceSwitch->findChildren<QLabel *>();
    const auto recordingStatusLabelsAreReused =
        [recordingStatusForSourceSwitch](const QList<QLabel *> &before) {
            const QList<QLabel *> after = recordingStatusForSourceSwitch->findChildren<QLabel *>();
            return after.size() == before.size() &&
                   std::all_of(before.cbegin(),
                               before.cend(),
                               [&after](QLabel *label) { return after.contains(label); });
        };
    sourceModeSwitch->click();
    processEvents();
    require(telemetrySummarySourcePillValue(homeSourcePill) == QStringLiteral("远程 192.168.1.2"),
            "home device overview title bar shows the remote Sky TCP host");
    require(recordingStatusLabelsAreReused(recordingStatusLabelsBeforeSourceSwitch),
            "local-to-remote source switch reuses recording status labels without rebuilding the card text");
    require(homeConfigCard->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill")).size() ==
                telemetryPillCountBeforeModeSwitch,
            "home telemetry summary keeps the same pill count when switching to remote mode");
    sourceModeSwitch->click();
    processEvents();
    require(telemetrySummarySourcePillValue(homeSourcePill) == QStringLiteral("本地"),
            "home device overview title bar returns to the local data source");
    require(recordingStatusLabelsAreReused(recordingStatusLabelsBeforeSourceSwitch),
            "remote-to-local source switch reuses recording status labels without rebuilding the card text");
    require(homeConfigCard->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill")).size() ==
                telemetryPillCountBeforeModeSwitch,
            "home telemetry summary keeps the same pill count when switching back to local mode");
    const int normalRecordingCardWidth = recordingCardForModeSwitch->width();
    const int normalRecordingViewMinimumWidth = recordingStatusForSourceSwitch->minimumWidth();

    epsilonPort->addItem(QStringLiteral("UNSAVED-COM42"), QStringLiteral("UNSAVED-COM42"));
    epsilonPort->setCurrentIndex(epsilonPort->count() - 1);
    rtkServer->setText(QStringLiteral("normal.unpersisted.caster"));
    QStringList epsilonItemsBefore;
    QList<QVariant> epsilonItemDataBefore;
    const int epsilonCurrentIndexBefore = epsilonPort->currentIndex();
    for (int index = 0; index < epsilonPort->count(); ++index)
    {
        epsilonItemsBefore.push_back(epsilonPort->itemText(index));
        epsilonItemDataBefore.push_back(epsilonPort->itemData(index));
    }
    const auto before = snapshotAll();

    QAction *modeAction = window->findChild<QAction *>(QStringLiteral("uiTestModeAction"));
    QLabel *badge = window->findChild<QLabel *>(QStringLiteral("uiTestModeBadge"));
    QPointer<QMenu> scenarioMenu =
        window->findChild<QMenu *>(QStringLiteral("uiTestScenarioMenu"));
    require(modeAction && badge && !scenarioMenu.isNull(), "UI test menu actions and title badge exist");

    // Reproduce the reported path: enter UI test mode while Remote Device
    // Configuration is already the visible page. Its controls must be ready
    // immediately, without a page switch to trigger the sync callback.
    sourceModeSwitch->click();
    processEvents();
    auto *uiTestDeviceConfigPage = window->findChild<QWidget *>(QStringLiteral("deviceConfigPage"));
    require(uiTestDeviceConfigPage != nullptr, "UI-test immediate-control regression page exists");
    mainPageStack->setCurrentWidget(uiTestDeviceConfigPage);
    processEvents();
    auto *uiTestSensorPath = uiTestDeviceConfigPage->findChild<QComboBox *>(
        QStringLiteral("deviceSensorTransportPathCombo"));
    auto *uiTestEpsilonPort = uiTestDeviceConfigPage->findChild<QComboBox *>(
        QStringLiteral("deviceEpsilonPortCombo"));
    auto *uiTestPtbRate = uiTestDeviceConfigPage->findChild<QComboBox *>(
        QStringLiteral("devicePressureRateCombo"));
    require(uiTestSensorPath && uiTestEpsilonPort && uiTestPtbRate,
            "UI-test immediate-control regression fields exist");
    modeAction->trigger();
    processEvents();
    require(modeAction->isChecked(), "UI test mode action becomes checked");
    auto *uiTestPtbReadback = uiTestDeviceConfigPage->findChild<QComboBox *>(
        QStringLiteral("devicePressureRateComboFpgaEditor"));
    require(uiTestSensorPath->currentData().toString() == QStringLiteral("fpga_relay") &&
                uiTestSensorPath->isEnabled() && !uiTestEpsilonPort->isEnabled() &&
                !uiTestPtbRate->isEnabled() && uiTestPtbRate->isHidden() && uiTestPtbReadback && !uiTestPtbReadback->isHidden(),
            "remote FPGA configuration exposes register readback while preserving disabled Direct presets");
    // The long-running assertions below intentionally continue in the normal
    // local fixture. Re-enter test mode after restoring the pre-regression
    // local combo snapshot so this focused remote check does not change the
    // state that the remainder of this test verifies on exit.
    modeAction->trigger();
    processEvents();
    sourceModeSwitch->click();
    processEvents();
    {
        const QSignalBlocker blocker(epsilonPort);
        epsilonPort->clear();
        for (int index = 0; index < epsilonItemsBefore.size(); ++index)
        {
            epsilonPort->addItem(epsilonItemsBefore.at(index), epsilonItemDataBefore.value(index));
        }
        epsilonPort->setCurrentIndex(
            std::clamp(epsilonCurrentIndexBefore, 0, epsilonPort->count() - 1));
    }
    mainPageStack->setCurrentWidget(homeScrollArea);
    processEvents();
    modeAction->trigger();
    processEvents();
    require(modeAction->isChecked(), "local UI test mode remains enabled for the shared fixture assertions");
    require(!badge->isHidden(), "persistent UI test badge is visible");
    auto *fpgaPage = window->findChild<FpgaControlPage *>(QStringLiteral("fpgaControlPage"));
    auto *fpgaStatus = fpgaPage ? fpgaPage->findChild<QLabel *>(QStringLiteral("fpgaConnectionStatus")) : nullptr;
    auto *fpgaPtb = fpgaPage ? fpgaPage->findChild<QLabel *>(QStringLiteral("fpgaSensor0040")) : nullptr;
    auto *fpgaWaveSummary = fpgaPage ? fpgaPage->findChild<QLabel *>(QStringLiteral("fpgaWaveSummary32")) : nullptr;
    auto *fpgaPlot = fpgaPage ? fpgaPage->findChild<QWidget *>(QStringLiteral("fpgaWavePlot32")) : nullptr;
    auto *liveStatus = fpgaPage ? fpgaPage->findChild<QLabel *>(QStringLiteral("fpgaManagementState")) : nullptr;
    require(fpgaPage && fpgaStatus && fpgaPtb && fpgaWaveSummary && fpgaPlot && liveStatus,
            "UI test mode exposes FPGA connection, measurements and live status");
    require(fpgaPage->uiTestController()&&!fpgaPage->uiTestConnected(),"UI test entry leaves FPGA disconnected");
    const auto fpgaOperation=[&](const QJsonObject& request) {
        fpgaPage->simulateOperation(request);
        const bool completed=VaporViewTest::processEventsUntil(12000,[&]{return !fpgaPage->uiTestBusy()&&(request.value("op")!="connect"||fpgaPage->uiTestReady());});
        if(!completed)std::cerr<<"FPGA fixture op="<<request.value("op").toString().toStdString()<<" source="<<request.value("source").toInt()<<"\n"<<fpgaStatus->text().toStdString()<<"\n";
        require(completed,"FPGA UI fixture awaits protocol completion");
    };
    auto *epsilonSettings=window->findChild<VaporView::Ground::Navigation::EpsilonConfigPanel*>();
    const auto settingsBeforeConnection=epsilonSettings->exportSettingsJson();
    epsilonSettings->settingsReadRequested(VaporView::EpsilonSettingsGroup::Installation);processEvents();
    require(epsilonSettings->exportSettingsJson()==settingsBeforeConnection&&!epsilonSettings->findChild<QAbstractButton*>("epsilonSettingsReadButton")->isEnabled(),
        "disconnected FPGA UI mode cannot fabricate an EPSILON parameter read");
    fpgaOperation({{"op","connect"}});
    for(quint16 source:{0x40,0x41,0x42,0x43,0x44,0x45,0x46})fpgaOperation({{"op","sensor"},{"source",source},{"enabled",true}});
    fpgaOperation({{"op","acquisition"},{"enabled",true}});
    require(VaporViewTest::processEventsUntil(3000,[&]{return fpgaPtb->text().contains("Pa");}),"FPGA fixture waits for valid wire measurements");
    const int pageIndexBeforeFpgaLayout = mainPageStack->currentIndex();
    mainPageStack->setCurrentWidget(fpgaPage);
    processEvents();
    require(fpgaPage->property("fpgaUiTestMode").toBool(),
            "UI test mode marks the FPGA page as simulated");
    require(fpgaStatus->text().contains(QStringLiteral("已连接")) ||
                fpgaStatus->text().contains(QStringLiteral("Connected")),
            "UI test mode exposes a connected FPGA status");
    require(fpgaPtb->text().contains(QStringLiteral("Pa")) &&
                (fpgaPtb->text().contains(QStringLiteral("测量有效")) ||
                 fpgaPtb->text().contains(QStringLiteral("Valid measurement"))),
            "UI test mode exposes a valid PTB210 pressure reading");
    window->findChild<QPushButton *>(QStringLiteral("fpgaRawStart"))->click();
    require(VaporViewTest::processEventsUntil(1200, [fpgaPlot, fpgaWaveSummary]() {
                return fpgaPlot->property("sampleCount").toInt() >= 100 &&
                       (fpgaWaveSummary->text().contains(QStringLiteral("完整周期")) ||
                        fpgaWaveSummary->text().contains(QStringLiteral("Complete cycle")));
            }),
            "UI test mode exposes a complete FPGA ADC waveform and plot samples");
    require(!liveStatus->text().isEmpty(),"UI test shows FPGA live status");
    window->findChild<QPushButton *>(QStringLiteral("fpgaAcquisitionStart"))->click();
    require(VaporViewTest::processEventsUntil(12000,[&]{return !fpgaPage->uiTestBusy();}),"FPGA UI acquisition waits for actual readback");
    window->findChild<QPushButton *>(QStringLiteral("fpgaDisconnect"))->click();
    require(VaporViewTest::processEventsUntil(5000, [&] {
                return window->findChild<QPushButton *>(QStringLiteral("fpgaConnect"))->isEnabled();
            }), "UI simulator disconnect routes to simulation");
    window->findChild<QPushButton *>(QStringLiteral("fpgaConnect"))->click();
    require(VaporViewTest::processEventsUntil(12000,[&]{return window->findChild<QPushButton *>(QStringLiteral("fpgaAcquisitionStop"))->isEnabled();}),"UI simulator reconnect resumes ready state after handshake");
    const auto scenarioAction = [scenarioMenu](int value) {
        for (QAction *action : scenarioMenu->actions())
            if (action->data().toInt() == value) return action;
        return static_cast<QAction *>(nullptr);
    };
    QAction *fpgaPartialFailureAction = scenarioAction(1);
    QAction *fpgaStalledAction = scenarioAction(2);
    QAction *fpgaNormalAction = scenarioAction(0);
    require(fpgaPartialFailureAction && fpgaStalledAction && fpgaNormalAction,
            "UI test FPGA coverage can select all simulation scenarios");
    fpgaPartialFailureAction->trigger();
    processEvents();
    require(VaporViewTest::processEventsUntil(3000,[&]{return fpgaPtb->text().contains(QStringLiteral("测量无效")) || fpgaPtb->text().contains(QStringLiteral("Invalid measurement"));}),"FPGA partial fault is reported through wire measurement flags");
    fpgaStalledAction->trigger();
    processEvents();
    require(VaporViewTest::processEventsUntil(6000,[&]{return fpgaPtb->text().contains(QStringLiteral("历史值")) || fpgaPtb->text().contains(QStringLiteral("historical")) || fpgaPtb->text().contains(QStringLiteral("Invalid measurement"));}),"FPGA stalled scenario expires the last sample through normal freshness handling");
    fpgaNormalAction->trigger();
    processEvents();
    mainPageStack->setCurrentIndex(pageIndexBeforeFpgaLayout);
    auto *directFixture=window->findChild<QComboBox*>("deviceSensorTransportPathCombo");
    directFixture->setCurrentIndex(directFixture->findData("direct_devices"));processEvents();
    processEvents();
    const auto overviewCells = window->findChildren<QFrame *>(
        QStringLiteral("ai8TemperatureOverviewCell"));
    require(overviewCells.size() == 6, "UI test mode exposes six temperature capsules");
    const QImage overviewWindowImage = window->grab().toImage();
    const auto imagePoint = [&](const QPoint& point) {
        const qreal ratio = overviewWindowImage.devicePixelRatio();
        return QPoint(qRound(point.x() * ratio), qRound(point.y() * ratio));
    };
    for (QFrame *cell : overviewCells)
    {
        require(cell->property("available").toBool(),
                "UI test mode supplies valid data to each temperature capsule");
        const QPoint backgroundPixel = cell->mapTo(window, QPoint(3, cell->height() / 2));
        const QPoint parentBackgroundPixel = cell->parentWidget()->mapTo(window,
            QPoint(0, cell->geometry().center().y()));
        require(overviewWindowImage.pixelColor(imagePoint(backgroundPixel)) ==
                    overviewWindowImage.pixelColor(imagePoint(parentBackgroundPixel)),
                "UI test temperature capsules preserve the card background using the loaded resource stylesheet");
        auto *value = cell->findChild<QLabel *>(QStringLiteral("ai8TemperatureOverviewValueLabel"));
        require(value != nullptr && value->property("temperatureState").toString() ==
                    QStringLiteral("normal") &&
                    value->palette().color(QPalette::WindowText) ==
                        VaporView::appThemeColor(
                            VaporView::AppThemeColor::HomeDeviceTemperatureNormal, false),
                "UI test normal temperature values use the light-theme primary color");
    }
    require(scenarioMenu->isEnabled(), "scenario menu is enabled in UI test mode");
    require(VaporViewTest::processEventsUntil(3500,[window]{return uiTestLidarDistanceUsesIntegerDigits(window,3);}),
            "Direct layout fixture reaches the three-digit phase after FPGA protocol checks");
    require(VaporViewTest::processEventsUntil(1500, [homeConfigCard]() {
                return homeTelemetrySummaryShowsUiTestRates(homeConfigCard);
            }),
            "UI test mode feeds representative home telemetry summary capsules");
    require(VaporViewTest::processEventsUntil(1500, [homeConfigCard]() {
                return homeTelemetrySummaryHasStableCompactTextGaps(homeConfigCard);
            }),
            "UI test mode settles home telemetry capsule layout after dynamic data arrives");
    requireUiTestHomeTelemetryCapsulesCovered(
        homeConfigCard,
        "UI-test home telemetry summary capsules are covered in Chinese");
    const QStringList dynamicValuesBefore = homeTelemetryDynamicSummaryValues(homeConfigCard);
    require(!dynamicValuesBefore.isEmpty(),
            "UI test mode exposes dynamic home telemetry capsule values");
    const QList<QFrame *> telemetryPillsBeforeRefresh = sortedHomeTelemetryPills(homeConfigCard);
    require(!telemetryPillsBeforeRefresh.isEmpty(),
            "UI test mode exposes home telemetry capsule widgets before dynamic refresh");
    require(VaporViewTest::processEventsUntil(1600, [homeConfigCard, dynamicValuesBefore]() {
                return homeTelemetryDynamicSummaryValues(homeConfigCard) != dynamicValuesBefore;
            }),
            "UI test mode refreshes home telemetry capsule values over time");
    require(sameWidgetSet(sortedHomeTelemetryPills(homeConfigCard), telemetryPillsBeforeRefresh),
            "UI test mode refreshes home telemetry values without rebuilding capsule widgets");
    require(VaporViewTest::processEventsUntil(1500, [homeConfigCard]() {
                return homeTelemetrySummaryHasStableCompactTextGaps(homeConfigCard);
            }),
            "UI test mode settles home telemetry capsule layout after dynamic refresh");
    requireUiTestHomeTelemetryCapsulesCovered(
        homeConfigCard,
        "UI-test home telemetry summary capsules stay covered after dynamic refresh");
    QWidget *epsilonPanel = window->findChild<QWidget *>(QStringLiteral("epsilonPanel"));
    require(epsilonPanel && epsilonPanel->isVisible(),
            "UI test mode exposes the EPSILON home panel");
    requireUiTestEpsilonPanelFieldsCovered(epsilonPanel);
    requireUiTestEpsilonPanelStatusCardsVisible(epsilonPanel);
    requireUiTestEpsilonValueColor(
        epsilonPanel, false, "light UI-test EPSILON values keep the blue theme color");
    require(VaporViewTest::processEventsUntil(4000, [window]() {
                return uiTestLidarDistanceUsesIntegerDigits(window, 3);
            }),
            "UI test mode keeps SDFM300 distance within three integer digits with two decimals every three seconds");
    require(VaporViewTest::processEventsUntil(2500, [window]() {
                return uiTestLidarDistanceUsesIntegerDigits(window, 3);
            }),
            "UI test mode returns lidar distance to three integer digits after two seconds");

    auto *epsilonProgressRow = window->findChild<QWidget *>(
        QStringLiteral("epsilonReconfigureProgressRow"));
    auto *epsilonProgressLabel = window->findChild<QLabel *>(
        QStringLiteral("epsilonReconfigureProgressLabel"));
    auto *epsilonProgressBar = window->findChild<QProgressBar *>(
        QStringLiteral("epsilonReconfigureProgressBar"));
    auto *epsilonLogModel = window->findChild<VaporView::Ground::Main::UiLogModel *>();
    require(epsilonProgressRow && epsilonProgressLabel && epsilonProgressBar,
            "UI test mode exposes the EPSILON reconfigure progress controls");
    require(epsilonLogModel != nullptr,
            "UI test mode exposes the EPSILON log source model");
    require(!epsilonProgressRow->isVisible(),
            "EPSILON reconfigure progress starts hidden before an operation");
    require(QMetaObject::invokeMethod(window,
                                      "onReconfigureEpsilonClicked",
                                      Qt::DirectConnection),
            "simulated EPSILON reconfigure action invoked");
    require(VaporViewTest::processEventsUntil(600, [epsilonProgressRow, epsilonProgressBar]() {
                return epsilonProgressRow->isVisible() &&
                    epsilonProgressBar->minimum() == 0 &&
                    epsilonProgressBar->maximum() == 100 &&
                    epsilonProgressBar->value() == 0;
            }),
            "UI test mode shows a determinate 0-100 EPSILON reconfigure progress row");
    const QString initialProgressText = epsilonProgressLabel->text();
    require(initialProgressText.contains(QStringLiteral("正在重配 EPSILON 输出")),
            "UI test mode labels the EPSILON reconfigure progress row");
    require(VaporViewTest::processEventsUntil(1200, [epsilonProgressBar,
                                                       epsilonProgressLabel,
                                                       initialProgressText]() {
                return epsilonProgressBar->value() > 0 &&
                    epsilonProgressLabel->text() != initialProgressText;
            }),
            "UI test mode advances EPSILON progress after simulated command/reply stages");
    require(VaporViewTest::processEventsUntil(6000, [epsilonProgressRow, epsilonProgressBar]() {
                return epsilonProgressRow->isVisible() && epsilonProgressBar->value() == 100;
            }),
            "UI test mode reaches 100 percent after the simulated navigation stream is restored");
    require(VaporViewTest::processEventsUntil(1000, [epsilonProgressRow]() {
                return !epsilonProgressRow->isVisible();
            }),
            "UI test mode hides the EPSILON reconfigure progress row after completion");
    const QStringList expectedEpsilonReconfigureEvents{
        QStringLiteral("epsilon_output_reconfigure_started"),
        QStringLiteral("epsilon_live_stream_pause_for_configuration"),
        QStringLiteral("epsilon_output_reconfigure_completed"),
        QStringLiteral("epsilon_configuration_completed_live_stream_restored"),
        QStringLiteral("epsilon_operation_completed"),
        QStringLiteral("ui_test_epsilon_output_reconfigure_completed")};
    for (const QString& event : expectedEpsilonReconfigureEvents)
    {
        require(findSourceLogEventRow(epsilonLogModel, event) >= 0,
                "UI test mode logs the complete EPSILON reconfigure event sequence");
    }
    require(findSourceLogEventRow(epsilonLogModel,
                                  QStringLiteral("epsilon_configuration_collector_output")) < 0,
            "UI test mode keeps raw EPSILON command and reply diagnostics out of the main log list");

    auto *temperatureOutputPercentPill =
        window->findChild<QLabel *>(QStringLiteral("temperatureOverviewOutputPercentPill"));
    auto *temperatureOutputSwitch =
        window->findChild<QPushButton *>(QStringLiteral("temperatureOverviewOutputSwitch"));
    QWidget *temperatureOverviewPlot = nullptr;
    for (QWidget *plot : window->findChildren<QWidget *>(QStringLiteral("temperatureTrendPlot")))
    {
        if (plot && plot->property("temperatureOverviewPlot").toBool())
        {
            temperatureOverviewPlot = plot;
            break;
        }
    }
    require(temperatureOutputPercentPill != nullptr && temperatureOutputSwitch != nullptr,
            "UI test mode exposes the home temperature output percent capsule and switch");
    require(temperatureOverviewPlot != nullptr,
            "UI test mode exposes the home temperature overview trend plot");
    auto *ai8HomeTemperatureOverview =
        window->findChild<QWidget *>(QStringLiteral("ai8TemperatureOverviewPanel"));
    const QList<QLabel *> ai8HomeTemperatureValues = ai8HomeTemperatureOverview
        ? ai8HomeTemperatureOverview->findChildren<QLabel *>(
              QStringLiteral("ai8TemperatureOverviewValueLabel"))
        : QList<QLabel *>();
    require(ai8HomeTemperatureOverview != nullptr && ai8HomeTemperatureValues.size() == 6 &&
                ai8HomeTemperatureOverview->findChildren<QWidget *>(
                    QStringLiteral("temperatureTrendPlot")).isEmpty(),
            "UI test mode exposes the six-value AI-8288 home overview without a trend plot");
    require(VaporViewTest::processEventsUntil(1500, [ai8HomeTemperatureValues]() {
                for (QLabel *valueLabel : ai8HomeTemperatureValues)
                {
                    if (!valueLabel || valueLabel->text() == QStringLiteral("---") ||
                        !valueLabel->text().contains(QStringLiteral("°C")))
                    {
                        return false;
                    }
                }
                return true;
            }),
            "UI test mode feeds all six AI-8288 temperatures into the home overview");
    require(VaporViewTest::processEventsUntil(1500, [temperatureOverviewPlot]() {
                return temperatureOverviewPlot->property("xAxisTimeMode").toBool() &&
                    temperatureOverviewPlot->property("xAxisTimeLabelFormat").toString() ==
                        QStringLiteral("hh:mm:ss") &&
                    temperatureOverviewPlot->property("sampleCount").toInt() >= 2 &&
                    temperatureOverviewPlot->property("xAxisTimeSampleCount").toInt() ==
                        temperatureOverviewPlot->property("sampleCount").toInt();
            }),
            "UI test mode feeds timestamped samples into the home temperature overview time axis");
    QLabel *targetOverviewValuePill = nullptr;
    QLabel *currentOverviewValuePill = nullptr;
    for (QLabel *pill : window->findChildren<QLabel *>(QStringLiteral("temperatureOverviewValuePill")))
    {
        const QString displayText = pill->property("displayText").toString();
        if (displayText.startsWith(QStringLiteral("目标 ")))
        {
            targetOverviewValuePill = pill;
        }
        else if (displayText.startsWith(QStringLiteral("当前 ")))
        {
            currentOverviewValuePill = pill;
        }
    }
    const QString targetLegendNumberColor = VaporView::appThemeColor(
        VaporView::AppThemeColor::ToolbarGreen,
        VaporView::isDarkThemeEnabled()).name(QColor::HexRgb);
    const QString currentLegendNumberColor = VaporView::appThemeColor(
        VaporView::AppThemeColor::PlotSeriesTemperature,
        VaporView::isDarkThemeEnabled()).name(QColor::HexRgb);
    require(targetOverviewValuePill != nullptr && currentOverviewValuePill != nullptr &&
                targetOverviewValuePill->textFormat() == Qt::RichText &&
                currentOverviewValuePill->textFormat() == Qt::RichText &&
                !targetOverviewValuePill->property("displayText").toString().contains(
                    QStringLiteral("温度")) &&
                !currentOverviewValuePill->property("displayText").toString().contains(
                    QStringLiteral("温度")) &&
                targetOverviewValuePill->property("legendNumberColor").toString() ==
                    targetLegendNumberColor &&
                currentOverviewValuePill->property("legendNumberColor").toString() ==
                    currentLegendNumberColor &&
                targetOverviewValuePill->text().contains(
                    QStringLiteral("<span style=\"color: %1;\">").arg(targetLegendNumberColor)) &&
                currentOverviewValuePill->text().contains(
                    QStringLiteral("<span style=\"color: %1;\">").arg(currentLegendNumberColor)),
            "UI test mode shows concise target/current legend labels with green/red numeric values");
    temperatureOverviewPlot->repaint();
    const double overviewTargetGuideLineY =
        temperatureOverviewPlot->property("targetGuideLineY").toDouble();
    require(temperatureOverviewPlot->property("targetGuideLineVisible").toBool() &&
                temperatureOverviewPlot->property("targetGuideLineColor").toString() ==
                    VaporView::appThemeColor(VaporView::AppThemeColor::ToolbarGreen,
                                             VaporView::isDarkThemeEnabled()).name(QColor::HexRgb) &&
                std::abs(temperatureOverviewPlot->property("targetGuideLineWidth").toDouble() - 1.0) < 0.001 &&
                std::isfinite(overviewTargetGuideLineY) &&
                overviewTargetGuideLineY > 0.0 &&
                overviewTargetGuideLineY < temperatureOverviewPlot->height(),
            "UI test mode draws a thin green target-temperature guide line in the home overview plot");
    const int defaultOverviewTimeTickCount = temperatureOverviewPlot->property("xAxisTickCount").toInt();
    const double defaultOverviewTimeSpan = temperatureOverviewPlot->property("xAxisTimeSpanSeconds").toDouble();
    const double defaultOverviewTimeFirstTick = temperatureOverviewPlot->property("xAxisTimeFirstTickX").toDouble();
    const double defaultOverviewTimeLastTick = temperatureOverviewPlot->property("xAxisTimeLastTickX").toDouble();
    const double defaultOverviewTimeFirstLabelAnchor =
        temperatureOverviewPlot->property("xAxisTimeFirstLabelAnchorX").toDouble();
    const double defaultOverviewTimeLastLabelCenter =
        temperatureOverviewPlot->property("xAxisTimeLastLabelCenterX").toDouble();
    const double defaultOverviewTimePlotBottom =
        temperatureOverviewPlot->property("xAxisPlotBottomY").toDouble();
    const double defaultOverviewTimeLabelTop =
        temperatureOverviewPlot->property("xAxisLabelTopY").toDouble();
    const double defaultOverviewTimeLabelGap =
        temperatureOverviewPlot->property("xAxisLabelGapFromPlot").toDouble();
    const double defaultOverviewTimeTickLength =
        temperatureOverviewPlot->property("xAxisTickLength").toDouble();
    require(defaultOverviewTimeTickCount >= 2 &&
                std::abs(defaultOverviewTimeSpan - (defaultOverviewTimeTickCount - 1)) < 1e-6 &&
                std::abs(defaultOverviewTimeFirstTick - defaultOverviewTimeFirstLabelAnchor) <= 2.0 &&
                std::abs(defaultOverviewTimeLastTick - defaultOverviewTimeLastLabelCenter) <= 2.0 &&
                defaultOverviewTimeLastTick < temperatureOverviewPlot->width() - 4.0,
            "default home temperature overview aligns endpoint times with their ticks");
    require(defaultOverviewTimeLabelGap >= 6.0 &&
                std::abs(defaultOverviewTimeLabelTop - defaultOverviewTimePlotBottom -
                         defaultOverviewTimeLabelGap) < 1e-6 &&
                defaultOverviewTimeTickLength >= 4.0,
            "default home temperature overview separates x-axis labels and draws aligned ticks");
    TemperatureTrendPlotWidget adaptiveTimePlot;
    adaptiveTimePlot.setTimeAxisEnabled(true);
    adaptiveTimePlot.setSamples({25.0, 25.5});
    const double localTimeSeconds = static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
    adaptiveTimePlot.setSampleTimes({localTimeSeconds - 26.0, localTimeSeconds});
    adaptiveTimePlot.resize(800, 180);
    adaptiveTimePlot.show();
    adaptiveTimePlot.repaint();
    processEvents();
    const int defaultTimeTickCount = adaptiveTimePlot.property("xAxisTickCount").toInt();
    const double defaultTimeSpan = adaptiveTimePlot.property("xAxisTimeSpanSeconds").toDouble();
    const double defaultTimeFirstTick = adaptiveTimePlot.property("xAxisTimeFirstTickX").toDouble();
    const double defaultTimeLastTick = adaptiveTimePlot.property("xAxisTimeLastTickX").toDouble();
    const double defaultMinimumTickSpacing =
        adaptiveTimePlot.property("xAxisTimeMinimumTickSpacing").toDouble();
    adaptiveTimePlot.resize(1600, 180);
    adaptiveTimePlot.repaint();
    processEvents();
    const int wideTimeTickCount = adaptiveTimePlot.property("xAxisTickCount").toInt();
    const double wideTimeSpan = adaptiveTimePlot.property("xAxisTimeSpanSeconds").toDouble();
    const double wideTimeFirstTick = adaptiveTimePlot.property("xAxisTimeFirstTickX").toDouble();
    const double wideTimeLastTick = adaptiveTimePlot.property("xAxisTimeLastTickX").toDouble();
    const double wideMinimumTickSpacing =
        adaptiveTimePlot.property("xAxisTimeMinimumTickSpacing").toDouble();
    const double wideTimeMax = adaptiveTimePlot.property("xAxisTimeMaxSeconds").toDouble();
    const QString wideTimeRightLabel = adaptiveTimePlot.property("xAxisTimeRightLabel").toString();
    const QString expectedWideTimeRightLabel = QDateTime::fromSecsSinceEpoch(
        static_cast<qint64>(std::floor(wideTimeMax)))
        .toLocalTime()
        .toString(QStringLiteral("hh:mm:ss"));
    adaptiveTimePlot.close();
    const double defaultTimeTickSpacing =
        (defaultTimeLastTick - defaultTimeFirstTick) / std::max(1, defaultTimeTickCount - 1);
    const double wideTimeTickSpacing =
        (wideTimeLastTick - wideTimeFirstTick) / std::max(1, wideTimeTickCount - 1);
    // Windows can constrain a top-level window to the desktop width. Verify
    // density against rendered spacing, not an assumed doubling of 800 pixels.
    require(defaultTimeTickCount >= 10 &&
                wideTimeTickCount > defaultTimeTickCount &&
                std::abs(defaultTimeSpan - (defaultTimeTickCount - 1)) < 1e-6 &&
                std::abs(wideTimeSpan - (wideTimeTickCount - 1)) < 1e-6 &&
                defaultMinimumTickSpacing > 0.0 &&
                wideMinimumTickSpacing > 0.0 &&
                defaultTimeTickSpacing >= defaultMinimumTickSpacing - 1.0 &&
                defaultTimeTickSpacing <= defaultMinimumTickSpacing + 8.0 &&
                wideTimeTickSpacing >= wideMinimumTickSpacing - 1.0 &&
                wideTimeTickSpacing <= wideMinimumTickSpacing + 8.0 &&
                std::abs(defaultTimeTickSpacing - wideTimeTickSpacing) <= 8.0 &&
                wideTimeMax >= localTimeSeconds &&
                wideTimeMax <= static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 1000.0 &&
                wideTimeRightLabel == expectedWideTimeRightLabel,
            "temperature overview time axis packs the densest stable tick spacing as the plot widens");

    require(VaporViewTest::processEventsUntil(1500, [temperatureOutputPercentPill, temperatureOutputSwitch]() {
                return temperatureOutputSwitch->isChecked() &&
                    temperatureOverviewOutputPercentShowsNonZero(temperatureOutputPercentPill);
            }),
            "UI test mode feeds a non-zero home temperature output percent capsule by default");
    require(temperatureOutputSwitch->isEnabled() && temperatureOutputSwitch->isChecked(),
            "UI test mode starts the home temperature output switch enabled and on");
    temperatureOutputSwitch->click();
    require(VaporViewTest::processEventsUntil(1500, [temperatureOutputPercentPill, temperatureOutputSwitch]() {
                return !temperatureOutputSwitch->isChecked() &&
                    temperatureOverviewOutputPercentShows(
                        temperatureOutputPercentPill, QStringLiteral("0.00%"));
            }),
            "UI test mode returns the home temperature output percent capsule to zero after disabling RD105 output");

    bool sawTemperatureOutputPrompt = false;
    QTimer temperatureOutputPromptCloser;
    QObject::connect(&temperatureOutputPromptCloser, &QTimer::timeout, [&sawTemperatureOutputPrompt]() {
        sawTemperatureOutputPrompt =
            acceptOpenMessageBoxesAsYes() || sawTemperatureOutputPrompt;
    });
    temperatureOutputPromptCloser.start(10);
    temperatureOutputSwitch->click();
    temperatureOutputPromptCloser.stop();
    require(sawTemperatureOutputPrompt,
            "UI test mode confirms the home temperature output re-enable prompt");
    const bool temperatureOutputPercentBecameNonZero =
        VaporViewTest::processEventsUntil(1500, [temperatureOutputPercentPill, temperatureOutputSwitch]() {
                return temperatureOutputSwitch->isChecked() &&
                    temperatureOverviewOutputPercentShowsNonZero(temperatureOutputPercentPill);
            });
    if (!temperatureOutputPercentBecameNonZero)
    {
        std::cerr << "home temperature output percent after enable: checked="
                  << temperatureOutputSwitch->isChecked()
                  << " enabled=" << temperatureOutputSwitch->isEnabled()
                  << " text='" << temperatureOutputPercentPill->text().toStdString()
                  << "'\n";
    }
    require(temperatureOutputPercentBecameNonZero,
            "UI test mode drives the home temperature output percent capsule after enabling RD105 output");
    auto findTitleMenuRow = [](QWidget *menu, const QStringList& texts) -> QWidget * {
        if (!menu)
        {
            return nullptr;
        }
        for (QToolButton *row : menu->findChildren<QToolButton *>())
        {
            if (!row || !row->property("titleApplicationMenuItem").toBool())
            {
                continue;
            }
            auto *label = row->findChild<QLabel *>(QStringLiteral("titleApplicationMenuText"));
            if (label && texts.contains(label->text()))
            {
                return row;
            }
        }
        return nullptr;
    };
    auto hoverTitleMenuRow = [](QWidget *row) {
        QEvent enter(QEvent::Enter);
        QApplication::sendEvent(row, &enter);
        processEvents();
    };

    auto *titleMenuButton = window->findChild<QToolButton *>(QStringLiteral("titleBarMenuButton"));
    require(titleMenuButton, "title application menu button exists in UI test mode");
    titleMenuButton->click();
    processEvents();
    auto *titleApplicationMainMenu =
        window->findChild<QFrame *>(QStringLiteral("titleApplicationMainMenu"));
    QWidget *developerRow = findTitleMenuRow(
        titleApplicationMainMenu,
        QStringList{QStringLiteral("开发者"), QStringLiteral("Developer")});
    require(developerRow, "title application menu exposes the Developer row");
    hoverTitleMenuRow(developerRow);
    auto *titleApplicationSubMenu =
        window->findChild<QFrame *>(QStringLiteral("titleApplicationSubMenu"));
    QWidget *scenarioRow = findTitleMenuRow(
        titleApplicationSubMenu,
        QStringList{QStringLiteral("界面测试场景"), QStringLiteral("UI Test Scenario")});
    require(scenarioRow && scenarioRow->isEnabled(),
            "Developer submenu exposes the enabled UI test scenario row");
    hoverTitleMenuRow(scenarioRow);
    auto *titleApplicationNestedMenu =
        window->findChild<QFrame *>(QStringLiteral("titleApplicationNestedMenu"));
    QList<QToolButton *> nestedScenarioRows;
    if (titleApplicationNestedMenu)
    {
        for (QToolButton *row : titleApplicationNestedMenu->findChildren<QToolButton *>(
                 QString(), Qt::FindDirectChildrenOnly))
        {
            if (row && row->property("titleApplicationMenuItem").toBool())
            {
                nestedScenarioRows.push_back(row);
            }
        }
    }
    require(!nestedScenarioRows.isEmpty() &&
                std::abs(nestedScenarioRows.first()->mapToGlobal(QPoint(0, 0)).y() -
                         scenarioRow->mapToGlobal(QPoint(0, 0)).y()) <= 1,
            "UI test scenario tertiary first row aligns with its secondary source row");
    titleMenuButton->click();
    processEvents();

    require(rtkServer->text() == QStringLiteral("persisted.ui-test.caster") &&
                rtkPort->text() == QStringLiteral("2201") &&
                rtkUsername->text() == QStringLiteral("persisted-user") &&
                rtkPassword->text() == QStringLiteral("persisted-password") &&
                rtkMountpoint->currentText() == QStringLiteral("PERSISTED_MOUNTPOINT"),
            "UI test mode reloads the real RTK profile as its sandbox baseline");
    QToolButton *epsilonAction = nullptr;
    for (QToolButton *button : window->findChildren<QToolButton *>(QStringLiteral("homeDeviceActionButton")))
    {
        if (!button->property("deviceConfigAction").toBool() &&
            button->toolTip().contains(QStringLiteral("EPSILON")))
        {
            epsilonAction = button;
            break;
        }
    }
    require(epsilonAction, "EPSILON home connection action exists");
    require(epsilonAction->isEnabled() &&
                epsilonAction->property("state").toString() == QStringLiteral("connected"),
            "EPSILON home action starts enabled and connected");
    epsilonAction->click();
    processEvents();
    require(epsilonAction->isEnabled() &&
                epsilonAction->property("state").toString() == QStringLiteral("disconnected"),
            "a disconnected UI-test device remains available for reconnect");
    epsilonAction->click();
    processEvents();
    require(!epsilonAction->isEnabled() &&
                epsilonAction->property("state").toString() == QStringLiteral("connecting"),
            "UI-test reconnect enters the temporary connecting state");
    require(VaporViewTest::processEventsUntil(2000, [epsilonAction]() {
                return epsilonAction->isEnabled() &&
                    epsilonAction->property("state").toString() == QStringLiteral("connected");
            }),
            "UI-test reconnect finishes and restores the connected action style");
    QLabel *ai8HomeCapsule = nullptr;
    for (QLabel *capsule : window->findChildren<QLabel *>(QStringLiteral("homeDeviceStatusCapsule")))
    {
        if (capsule->text().contains(QStringLiteral("AI-8288六路温控")))
        {
            ai8HomeCapsule = capsule;
            break;
        }
    }
    QToolButton *ai8HomeAction = nullptr;
    QToolButton *ai8DeviceAction = nullptr;
    for (QToolButton *button : window->findChildren<QToolButton *>())
    {
        if (button->property("deviceConfigAction").toBool() &&
            button->toolTip().contains(QStringLiteral("AI-8288")))
        {
            ai8DeviceAction = button;
        }
        if (!button->property("deviceConfigAction").toBool() &&
            button->objectName() == QStringLiteral("homeDeviceActionButton") &&
            button->toolTip().contains(QStringLiteral("AI-8288")))
        {
            ai8HomeAction = button;
        }
    }
    require(ai8HomeCapsule != nullptr,
            "AI-8288 home status capsule exists in UI test mode");
    require(ai8HomeAction != nullptr && ai8HomeAction->isEnabled() &&
                ai8HomeAction->property("state").toString() == QStringLiteral("connected"),
            "AI-8288 home connection action starts connected in UI test mode");
    require(ai8DeviceAction != nullptr && ai8DeviceAction->isEnabled(),
            "AI-8288 device configuration connection action exists and is enabled");
    auto *ai8TitleAction = window->findChild<QToolButton *>(QStringLiteral("ai8TitleActionButton"));
    require(ai8TitleAction != nullptr &&
                window->findChild<QToolButton *>(QStringLiteral("ai8TitleConnectButton")) == nullptr &&
                window->findChild<QToolButton *>(QStringLiteral("ai8TitleDisconnectButton")) == nullptr &&
                ai8TitleAction->property("temperatureTitleCommand").toString() == QStringLiteral("disconnect"),
            "AI-8288 temperature title uses one connected-state icon action");
    ai8HomeAction->click();
    processEvents();
    require(ai8HomeAction->isEnabled() &&
                ai8HomeAction->property("state").toString() == QStringLiteral("disconnected"),
            "AI-8288 home action supports simulated disconnect");
    require(ai8TitleAction->isEnabled() &&
                ai8TitleAction->property("temperatureTitleCommand").toString() == QStringLiteral("connect"),
            "AI-8288 temperature title reuses the same icon action for reconnect");
    ai8HomeAction->click();
    require(VaporViewTest::processEventsUntil(900, [ai8HomeAction, ai8DeviceAction, ai8TitleAction]() {
                return !ai8HomeAction->isEnabled() &&
                    ai8HomeAction->property("state").toString() == QStringLiteral("connecting") &&
                    !ai8DeviceAction->isEnabled() &&
                    ai8DeviceAction->property("state").toString() == QStringLiteral("connecting") &&
                    !ai8TitleAction->isEnabled() &&
                    ai8TitleAction->property("state").toString() == QStringLiteral("connecting") &&
                    ai8TitleAction->property("temperatureTitleCommand").toString() ==
                        QStringLiteral("disconnect");
            }),
            "AI-8288 connection icons keep the spinner state briefly after fast reconnect");
    require(VaporViewTest::processEventsUntil(2000, [ai8HomeAction, ai8DeviceAction, ai8TitleAction]() {
                return ai8HomeAction->isEnabled() &&
                    ai8HomeAction->property("state").toString() == QStringLiteral("connected") &&
                    ai8DeviceAction->isEnabled() &&
                    ai8DeviceAction->property("state").toString() == QStringLiteral("connected") &&
                    ai8TitleAction->isEnabled() &&
                    ai8TitleAction->property("state").toString() == QStringLiteral("connected") &&
                    ai8TitleAction->property("temperatureTitleCommand").toString() ==
                        QStringLiteral("disconnect");
            }),
            "AI-8288 home action supports simulated reconnect");
    require(ai8TitleAction->isEnabled() &&
                ai8TitleAction->property("temperatureTitleCommand").toString() == QStringLiteral("disconnect"),
            "AI-8288 temperature title icon action returns to disconnect state after reconnect");

    ai8TitleAction->setEnabled(false);
    ai8TitleAction->setProperty("state", QStringLiteral("connecting"));
    ai8TitleAction->setProperty("temperatureTitleCommand", QStringLiteral("connect"));
    auto *ai8PanelForTitleRefresh =
        window->findChild<VaporView::Ground::Widgets::Ai8TemperatureControllerPanel *>(
            QStringLiteral("ai8TemperatureControllerPanel"));
    require(ai8PanelForTitleRefresh != nullptr,
            "AI-8 panel is available for title action refresh regression");
    VaporView::Ai8TemperatureControllerProtocol::LiveData ai8TitleRefreshData;
    ai8TitleRefreshData.valid = true;
    ai8TitleRefreshData.controlStatesValid = true;
    ai8TitleRefreshData.controlStates.fill(
        VaporView::Ai8TemperatureControllerProtocol::ChannelControlState::ApidOutput);
    ai8PanelForTitleRefresh->applyLiveData(ai8TitleRefreshData);
    processEvents();
    require(ai8TitleAction->isEnabled() &&
                ai8TitleAction->property("state").toString() == QStringLiteral("connected") &&
                ai8TitleAction->property("temperatureTitleCommand").toString() == QStringLiteral("disconnect"),
            "AI-8288 live data refresh restores a stale title action from connecting to disconnect");

    auto *temperaturePage = window->findChild<QWidget *>(QStringLiteral("temperaturePage"));
    auto *ai8Panel = window->findChild<QWidget *>(QStringLiteral("ai8TemperatureControllerPanel"));
    auto *ai8Plot = window->findChild<QWidget *>(QStringLiteral("ai8TemperatureTrendPlot"));
    auto *ai8ParameterStack = window->findChild<QStackedWidget *>(QStringLiteral("ai8ParameterStack"));
    auto *ai8ProtocolStatus = window->findChild<QLabel *>(QStringLiteral("ai8ProtocolStatus"));
    auto *ai8ChannelSpin = window->findChild<QSpinBox *>(QStringLiteral("ai8ChannelSpin"));
    auto *ai8MeasuredTemperature = window->findChild<QLineEdit *>(
        QStringLiteral("ai8MeasuredTemperatureEdit"));
    auto *ai8GlobalButton = window->findChild<QPushButton *>(QStringLiteral("ai8PageSelectorButton4"));
    auto *ai8ChannelButton = window->findChild<QPushButton *>(QStringLiteral("ai8PageSelectorButton1"));
    require(mainPageStack && temperaturePage && ai8Panel && ai8Plot && ai8ParameterStack &&
                ai8ProtocolStatus && ai8ChannelSpin && ai8MeasuredTemperature &&
                ai8GlobalButton && ai8ChannelButton,
            "UI test mode exposes the AI-8 temperature page and controls");
    mainPageStack->setCurrentWidget(temperaturePage);
    require(VaporViewTest::processEventsUntil(1500, [ai8Plot]() {
                return ai8Plot->isVisible() && ai8Plot->property("sampleCount").toInt() >= 2;
            }),
            "UI test mode continuously feeds AI-8 samples into the temperature trend plot");
    require(ai8Panel->isVisible() && ai8ProtocolStatus->property("protocolReady").toBool() &&
                ai8ProtocolStatus->text().contains(QStringLiteral("UI-TEST-AI8")),
            "AI-8 panel receives the simulated connected backend status");
    require(ai8Plot->property("sampleCount").toInt() >= 2 &&
                ai8Plot->property("axisLabelsVisible").toBool() &&
                ai8Plot->property("yAxisTickCount").toInt() == 7 &&
                ai8Plot->property("xAxisTimeMode").toBool() &&
                ai8Plot->property("xAxisTimeSampleCount").toInt() ==
                    ai8Plot->property("sampleCount").toInt() &&
                ai8Plot->property("xAxisTimeLabelFormat").toString() ==
                    QStringLiteral("hh:mm:ss") &&
                ai8Plot->property("xAxisTickCount").toInt() >= 2 &&
                ai8Plot->property("yAxisMaxC").toDouble() > ai8Plot->property("yAxisMinC").toDouble(),
            "AI-8 trend plot exposes populated samples and a time axis in UI test mode");
    ai8Plot->repaint();
    const double ai8TargetGuideLineY = ai8Plot->property("targetGuideLineY").toDouble();
    require(ai8Plot->property("targetGuideLineVisible").toBool() &&
                ai8Plot->property("targetGuideLineColor").toString() ==
                    VaporView::appThemeColor(VaporView::AppThemeColor::ToolbarGreen,
                                             VaporView::isDarkThemeEnabled()).name(QColor::HexRgb) &&
                std::abs(ai8Plot->property("targetGuideLineWidth").toDouble() - 1.0) < 0.001 &&
                std::isfinite(ai8TargetGuideLineY) &&
                ai8TargetGuideLineY > 0.0 &&
                ai8TargetGuideLineY < ai8Plot->height(),
            "AI-8 trend plot draws the same bright green target-temperature guide line");
    ai8ChannelSpin->setValue(6);
    require(ai8ChannelSpin->maximum() == 6, "AI-8 UI test selector is limited to six channels");
    processEvents();
    require(ai8MeasuredTemperature->text() != QStringLiteral("---") &&
                ai8MeasuredTemperature->text().contains(QStringLiteral("°C")) &&
                ai8Plot->property("sampleCount").toInt() > 0,
            "AI-8 UI test data follows the selected sixth channel");
    ai8GlobalButton->click();
    processEvents();
    require(ai8ParameterStack->currentIndex() == 3 && ai8GlobalButton->isChecked(),
            "AI-8 UI test page navigation reaches global parameters");
    ai8ChannelButton->click();
    processEvents();
    require(ai8ParameterStack->currentIndex() == 0 && ai8ChannelButton->isChecked(),
            "AI-8 UI test page navigation returns to channel parameters");
    const QImage ai8PlotImage = ai8Plot->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    const QColor expectedSeriesColor = VaporView::appThemeColor(
        VaporView::AppThemeColor::PlotSeriesTemperature, VaporView::isDarkThemeEnabled());
    int seriesPixelCount = 0;
    for (int y = 0; y < ai8PlotImage.height(); ++y)
    {
        for (int x = 0; x < ai8PlotImage.width(); ++x)
        {
            const QColor pixel = ai8PlotImage.pixelColor(x, y);
            if (std::abs(pixel.red() - expectedSeriesColor.red()) <= 8 &&
                std::abs(pixel.green() - expectedSeriesColor.green()) <= 8 &&
                std::abs(pixel.blue() - expectedSeriesColor.blue()) <= 8)
            {
                ++seriesPixelCount;
            }
        }
    }
    require(!ai8PlotImage.isNull() && ai8PlotImage.width() > 0 && ai8PlotImage.height() > 0 &&
                seriesPixelCount > 0,
            "AI-8 trend plot renders the temperature series in a QWidget snapshot");
    QDialog testCreatedAuxiliary;
    testCreatedAuxiliary.show();
    processEvents();
    require(testCreatedAuxiliary.isVisible(), "test-created auxiliary window is visible during UI test mode");
    // TCP connection controls belong to the Direct path; FPGA uses acquisition controls.
    const int waveformPathBefore = uiTestSensorPath->currentIndex();
    uiTestSensorPath->setCurrentIndex(uiTestSensorPath->findData(QStringLiteral("direct_devices")));
    processEvents();
    TcpWavePanel *wavePanel = window->findChild<TcpWavePanel *>();
    RtkConfigDialog *rtkDialog = window->findChild<RtkConfigDialog *>();
    require(wavePanel && rtkDialog, "TCP waveform and RTK test-session participants exist");
    require(wavePanel->isConnected(), "TCP waveform panel starts connected in UI test mode");
    require(VaporViewTest::processEventsUntil(3000, [wavePanel]() {
                const auto raw = wavePanel->findChild<QWidget *>(QStringLiteral("tcpWaveRawPlot"));
                const auto harmonic = wavePanel->findChild<QWidget *>(QStringLiteral("tcpWaveHarmonicPlot"));
                const auto peak = wavePanel->findChild<QWidget *>(QStringLiteral("tcpWavePeakTrendPlot"));
                return raw && harmonic && peak && raw->property("sampleCount").toInt() > 0 &&
                    harmonic->property("sampleCount").toInt() > 0 && peak->property("sampleCount").toInt() > 0;
            }),
            "UI test mode populates raw, harmonic, and peak trend plots");
    wavePanel->toggleConnection();
    require(!wavePanel->isConnected(), "TCP waveform disconnect is simulated in memory");
    wavePanel->toggleConnection();
    require(wavePanel->isConnected(), "TCP waveform reconnect is simulated in memory");
    uiTestSensorPath->setCurrentIndex(waveformPathBefore);
    processEvents();

    QTcpServer mountpointCaster;
    require(mountpointCaster.listen(QHostAddress::LocalHost, 0),
            "UI-test real mountpoint caster starts");
    bool mountpointRequestReceived = false;
    QObject::connect(&mountpointCaster, &QTcpServer::newConnection,
                     [&mountpointCaster, &mountpointRequestReceived]() {
        while (QTcpSocket *socket = mountpointCaster.nextPendingConnection())
        {
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, &mountpointRequestReceived]() {
                if (socket->readAll().isEmpty())
                {
                    return;
                }
                mountpointRequestReceived = true;
                const QByteArray body =
                    "STR;PERSISTED_MOUNTPOINT;Saved mountpoint;RTCM 3;1004(1);2;GPS;NONE;B;N;0;0;VaporView;none;B;N;0;\r\n"
                    "STR;REAL_UI_TEST_MOUNTPOINT;UI test mountpoint;RTCM 3;1004(1);2;GPS;NONE;B;N;0;0;VaporView;none;B;N;0;\r\n"
                    "ENDSOURCETABLE\r\n";
                const QByteArray response =
                    "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\n\r\n" + body;
                socket->write(response);
                socket->disconnectFromHost();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
    auto *rtkServiceLog = rtkDialog->findChild<QTextEdit *>(QStringLiteral("rtkServiceLogTextEdit"));
    require(rtkServiceLog, "RTK service log exists");
    rtkServer->setText(QStringLiteral("127.0.0.1"));
    rtkPort->setText(QString::number(mountpointCaster.serverPort()));
    require(QMetaObject::invokeMethod(rtkDialog, "onFetchMountpointsClicked", Qt::DirectConnection),
            "RTK real mountpoint request invoked in UI test mode");
    require(VaporViewTest::processEventsUntil(5000, [rtkDialog, rtkMountpoint, rtkServiceLog, &mountpointRequestReceived]() {
                const QString log = rtkServiceLog->toPlainText();
                return mountpointRequestReceived && !rtkDialog->hasActiveExternalOperation() &&
                    rtkMountpoint->findText(QStringLiteral("REAL_UI_TEST_MOUNTPOINT")) >= 0 &&
                    (log.contains(QStringLiteral("[界面测试] 已从真实源表获取")) ||
                     log.contains(QStringLiteral("[界面测试] Fetched")));
            }),
            "UI-test mountpoint detection sends a real sourcetable request");
    auto *ggaMonitorLog = rtkDialog->findChild<QTextEdit *>(QStringLiteral("rtkGgaTextEdit"));
    require(ggaMonitorLog, "RTK GGA monitor output exists");
    ggaMonitorLog->clear();
    require(QMetaObject::invokeMethod(rtkDialog, "onGgaToggleClicked", Qt::DirectConnection),
            "RTK simulated GGA monitor starts");
    require(VaporViewTest::processEventsUntil(2500, [ggaMonitorLog]() {
                return ggaMonitorLog->toPlainText().count(QStringLiteral("$GPGGA,")) >= 3;
            }),
            "RTK simulated GGA monitor continuously appends one-hertz data");
    require(QMetaObject::invokeMethod(rtkDialog, "onGgaToggleClicked", Qt::DirectConnection),
            "RTK simulated GGA monitor stops");
    const int stoppedGgaCount = ggaMonitorLog->toPlainText().count(QStringLiteral("$GPGGA,"));
    require(!VaporViewTest::processEventsUntil(1200, [ggaMonitorLog, stoppedGgaCount]() {
                return ggaMonitorLog->toPlainText().count(QStringLiteral("$GPGGA,")) > stoppedGgaCount;
            }),
            "RTK simulated GGA monitor stops appending after the user stops it");

    QTcpServer ntripValidationCaster;
    require(ntripValidationCaster.listen(QHostAddress::LocalHost, 0),
            "UI-test real NTRIP validation caster starts");
    bool ntripRequestReceived = false;
    QObject::connect(&ntripValidationCaster, &QTcpServer::newConnection,
                     [&ntripValidationCaster, &ntripRequestReceived]() {
        while (QTcpSocket *socket = ntripValidationCaster.nextPendingConnection())
        {
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, &ntripRequestReceived]() {
                if (socket->readAll().isEmpty())
                {
                    return;
                }
                ntripRequestReceived = true;
                if (socket->property("sentHeader").toBool())
                {
                    return;
                }
                socket->setProperty("sentHeader", true);
                socket->write("ICY 200 OK\r\n\r\n");
                auto *burstTimer = new QTimer(socket);
                burstTimer->setInterval(50);
                QObject::connect(burstTimer, &QTimer::timeout, socket, [socket, burstTimer]() {
                    const int count = socket->property("burstCount").toInt();
                    if (count >= 12)
                    {
                        burstTimer->stop();
                        socket->disconnectFromHost();
                        return;
                    }
                    socket->write(QByteArray(48, '\xD3'));
                    socket->flush();
                    socket->setProperty("burstCount", count + 1);
                });
                burstTimer->start();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
    require(rtkServer && rtkPort && rtkMountpoint && rtkServiceLog,
            "RTK sandbox fields and service log exist");
    rtkServer->setText(QStringLiteral("127.0.0.1"));
    rtkPort->setText(QString::number(ntripValidationCaster.serverPort()));
    rtkMountpoint->setCurrentText(QStringLiteral("REAL_UI_TEST_MOUNTPOINT"));
    require(QMetaObject::invokeMethod(rtkDialog, "onTestClicked", Qt::DirectConnection),
            "RTK real NTRIP validation action invoked in UI test mode");
    require(VaporViewTest::processEventsUntil(6000, [rtkDialog, rtkServiceLog, &ntripRequestReceived]() {
                const QString log = rtkServiceLog->toPlainText();
                return ntripRequestReceived && !rtkDialog->hasActiveExternalOperation() &&
                    (log.contains(QStringLiteral("[界面测试] 真实 NTRIP 验证成功")) ||
                     log.contains(QStringLiteral("[界面测试] Real NTRIP validation succeeded")));
            }),
            "UI-test NTRIP validation sends a real request and receives RTCM locally");
    require(QMetaObject::invokeMethod(rtkDialog, "onStartClicked", Qt::DirectConnection),
            "RTK simulated start action invoked");
    require(rtkDialog->isRunning(), "RTK simulated service enters running state");
    require(QMetaObject::invokeMethod(rtkDialog, "onStopClicked", Qt::DirectConnection),
            "RTK simulated stop action invoked");

    QPushButton *deviceConfigNav = nullptr;
    for (QPushButton *button : window->findChildren<QPushButton *>())
    {
        if (button &&
            (button->accessibleName() == QStringLiteral("设备配置") ||
             button->accessibleName() == QStringLiteral("Device")))
        {
            deviceConfigNav = button;
            break;
        }
    }
    require(deviceConfigNav, "device configuration navigation exists in UI test mode");
    deviceConfigNav->click();
    processEvents();
    QWidget *deviceConfigPage = window->findChild<QWidget *>(QStringLiteral("deviceConfigPage"));
    require(deviceConfigPage && deviceConfigPage->isVisible(),
            "unified device configuration page is visible in UI test mode");
    auto *deviceSourceMode = findTitleBarSourceModeSwitch(window);
    require(deviceSourceMode && deviceSourceMode->property("segmentedSwitchControl").toBool() &&
                deviceSourceMode->parentWidget() == titleBar &&
                deviceConfigPage->findChild<QPushButton *>(
                    QStringLiteral("deviceConfigSourceModeOverviewSwitch")) == nullptr,
            "unified device configuration uses the shared title-bar source-mode selector");
    QFrame *deviceSummaryCard = findDeviceConfigTelemetrySummaryCard(deviceConfigPage);
    auto *linkHeader = deviceSummaryCard ? deviceSummaryCard->findChild<QWidget *>(QStringLiteral("sectionTitleBar")) : nullptr;
    auto *linkHost = linkHeader ? linkHeader->findChild<QLineEdit *>(QStringLiteral("deviceSkyTelemetryTcpHostEdit")) : nullptr;
    require(linkHost && !findTelemetrySummarySourcePill(deviceSummaryCard),
            "device configuration title bar contains Sky link controls without a duplicate source pill");
    deviceSourceMode->click();
    processEvents();
    require(linkHost->text() == QStringLiteral("192.168.1.2"),
            "device configuration title bar shows the remote Sky TCP host");
    auto *deviceRemoteCard =
        deviceConfigPage->findChild<QGroupBox *>(QStringLiteral("deviceRemoteSkyConfigCard"));
    auto *deviceRemoteRead =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyReadButton"));
    auto *deviceRemoteApply =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyApplyButton"));
    auto *deviceRemoteSave =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkySaveButton"));
    auto *deviceRemoteRawJson =
        deviceConfigPage->findChild<QPlainTextEdit *>(QStringLiteral("deviceRemoteSkyRawJsonEdit"));
    auto *deviceRemoteStatus =
        deviceConfigPage->findChild<QLabel *>(QStringLiteral("deviceRemoteSkyConfigStatus"));
    auto *deviceRemoteWavePort =
        deviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceTcpWavePortSpin"));
    auto *deviceEpsilonPort =
        deviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceEpsilonPortCombo"));
    require(deviceRemoteCard && deviceRemoteCard->isVisible() &&
                deviceRemoteRead && deviceRemoteApply && deviceRemoteSave &&
                deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyRawModeButton")) == nullptr &&
                deviceRemoteRawJson && deviceRemoteStatus &&
                deviceRemoteWavePort && deviceEpsilonPort,
            "remote sky configuration controls live on the unified device configuration page");
    require(deviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceRemoteSkyRd105SlaveSpin")) == nullptr,
            "Remote Sky RD105 address is configured from the temperature page, not Device Config");
    deviceRemoteRead->click();
    require(VaporViewTest::processEventsUntil(1500, [deviceEpsilonPort]() {
                return deviceEpsilonPort->currentText() == QStringLiteral("UI-TEST-EPSILON");
            }),
            "UI-test Remote Sky read loads a fixed config into the shared device rows");
    require(deviceRemoteStatus->property("status").toString() == QStringLiteral("success"),
            "UI-test Remote Sky read uses the synced/success status vocabulary");
    require(VaporViewTest::processEventsUntil(800, [deviceRemoteRawJson]() {
                return deviceRemoteRawJson->isVisible() &&
                    deviceRemoteRawJson->toPlainText().contains(QStringLiteral("\"wave_tcp\"")) &&
                    deviceRemoteRawJson->toPlainText().contains(QStringLiteral("\"packet_rates\"")) &&
                    deviceRemoteRawJson->toPlainText().contains(QStringLiteral("\"slave_address\": 1"));
            }),
            "unified device configuration shows Remote Sky Raw JSON directly without a duplicate RD105 address editor");
    deviceRemoteWavePort->setValue(deviceRemoteWavePort->value() + 1);
    processEvents();
    require(deviceRemoteApply->isEnabled(),
            "editing Remote Sky fields marks the unified page dirty and enables Apply in UI test mode");
    require(deviceRemoteStatus->property("status").toString() == QStringLiteral("dirty"),
            "UI-test Remote Sky edit uses the dirty status vocabulary");
    deviceRemoteApply->click();
    require(VaporViewTest::processEventsUntil(800, [deviceRemoteStatus]() {
                const QString text = deviceRemoteStatus->text();
                return text.contains(QStringLiteral("已验证")) ||
                    text.contains(QStringLiteral("validated"));
            }),
            "UI-test Remote Sky apply validates and applies on the unified page");
    require(deviceRemoteStatus->property("status").toString() == QStringLiteral("success"),
            "UI-test Remote Sky apply returns to the synced/success status vocabulary");
    deviceRemoteSave->click();
    require(VaporViewTest::processEventsUntil(800, [deviceRemoteStatus]() {
                const QString text = deviceRemoteStatus->text();
                return text.contains(QStringLiteral("模拟保存")) ||
                    text.contains(QStringLiteral("Simulated"));
            }),
            "UI-test Remote Sky save is simulated from the unified page");
    require(deviceRemoteStatus->property("status").toString() == QStringLiteral("success"),
            "UI-test Remote Sky save keeps the saved/success status vocabulary");

    QAction *partialFailureAction = findUiTestScenarioAction(
        window,
        1,
        QStringList{QStringLiteral("部分设备异常"), QStringLiteral("Partial Device Failure")});
    QAction *stalledAction = findUiTestScenarioAction(
        window,
        2,
        QStringList{QStringLiteral("数据停更"), QStringLiteral("Data Stalled")});
    require(partialFailureAction && stalledAction, "all UI test scenarios are present");
    partialFailureAction->trigger();
    stalledAction->trigger();
    processEvents();

    auto *recordingCard = window->findChild<QFrame *>(QStringLiteral("recordingStatusCard"));
    auto *recordingStatusWidget =
        window->findChild<QWidget *>(QStringLiteral("recordingStatusView"));
    require(recordingCard && recordingStatusWidget, "recording status card exists");
    auto *recordingStatus =
        static_cast<VaporView::Ground::Main::RecordingStatusView *>(recordingStatusWidget);
    require(recordingCard->toolTip().isEmpty() && recordingStatus->toolTip().isEmpty(),
            "UI-test recording status card fields do not expose redundant hover tooltips");
    QLabel *recordingTitle = nullptr;
    for (QLabel *label : recordingCard->findChildren<QLabel *>())
    {
        if (label->text().contains(QStringLiteral("记录状态")))
        {
            recordingTitle = label;
            break;
        }
    }
    require(recordingTitle && recordingTitle->text() == QStringLiteral("记录状态（测试）"),
            "recording card title identifies UI test mode");
    require(recordingTitle->fontMetrics().horizontalAdvance(recordingTitle->text()) <=
                recordingTitle->width() + 1,
            "UI-test recording card title fits without clipping");
    auto recordingStatusUnitColumnIsStable = [recordingStatus]() {
        const QList<QLabel *> units =
            recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusUnitLabel"));
        const QList<QLabel *> values =
            recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusValueLabel"));
        const QList<QLabel *> fields =
            recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusFieldLabel"));
        const QList<QLabel *> fullLabels =
            recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusStateLabel")) +
            recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusSectionLabel"));
        for (QLabel *field : fields)
        {
            if (!field->isVisible())
            {
                continue;
            }
            if (field->fontMetrics().horizontalAdvance(field->text()) > field->width() + 1)
            {
                return false;
            }
            if (!field->alignment().testFlag(Qt::AlignLeft))
            {
                return false;
            }
            const QRect fieldRect(field->mapTo(recordingStatus, QPoint(0, 0)), field->size());
            if (!recordingStatus->rect().contains(fieldRect.topLeft()) ||
                fieldRect.right() > recordingStatus->rect().right())
            {
                return false;
            }
        }
        for (QLabel *value : values)
        {
            if (!value->isVisible())
            {
                continue;
            }
            if (value->fontMetrics().horizontalAdvance(value->text()) > value->width() + 1)
            {
                return false;
            }
            const QRect valueRect(value->mapTo(recordingStatus, QPoint(0, 0)), value->size());
            if (!recordingStatus->rect().contains(valueRect.topLeft()) ||
                valueRect.right() > recordingStatus->rect().right())
            {
                return false;
            }
        }
        for (QLabel *fullLabel : fullLabels)
        {
            if (fullLabel->isVisible() &&
                fullLabel->fontMetrics().horizontalAdvance(fullLabel->text()) > fullLabel->width() + 1)
            {
                return false;
            }
        }
        QList<QLabel *> visibleUnits;
        for (QLabel *unit : units)
        {
            if (unit->isVisible())
            {
                visibleUnits.append(unit);
            }
        }
        if (visibleUnits.size() < 6)
        {
            return false;
        }
        int rightEdge = -1;
        for (QLabel *unit : visibleUnits)
        {
            if (!unit->alignment().testFlag(Qt::AlignRight) ||
                unit->fontMetrics().horizontalAdvance(unit->text()) > unit->width() + 1)
            {
                return false;
            }
            const QRect unitRect(unit->mapTo(recordingStatus, QPoint(0, 0)), unit->size());
            if (!recordingStatus->rect().contains(unitRect.topLeft()) ||
                unitRect.right() > recordingStatus->rect().right())
            {
                return false;
            }
            if (rightEdge < 0)
            {
                rightEdge = unitRect.right();
            }
            else if (std::abs(rightEdge - unitRect.right()) > 1)
            {
                return false;
            }
            bool hasTightValueBeforeUnit = false;
            for (QLabel *value : values)
            {
                if (!value->isVisible())
                {
                    continue;
                }
                const QRect valueRect(value->mapTo(recordingStatus, QPoint(0, 0)), value->size());
                if (std::abs(valueRect.center().y() - unitRect.center().y()) > 4)
                {
                    continue;
                }
                const int gap = unitRect.left() - valueRect.right();
                if (value->alignment().testFlag(Qt::AlignRight) &&
                    gap >= 0 && gap <= 24)
                {
                    hasTightValueBeforeUnit = true;
                    break;
                }
            }
            if (!hasTightValueBeforeUnit)
            {
                return false;
            }
        }
        return true;
    };
    const bool recordingUsesFpga = uiTestSensorPath->currentData().toString() == QStringLiteral("fpga_relay");
    require(VaporViewTest::processEventsUntil(1500, [recordingStatus, recordingStatusUnitColumnIsStable, recordingUsesFpga]() {
                const QString text = recordingStatus->statusText();
                return text.contains(QStringLiteral("记录（本地）：进行中（测试）")) &&
                    text.contains(QStringLiteral("会话：\nUI-TEST-SESSION")) &&
                    text.contains(QStringLiteral("外部设备记录：")) &&
                    !text.contains(QStringLiteral("外部设备记录：0 行\n")) &&
                    text.contains(QStringLiteral("波形帧数：")) &&
                    (recordingUsesFpga
                        ? (text.contains(QStringLiteral("H1/H2 周期：")) &&
                           text.contains(QStringLiteral("归一化峰值记录：")) &&
                           !text.contains(QStringLiteral("H1/H2 周期：0\n")) &&
                           !text.contains(QStringLiteral("归一化峰值记录：0\n")))
                        : text.contains(QStringLiteral("波形特征：仅远程有效"))) &&
                    text.contains(QStringLiteral(" 帧\n已记录条数\n")) &&
                    text.contains(QStringLiteral("已记录条数\nRAW EPSILON：")) &&
                    text.contains(QStringLiteral(" 条\nRAW PTB210：")) &&
                    text.contains(QStringLiteral(" 条\nRAW HC2A：")) &&
                    text.contains(QStringLiteral(" 条\nSDFM300：")) &&
                    text.contains(QStringLiteral(" 条\nRAW WAVE：")) &&
                    text.contains(QStringLiteral(" 条\nRAW TEC103：")) &&
                    text.contains(QStringLiteral(" 条\nRAW AI-8288：")) &&
                    text.contains(QStringLiteral("RAW 记录总数：")) &&
                    text.contains(QStringLiteral(" 条\n文件写入：无（仅内存模拟）")) &&
                    !text.contains(QStringLiteral("RAW TEC103：0 条")) &&
                    !text.contains(QStringLiteral("RAW AI-8288：0 条")) &&
                    !text.contains(QStringLiteral("已记录 RAW")) &&
                    text.contains(QStringLiteral("文件写入：无（仅内存模拟）")) &&
                    recordingStatusUnitColumnIsStable();
            }),
            "UI test mode immediately covers recording status with aligned non-zero counters");
    QLabel *recordedSectionLabel = nullptr;
    for (QLabel *label : recordingStatus->findChildren<QLabel *>(
             QStringLiteral("recordingStatusSectionLabel")))
    {
        if (label->text() == QStringLiteral("已记录条数"))
        {
            recordedSectionLabel = label;
            break;
        }
    }
    require(recordedSectionLabel &&
                recordedSectionLabel->alignment().testFlag(Qt::AlignHCenter) &&
                !recordedSectionLabel->text().contains(QChar(0xFF1A)),
            "recording RAW section title is centered without a colon");
    const QStringList leftAlignedRecordingFields{QStringLiteral("会话："),
                                                 QStringLiteral("时长："),
                                                 QStringLiteral("文件写入：")};
    const QList<QLabel *> recordingStatusFields =
        recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusFieldLabel")) +
        recordingStatus->findChildren<QLabel *>(QStringLiteral("recordingStatusSectionLabel"));
    bool namedRecordingFieldsLeftAligned = true;
    for (const QString& fieldName : leftAlignedRecordingFields)
    {
        bool fieldFound = false;
        for (QLabel *field : recordingStatusFields)
        {
            if (!field->isVisible() || field->text() != fieldName)
            {
                continue;
            }
            fieldFound = true;
            const QRect fieldRect(field->mapTo(recordingStatus, QPoint(0, 0)), field->size());
            if (fieldRect.left() > 1)
            {
                namedRecordingFieldsLeftAligned = false;
            }
            break;
        }
        if (!fieldFound)
        {
            namedRecordingFieldsLeftAligned = false;
        }
    }
    require(namedRecordingFieldsLeftAligned,
            "recording session, duration, and file-write fields stay left aligned");
    auto *recordingBody =
        recordingCard->findChild<QWidget *>(QStringLiteral("recordingStatusBody"));
    require(recordingBody != nullptr,
            "UI-test recording status card body exists");
    const QRect recordingViewRectInBody(
        recordingStatus->mapTo(recordingBody, QPoint(0, 0)), recordingStatus->size());
    const QRect recordingBodyContents = recordingBody->contentsRect();
    require(recordingBodyContents.contains(recordingViewRectInBody.topLeft()) &&
                recordingViewRectInBody.right() <= recordingBodyContents.right() &&
                recordingViewRectInBody.bottom() <= recordingBodyContents.bottom(),
            "UI-test recording status view remains inside its card body");
    auto *recordingStatusGrid = qobject_cast<QGridLayout *>(recordingStatus->layout());
    require(recordingStatusGrid != nullptr &&
                recordingStatusGrid->horizontalSpacing() == 2 &&
                recordingStatusGrid->columnStretch(0) == 0 &&
                recordingStatusGrid->columnStretch(1) == 1,
            "UI-test recording status gives spare width to value columns");
    require(std::abs(recordingCard->width() - normalRecordingCardWidth) <= 1 &&
                recordingStatus->minimumWidth() <= normalRecordingViewMinimumWidth + 1,
            "UI-test recording status does not widen its card for unit-less text");
    const QList<QLabel *> recordingStatusLabelsBeforeCounterRefresh =
        recordingStatus->findChildren<QLabel *>();
    QVector<QPointer<QLabel>> stableRecordingStatusLabels;
    stableRecordingStatusLabels.reserve(recordingStatusLabelsBeforeCounterRefresh.size());
    for (QLabel *label : recordingStatusLabelsBeforeCounterRefresh)
    {
        stableRecordingStatusLabels.append(label);
    }
    const QString recordingTextBeforeCounterRefresh = recordingStatus->statusText();
    require(VaporViewTest::processEventsUntil(1500, [recordingStatus, recordingTextBeforeCounterRefresh]() {
                return recordingStatus->statusText() != recordingTextBeforeCounterRefresh;
            }),
            "UI test mode recording counters continue refreshing");
    const QList<QLabel *> recordingStatusLabelsAfterCounterRefresh =
        recordingStatus->findChildren<QLabel *>();
    require(recordingStatusLabelsAfterCounterRefresh.size() == stableRecordingStatusLabels.size(),
            "recording status counter refresh keeps the same number of label widgets");
    for (int labelIndex = 0; labelIndex < stableRecordingStatusLabels.size(); ++labelIndex)
    {
        require(stableRecordingStatusLabels.at(labelIndex) &&
                    recordingStatusLabelsAfterCounterRefresh.at(labelIndex) ==
                        stableRecordingStatusLabels.at(labelIndex).data(),
                "recording status counter refresh reuses existing label widgets");
    }
    require(QMetaObject::invokeMethod(window, "onPauseRecordingClicked", Qt::DirectConnection),
            "simulated recording pause slot invoked");
    processEvents();
    const QString pausedRecordingText = recordingStatus->statusText();
    require(pausedRecordingText.contains(QStringLiteral("记录（本地）：已暂停（测试）")),
            "simulated recording displays the paused UI-test state");
    require(!VaporViewTest::processEventsUntil(400, [recordingStatus, pausedRecordingText]() {
                return recordingStatus->statusText() != pausedRecordingText;
            }),
            "simulated recording counters freeze while paused");
    require(QMetaObject::invokeMethod(window, "onStartRecordingClicked", Qt::DirectConnection),
            "simulated recording resume slot invoked");
    require(VaporViewTest::processEventsUntil(1500, [recordingStatus, pausedRecordingText]() {
                return recordingStatus->statusText().contains(QStringLiteral("记录（本地）：进行中（测试）")) &&
                    recordingStatus->statusText() != pausedRecordingText;
            }),
            "simulated recording counters resume without starting the real recorder");
    require(QMetaObject::invokeMethod(window, "onStopRecordingClicked", Qt::DirectConnection),
            "simulated recording stop slot invoked");
    processEvents();
    require(recordingStatus->statusText().contains(QStringLiteral("记录（本地）：未记录（测试）")) &&
                recordingStatus->statusText().contains(QStringLiteral("外部设备记录：0 行")) &&
                recordingStatus->statusText().contains(QStringLiteral("文件写入：无（仅内存模拟）")),
            "stopping simulated recording clears only its in-memory counters");
    require(QMetaObject::invokeMethod(window, "onDisconnectClicked", Qt::DirectConnection),
            "simulated disconnect slot invoked");
    require(QMetaObject::invokeMethod(window, "onConnectClicked", Qt::DirectConnection),
            "simulated connect slot invoked");
    require(QMetaObject::invokeMethod(window, "onCancelConnectClicked", Qt::DirectConnection),
            "simulated cancel slot invoked");
    require(QMetaObject::invokeMethod(window, "onRefreshPortsClicked", Qt::DirectConnection),
            "fixed-port refresh slot invoked");
    processEvents();
    require(settingsSnapshotsEqual(snapshotAll(), before,
                                   "all settings namespaces remain byte-for-byte equivalent during UI test mode"),
            "all settings namespaces remain byte-for-byte equivalent during UI test mode");
    require(!QDir(settingsDirectory.filePath(QStringLiteral("business-output"))).exists(),
            "simulated recording did not create its configured business directory");

    modeAction->trigger();
    processEvents();
    require(!modeAction->isChecked(), "UI test mode action clears after exit");
    require(!fpgaPage->property("fpgaUiTestMode").toBool() &&
                fpgaPlot->property("sampleCount").toInt() == 0,
            "FPGA UI test samples are cleared after leaving UI test mode");
    require(badge->isHidden(), "UI test badge hides after exit");
    QMenu *scenarioMenuAfterExit = window->findChild<QMenu *>(QStringLiteral("uiTestScenarioMenu"));
    const bool cachedScenarioMenuEnabled = !scenarioMenu.isNull() && scenarioMenu->isEnabled();
    const bool currentScenarioMenuEnabled = scenarioMenuAfterExit && scenarioMenuAfterExit->isEnabled();
    if (cachedScenarioMenuEnabled || currentScenarioMenuEnabled)
    {
        std::cerr << "scenario menu after exit: found=" << (scenarioMenuAfterExit != nullptr)
                  << " cachedAlive=" << !scenarioMenu.isNull()
                  << " cachedEnabled=" << cachedScenarioMenuEnabled
                  << " currentEnabled=" << currentScenarioMenuEnabled
                  << " actionChecked=" << modeAction->isChecked()
                  << " badgeHidden=" << badge->isHidden()
                  << '\n';
    }
    require(!cachedScenarioMenuEnabled && !currentScenarioMenuEnabled,
            "scenario menu is disabled after exit");
    require(std::abs(recordingCard->width() - normalRecordingCardWidth) <= 1,
            "recording status card returns to its normal width after UI test mode");
    require(!testCreatedAuxiliary.isVisible(), "test-created auxiliary window closes on UI test exit");
    require(settingsSnapshotsEqual(snapshotAll(), before,
                                   "all settings namespaces remain unchanged after normal UI test exit"),
            "all settings namespaces remain unchanged after normal UI test exit");
    require(epsilonPort->currentText() == QStringLiteral("UNSAVED-COM42") &&
                rtkServer->text() == QStringLiteral("normal.unpersisted.caster"),
            "unsaved normal-mode control values are restored after UI test mode");
    QStringList epsilonItemsAfter;
    for (int index = 0; index < epsilonPort->count(); ++index)
    {
        epsilonItemsAfter.push_back(epsilonPort->itemText(index));
    }
    require(epsilonItemsAfter == epsilonItemsBefore,
            "normal-mode serial choices are restored without UI-test entries");
    window->close();
    delete window;
    const auto beforeDirectClose = snapshotAll();

    auto *directCloseWindow = new MainWindow();
    directCloseWindow->show();
    processEvents();
    QAction *directCloseModeAction = directCloseWindow->findChild<QAction *>(QStringLiteral("uiTestModeAction"));
    require(directCloseModeAction, "UI test action exists after recreating main window");
    directCloseModeAction->trigger();
    processEvents();
    directCloseWindow->close();
    delete directCloseWindow;
    require(VaporView::settingsWritesSuspended(), "direct close keeps the write barrier active through destruction");
    require(settingsSnapshotsEqual(snapshotAll(), beforeDirectClose,
                                   "direct close from UI test mode does not persist destructor state"),
            "direct close from UI test mode does not persist destructor state");
    VaporView::setSettingsWritesSuspended(false);

    {
        VaporView::setSettingsWritesSuspended(true);
        QTemporaryDir connectionLogDirectory;
        require(connectionLogDirectory.isValid(), "temporary connection log directory created");
        VaporView::LogService connectionLogService(
            QStringLiteral("VaporViewUiTestModeWindowConnectionTest"),
            nullptr,
            connectionLogDirectory.path(),
            connectionLogDirectory.path());
        QTcpServer localWaveSource;
        require(localWaveSource.listen(QHostAddress::LocalHost),
                "local TCP waveform source starts for title-bar connection coverage");
        auto *connectionWindow = new MainWindow();
        connectionWindow->show();
        processEvents();
        auto *connectionSourceModeSwitch = findTitleBarSourceModeSwitch(connectionWindow);
        require(connectionSourceModeSwitch != nullptr,
                "normal-mode source mode switch exists");
        if (connectionSourceModeSwitch->switchChecked())
        {
            connectionSourceModeSwitch->click();
            processEvents();
        }

        QTcpServer remoteIdleSource;
        require(remoteIdleSource.listen(QHostAddress::LocalHost),
                "idle TCP telemetry source starts for zero-rate link coverage");
        auto *remoteController = qobject_cast<VaporView::Ground::Devices::RemoteSkyController *>(
            connectionWindow->property("remoteSkyController").value<QObject *>());
        require(remoteController != nullptr,
                "normal-mode window exposes its remote Sky controller");
        VaporView::setSettingsWritesSuspended(false);
        require(remoteController->openTcp(QStringLiteral("127.0.0.1"), remoteIdleSource.serverPort()),
                "remote Sky controller connects to the idle TCP telemetry source");
        VaporView::setSettingsWritesSuspended(true);
        connectionSourceModeSwitch->click();
        processEvents();
        QGroupBox *remoteHomeConfigCard = findHomeDeviceOverviewCard(connectionWindow);
        require(remoteHomeConfigCard != nullptr && connectionSourceModeSwitch->switchChecked(),
                "remote source mode is active for zero-rate link coverage");
        for (const QString& name : {QStringLiteral("天→地"), QStringLiteral("地→天"), QStringLiteral("合计")})
        {
            QFrame *pill = homeTelemetryPill(remoteHomeConfigCard, name);
            require(pill != nullptr,
                    "remote zero-rate link summary exposes the expected rate pill");
            QLabel *nameLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel"));
            QLabel *valueLabel = pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryValueLabel"));
            require(nameLabel && valueLabel && valueLabel->text() == QStringLiteral("0 bps"),
                    "remote zero-rate link summary shows 0 bps");
            require(nameLabel->property("telemetryAvailable").toBool() &&
                        valueLabel->property("telemetryAvailable").toBool(),
                    "remote zero-rate link summary remains visually available while connected");
        }
        remoteController->close();
        processEvents();
        require(!remoteController->isOpen(),
                "remote zero-rate link coverage closes the remote telemetry connection");
        connectionSourceModeSwitch->click();
        processEvents();

        auto *connectionWavePanel = connectionWindow->findChild<TcpWavePanel *>();
        require(connectionWavePanel != nullptr,
                "normal-mode window exposes its TCP waveform panel");
        auto *connectionLogList = connectionWindow->findChild<QListView *>(QStringLiteral("logListView"));
        require(connectionLogList && connectionLogList->model(),
                "normal-mode window exposes the log model");
        auto *connectionLogAllAction =
            connectionWindow->findChild<QAction *>(QStringLiteral("logFilterAllMenuAction"));
        require(connectionLogAllAction != nullptr,
                "normal-mode window exposes the all-log view action");
        connectionLogAllAction->trigger();
        processEvents();
        const QList<QLineEdit *> waveInputs = connectionWavePanel->findChildren<QLineEdit *>();
        require(waveInputs.size() >= 2,
                "normal-mode TCP waveform panel exposes host and port inputs");
        waveInputs.at(0)->setText(QStringLiteral("127.0.0.1"));
        waveInputs.at(1)->setText(QString::number(localWaveSource.serverPort()));
        for (const QString& objectName : {
                 QStringLiteral("deviceEpsilonPortCombo"),
                 QStringLiteral("devicePressurePortCombo"),
                 QStringLiteral("deviceHumidityPortCombo"),
                 QStringLiteral("deviceLidarPortCombo"),
                 QStringLiteral("deviceTemperaturePortCombo"),
                 QStringLiteral("deviceAi8TemperaturePortCombo")})
        {
            if (QComboBox *combo = connectionWindow->findChild<QComboBox *>(objectName))
            {
                combo->setCurrentIndex(0);
            }
        }
        VaporView::setSettingsWritesSuspended(false);
        require(QMetaObject::invokeMethod(connectionWindow, "onConnectClicked", Qt::DirectConnection),
                "normal-mode title-bar connection slot invoked");
        VaporView::setSettingsWritesSuspended(true);
        const bool connectionLogsFlushed =
            VaporViewTest::processEventsUntil(7000, [connectionWavePanel, connectionLogList]() {
                    return connectionWavePanel->isConnected() &&
                        findLogEventRow(connectionLogList,
                                        QStringLiteral("local_connection_summary")) >= 0 &&
                        findLogEventRow(connectionLogList,
                                        QStringLiteral("local_serial_device_phase_completed")) >= 0 &&
                        findLogEventRow(connectionLogList,
                                        QStringLiteral("tcp_wave_connection_started")) >= 0 &&
                        findLogEventRow(connectionLogList,
                                        QStringLiteral("tcp_wave_connected")) >= 0;
                });
        if (connectionLogsFlushed == false)
        {
            std::cerr << "title-bar connection log rows: connected="
                      << connectionWavePanel->isConnected()
                      << " summary=" << findLogEventRow(connectionLogList,
                                                        QStringLiteral("local_connection_summary"))
                      << " serial=" << findLogEventRow(connectionLogList,
                                                       QStringLiteral("local_serial_device_phase_completed"))
                      << " waveConnecting=" << findLogEventRow(connectionLogList,
                                                               QStringLiteral("tcp_wave_connection_started"))
                      << " waveConnected=" << findLogEventRow(connectionLogList,
                                                              QStringLiteral("tcp_wave_connected"))
                      << "\n";
            dumpLogRows(connectionLogList, "title-bar connection log rows");
        }
        require(connectionLogsFlushed,
                "title-bar connection connects the local TCP waveform source and flushes its logs");
        const int summaryRow = findLogEventRow(connectionLogList,
                                               QStringLiteral("local_connection_summary"));
        const int serialPhaseRow = findLogEventRow(connectionLogList,
                                                   QStringLiteral("local_serial_device_phase_completed"));
        const int waveformConnectingRow = findLogEventRow(connectionLogList,
                                                          QStringLiteral("tcp_wave_connection_started"));
        const int waveformConnectedRow = findLogEventRow(connectionLogList,
                                                         QStringLiteral("tcp_wave_connected"));
        require(serialPhaseRow >= 0 && waveformConnectingRow > serialPhaseRow,
                "title-bar waveform connection starts after the serial device phase");
        require(waveformConnectedRow == waveformConnectingRow + 1,
                "TCP waveform connection logs remain adjacent");
        require(summaryRow > waveformConnectedRow,
                "connection summary follows both waveform logs");
        require(QMetaObject::invokeMethod(connectionWindow, "onDisconnectClicked", Qt::DirectConnection),
                "normal-mode title-bar disconnect slot invoked");
        require(VaporViewTest::processEventsUntil(1500, [connectionWavePanel]() {
                    return !connectionWavePanel->isConnected();
                }),
                "title-bar disconnect also disconnects the local TCP waveform source");
        connectionWindow->close();
        delete connectionWindow;
        VaporView::setSettingsWritesSuspended(false);

        VaporView::setSettingsWritesSuspended(true);
        QTcpServer reservedClosedPort;
        require(reservedClosedPort.listen(QHostAddress::LocalHost),
                "closed TCP waveform port can be reserved");
        const quint16 closedWavePort = reservedClosedPort.serverPort();
        reservedClosedPort.close();

        auto *failedConnectionWindow = new MainWindow();
        failedConnectionWindow->show();
        processEvents();
        auto *failedSourceModeSwitch = findTitleBarSourceModeSwitch(failedConnectionWindow);
        require(failedSourceModeSwitch != nullptr,
                "failed-path normal-mode source mode switch exists");
        if (failedSourceModeSwitch->switchChecked())
        {
            failedSourceModeSwitch->click();
            processEvents();
        }
        auto *failedWavePanel = failedConnectionWindow->findChild<TcpWavePanel *>();
        require(failedWavePanel != nullptr,
                "failed-path normal-mode window exposes its TCP waveform panel");
        auto *failedLogList = failedConnectionWindow->findChild<QListView *>(QStringLiteral("logListView"));
        require(failedLogList && failedLogList->model(),
                "failed-path normal-mode window exposes the log model");
        auto *failedLogAllAction =
            failedConnectionWindow->findChild<QAction *>(QStringLiteral("logFilterAllMenuAction"));
        require(failedLogAllAction != nullptr,
                "failed-path normal-mode window exposes the all-log view action");
        failedLogAllAction->trigger();
        processEvents();
        const QList<QLineEdit *> failedWaveInputs = failedWavePanel->findChildren<QLineEdit *>();
        require(failedWaveInputs.size() >= 2,
                "failed-path TCP waveform panel exposes host and port inputs");
        failedWaveInputs.at(0)->setText(QStringLiteral("127.0.0.1"));
        failedWaveInputs.at(1)->setText(QString::number(closedWavePort));
        for (const QString& objectName : {
                 QStringLiteral("deviceEpsilonPortCombo"),
                 QStringLiteral("devicePressurePortCombo"),
                 QStringLiteral("deviceHumidityPortCombo"),
                 QStringLiteral("deviceLidarPortCombo"),
                 QStringLiteral("deviceTemperaturePortCombo"),
                 QStringLiteral("deviceAi8TemperaturePortCombo")})
        {
            if (QComboBox *combo = failedConnectionWindow->findChild<QComboBox *>(objectName))
            {
                combo->setCurrentIndex(0);
            }
        }
        VaporView::setSettingsWritesSuspended(false);
        require(QMetaObject::invokeMethod(failedConnectionWindow, "onConnectClicked", Qt::DirectConnection),
                "failed-path normal-mode title-bar connection slot invoked");
        VaporView::setSettingsWritesSuspended(true);
        const bool failedLogsFlushed = VaporViewTest::processEventsUntil(5000, [failedLogList]() {
            return findLogEventRow(failedLogList,
                                   QStringLiteral("local_serial_devices_not_connected")) >= 0 &&
                findLogEventRow(failedLogList,
                                QStringLiteral("tcp_wave_connection_started")) >= 0 &&
                findLogEventRow(failedLogList,
                                QStringLiteral("tcp_wave_socket_error")) >= 0 &&
                findLogEventRow(failedLogList,
                                QStringLiteral("local_connection_summary")) >= 0;
        });
        if (!failedLogsFlushed)
        {
            dumpLogRows(failedLogList, "failed-path title-bar connection log rows");
        }
        require(failedLogsFlushed,
                "failed-path title-bar connection flushes serial, TCP error, and summary logs");
        const int failedNoSerialRow = findLogEventRow(
            failedLogList, QStringLiteral("local_serial_devices_not_connected"));
        const int failedWaveformConnectingRow = findLogEventRow(
            failedLogList, QStringLiteral("tcp_wave_connection_started"));
        const int failedWaveformErrorRow = findLogEventRow(
            failedLogList, QStringLiteral("tcp_wave_socket_error"));
        const int failedSummaryRow = findLogEventRow(
            failedLogList, QStringLiteral("local_connection_summary"));
        require(failedNoSerialRow >= 0 && failedWaveformConnectingRow > failedNoSerialRow,
                "failed-path TCP waveform connection starts after the no-serial-device log");
        require(failedWaveformErrorRow > failedWaveformConnectingRow,
                "failed-path TCP waveform error follows its connecting log");
        require(failedSummaryRow > failedWaveformErrorRow,
                "failed-path connection summary follows the TCP waveform error");
        failedConnectionWindow->close();
        delete failedConnectionWindow;
        VaporView::setSettingsWritesSuspended(false);
    }

    {
        VaporView::setSettingsWritesSuspended(true);
        QTemporaryDir singleDeviceLogDirectory;
        require(singleDeviceLogDirectory.isValid(),
                "temporary single-device connection log directory created");
        VaporView::LogService singleDeviceLogService(
            QStringLiteral("VaporViewUiTestModeWindowSingleDeviceConnectionTest"),
            nullptr,
            singleDeviceLogDirectory.path(),
            singleDeviceLogDirectory.path());
        auto *singleDeviceWindow = new MainWindow();
        singleDeviceWindow->show();
        processEvents();
        auto *singleDeviceSourceModeSwitch = findTitleBarSourceModeSwitch(singleDeviceWindow);
        require(singleDeviceSourceModeSwitch != nullptr,
                "single-device normal-mode source mode switch exists");
        if (singleDeviceSourceModeSwitch->switchChecked())
        {
            singleDeviceSourceModeSwitch->click();
            processEvents();
        }
        auto *singleDeviceLogList =
            singleDeviceWindow->findChild<QListView *>(QStringLiteral("logListView"));
        require(singleDeviceLogList && singleDeviceLogList->model(),
                "single-device normal-mode window exposes the log model");
        auto *singleDeviceLogAllAction =
            singleDeviceWindow->findChild<QAction *>(QStringLiteral("logFilterAllMenuAction"));
        require(singleDeviceLogAllAction != nullptr,
                "single-device normal-mode window exposes the all-log view action");
        singleDeviceLogAllAction->trigger();
        auto *singleDeviceEpsilonPort =
            singleDeviceWindow->findChild<QComboBox *>(QStringLiteral("deviceEpsilonPortCombo"));
        require(singleDeviceEpsilonPort != nullptr,
                "single-device normal-mode window exposes the EPSILON port combo");
        const QString singleDevicePort = QStringLiteral("__invalid_vaporview_home_epsilon__");
        singleDeviceEpsilonPort->addItem(singleDevicePort, singleDevicePort);
        singleDeviceEpsilonPort->setCurrentIndex(singleDeviceEpsilonPort->findData(singleDevicePort));
        processEvents();
        QToolButton *singleDeviceEpsilonAction = nullptr;
        for (QToolButton *button :
             singleDeviceWindow->findChildren<QToolButton *>(QStringLiteral("homeDeviceActionButton")))
        {
            if (!button->property("deviceConfigAction").toBool() &&
                button->toolTip().contains(QStringLiteral("EPSILON")))
            {
                singleDeviceEpsilonAction = button;
                break;
            }
        }
        require(singleDeviceEpsilonAction != nullptr && singleDeviceEpsilonAction->isEnabled(),
                "single-device EPSILON home action is enabled when only EPSILON has a port");
        VaporView::setSettingsWritesSuspended(false);
        singleDeviceEpsilonAction->click();
        VaporView::setSettingsWritesSuspended(true);
        const bool singleDeviceLogsFlushed =
            VaporViewTest::processEventsUntil(5000, [singleDeviceLogList]() {
                return findLogEventWithDevice(
                           singleDeviceLogList,
                           QStringLiteral("local_device_connection_started"),
                           QStringLiteral("EPSILON")) &&
                    findLogEventRow(singleDeviceLogList,
                                    QStringLiteral("local_connection_summary")) >= 0;
            });
        if (!singleDeviceLogsFlushed)
        {
            dumpLogRows(singleDeviceLogList, "single-device home connection log rows");
        }
        require(singleDeviceLogsFlushed,
                "single-device home action logs only the EPSILON connection attempt and summary");
        require(findLogEventRow(singleDeviceLogList,
                                QStringLiteral("tcp_wave_connection_started")) < 0,
                "single-device home action does not start TCP waveform connection");
        for (const QString& nonTargetDevice : {
                 QStringLiteral("PTB210"),
                 QStringLiteral("BMP390"),
                 QStringLiteral("HC2A"),
                 QStringLiteral("SHT45"),
                 QStringLiteral("SDFM300"),
                 QStringLiteral("RD105"),
                 QStringLiteral("AI-8288")})
        {
            require(!findLogEventWithDevice(
                        singleDeviceLogList,
                        QStringLiteral("local_device_connection_skipped"),
                        nonTargetDevice),
                    "single-device home action does not emit skipped logs for non-target devices");
        }
        singleDeviceWindow->close();
        delete singleDeviceWindow;
        VaporView::setSettingsWritesSuspended(false);
    }
    require(settingsSnapshotsEqual(snapshotAll(), beforeDirectClose,
                                   "normal-mode waveform connection coverage does not persist temporary inputs"),
            "normal-mode waveform connection coverage does not persist temporary inputs");

    std::cout << "ui_test_mode_window_test passed\n";
    return 0;
}
