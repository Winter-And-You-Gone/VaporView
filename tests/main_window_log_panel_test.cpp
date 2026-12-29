#include "LogService.h"
#include "ground/calibration/CalibrationService.h"
#include "ground/main/MainWindow.h"
#include "ground/main/GroundMainWindowState.h"
#include "ground/session/GroundRecordingService.h"
#include "ground/main/UiLogModel.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "shared/theme/AppTheme.h"
#include "test_settings_sandbox.h"
#include "test_ui_helpers.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QFile>
#include <QLayout>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>

#include <cstdlib>
#include <algorithm>
#include <iostream>
#include <memory>

struct MainWindowRecordingTestAccess
{
    static bool start(MainWindow& window) { return window.startRecordingSession(); }
    static void pause(MainWindow& window) { window.pauseRecordingSession(); }
    static void stop(MainWindow& window) { window.stopRecording(); }
    static void remoteAck(MainWindow& window, const VaporView::CommandAck& ack)
    {
        window.onRemoteCommandAckReceived(ack);
    }
    static void unrelatedCommandLog(MainWindow& window)
    {
        window.publishGroundLog(VaporView::LogLevel::Info, QStringLiteral("telemetry.command"),
                                QStringLiteral("test_unrelated_command_event"), QStringLiteral("测试事件。"));
    }
    static VaporView::Ground::Main::MainWindowState& state(MainWindow& window) { return *window.state_; }
    static void unrelated(MainWindow& window)
    {
        window.publishGroundLog(VaporView::LogLevel::Info, QStringLiteral("session.recording"),
                                QStringLiteral("test_unrelated_recording_event"), QStringLiteral("测试事件。"));
    }
};

namespace
{

struct MainWindowSettingsBackup
{
    MainWindowSettingsBackup()
    {
        QSettings settings(QStringLiteral("VaporViewImprove"), QStringLiteral("MainWindow"));
        hadLogAutoFollow = settings.contains(QStringLiteral("log_auto_follow"));
        logAutoFollow = settings.value(QStringLiteral("log_auto_follow"));
        hadLogViewMode = settings.contains(QStringLiteral("log_view_mode"));
        logViewMode = settings.value(QStringLiteral("log_view_mode"));
        hadLogHideSourceCategory = settings.contains(QStringLiteral("log_hide_source_category"));
        logHideSourceCategory = settings.value(QStringLiteral("log_hide_source_category"));
        settings.remove(QStringLiteral("log_auto_follow"));
        settings.remove(QStringLiteral("log_view_mode"));
        settings.remove(QStringLiteral("log_hide_source_category"));
        settings.sync();
    }

    void restore()
    {
        QSettings settings(QStringLiteral("VaporViewImprove"), QStringLiteral("MainWindow"));
        if (hadLogAutoFollow)
        {
            settings.setValue(QStringLiteral("log_auto_follow"), logAutoFollow);
        }
        else
        {
            settings.remove(QStringLiteral("log_auto_follow"));
        }
        if (hadLogViewMode)
        {
            settings.setValue(QStringLiteral("log_view_mode"), logViewMode);
        }
        else
        {
            settings.remove(QStringLiteral("log_view_mode"));
        }
        if (hadLogHideSourceCategory)
        {
            settings.setValue(QStringLiteral("log_hide_source_category"), logHideSourceCategory);
        }
        else
        {
            settings.remove(QStringLiteral("log_hide_source_category"));
        }
        settings.sync();
    }

    bool hadLogAutoFollow = false;
    QVariant logAutoFollow;
    bool hadLogViewMode = false;
    QVariant logViewMode;
    bool hadLogHideSourceCategory = false;
    QVariant logHideSourceCategory;
};

MainWindowSettingsBackup *settingsBackup = nullptr;

[[noreturn]] void fail(const char *message)
{
    std::cerr << "FAIL: " << message << '\n';
    VaporView::setSettingsWritesSuspended(false);
    if (settingsBackup)
    {
        settingsBackup->restore();
    }
    std::exit(1);
}

void require(bool condition, const char *message)
{
    if (!condition)
    {
        fail(message);
    }
}

void requireLastRuleContains(const QString& styleSheet,
                             const QString& selector,
                             const QString& expected,
                             const char *message)
{
    const qsizetype selectorPos = styleSheet.lastIndexOf(selector);
    require(selectorPos >= 0, message);
    const qsizetype ruleEnd = styleSheet.indexOf(QLatin1Char('}'), selectorPos);
    require(ruleEnd > selectorPos, message);
    require(styleSheet.mid(selectorPos, ruleEnd - selectorPos).contains(expected), message);
}

void publishRecord(VaporView::LogService& logService,
                   VaporView::LogLevel level,
                   const QString& source,
                   const QString& category,
                   const QString& message,
                   QVariantMap fields = {})
{
    logService.publish(level, source, category, message, fields);
    VaporViewTest::processEventsFor(90);
}

QToolButton *findLogModeButton(MainWindow& window, const QString& text)
{
    const QList<QToolButton*> buttons = window.findChildren<QToolButton *>(QStringLiteral("logViewModeButton"));
    for (QToolButton *button : buttons)
    {
        if (button && button->text() == text)
        {
            return button;
        }
    }
    return nullptr;
}

QToolButton *findAccessibleToolButton(MainWindow& window, const QString& accessibleName)
{
    const QList<QToolButton*> buttons = window.findChildren<QToolButton *>();
    for (QToolButton *button : buttons)
    {
        if (button && button->accessibleName() == accessibleName)
        {
            return button;
        }
    }
    return nullptr;
}

QToolButton *findActionButton(MainWindow& window, const QString& actionText, const QString& toolTipText)
{
    const QList<QToolButton*> buttons = window.findChildren<QToolButton *>();
    for (QToolButton *button : buttons)
    {
        if (!button)
        {
            continue;
        }
        if ((button->defaultAction() && button->defaultAction()->text() == actionText) ||
            button->toolTip() == toolTipText)
        {
            return button;
        }
    }
    return nullptr;
}

void clickLogRow(QListView *logList, const QModelIndex& index)
{
    require(logList != nullptr && logList->viewport() != nullptr, "log list viewport exists");
    require(index.isValid(), "clicked log index is valid");
    logList->scrollTo(index, QAbstractItemView::PositionAtCenter);
    VaporViewTest::processEventsFor(30);
    const QRect rowRect = logList->visualRect(index);
    require(rowRect.isValid() && !rowRect.isEmpty(), "clicked log row is visible");
    const QPoint localPos = rowRect.center();
    const QPoint globalPos = logList->viewport()->mapToGlobal(localPos);
    QMouseEvent press(QEvent::MouseButtonPress,
                      localPos,
                      globalPos,
                      Qt::LeftButton,
                      Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(logList->viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease,
                        localPos,
                        globalPos,
                        Qt::LeftButton,
                        Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(logList->viewport(), &release);
    VaporViewTest::processEventsFor(30);
}

}  // namespace

int main(int argc, char **argv)
{
    QTemporaryDir logDirectory;
    require(logDirectory.isValid(), "temporary log directory created");

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("VaporView"));
    app.setOrganizationName(QStringLiteral("VaporViewImprove"));

    MainWindowSettingsBackup backup;
    settingsBackup = &backup;
    VaporView::setSettingsWritesSuspended(true);

    VaporView::LogService logService(QStringLiteral("VaporViewLogPanelTest"),
                                     nullptr,
                                     logDirectory.path(),
                                     logDirectory.path());
    auto window = std::make_unique<MainWindow>();
    window->show();
    require(VaporViewTest::waitForWindowExposed(window.get()), "main window exposed for log panel test");

    auto *logList = window->findChild<QListView *>(QStringLiteral("logListView"));
    auto *searchButton = findAccessibleToolButton(*window, QStringLiteral("logSearchButton"));
    auto *searchMenu = window->findChild<QMenu *>(QStringLiteral("logSearchMenu"));
    auto *searchEdit = window->findChild<QLineEdit *>(QStringLiteral("logSearchEdit"));
    auto *logTitleActions = window->findChild<QWidget *>(QStringLiteral("logTitleActions"));
    auto *newEntriesRow = window->findChild<QWidget *>(QStringLiteral("logNewEntriesRow"));
    auto *newEntriesButton = window->findChild<QPushButton *>(QStringLiteral("logNewEntriesButton"));
    auto *attentionAction = window->findChild<QAction *>(QStringLiteral("logFilterAttentionMenuAction"));
    auto *allAction = window->findChild<QAction *>(QStringLiteral("logFilterAllMenuAction"));
    auto *debugAction = window->findChild<QAction *>(QStringLiteral("logFilterDebugMenuAction"));
    auto *followAction = window->findChild<QAction *>(QStringLiteral("logFilterAutoFollowMenuAction"));
    auto *hideSourceCategoryAction = window->findChild<QAction *>(QStringLiteral("logFilterSourceCategoryMenuAction"));
    auto *clearButton = findActionButton(*window,
                                         QStringLiteral("清空显示"),
                                         QStringLiteral("仅清空当前显示，不删除日志文件"));

    require(logList && logList->model(), "log list view is backed by a model");
    require(searchButton != nullptr, "log search icon button exists");
    require(!searchButton->icon().isNull(), "log search icon is backed by a visible resource");
    require(logTitleActions != nullptr && logTitleActions->layout() &&
                logTitleActions->layout()->spacing() == 0,
            "log title action icons share a zero-spacing container");
    require(searchMenu != nullptr, "log search popup menu exists");
    require(searchEdit != nullptr, "log search edit exists inside the popup");
    require(newEntriesRow != nullptr, "new log indicator row exists below the title bar");
    require(newEntriesButton != nullptr, "new log indicator button exists");
    require(newEntriesButton->parentWidget() == newEntriesRow,
            "new log indicator lives below the title bar instead of inside it");
    require(findLogModeButton(*window, QStringLiteral("关注")) == nullptr &&
                findLogModeButton(*window, QStringLiteral("全部")) == nullptr &&
                findLogModeButton(*window, QStringLiteral("调试")) == nullptr,
            "positive log view buttons are not duplicated outside the filter menu");
    require(window->findChild<QToolButton *>(QStringLiteral("logAutoFollowButton")) == nullptr,
            "auto-follow is not duplicated outside the filter menu");
    require(attentionAction && allAction && debugAction && followAction && hideSourceCategoryAction,
            "log filter menu actions exist");
    require(clearButton != nullptr, "clear display button exists");
    require(searchButton->parentWidget() == logTitleActions &&
                clearButton->parentWidget() == logTitleActions,
            "log search and clear buttons sit in the zero-spacing title action cluster");
    auto *bar = logTitleActions->parentWidget();
    auto *frame = window->findChild<QWidget *>(QStringLiteral("logPanelFrame"));
    const int margin = bar->layout()->contentsMargins().right();
    require(frame && margin > 0 && clearButton->mapTo(bar, clearButton->rect().topRight()).x() <=
                bar->contentsRect().right() - margin &&
                clearButton->mapTo(frame, clearButton->rect().topRight()).x() <= frame->contentsRect().right() - margin,
            "clear button retains the full right margin inside the log title bar and frame");
    require(!searchEdit->isVisible(), "log search edit is hidden until the search icon is clicked");
    searchButton->click();
    VaporViewTest::processEventsFor(90);
    require(searchMenu->isVisible() && searchEdit->isVisible(),
            "clicking the search icon opens the search popup");
    searchMenu->hide();
    VaporViewTest::processEventsFor(30);

    publishRecord(logService,
                  VaporView::LogLevel::Info,
                  QStringLiteral("Ground"),
                  QStringLiteral("ordinary"),
                  QStringLiteral("普通 Info"),
                  {{QStringLiteral("event"), QStringLiteral("ordinary_info")}});
    publishRecord(logService,
                  VaporView::LogLevel::Debug,
                  QStringLiteral("Qt"),
                  QStringLiteral("qt"),
                  QStringLiteral("调试细节"),
                  {{QStringLiteral("event"), QStringLiteral("debug_line")}});
    publishRecord(logService,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("Ground"),
                  QStringLiteral("device.connection"),
                  QStringLiteral("设备连接失败。"),
                  {{QStringLiteral("event"), QStringLiteral("device_connection_failed")},
                   {QStringLiteral("error_code"), QStringLiteral("DEVICE_CONNECTION_FAILED")}});
    publishRecord(logService,
                  VaporView::LogLevel::Info,
                  QStringLiteral("Ground"),
                  QStringLiteral("recording"),
                  QStringLiteral("记录已开始。"),
                  {{QStringLiteral("event"), QStringLiteral("recording_started")},
                   {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
    publishRecord(logService,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("Ground"),
                  QStringLiteral("device.connection"),
                  QStringLiteral("打开本地设备串口失败。"),
                  {{QStringLiteral("event"), QStringLiteral("local_device_port_open_failed")},
                   {QStringLiteral("device"), QStringLiteral("EPSILON")},
                   {QStringLiteral("error_code"), QStringLiteral("PORT_OPEN_FAILED")},
                   {QStringLiteral("ui_visibility"), QStringLiteral("attention")},
                   {QStringLiteral("system_error"), QStringLiteral("Access denied")}});

    require(logList->model()->rowCount() == 4,
            "default log view shows Info and higher records while keeping Debug hidden");
    attentionAction->trigger();
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 3,
            "attention view shows warnings and explicit attention Info");
    QModelIndex connectionLogIndex;
    for (int row = 0; row < logList->model()->rowCount(); ++row)
    {
        const QModelIndex index = logList->model()->index(row, 0);
        if (index.data(VaporView::Ground::Main::UiLogModel::MessageRole)
                .toString()
                .contains(QStringLiteral("打开本地设备串口失败")))
        {
            connectionLogIndex = index;
            break;
        }
    }
    require(connectionLogIndex.isValid(), "connection log row is visible in attention view");
    clickLogRow(logList, connectionLogIndex);
    require(logList->selectionModel() &&
                logList->selectionModel()->isSelected(connectionLogIndex),
            "clicking a log row selects it");
    clickLogRow(logList, connectionLogIndex);
    require(logList->selectionModel() && !logList->selectionModel()->hasSelection(),
            "clicking the selected log row again clears the highlight");
    require(connectionLogIndex.data(Qt::DisplayRole).toString().contains(QStringLiteral("Ground/device.connection")),
            "connection row shows source/category by default");
    hideSourceCategoryAction->trigger();
    VaporViewTest::processEventsFor(30);
    connectionLogIndex = logList->model()->index(connectionLogIndex.row(), 0);
    require(!connectionLogIndex.data(Qt::DisplayRole).toString().contains(QStringLiteral("Ground/device.connection")),
            "source/category filter hides source/category from the visible row text");
    require(connectionLogIndex.data(VaporView::Ground::Main::UiLogModel::SourceRole).toString() == QStringLiteral("Ground") &&
                connectionLogIndex.data(VaporView::Ground::Main::UiLogModel::CategoryRole).toString() == QStringLiteral("device.connection"),
            "source/category filter keeps structured source and category roles intact");
    searchEdit->setText(QStringLiteral("device.connection"));
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 2,
            "source/category filter does not remove source/category from structured search");
    searchEdit->clear();
    VaporViewTest::processEventsFor(30);
    hideSourceCategoryAction->trigger();
    VaporViewTest::processEventsFor(30);

    allAction->trigger();
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 4, "all view includes ordinary Info but keeps Debug hidden");

    debugAction->trigger();
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 5, "debug view includes Debug records");

    publishRecord(logService,
                  VaporView::LogLevel::Warning,
                  QStringLiteral("Ground"),
                  QStringLiteral("ui.legacy.detail"),
                  QStringLiteral("这是一条用于验证窄日志面板自动换行的较长详情：连接状态、设备路径、数据帧和错误上下文都应在默认宽度下完整显示。"),
                  {{QStringLiteral("event"), QStringLiteral("narrow_log_detail_wrap")}});
    const QModelIndex wrappedLogIndex = logList->model()->index(logList->model()->rowCount() - 1, 0);
    logList->scrollTo(wrappedLogIndex, QAbstractItemView::PositionAtCenter);
    VaporViewTest::processEventsFor(30);
    require(logList->visualRect(wrappedLogIndex).height() > logList->fontMetrics().height() * 2,
            "long log details wrap into multiple visible lines");
    require(logList->resizeMode() == QListView::Adjust,
            "log list recalculates variable row heights when its width changes");
    require(logList->wordWrap(), "log list keeps word wrapping enabled for multi-line rows");
    auto wrappedRowHeight = [&]() {
        logList->scrollTo(wrappedLogIndex, QAbstractItemView::PositionAtCenter);
        VaporViewTest::processEventsFor(90);
        const QRect rowRect = logList->visualRect(wrappedLogIndex);
        require(rowRect.isValid() && !rowRect.isEmpty(), "wrapped log row remains visible after resize");
        require(rowRect.height() >= logList->fontMetrics().height(),
                "wrapped log row height remains at least one text line");
        return rowRect.height();
    };
    const int originalMinimumWidth = logList->minimumWidth();
    const int originalMaximumWidth = logList->maximumWidth();
    const int narrowLogWidth = std::max(220, logList->width() / 2);
    const int wideLogWidth = std::max(narrowLogWidth + 180, narrowLogWidth * 2);
    logList->setFixedWidth(narrowLogWidth);
    const int narrowRowHeight = wrappedRowHeight();
    logList->setFixedWidth(wideLogWidth);
    const int wideRowHeight = wrappedRowHeight();
    require(wideRowHeight <= narrowRowHeight,
            "wider log list does not keep a stale taller wrapped row height");
    logList->setFixedWidth(narrowLogWidth);
    const int restoredNarrowRowHeight = wrappedRowHeight();
    require(std::abs(restoredNarrowRowHeight - narrowRowHeight) <= logList->fontMetrics().height(),
            "log row height is stable after narrow-wide-narrow resize");
    logList->setMinimumWidth(originalMinimumWidth);
    logList->setMaximumWidth(originalMaximumWidth);
    VaporViewTest::processEventsFor(90);

    searchEdit->setText(QStringLiteral("DEVICE_CONNECTION_FAILED"));
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 1, "search matches structured error_code");
    searchEdit->clear();
    VaporViewTest::processEventsFor(30);

    clearButton->click();
    VaporViewTest::processEventsFor(90);
    require(logList->model()->rowCount() == 0, "clear display leaves the visible panel empty");

    attentionAction->trigger();
    followAction->trigger();
    VaporViewTest::processEventsFor(30);
    publishRecord(logService,
                  VaporView::LogLevel::Error,
                  QStringLiteral("Ground"),
                  QStringLiteral("device.connection"),
                  QStringLiteral("设备连接失败。"),
                   {{QStringLiteral("event"), QStringLiteral("device_connection_failed")},
                    {QStringLiteral("error_code"), QStringLiteral("DEVICE_CONNECTION_FAILED")}});
    require(newEntriesRow->isVisible(), "new log indicator row appears with pending visible rows");
    require(newEntriesButton->isVisible(), "new log indicator appears when auto follow is disabled");
    require(newEntriesButton->text().contains(QStringLiteral("1")), "new log indicator counts pending visible rows");
    newEntriesButton->click();
    VaporViewTest::processEventsFor(30);
    require(!newEntriesRow->isVisible(), "clicking new log indicator hides the indicator row");
    require(!newEntriesButton->isVisible(), "clicking new log indicator clears unread state");

    clearButton->click();
    VaporViewTest::processEventsFor(90);
    require(logList->model()->rowCount() == 0, "clear display resets before pending overload test");
    logService.publish(VaporView::LogLevel::Critical,
                       QStringLiteral("Ground"),
                       QStringLiteral("pending.overload"),
                       QStringLiteral("关键待处理日志"),
                       {{QStringLiteral("event"), QStringLiteral("pending_overload_critical")},
                        {QStringLiteral("ui_visibility"), QStringLiteral("attention")}});
    for (int i = 0; i < VaporView::Ground::Main::kMaxPendingUiLogRecords; ++i)
    {
        logService.publish(VaporView::LogLevel::Info,
                           QStringLiteral("Ground"),
                           QStringLiteral("pending.overload"),
                           QStringLiteral("普通待处理日志 %1").arg(i),
                           {{QStringLiteral("event"), QStringLiteral("pending_overload_info_%1").arg(i)},
                            {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
    VaporViewTest::processEventsFor(140);
    searchEdit->setText(QStringLiteral("pending_overload_critical"));
    VaporViewTest::processEventsFor(30);
    require(logList->model()->rowCount() == 1,
            "pending overload keeps Critical instead of dropping it behind ordinary Info");
    searchEdit->clear();
    VaporViewTest::processEventsFor(30);

    clearButton->click();
    VaporViewTest::processEventsFor(90);
    followAction->trigger();
    VaporViewTest::processEventsFor(30);
    for (int i = 0; i < 36; ++i)
    {
        logService.publish(VaporView::LogLevel::Warning,
                           QStringLiteral("Ground"),
                           QStringLiteral("scroll.follow"),
                           QStringLiteral("自动跟随长日志 %1：这是一条会在窄日志卡片中自动换行的真实日志路径记录，用来验证滚动条到达最新底部后最后一条内容完整可见。").arg(i),
                           {{QStringLiteral("event"), QStringLiteral("scroll_follow_wrapped_warning_%1").arg(i)}});
    }
    auto logListSettledAtBottom = [logList]() {
        if (!logList || !logList->model() || !logList->viewport())
        {
            return false;
        }
        QScrollBar *scrollBar = logList->verticalScrollBar();
        if (!scrollBar || scrollBar->maximum() <= 0 || scrollBar->value() != scrollBar->maximum())
        {
            return false;
        }
        const int lastRow = logList->model()->rowCount() - 1;
        if (lastRow < 0)
        {
            return false;
        }
        const QRect lastRowRect = logList->visualRect(logList->model()->index(lastRow, 0));
        return lastRowRect.isValid() &&
               !lastRowRect.isEmpty() &&
               lastRowRect.bottom() <= logList->viewport()->rect().bottom();
    };
    require(VaporViewTest::processEventsUntil(2000, logListSettledAtBottom),
            "auto-follow keeps the final wrapped log row fully visible at the bottom");
    clearButton->click();
    VaporViewTest::processEventsFor(90);
    for (int i = 0; i < 80; ++i)
    {
        logService.publish(VaporView::LogLevel::Warning,
                           QStringLiteral("Ground"),
                           QStringLiteral("scroll.history"),
                           QStringLiteral("滚动测试警告 %1").arg(i),
                           {{QStringLiteral("event"), QStringLiteral("scroll_history_warning_%1").arg(i)}});
    }
    VaporViewTest::processEventsFor(140);
    logList->scrollToBottom();
    VaporViewTest::processEventsFor(30);
    QScrollBar *logScrollBar = logList->verticalScrollBar();
    require(logScrollBar != nullptr, "log list has a vertical scrollbar");
    require(logScrollBar->maximum() > 0, "log list has enough rows to scroll");
    const int historyScrollValue = logScrollBar->maximum() / 2;
    logScrollBar->setValue(historyScrollValue);
    VaporViewTest::processEventsFor(30);
    const int beforeNewLogScrollValue = logScrollBar->value();
    require(beforeNewLogScrollValue < logScrollBar->maximum(), "manual scroll moves away from bottom");
    logService.publish(VaporView::LogLevel::Warning,
                       QStringLiteral("Ground"),
                       QStringLiteral("scroll.history"),
                       QStringLiteral("滚动测试新增警告"),
                       {{QStringLiteral("event"), QStringLiteral("scroll_history_new_warning")}});
    VaporViewTest::processEventsFor(140);
    require(logScrollBar->value() == beforeNewLogScrollValue,
            "new log does not jump when auto follow is enabled but the user is viewing history");
    require(newEntriesButton->isVisible(), "new log indicator appears while viewing history with auto follow enabled");
    const bool startedDark = qApp->property(VaporView::kAppDarkThemeProperty).toBool();
    if (!startedDark)
    {
        require(QMetaObject::invokeMethod(window.get(), "onToggleTheme", Qt::DirectConnection),
                "main window can switch to dark theme for new log indicator style checks");
        VaporViewTest::processEventsFor(90);
    }
    require(qApp->property(VaporView::kAppDarkThemeProperty).toBool(),
            "main window is in dark theme for new log indicator style checks");
    const QString darkStyleSheet = VaporView::appStyleSheet();
    requireLastRuleContains(
        darkStyleSheet,
        QStringLiteral("QPushButton#logNewEntriesButton {"),
        QStringLiteral("background-color: %1").arg(
            VaporView::appThemeColorName(VaporView::AppThemeColor::PrimarySubtle, true)),
        "dark new log indicator uses the orange theme background");
    requireLastRuleContains(
        darkStyleSheet,
        QStringLiteral("QPushButton#logNewEntriesButton {"),
        QStringLiteral("border: 1px solid %1").arg(
            VaporView::appThemeColorName(VaporView::AppThemeColor::Primary, true)),
        "dark new log indicator border uses the orange theme color");
    requireLastRuleContains(
        darkStyleSheet,
        QStringLiteral("QPushButton#logNewEntriesButton {"),
        QStringLiteral("color: %1").arg(
            VaporView::appThemeColorName(VaporView::AppThemeColor::Primary, true)),
        "dark new log indicator text uses the orange theme color");
    if (!startedDark)
    {
        require(QMetaObject::invokeMethod(window.get(), "onToggleTheme", Qt::DirectConnection),
                "main window can restore the original light theme after new log indicator style checks");
        VaporViewTest::processEventsFor(90);
    }

    {
        QTemporaryDir recordingDirectory;
        require(recordingDirectory.isValid(), "temporary recording directory created");
        auto& state = MainWindowRecordingTestAccess::state(*window);
        const QString originalDirectory = state.recording_directory_;
        const bool originalRemoteMode = state.remote_sky_mode_;
        state.recording_directory_ = recordingDirectory.path();
        state.remote_sky_mode_ = false;
        state.recording_service_->setCalibrationPolicy(nullptr);
        QVector<VaporView::LogRecord> recordingRecords;
        const auto connection = QObject::connect(&logService, &VaporView::LogService::recordPublished,
            window.get(), [&recordingRecords](const VaporView::LogRecord& record) {
                if (record.category == QStringLiteral("session.recording")) recordingRecords.push_back(record);
            }, Qt::DirectConnection);
        QString unexpectedModal;
        QTimer modalCloser;
        QObject::connect(&modalCloser, &QTimer::timeout, window.get(), [&unexpectedModal] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                unexpectedModal = box->text();
                std::cerr << "recording correlation test: unexpected dialog: "
                          << unexpectedModal.toStdString() << std::endl;
                box->accept();
            }
        });
        modalCloser.start(10);
        const bool writesWereSuspended = VaporView::settingsWritesSuspended();
        const auto restoreWriteBarrier = qScopeGuard([writesWereSuspended] {
            VaporView::setSettingsWritesSuspended(writesWereSuspended);
        });
        VaporView::setSettingsWritesSuspended(false);
        std::cerr << "recording correlation test: starting" << std::endl;
        require(MainWindowRecordingTestAccess::start(*window), "start real local recording");
        require(unexpectedModal.isEmpty(), "start recording displayed an unexpected modal dialog");
        std::cerr << "recording correlation test: pausing" << std::endl;
        MainWindowRecordingTestAccess::pause(*window);
        require(unexpectedModal.isEmpty(), "pause recording displayed an unexpected modal dialog");
        std::cerr << "recording correlation test: resuming" << std::endl;
        require(MainWindowRecordingTestAccess::start(*window), "resume real local recording");
        require(unexpectedModal.isEmpty(), "resume recording displayed an unexpected modal dialog");
        std::cerr << "recording correlation test: stopping" << std::endl;
        MainWindowRecordingTestAccess::stop(*window);
        require(unexpectedModal.isEmpty(), "stop recording displayed an unexpected modal dialog");
        VaporView::setSettingsWritesSuspended(writesWereSuspended);
        modalCloser.stop();
        std::cerr << "recording correlation test: stopped" << std::endl;
        MainWindowRecordingTestAccess::unrelated(*window);
        const QStringList expected{QStringLiteral("session_recording_started"),
            QStringLiteral("session_recording_paused"), QStringLiteral("session_recording_resumed"),
            QStringLiteral("session_recording_stopped")};
        QSet<QString> operationIds;
        QString sessionId;
        for (const QString& event : expected) {
            const auto it = std::find_if(recordingRecords.cbegin(), recordingRecords.cend(),
                [&event](const VaporView::LogRecord& record) { return record.fields.value(QStringLiteral("event")) == event; });
            require(it != recordingRecords.cend() && !it->correlation_id.isEmpty(), "recording event has operation identity");
            require(!it->session_id.isEmpty(), "recording event has actual session identity");
            if (sessionId.isEmpty()) sessionId = it->session_id;
            require(it->session_id == sessionId, "recording lifecycle keeps the same session identity");
            operationIds.insert(it->correlation_id);
        }
        require(operationIds.size() == expected.size(), "recording operations use distinct identities");
        const auto unrelated = std::find_if(recordingRecords.cbegin(), recordingRecords.cend(),
            [](const VaporView::LogRecord& record) { return record.fields.value(QStringLiteral("event")) == QStringLiteral("test_unrelated_recording_event"); });
        require(unrelated != recordingRecords.cend() && unrelated->correlation_id.isEmpty() && unrelated->session_id.isEmpty(),
                "later unrelated recording log does not inherit previous identity");

        recordingRecords.clear();
        QFile blockedDirectory(recordingDirectory.filePath(QStringLiteral("not-a-directory")));
        require(blockedDirectory.open(QIODevice::WriteOnly), "create invalid recording directory target");
        blockedDirectory.close();
        state.recording_directory_ = blockedDirectory.fileName();
        bool observedFailureModal = false;
        QTimer failureModalCloser;
        QObject::connect(&failureModalCloser, &QTimer::timeout, window.get(), [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                observedFailureModal = true;
                MainWindowRecordingTestAccess::unrelated(*window);
                box->accept();
            }
        });
        failureModalCloser.start(10);
        VaporView::setSettingsWritesSuspended(false);
        const bool unexpectedlyStarted = MainWindowRecordingTestAccess::start(*window);
        VaporView::setSettingsWritesSuspended(writesWereSuspended);
        failureModalCloser.stop();
        QObject::disconnect(connection);
        require(!unexpectedlyStarted && observedFailureModal, "failed start displayed its error dialog");
        const auto failure = std::find_if(recordingRecords.cbegin(), recordingRecords.cend(),
            [](const VaporView::LogRecord& record) { return record.fields.value(QStringLiteral("event")) == QStringLiteral("session_recording_start_failed"); });
        require(failure != recordingRecords.cend() && !failure->correlation_id.isEmpty() && failure->session_id.isEmpty(),
                "failed new recording has its own operation identity and no session");
        const auto modalUnrelated = std::find_if(recordingRecords.cbegin(), recordingRecords.cend(),
            [](const VaporView::LogRecord& record) { return record.fields.value(QStringLiteral("event")) == QStringLiteral("test_unrelated_recording_event"); });
        require(modalUnrelated != recordingRecords.cend() && modalUnrelated->correlation_id.isEmpty() && modalUnrelated->session_id.isEmpty(),
                "unrelated event in failure dialog does not inherit recording context");
        state.recording_service_->setCalibrationPolicy(state.calibration_service_);
        state.recording_directory_ = originalDirectory;
        state.remote_sky_mode_ = originalRemoteMode;
    }
    {
        QVector<VaporView::LogRecord> records;
        const auto connection = QObject::connect(&logService, &VaporView::LogService::recordPublished,
            window.get(), [&records](const VaporView::LogRecord& record) {
                const QString event = record.fields.value(QStringLiteral("event")).toString();
                if (event == QStringLiteral("remote_command_ack_received") ||
                    event == QStringLiteral("remote_command_failed") ||
                    event == QStringLiteral("remote_serial_port_detection_cancel_failed") ||
                    event == QStringLiteral("peak_search_range_applied") ||
                    event == QStringLiteral("test_unrelated_command_event"))
                    records.push_back(record);
            }, Qt::DirectConnection);
        VaporView::CommandAck ack;
        ack.command_id = VaporView::CommandId::SaveSkyConfig;
        ack.command_seq = 65432;
        ack.correlation_id = QStringLiteral("ack-success");
        ack.session_id = QStringLiteral("active-session");
        MainWindowRecordingTestAccess::remoteAck(*window, ack);
        ack.correlation_id = QStringLiteral("ack-failure");
        ack.result = 1;
        ack.error_code = VaporView::CommandErrorCode::InvalidPayload;
        MainWindowRecordingTestAccess::remoteAck(*window, ack);
        ack.correlation_id.clear();
        ack.session_id.clear();
        ack.result = 0;
        ack.error_code = VaporView::CommandErrorCode::Ok;
        MainWindowRecordingTestAccess::remoteAck(*window, ack);
        auto& state = MainWindowRecordingTestAccess::state(*window);
        ack.command_id = VaporView::CommandId::CancelSerialPortDetection;
        ack.command_seq = 65431;
        ack.correlation_id = QStringLiteral("cancel-failure");
        ack.session_id = QStringLiteral("cancel-session");
        ack.result = 1;
        ack.error_code = VaporView::CommandErrorCode::InvalidPayload;
        state.remote_serial_detection_cancel_seq_ = ack.command_seq;
        MainWindowRecordingTestAccess::remoteAck(*window, ack);
        ack.command_id = VaporView::CommandId::SetPeakSearchRange;
        ack.command_seq = 65430;
        ack.correlation_id = QStringLiteral("peak-success");
        ack.session_id = QStringLiteral("peak-session");
        ack.result = 0;
        ack.error_code = VaporView::CommandErrorCode::Ok;
        require(state.tcp_wave_panel_ != nullptr, "peak range test has a wave panel");
        state.remote_peak_search_commands_.insert(ack.command_seq, {10, 20});
        MainWindowRecordingTestAccess::remoteAck(*window, ack);
        MainWindowRecordingTestAccess::unrelatedCommandLog(*window);
        QObject::disconnect(connection);
        require(records.size() == 8, "ACK, derived and unrelated logs published");
        require(records[0].fields.value(QStringLiteral("event")) == QStringLiteral("remote_command_ack_received") &&
                records[0].correlation_id == QStringLiteral("ack-success") &&
                records[0].session_id == QStringLiteral("active-session"), "successful ACK keeps its context");
        require(records[1].fields.value(QStringLiteral("event")) == QStringLiteral("remote_command_failed") &&
                records[1].correlation_id == QStringLiteral("ack-failure") &&
                records[1].session_id == QStringLiteral("active-session"), "failed ACK keeps its context");
        require(records[2].fields.value(QStringLiteral("event")) == QStringLiteral("remote_command_ack_received") &&
                records[2].correlation_id.isEmpty() && records[2].session_id.isEmpty(),
                "legacy ACK does not invent context");
        require(records[4].fields.value(QStringLiteral("event")) == QStringLiteral("remote_serial_port_detection_cancel_failed") &&
                records[4].correlation_id == QStringLiteral("cancel-failure") &&
                records[4].session_id == QStringLiteral("cancel-session"), "cancel failure keeps ACK context");
        require(records[6].fields.value(QStringLiteral("event")) == QStringLiteral("peak_search_range_applied") &&
                records[6].correlation_id == QStringLiteral("peak-success") &&
                records[6].session_id == QStringLiteral("peak-session"), "applied peak range keeps ACK context");
        require(records[7].correlation_id.isEmpty() && records[7].session_id.isEmpty(),
                "unrelated command log does not inherit ACK context");
    }
    window.reset();
    VaporView::setSettingsWritesSuspended(false);
    backup.restore();
    settingsBackup = nullptr;
    return 0;
}
