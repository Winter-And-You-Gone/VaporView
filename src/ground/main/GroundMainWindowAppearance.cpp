#include "ground/widgets/NavigationTabs.h"
#include "ground/main/GroundMainWindowImplementation.h"
#include "ground/widgets/SerialPortComboSupport.h"
#include "BaudRateComboSupport.h"
#include "ground/calibration/WaterCalibrationPage.h"

void MainWindow::loadModernStyleSheet()
{
    VaporView::installButtonFocusStyle();
    if (!qApp->property("spinArrowHoverFilterInstalled").toBool())
    {
        installSpinBoxArrowHoverFilter(qApp);
        qApp->setProperty("spinArrowHoverFilterInstalled", true);
    }

    const QDir appDir(QCoreApplication::applicationDirPath());
    const QString chevronDownIconPath = findResourceFile(QStringLiteral("resources/lucide/chevron-down.svg")).replace('\\', '/');
    const QString chevronDownPrimaryIconPath = findResourceFile(QStringLiteral("resources/lucide/chevron-down-primary.svg")).replace('\\', '/');
    const QString chevronUpIconPath = findResourceFile(QStringLiteral("resources/lucide/chevron-up.svg")).replace('\\', '/');
    const QString chevronUpPrimaryIconPath = findResourceFile(QStringLiteral("resources/lucide/chevron-up-primary.svg")).replace('\\', '/');
    const QStringList styleCandidates = {
        appDir.filePath("resources/modern_style.qss"),
        appDir.filePath("../resources/modern_style.qss"),
        appDir.filePath("../../resources/modern_style.qss"),
    };

    QString stylePath;
    QFile styleFile;
    for (const QString& candidate : styleCandidates)
    {
        styleFile.setFileName(QDir::cleanPath(candidate));
        if (styleFile.open(QFile::ReadOnly | QFile::Text))
        {
            stylePath = styleFile.fileName();
            break;
        }
    }

    if (styleFile.isOpen())
    {
        state_->base_style_sheet_ = QString::fromUtf8(styleFile.readAll());
        styleFile.close();

        const QFileInfo styleInfo(stylePath);
        const QString resourceDir = styleInfo.absolutePath();
        const QString comboArrowPath = QDir(resourceDir).absoluteFilePath("combo_arrow_down.xpm").replace('\\', '/');
        const QString comboArrowUpPath = QDir(resourceDir).absoluteFilePath("combo_arrow_up.xpm").replace('\\', '/');
        const QString squareIconPath = QDir(resourceDir).absoluteFilePath("lucide/square-primary.svg").replace('\\', '/');
        const QString squareCheckIconPath = QDir(resourceDir).absoluteFilePath("lucide/square-check-big-primary.svg").replace('\\', '/');
        state_->base_style_sheet_.replace("url(combo_arrow_down.xpm)", QString("url(%1)").arg(comboArrowPath));
        state_->base_style_sheet_.replace("url(combo_arrow_up.xpm)", QString("url(%1)").arg(comboArrowUpPath));
        state_->base_style_sheet_.replace("url(lucide/square-primary.svg)", QString("url(%1)").arg(squareIconPath));
        state_->base_style_sheet_.replace("url(lucide/square-check-big-primary.svg)", QString("url(%1)").arg(squareCheckIconPath));
    }
    else
    {
        state_->base_style_sheet_ =
            "* { font-family: \"Segoe UI\", \"Microsoft YaHei\", \"PingFang SC\", sans-serif; }"
            "QMainWindow { background-color: @vv-surface; }"
            "QWidget#appCentralWidget, QWidget#mainCardsPane, QFrame#appSidebar, QStackedWidget#mainPageStack, QWidget#temperaturePage, QWidget#deviceConfigPage, QWidget#logSidePanel, QMainWindow#sessionViewerWindow, QWidget#sessionViewerWorkspace, QWidget#sessionViewerCentralWidget, QWidget#sessionViewerViewport, QWidget#sessionViewerContentPane, QScrollArea#mainCardsScrollArea, QScrollArea#sessionViewerScrollArea, QWidget#mainCardsViewport, QScrollArea#mainCardsScrollArea > QWidget, QScrollArea#mainCardsScrollArea > QWidget > QWidget, QScrollArea#sessionViewerScrollArea > QWidget, QScrollArea#sessionViewerScrollArea > QWidget > QWidget, QSplitter#appLayoutSplitter, QSplitter#mainContentSplitter, QSplitter#homeOverviewSplitter, QSplitter#homeOverviewSplitter > QWidget, QSplitter#homeSensorCardSplitter, QSplitter#homeSensorCardSplitter > QWidget, QSplitter#sessionViewerContentSplitter { background-color: @vv-surface; }"
            "QFrame#appSidebar { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
            "QPushButton#appSidebarButton { background-color: transparent; border: 1px solid transparent; border-radius: 6px; color: @vv-text; font-weight: 600; min-height: 34px; max-height: 34px; padding: 6px 8px; text-align: left; outline: none; }"
            "QPushButton#appSidebarButton:focus { outline: none; }"
            "QPushButton#appSidebarButton[_vv_sidebar_compact=\"true\"] { min-width: 42px; max-width: 42px; min-height: 42px; max-height: 42px; padding: 0px; text-align: center; outline: none; }"
            "QPushButton#appSidebarButton[_vv_sidebar_compact=\"true\"][_vv_sidebar_caption=\"true\"] { min-height: 54px; max-height: 54px; font-size: 10px; }"
            "QPushButton#appSidebarButton:hover, QPushButton#appSidebarButton[_vv_hover=\"true\"] { background-color: @vv-title-hover; color: @vv-text; }"
            "QPushButton#appSidebarButton:checked { background-color: @vv-primary; border-color: @vv-primary; color: @vv-white; }"
            "QPushButton#dangerButton { background-color: @vv-danger; border: 1px solid @vv-danger; border-radius: 6px; color: @vv-white; font-weight: 700; padding: 6px 14px; }"
            "QMenuBar { background-color: @vv-surface; border-bottom: 1px solid @vv-border; padding: 4px 8px; }"
            "QMenuBar::item { background-color: transparent; padding: 6px 12px; border-radius: 4px; color: @vv-text; }"
            "QMenuBar::item:selected { background-color: @vv-primary-subtle; color: @vv-primary; }"
            "QMenu { background-color: @vv-menu-panel; border: 1px solid @vv-border; border-radius: 10px; color: @vv-menu-text; padding: 12px 0px; }"
            "QMenu::item { background-color: transparent; border: none; border-radius: 0px; color: @vv-menu-text; padding: 8px 32px 8px 16px; }"
            "QMenu::item:selected { background-color: transparent; color: @vv-menu-text; }"
            "QMenu::item:hover { background-color: @vv-menu-hover; color: @vv-menu-text; }"
            "QMenu::item:disabled { background-color: transparent; color: @vv-menu-disabled; }"
            "QToolBar { background-color: @vv-surface; border-bottom: 1px solid @vv-border; padding: 8px 12px; spacing: 8px; }"
            "QToolBar QToolButton { background-color: transparent; border: none; border-radius: 6px; padding: 10px 14px; color: @vv-text; font-size: 15px; }"
            "QToolBar QToolButton:hover { background-color: @vv-surface-alt; }"
            "QToolBar QToolButton:disabled { color: @vv-text; }"
            "QStatusBar { background-color: @vv-surface; border-top: 1px solid @vv-border; padding: 4px 12px; color: @vv-text; font-size: 14px; }"
            "QGroupBox { background-color: @vv-surface; border: 1px solid @vv-border; border-top: 40px solid @vv-surface; border-radius: 8px; margin-top: 0px; padding: 8px 8px 8px 8px; font-size: 15px; font-weight: bold; color: @vv-text; }"
            "QGroupBox#sensorGroupBox, QGroupBox#homeMotionCard, QGroupBox#deviceRemoteSkyConfigCard { margin-top: 0px; background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; padding: 0px 0px 0px 0px; }"
            "QGroupBox#sensorGroupBox::title, QGroupBox#homeMotionCard::title, QGroupBox#deviceRemoteSkyConfigCard::title { color: transparent; height: 0px; margin: 0px; padding: 0px; }"
            "QWidget#tcpWaveCardOutline { background-color: transparent; border: 1px solid @vv-border; border-radius: 8px; }"
            "QGroupBox#sensorRowContainer { margin-top: 0px; background-color: transparent; border: none; border-radius: 0px; padding: 0px 0px 0px 0px; }"
            "QFrame#logPanelFrame { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame#recordingStatusCard { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame#recordingStatusCard QWidget#sectionTitleBar { background-color: @vv-surface; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 7px; border-top-right-radius: 7px; }"
            "QFrame#recordingStatusCard QLabel#sectionTitleLabel { background-color: transparent; border: none; }"
            "QWidget#recordingStatusBody { background-color: @vv-surface; border: none; border-bottom-left-radius: 7px; border-bottom-right-radius: 7px; }"
            "QWidget#recordingStatusView { background-color: transparent; border: none; }"
            "QWidget#recordingStatusView QLabel { background-color: transparent; border: none; color: @vv-text; font-size: 14px; font-weight: 600; padding: 0px; margin: 0px; }"
            "QWidget#recordingStatusView QLabel#recordingStatusValueLabel { font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; }"
            "QGroupBox::title { subcontrol-origin: border; subcontrol-position: top left; left: 12px; top: -30px; padding: 0px 2px; background-color: transparent; border: none; border-radius: 0px; color: @vv-text; }"
            "QDialog#rtkConfigDialog, QWidget#rtkConfigViewport, QWidget#rtkConfigContent, QScrollArea#rtkConfigScrollArea { background-color: @vv-surface; }"
            "QDialog#rtkConfigDialog QGroupBox#sensorGroupBox { background-color: @vv-surface; border: 1px solid @vv-border; border-top: 1px solid @vv-border; border-radius: 8px; margin-top: 0px; padding: 0px; color: @vv-text; }"
            "QDialog#rtkConfigDialog QGroupBox#sensorGroupBox::title { color: transparent; height: 0px; margin: 0px; padding: 0px; }"
            "QDialog#rtkConfigDialog QGroupBox#rtkCardGroup { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; margin-top: 0px; padding: 0px; color: @vv-text; }"
            "QDialog#rtkConfigDialog QGroupBox#rtkCardGroup::title { color: transparent; }"
            "QDialog#rtkConfigDialog QWidget#sectionTitleBar { background-color: @vv-surface; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 7px; border-top-right-radius: 7px; }"
            "QDialog#rtkConfigDialog QLabel#sectionTitleLabel { background-color: transparent; border: none; color: @vv-text; margin: 0px; padding: 0px; }"
            "QWidget#sectionTitleBar { background-color: @vv-surface; border-bottom: 1px solid @vv-border; border-top-left-radius: 7px; border-top-right-radius: 7px; }"
            "QWidget#sectionTitleBar QLabel { background-color: transparent; border: none; }"
            "QFrame#homeInternalEnvironmentPill { background-color: transparent; border: 1px solid @vv-border; border-radius: 10px; }"
            "QFrame#homeInternalEnvironmentPill QLabel { background-color: transparent; border: none; font-size: 14px; font-weight: normal; padding: 0px; margin: 0px; }"
            "QFrame#homeInternalEnvironmentPill QLabel#homeInternalEnvironmentValueLabel { color: @vv-primary; font-weight: 600; }"
            "QLabel { color: @vv-text; background-color: transparent; border: none; }"
            "QLabel#rateLabel { color: @vv-text; font-size: 13px; font-weight: bold; font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; margin: 0px; padding: 0px; }"
            "TemperatureControllerPanel QLabel#rateLabel[temperatureControllerRateValue=\"true\"] { font-size: 16px; font-weight: 700; }"
            "QLabel#fieldLabel { color: @vv-text; font-size: 14px; font-weight: 600; }"
            "QLabel#separatorLabel { color: @vv-text; font-size: 14px; font-weight: bold; }"
            "QLabel#rtkStatusLabel { color: @vv-text; font-weight: bold; }"
            "QWidget#environmentSectionTitleBar { background-color: @vv-surface; border-bottom: 1px solid @vv-border; border-top-left-radius: 7px; border-top-right-radius: 7px; }"
            "QWidget#environmentSectionTitleBar QLabel { background-color: transparent; border: none; }"
            "QWidget#environmentSectionTitleBar QLabel#sectionTitleLabel { background-color: transparent; border: none; margin: 0px; padding: 0px; }"
            "QLabel#sectionTitleLabel { background-color: @vv-surface; border: none; border-bottom: 1px solid @vv-border; border-radius: 0px; color: @vv-text; font-size: 16px; font-weight: bold; margin: 0px; padding: 0px; }"
            "QWidget#sectionTitleBar QLabel#sectionTitleLabel { background-color: transparent; border: none; margin: 0px; padding: 0px; }"
            "QWidget#sectionTitleCluster { background-color: transparent; border: none; }"
            "QWidget#sectionTitleCluster QLabel#sectionTitleIcon { background-color: transparent; border: none; padding: 0px; margin: 0px; }"
            "QWidget#sectionTitleBar QWidget#sectionTitleCluster QLabel#sectionTitleLabel, QWidget#environmentSectionTitleBar QWidget#sectionTitleCluster QLabel#sectionTitleLabel { margin: 0px; padding: 0px; }"
            "QFrame#epsilonSectionCard { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame[epsilonSubcard=\"true\"] { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
            "QWidget#homeTelemetrySummaryContainer { background-color: transparent; border: none; }"
            "QFrame#homeRadioLinkCard QLabel { background-color: transparent; border: none; color: @vv-text; font-size: 12px; }"
            "QFrame#homeRadioLinkCard QLabel#homeTelemetrySummaryTitleLabel { color: @vv-primary; font-weight: 700; font-size: 13px; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioLinkRoleLabel { font-size: 12px; font-weight: 600; color: @vv-text-muted; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioLinkValueLabel { font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; font-size: 11px; font-weight: 700; }"
            "QFrame#homeRadioBlock, QFrame#homeRadioParameterBlock { background-color: transparent; border: none; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioParameterName { color: @vv-text-muted; font-size: 10px; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioParameterValue { color: @vv-primary; font-family: Consolas, monospace; font-size: 12px; font-weight: 700; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioLinkBadgeLabel { font-size: 12px; font-weight: 700; }"
            "QFrame#homeRadioLinkCard QLabel#homeRadioLinkQualityLabel { font-size: 11px; font-weight: 700; }"
            "QFrame#homeTelemetrySectionCard, QFrame#homeRadioLinkCard { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 6px; }"
            "QFrame#deviceTelemetrySectionTitlePane { background-color: @vv-surface-alt; border: none; border-right: 1px solid @vv-border; border-top-left-radius: 6px; border-bottom-left-radius: 6px; }"
            "QLabel#deviceTelemetrySectionTitleLabel { background-color: transparent; border: none; color: @vv-text-strong; font-size: 13px; font-weight: 700; padding: 0px; margin: 0px; }"
            "QLabel#homeOverviewSectionTitle { color: @vv-primary; font-size: 14px; font-weight: 700; padding: 0px; margin: 0px; }"
            "QLabel#homeTelemetrySummaryTitleLabel { color: @vv-primary; font-size: 13px; font-weight: 700; padding: 0px; margin: 0px; }"
            "QFrame#homeTelemetrySummaryPill { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 8px; padding: 0px; margin: 0px; }"
            "QFrame#homeTelemetrySummaryPill QLabel { background-color: transparent; border: none; color: @vv-text; font-size: 13px; font-weight: 600; padding: 0px; margin: 0px; }"
            "QFrame#homeTelemetrySummaryPill QLabel#homeTelemetrySummaryValueLabel { font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; }"
            "QFrame#homeTelemetrySummaryPill QLabel[telemetryAvailable=\"false\"] { color: @vv-text-muted; }"
            "QFrame#homeTelemetrySummaryPill QLabel#homeTelemetrySummaryValueLabel[telemetryError=\"true\"] { color: @vv-danger; }"
            "QWidget#sectionTitleBar QFrame#telemetrySummarySourcePill { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 8px; padding: 0px; margin: 0px; }"
            "QWidget#sectionTitleBar QFrame#telemetrySummarySourcePill QLabel { background-color: transparent; border: none; color: @vv-text; font-size: 13px; font-weight: 600; padding: 0px; margin: 0px; }"
            "QWidget#sectionTitleBar QFrame#telemetrySummarySourcePill QLabel#telemetrySummarySourcePillValueLabel { font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; }"
            "QLabel#homeTelemetrySummaryNameLabel[deviceConfigLink=\"true\"] { color: @vv-text-strong; font-size: 14px; font-weight: 700; }"
            "QLabel#homeTelemetrySummaryValueLabel[deviceConfigLink=\"true\"] { color: @vv-text-strong; font-size: 14px; font-weight: 600; }"
            "QLabel#homeTelemetrySummaryTitleLabel[skyTelemetryTitle=\"true\"] { color: @vv-primary; }"
            "QLabel#temperatureOverviewValuePill { background-color: transparent; border: none; color: @vv-text-strong; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; font-weight: 700; padding: 0px; margin: 0px; }"
            "QWidget#ai8TemperatureOverviewPanel { background-color: transparent; }"
            "QFrame#ai8TemperatureOverviewCell { background-color: transparent; border: 1px solid @vv-border; border-radius: 12px; }"
            "QFrame#ai8TemperatureOverviewCell QLabel { background-color: transparent; border: none; }"
            "QFrame#ai8TemperatureOverviewCell QLabel#ai8TemperatureOverviewChannelLabel { background-color: @vv-surface-alt; color: @vv-text-muted; font-size: 11px; font-weight: 600; }"
            "QLabel#ai8TemperatureOverviewCaptionLabel { color: @vv-black; font-size: 11px; }"
            "QFrame#ai8TemperatureOverviewDivider { background-color: @vv-border; border: none; border-radius: 0px; }"
            "QLabel#ai8TemperatureOverviewTargetLabel { color: @vv-hd-ok; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; font-weight: 700; }"
            "QLabel#ai8TemperatureOverviewValueLabel { color: @vv-text-strong; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; font-weight: 700; }"
            "QLabel#ai8TemperatureOverviewValueLabel[temperatureState=\"normal\"] { color: @vv-hd-temperature-normal; }"
            "QLabel#ai8TemperatureOverviewValueLabel[temperatureState=\"warm\"] { color: @vv-warning; }"
            "QLabel#ai8TemperatureOverviewValueLabel[temperatureState=\"hot\"] { color: @vv-hd-bad; }"
            "QLabel#temperatureOverviewOutputPercentPill { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 10px; color: @vv-text-strong; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; font-weight: 700; padding: 2px 3px; margin: 0px; }"
            "QPushButton#temperatureOverviewOutputSwitch { background-color: transparent; border: none; padding: 0px; margin: 0px; color: @vv-text; font-size: 14px; font-weight: 700; }"
            "QFrame#homeOverviewDivider { background-color: @vv-border; border: none; min-width: 1px; max-width: 1px; }"
            "QLabel#epsilonSectionLabel { color: @vv-text; background-color: @vv-surface-alt; border: none; border-right: 1px solid @vv-border; font-size: 14px; font-weight: 700; padding: 2px; }"
            "QLabel#valueLabel, QLabel#fpgaMonitorPeakValue { font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 14px; font-weight: 600; }"
            "QLabel#fpgaMonitorPeakValue { color: @vv-primary; }"
            "QLabel#highlightedValue { font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; }"
            "PtbPanel QLabel#highlightedValue, Hc2aPanel QLabel#highlightedValue, LidarPanel QLabel#highlightedValue, TemperatureControllerPanel QLabel#highlightedValue { font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 14px; font-weight: 600; background-color: transparent; padding: 0px; border-radius: 0px; }"
            "QComboBox { background-color: @vv-combo-panel; border: 1px solid @vv-combo-border; border-radius: 8px; padding: 0px 10px; min-height: 30px; max-height: 30px; color: @vv-combo-text; font-size: 14px; }"
            "QComboBox:hover { border-color: @vv-border-strong; }"
            "QComboBox:focus { border-color: @vv-primary; border-width: 1px; }"
            "QComboBox:disabled { background-color: @vv-surface-alt; color: @vv-text-muted; }"
            "QComboBox::drop-down { border: none; width: 20px; border-top-right-radius: 4px; border-bottom-right-radius: 4px; }"
            "QComboBox::down-arrow { image: url(lucide/combo-chevron.svg); width: 14px; height: 14px; margin-right: 4px; }"
            "QComboBox::down-arrow:hover, QComboBox::down-arrow:focus, QComboBox::down-arrow:on { image: url(lucide/combo-chevron.svg); }"
            "@vv-combo-popup"
            "QLineEdit { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 6px; padding: 4px 10px; min-height: 26px; max-height: 26px; color: @vv-text; font-size: 14px; }"
            "QLineEdit:hover { border-color: @vv-border-strong; }"
            "QLineEdit:focus { border-color: @vv-primary; border-width: 1px; }"
            "QLineEdit:disabled { background-color: @vv-surface-alt; color: @vv-text; }"
            "QAbstractSpinBox { background-color: @vv-field-bg; border: 1px solid @vv-border; border-radius: 6px; padding: 4px 0px 4px 10px; min-height: 26px; max-height: 26px; color: @vv-text; font-size: 14px; }"
            "QAbstractSpinBox QLineEdit { background-color: transparent; border: none; border-radius: 0px; padding: 0px; min-height: 0px; max-height: 16777215px; }"
            "QAbstractSpinBox:hover { border-color: @vv-border-strong; }"
            "QAbstractSpinBox:focus { border-color: @vv-primary; border-width: 1px; }"
            "QAbstractSpinBox:disabled { background-color: @vv-surface-alt; color: @vv-text; }"
            "QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 20px; border: none; background-color: transparent; subcontrol-origin: border; }"
            "QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-position: top right; border-top-right-radius: 6px; }"
            "QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-position: bottom right; border-bottom-right-radius: 6px; }"
            "QAbstractSpinBox::up-button:hover, QAbstractSpinBox::down-button:hover, QAbstractSpinBox::up-button:pressed, QAbstractSpinBox::down-button:pressed { background-color: transparent; }"
            "QAbstractSpinBox::up-arrow, QAbstractSpinBox::down-arrow { width: 12px; height: 12px; margin-right: 6px; }"
            "QAbstractSpinBox::up-arrow { image: url(lucide/chevron-up.svg); }"
            "QAbstractSpinBox::down-arrow { image: url(lucide/chevron-down.svg); }"
            "QAbstractSpinBox[spinArrowHover=\"up\"]::up-arrow { image: url(lucide/chevron-up-primary.svg); width: 14px; height: 14px; margin-right: 5px; }"
            "QAbstractSpinBox[spinArrowHover=\"down\"]::down-arrow { image: url(lucide/chevron-down-primary.svg); width: 14px; height: 14px; margin-right: 5px; }"
            "QPlainTextEdit, QTextEdit { background-color: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; padding: 10px; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; }"
            "QListView#logListView { background-color: transparent; border: none; border-radius: 0px; padding: 4px 0px; }"
            "QListView#logListView::item { padding: 2px 8px; }"
            "QListView#logListView::item:selected { background-color: @vv-primary-subtle; color: @vv-text; }"
            "QWidget#logNewEntriesRow { background-color: transparent; border: none; }"
            "QPushButton#logNewEntriesButton { background-color: @vv-primary-subtle; border: 1px solid @vv-primary; border-radius: 6px; color: @vv-text-strong; padding: 0px 9px; }"
            "QScrollBar:vertical { background-color: @vv-surface-sunken; width: 8px; border: none; border-radius: 4px; margin: 14px 0px 14px 0px; }"
            "QScrollBar::handle:vertical { background-color: @vv-scrollbar-handle; min-height: 30px; border-radius: 4px; border: none; margin: 0px; }"
            "QScrollBar::handle:vertical:hover { background-color: @vv-scrollbar-handle-hover; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background-color: @vv-surface-sunken; border-radius: 4px; }"
            "QScrollBar::add-page:vertical:hover, QScrollBar::sub-page:vertical:hover, QScrollBar::add-page:vertical:pressed, QScrollBar::sub-page:vertical:pressed { background-color: @vv-surface-sunken; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { background-color: @vv-surface-sunken; border: none; height: 14px; subcontrol-origin: margin; }"
            "QScrollBar::sub-line:vertical { border-top-left-radius: 4px; border-top-right-radius: 4px; subcontrol-position: top; }"
            "QScrollBar::add-line:vertical { border-bottom-left-radius: 4px; border-bottom-right-radius: 4px; subcontrol-position: bottom; }"
            "QScrollBar::add-line:vertical:hover, QScrollBar::sub-line:vertical:hover, QScrollBar::add-line:vertical:pressed, QScrollBar::sub-line:vertical:pressed { background-color: @vv-surface-sunken; }"
            "QScrollBar::up-arrow:vertical { image: url(combo_arrow_up.xpm); width: 8px; height: 8px; }"
            "QScrollBar::down-arrow:vertical { image: url(combo_arrow_down.xpm); width: 8px; height: 8px; }"
            "QScrollBar:horizontal { background-color: @vv-surface-sunken; height: 8px; border: none; border-radius: 4px; }"
            "QScrollBar::handle:horizontal { background-color: @vv-scrollbar-handle; min-width: 30px; border-radius: 4px; border: none; margin: 0px; }"
            "QScrollBar::handle:horizontal:hover { background-color: @vv-scrollbar-handle-hover; }"
            "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background-color: @vv-surface-sunken; border-radius: 4px; }"
            "QScrollBar::add-page:horizontal:hover, QScrollBar::sub-page:horizontal:hover, QScrollBar::add-page:horizontal:pressed, QScrollBar::sub-page:horizontal:pressed { background-color: @vv-surface-sunken; }"
            "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; background-color: @vv-surface-sunken; }"
            "QScrollArea#mainCardsScrollArea QScrollBar:vertical { background-color: @vv-surface; width: 8px; border-radius: 4px; margin: 14px 0px 14px 0px; } QScrollArea#mainCardsScrollArea QScrollBar:horizontal { background-color: @vv-surface; height: 8px; border-radius: 4px; margin: 0px; }"
            "QScrollArea#mainCardsScrollArea QScrollBar::add-page:vertical, QScrollArea#mainCardsScrollArea QScrollBar::sub-page:vertical, QScrollArea#mainCardsScrollArea QScrollBar::add-page:horizontal, QScrollArea#mainCardsScrollArea QScrollBar::sub-page:horizontal { background-color: @vv-surface; }"
            "QScrollArea#mainCardsScrollArea QScrollBar::add-line:vertical, QScrollArea#mainCardsScrollArea QScrollBar::sub-line:vertical { background-color: @vv-surface; border: none; height: 14px; subcontrol-origin: margin; } QScrollArea#mainCardsScrollArea QScrollBar::add-line:vertical:hover, QScrollArea#mainCardsScrollArea QScrollBar::sub-line:vertical:hover, QScrollArea#mainCardsScrollArea QScrollBar::add-line:vertical:pressed, QScrollArea#mainCardsScrollArea QScrollBar::sub-line:vertical:pressed { background-color: @vv-surface; } QScrollArea#mainCardsScrollArea QScrollBar::add-line:horizontal, QScrollArea#mainCardsScrollArea QScrollBar::sub-line:horizontal { background-color: @vv-surface; border: none; width: 0px; }"
            ""
            "QScrollArea#mainCardsScrollArea QScrollBar::handle:vertical, QScrollArea#mainCardsScrollArea QScrollBar::handle:horizontal { border: none; border-radius: 4px; margin: 0px; }"
            "QSplitter::handle { background-color: transparent; }"
            "QSplitter#appLayoutSplitter::handle:horizontal { width: 0px; background-color: transparent; }"
            "QSplitter#appLayoutSplitter::handle:horizontal:hover { background-color: transparent; }"
            "QSplitter#appLayoutSplitter::handle:horizontal:pressed { background-color: transparent; }"
            "QSplitter#mainContentSplitter::handle:horizontal { width: 0px; background-color: transparent; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal { width: 12px; background-color: @vv-surface; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal:hover { background-color: @vv-surface; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal:pressed { background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal { width: 12px; background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:vertical { height: 12px; background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal:hover, QSplitter#homeSensorCardSplitter::handle:vertical:hover { background-color: @vv-resize-hover; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal:pressed, QSplitter#homeSensorCardSplitter::handle:vertical:pressed { background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:focus { background-color: @vv-surface; border: none; outline: none; }"
            "QWidget#mainCardResizeHandle { min-height: 3px; max-height: 3px; background-color: transparent; }"
            "QSplitter#mainContentSplitter::handle:horizontal:hover { background-color: @vv-resize-hover; }"
            "QWidget#mainCardResizeHandle:hover { background-color: @vv-resize-hover; }"
            "QSplitter#mainContentSplitter::handle:horizontal:pressed { background-color: @vv-resize-pressed; }"
            "QWidget#mainCardResizeHandle[dragging=\"true\"] { background-color: @vv-resize-pressed; }"
            "QSplitter::handle:horizontal { width: 0px; }"
            "QSplitter::handle:vertical { height: 0px; }"
            "QSplitter#appLayoutSplitter::handle:horizontal { width: 0px; background-color: @vv-window; }"
            "QSplitter#appLayoutSplitter::handle:horizontal:hover { background-color: @vv-window; }"
            "QSplitter#appLayoutSplitter::handle:horizontal:pressed { background-color: @vv-window; }"
            "QSplitter#mainContentSplitter::handle:horizontal { width: 0px; background-color: transparent; }"
            "QSplitter#mainContentSplitter::handle:horizontal:hover { background-color: @vv-resize-hover; }"
            "QSplitter#mainContentSplitter::handle:horizontal:pressed { background-color: @vv-resize-pressed; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal { width: 12px; background-color: @vv-surface; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal:hover { background-color: @vv-surface; }"
            "QSplitter#homeOverviewSplitter::handle:horizontal:pressed { background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal { width: 12px; background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:vertical { height: 12px; background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal:hover, QSplitter#homeSensorCardSplitter::handle:vertical:hover { background-color: @vv-resize-hover; }"
            "QSplitter#homeSensorCardSplitter::handle:horizontal:pressed, QSplitter#homeSensorCardSplitter::handle:vertical:pressed { background-color: @vv-surface; }"
            "QSplitter#homeSensorCardSplitter::handle:focus { background-color: @vv-surface; border: none; outline: none; }"
            "QPushButton { background-color: @vv-primary; color: @vv-white; border: none; border-radius: 6px; padding: 4px 16px; font-size: 15px; font-weight: 500; min-height: 28px; max-height: 28px; }"
            "QPushButton:hover { background-color: @vv-primary-hover; }"
            "QPushButton:pressed { background-color: @vv-primary-pressed; }"
            "QPushButton:disabled { background-color: @vv-border-strong; color: @vv-white; }"
            "QPushButton#compactTcpButton { padding: 4px 14px; min-height: 28px; max-height: 28px; font-size: 14px; }"
            "QPushButton#tcpWavePeakPlotModeSwitch { background-color: transparent; border: none; padding: 0px; margin: 0px; min-height: 36px; max-height: 36px; outline: none; }"
            "QPushButton#compactTcpStartButton, QPushButton[fpgaWaveAction=\"true\"] { padding: 4px 14px; min-height: 28px; max-height: 28px; font-size: 14px; }"
            "TemperatureControllerPanel QFrame#temperatureConfigCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
            "TemperatureControllerPanel QFrame#temperatureControllerControlsCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
            "TemperatureControllerPanel QFrame#temperatureChannelTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "TemperatureControllerPanel QFrame#temperatureCommonSettingsSubTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "TemperatureControllerPanel QFrame#temperatureChannelSubTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "TemperatureControllerPanel QStackedWidget#temperatureChannelStack { background-color: transparent; border: none; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"] { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"] { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"]:checked { background-color: transparent; color: @vv-primary-hover; font-weight: 600; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"]:!checked:hover { background-color: @vv-primary-subtle; color: @vv-primary-hover; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"]:checked { background-color: transparent; color: @vv-primary-hover; font-weight: 600; }"
            "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"]:!checked:hover { background-color: @vv-primary-subtle; color: @vv-primary-hover; }"
            "TemperatureControllerPanel QPushButton[temperatureOutputEnableSwitch=\"true\"] { background-color: transparent; border: none; padding: 0px; margin: 0px; min-width: 106px; max-width: 106px; min-height: 34px; max-height: 34px; outline: none; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton:checked { background-color: transparent; color: @vv-primary-hover; font-weight: 600; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton:!checked:hover { background-color: @vv-primary-subtle; color: @vv-primary-hover; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8MainContentCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
            "QWidget#ai8TemperatureControllerPanel QStackedWidget#ai8ParameterStack, QWidget#ai8TemperatureControllerPanel QStackedWidget#ai8DetailParametersStack { background-color: transparent; border: none; }"
            "QWidget#ai8TemperatureControllerPanel QFrame#ai8DetailParametersCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
            "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"] { background-color: transparent; border: 1px solid transparent; border-radius: 6px; color: @vv-text; font-size: 14px; font-weight: 600; min-height: 34px; max-height: 34px; padding: 0px 10px; text-align: left; }"
            "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:checked { background-color: transparent; color: @vv-primary; }"
            "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:hover, QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:checked:hover { background-color: @vv-title-hover; color: @vv-primary; }"
            "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:focus { border-color: @vv-primary; }"
            "QWidget#ai8TemperatureControllerPanel QWidget[ai8DetailContent=\"true\"] { background-color: transparent; border: none; }"
            "QToolTip { background-color: rgb(45, 45, 45); color: #FFFFFF; border: 1px solid #474747; border-radius: 13px; padding: 8px 16px; font-size: 16px; }"
            "QGroupBox#sensorGroupBox[vaporViewTopLevelCard=\"true\"], QGroupBox#homeMotionCard[vaporViewTopLevelCard=\"true\"], QGroupBox#deviceRemoteSkyConfigCard[vaporViewTopLevelCard=\"true\"], QFrame#epsilonSectionCard[vaporViewTopLevelCard=\"true\"], QFrame#recordingStatusCard[vaporViewTopLevelCard=\"true\"], QFrame#logPanelFrame[vaporViewTopLevelCard=\"true\"], QFrame[vaporViewTopLevelCard=\"true\"] { background-color: @vv-surface-raised; border: 1px solid rgba(0, 0, 0, 0.04); border-radius: 12px; }"
            "QGroupBox#sensorGroupBox[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QGroupBox#homeMotionCard[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QGroupBox#deviceRemoteSkyConfigCard[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QGroupBox#sensorGroupBox[vaporViewTopLevelCard=\"true\"] > QWidget#environmentSectionTitleBar, QGroupBox#sensorGroupBox[vaporViewTopLevelCard=\"true\"] > TcpWavePanel > QWidget#sectionTitleBar, QFrame#epsilonSectionCard[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QFrame#deviceMotionCard[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QFrame#h300ConfigPanel[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QFrame#recordingStatusCard[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar, QFrame#logPanelFrame[vaporViewTopLevelCard=\"true\"] > QWidget#sectionTitleBar { background-color: @vv-surface-raised; border-top-left-radius: 11px; border-top-right-radius: 11px; }"
            "QFrame#recordingStatusCard[vaporViewTopLevelCard=\"true\"] > QWidget#recordingStatusBody { background-color: @vv-surface-raised; border-bottom-left-radius: 11px; border-bottom-right-radius: 11px; }";
    }

    state_->base_style_sheet_ += QStringLiteral(R"(
QComboBox#temperatureOutputModeComboChannel1,
QComboBox#temperatureOutputModeComboChannel2 {
    padding-top: 4px;
    padding-bottom: 4px;
    min-height: 26px;
    max-height: 26px;
}
QFrame#temperatureChannelTopBar QPushButton[temperatureChannelSelector="true"] {
    min-height: 28px;
    max-height: 28px;
    padding: 0;
}
QFrame#waveformPageOuterCard[vaporViewTopLevelCard="true"] > QWidget#sectionTitleBar {
    background-color: @vv-surface-raised;
    border-top-left-radius: 11px;
    border-top-right-radius: 11px;
}
QScrollArea#waveformMonitorPage,
QWidget#waveformPageViewport,
QWidget#waveformPageBody {
    background-color: @vv-window;
}
QWidget#waveformPageContent,
QWidget#waveformPageRow {
    background-color: @vv-surface-raised;
}
QFrame#waveformPageCard {
    background-color: @vv-surface;
    border: 1px solid @vv-border;
    border-radius: 8px;
}
QFrame#waveformPageCard > .QWidget,
QFrame#waveformPageCard > QLabel {
    background-color: @vv-surface;
}
QWidget#waveformChannelHeader {
    background-color: transparent;
    border: none;
}
QFrame#waveformChannelPill {
    background-color: @vv-surface;
    border: 1px solid @vv-primary-hover;
    border-radius: 14px;
    min-height: 26px;
    max-height: 26px;
}
QFrame#waveformChannelPill QLabel#waterCalibrationLabel1368,
QFrame#waveformChannelPill QLabel#waterCalibrationLabel816 {
    background-color: @vv-primary-hover;
    color: @vv-white;
    border: none;
    border-radius: 11px;
    font-size: 11px;
    font-weight: 700;
    padding: 0px 7px;
    min-height: 22px;
    max-height: 22px;
}
QFrame#waveformChannelPill QLabel#waveformChannelText {
    background-color: transparent;
    border: none;
    color: @vv-primary-hover;
    font-size: 11px;
    font-weight: 600;
    padding: 0px;
    margin: 0px;
}
QWidget#waveformChannelHeader QComboBox#waterCalibrationComboBox1368,
QWidget#waveformChannelHeader QComboBox#waterCalibrationComboBox816 {
    min-width: 0px;
}
)");
    state_->base_style_sheet_.replace("url(lucide/combo-chevron.svg)", QString("url(%1)").arg(
        findResourceFile(QStringLiteral("resources/lucide/combo-chevron.svg")).replace('\\', '/')));
    state_->base_style_sheet_.replace("url(lucide/chevron-down.svg)", QString("url(%1)").arg(chevronDownIconPath));
    state_->base_style_sheet_.replace("url(lucide/chevron-down-primary.svg)", QString("url(%1)").arg(chevronDownPrimaryIconPath));
    state_->base_style_sheet_.replace("url(lucide/chevron-up.svg)", QString("url(%1)").arg(chevronUpIconPath));
    state_->base_style_sheet_.replace("url(lucide/chevron-up-primary.svg)", QString("url(%1)").arg(chevronUpPrimaryIconPath));
}

QString temperatureControllerConfigStyleSheet(bool dark)
{
    return QStringLiteral(
        "QWidget#temperatureTitleStatusStrip { background-color: transparent; border: none; }"
        "QWidget#temperatureTitleStatusStrip QWidget[temperatureTitleStatusField=\"true\"] { background-color: transparent; border: none; }"
        "QWidget#temperatureTitleStatusStrip QLabel#fieldLabel { color: @vv-text; font-size: 13px; font-weight: 600; margin: 0px; padding: 0px; }"
        "QWidget#temperatureTitleStatusStrip QLabel#highlightedValue { color: @vv-text; font-family: \"Consolas\", \"Monaco\", \"Courier New\", monospace; font-size: 13px; font-weight: 600; background-color: transparent; margin: 0px; padding: 0px; }"
        "QWidget#temperatureTitleStatusStrip QLabel#rateLabel[temperatureControllerRateValue=\"true\"] { color: @vv-text; font-family: \"Cascadia Mono\", \"Consolas\", \"Courier New\", monospace; font-size: 15px; font-weight: 700; margin: 0px; padding: 0px; }"
        "TemperatureControllerPanel QFrame#temperatureConfigCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QFrame#temperatureControllerControlsCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QComboBox#temperatureOutputModeComboChannel1, TemperatureControllerPanel QComboBox#temperatureOutputModeComboChannel2 { min-height: 26px; max-height: 26px; padding-top: 4px; padding-bottom: 4px; }"
        "TemperatureControllerPanel QWidget#temperatureConfigPlotContainer { background-color: transparent; border: none; }"
        "TemperatureControllerPanel QWidget#temperatureControllerModeField { background-color: transparent; border: none; }"
        "TemperatureControllerPanel QFrame#temperatureChannelTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QFrame#temperatureCommonSettingsSubTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QFrame#temperatureChannelSubTopBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QFrame#temperaturePolynomialFieldsChannel1, TemperatureControllerPanel QFrame#temperaturePolynomialFieldsChannel2 { background-color: @vv-surface; border: 1px solid @vv-border; border-radius: 8px; }"
        "TemperatureControllerPanel QWidget[temperatureCalibrationSideDrawer=\"true\"] { background-color: transparent; border: none; }"
        "TemperatureControllerPanel QStackedWidget#temperatureChannelStack { background-color: transparent; border: none; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"] { background-color: transparent; border: none; border-radius: 6px; min-height: 28px; max-height: 28px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"] { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"]:checked { background-color: transparent; color: @navigation-accent; font-weight: 600; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSelector=\"true\"]:!checked:hover { background-color: @vv-primary-subtle; color: @navigation-accent; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"]:checked { background-color: transparent; color: @navigation-accent; font-weight: 600; }"
        "TemperatureControllerPanel QPushButton[temperatureChannelSubSelector=\"true\"]:!checked:hover { background-color: @vv-primary-subtle; color: @navigation-accent; }"
        "TemperatureControllerPanel QPushButton[temperatureOutputEnableSwitch=\"true\"] { background-color: transparent; border: none; padding: 0px; margin: 0px; min-width: 106px; max-width: 106px; min-height: 34px; max-height: 34px; outline: none; }"
        "TemperatureControllerPanel QPushButton#temperatureFactoryResetButton { background-color: transparent; border: 1px solid @vv-border; border-radius: 8px; color: @vv-text; font-size: 14px; font-weight: 600; padding: 0px 12px; text-align: center; }"
        "TemperatureControllerPanel QPushButton#temperatureFactoryResetButton:hover { background-color: @vv-title-hover; }"
        "TemperatureControllerPanel QLabel#fieldLabel[temperatureOvertempWarning=\"true\"] { color: @vv-danger; }"
        "TemperatureControllerPanel QLabel#fieldLabel[temperatureMaxOutputWarning=\"true\"] { color: @vv-danger; }"
        "TemperatureControllerPanel QSpinBox[temperatureMaxOutputWarning=\"true\"] { color: @vv-danger; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton { background-color: transparent; border: none; border-radius: 6px; color: @vv-text; padding: 0; text-align: center; outline: none; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton:checked { background-color: transparent; color: @navigation-accent; font-weight: 600; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8NavigationBar QPushButton:!checked:hover { background-color: @vv-primary-subtle; color: @navigation-accent; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8MainContentCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#ai8TemperatureControllerPanel QStackedWidget#ai8ParameterStack, QWidget#ai8TemperatureControllerPanel QStackedWidget#ai8DetailParametersStack { background-color: transparent; border: none; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8DetailParametersCard { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 8px; }"
        "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"] { background-color: transparent; border: 1px solid transparent; border-radius: 6px; color: @vv-text; font-size: 14px; font-weight: 600; min-height: 34px; max-height: 34px; padding: 0px 10px; text-align: left; }"
        "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:checked { background-color: transparent; color: @vv-primary; }"
        "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:hover, QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:checked:hover { background-color: @vv-title-hover; color: @vv-primary; }"
        "QWidget#ai8TemperatureControllerPanel QToolButton[ai8DetailToggle=\"true\"]:focus { border-color: @vv-primary; }"
        "QWidget#ai8TemperatureControllerPanel QWidget[ai8DetailContent=\"true\"] { background-color: transparent; border: none; }"
        "QWidget#ai8TemperatureControllerPanel QFrame#ai8ParameterField { background-color: transparent; border: none; border-radius: 0px; }"
        "QLabel#ai8ProtocolStatus[protocolReady=\"false\"] { color: @vv-text-muted; font-weight: 500; }"
        "QLabel#ai8ProtocolStatus[protocolReady=\"true\"] { color: @vv-success; font-weight: 600; }"
        "QLabel#ai8ProtocolStatus[operationFailed=\"true\"] { color: @vv-danger; font-weight: 600; }"
        "Ai8TemperatureControllerPanel QPushButton#ai8WriteParametersButton[primaryAction=\"true\"] { background-color: @vv-primary; border-color: @vv-primary; color: @vv-white; }"
        "Ai8TemperatureControllerPanel QPushButton#ai8WriteParametersButton[primaryAction=\"true\"]:disabled { background-color: @vv-surface-alt; border-color: @vv-border; color: @vv-text-muted; }")
        .replace("@navigation-accent", dark ? "@vv-primary" : "@vv-primary-hover");
}

QString MainWindow::themedStyleSheet() const
{
    const QString baseStyle = applyAppThemeTokens(state_->base_style_sheet_, false);
    QString darkStyle = applyAppThemeTokens(darkThemeStyleSheet(), true);
    for (const QString& name : {QStringLiteral("square-primary-dark"), QStringLiteral("square-check-big-primary-dark")})
    {
        const QString path = findResourceFile(QStringLiteral("resources/lucide/%1.svg").arg(name)).replace('\\', '/');
        darkStyle.replace(QStringLiteral("url(lucide/%1.svg)").arg(name), QStringLiteral("url(%1)").arg(path));
    }
    const QString chevronDownDarkIconPath = findResourceFile(
        QStringLiteral("resources/lucide/chevron-down-dark.svg")).replace('\\', '/');
    const QString chevronDownPrimaryDarkIconPath = findResourceFile(
        QStringLiteral("resources/lucide/chevron-down-primary-dark.svg")).replace('\\', '/');
    const QString chevronUpDarkIconPath = findResourceFile(
        QStringLiteral("resources/lucide/chevron-up-dark.svg")).replace('\\', '/');
    const QString chevronUpPrimaryDarkIconPath = findResourceFile(
        QStringLiteral("resources/lucide/chevron-up-primary-dark.svg")).replace('\\', '/');
    darkStyle.replace("url(lucide/chevron-down-dark.svg)",
                      QString("url(%1)").arg(chevronDownDarkIconPath));
    darkStyle.replace("url(lucide/chevron-down-primary-dark.svg)",
                      QString("url(%1)").arg(chevronDownPrimaryDarkIconPath));
    darkStyle.replace("url(lucide/chevron-up-dark.svg)",
                      QString("url(%1)").arg(chevronUpDarkIconPath));
    darkStyle.replace("url(lucide/chevron-up-primary-dark.svg)",
                      QString("url(%1)").arg(chevronUpPrimaryDarkIconPath));
    const QString mainCardsScrollBarStyle =
        applyAppThemeTokens(mainCardsScrollBarBackgroundStyleSheet(state_->dark_theme_enabled_),
                            state_->dark_theme_enabled_);
    const QString mainCardsTopLevelCardStyle =
        applyAppThemeTokens(mainCardsTopLevelCardStyleSheet(), state_->dark_theme_enabled_);
    const QString rtkConfigCardStyle =
        applyAppThemeTokens(rtkConfigCardStyleSheet(), state_->dark_theme_enabled_);
    const QString replayStyle = applyAppThemeTokens(QStringLiteral(R"(
QWidget#uiTestReplayWindow, QWidget#uiTestReplayWindow QWidget#customTitleBarContent {
    background: @vv-surface; color: @vv-text;
}
QLabel#replaySource { color: @vv-text-title; font-weight: 600; }
QWidget#uiTestReplayWindow QPushButton {
    background: @vv-surface; color: @vv-text; border: 1px solid @vv-border;
    border-radius: 6px; padding: 0px 12px; min-height: 30px; font-size: 13px;
}
QWidget#uiTestReplayWindow QPushButton:hover, QToolButton#replayPin:hover { background: @vv-primary-subtle; }
QWidget#uiTestReplayWindow QPushButton#replayChoose { background: @vv-primary; border-color: @vv-primary; color: @vv-text-inverse; }
QWidget#uiTestReplayWindow QPushButton#replayChoose:hover { background: @vv-primary-hover; }
QWidget#uiTestReplayWindow QPushButton:disabled { color: @vv-text-disabled; background: @vv-surface-alt; }
QToolButton#replayPin { color: @vv-text-secondary; background: transparent; border: none; padding: 4px 8px; border-radius: 5px; }
QToolButton#replayPin:checked { background: @vv-primary-subtle; color: @vv-primary; }
QProgressBar#replayLoading { color: @vv-text-strong; background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 5px; min-height: 18px; }
QProgressBar#replayLoading::chunk { background: @vv-primary-subtle-pressed; border-radius: 4px; }
QWidget#uiTestReplayWindow QSlider::groove:horizontal { background: @vv-border; height: 4px; border-radius: 2px; }
QWidget#uiTestReplayWindow QSlider::sub-page:horizontal { background: @vv-primary; border-radius: 2px; }
QWidget#uiTestReplayWindow QSlider::handle:horizontal { background: @vv-primary; width: 14px; margin: -5px 0; border-radius: 7px; }
)"), state_->dark_theme_enabled_);
    const QString motorTabsStyle = applyAppThemeTokens(QStringLiteral(R"(
QPushButton#h300Read { background: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; padding: 3px 15px; }
QPushButton#h300Read:hover { background: @vv-surface-subtle; }
QFrame#deviceMotorTabs, QFrame#h300TargetTrack { background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }
QFrame#deviceMotorTabs QPushButton, QFrame#h300TargetTrack QPushButton { background: transparent; color: @vv-text; border: none; border-radius: 6px; padding: 0; }
QFrame#deviceMotorTabs QPushButton:!checked:hover, QFrame#h300TargetTrack QPushButton:!checked:hover { background: @vv-primary-subtle; color: %1; }
QFrame#deviceMotorTabs QPushButton:checked, QFrame#h300TargetTrack QPushButton:checked { background: transparent; color: %1; font-weight: 600; }
)").arg(state_->dark_theme_enabled_ ? QStringLiteral("@vv-primary") : QStringLiteral("@vv-primary-hover")), state_->dark_theme_enabled_);
    const QString compactEnvironmentStyle = QStringLiteral(R"(
QGroupBox#sensorGroupBox PtbPanel QLabel#rateLabel,
QGroupBox#sensorGroupBox Hc2aPanel QLabel#rateLabel,
QGroupBox#sensorGroupBox LidarPanel QLabel#rateLabel { font-size: 11px; }
QGroupBox#sensorGroupBox PtbPanel QLabel#highlightedValue { font-size: 12px; }
)");
    const bool dark = state_->dark_theme_enabled_;
    const QString waveformControls = QStringLiteral(R"(
QFrame#waveformPageOuterCard > QWidget#sectionTitleBar > QPushButton {
    min-height: 28px; max-height: 28px; padding: 0px 12px; font-size: 14px;
}
QFrame#waveformPageCard QPushButton#compactTcpButton {
    min-height: 22px; max-height: 22px; padding: 0px 9px;
    font-size: 12px; font-weight: 500; border-radius: 6px;
    background-color: %1; border: 1px solid %2; color: %3;
}
QFrame#waveformPageCard QPushButton#compactTcpButton:hover:enabled {
    background-color: %4; border-color: %5;
}
QFrame#waveformPageCard QPushButton#compactTcpButton:pressed:enabled { background-color: %6; }
QFrame#waveformPageCard QPushButton#compactTcpButton:disabled {
    background-color: %7; border-color: %8; color: %9;
}
QFrame#waveformPageCard QPushButton[segmentedSwitchControl="true"] {
    min-height: 24px; max-height: 24px; padding: 0px; border: none; background: transparent;
}
QFrame#waveformPageCard QComboBox#waterProfileResolution0 {
    min-height: 22px; max-height: 22px; padding: 0px 8px; font-size: 12px; border-radius: 6px;
}
)").arg(dark ? "#2F2019" : "#EAF2FC", dark ? "#6A3D29" : "#BFD8F7", dark ? "#E88B68" : "#1E5FAF",
        dark ? "#3B271E" : "#DCEBFA", dark ? "#8F5238" : "#8AB8F0", dark ? "#462E22" : "#CEE2F8",
        dark ? "#282220" : "#F2F5F9", dark ? "#503B32" : "#D6E2F0", dark ? "#BB9180" : "#677F9D");
    return state_->dark_theme_enabled_
        ? baseStyle +
              darkStyle +
              applyAppThemeTokens(darkOverviewStyleSheet(), true) +
              mainCardsScrollBarStyle +
              mainCardsTopLevelCardStyle +
              rtkConfigCardStyle + replayStyle + motorTabsStyle + compactEnvironmentStyle + waveformControls +
              applyAppThemeTokens(customTitleBarStyleSheet(true), true) +
              applyAppThemeTokens(temperatureControllerConfigStyleSheet(true), true)
        : baseStyle +
              mainCardsScrollBarStyle +
              mainCardsTopLevelCardStyle +
              rtkConfigCardStyle + replayStyle + motorTabsStyle + compactEnvironmentStyle + waveformControls +
              applyAppThemeTokens(customTitleBarStyleSheet(false), false) +
              applyAppThemeTokens(temperatureControllerConfigStyleSheet(false), false);
}

QString MainWindow::scaledStyleSheet(const QString& styleSheet) const
{
    const QRegularExpression pixelRegex(R"((\d+)px)");
    QString scaled = styleSheet;
    QRegularExpressionMatchIterator it = pixelRegex.globalMatch(styleSheet);
    struct Replacement
    {
        qsizetype start;
        qsizetype length;
        QString text;
    };
    QList<Replacement> replacements;

    while (it.hasNext())
    {
        const QRegularExpressionMatch match = it.next();
        const int originalPx = match.captured(1).toInt();
        const int scaledPx = originalPx == 0 ? 0 : std::max(1, scalePixels(originalPx));
        replacements.append({match.capturedStart(0), match.capturedLength(0), QString("%1px").arg(scaledPx)});
    }

    for (auto replacementIt = replacements.crbegin(); replacementIt != replacements.crend(); ++replacementIt)
    {
        scaled.replace(replacementIt->start, replacementIt->length, replacementIt->text);
    }

    return scaled;
}

int MainWindow::scalePixels(int pixels) const
{
    return static_cast<int>(std::lround(pixels * state_->font_scale_percent_ / 100.0));
}

int MainWindow::minimumLogSidePanelWidth() const
{
    const QString titleText = state_->is_english_ ? QStringLiteral("Log") : QStringLiteral("日志");
    QFontMetrics titleMetrics(state_->log_inline_title_lbl_ ? state_->log_inline_title_lbl_->font() : font());
    const int titleClusterWidth =
        scalePixels(kSectionTitleIconBoxSize + 6) +
        titleMetrics.horizontalAdvance(titleText);
    const int titleBarMargins = scalePixels(16);
    const int titleBarSpacing = scalePixels(16);
    const int actionButtonsWidth = scalePixels(kMainPageButtonHeight * 3);
    const int cardMargins = scalePixels(2);
    const QMargins panelMargins = state_->log_side_panel_ && state_->log_side_panel_->layout()
        ? state_->log_side_panel_->layout()->contentsMargins()
        : QMargins(scalePixels(kMainContentRightSidebarInset), 0, 0, 0);
    const int logSidePanelMargins = panelMargins.left() + panelMargins.right();
    const int safetyPadding = scalePixels(20);
    const int logTitleMinimumWidth =
        titleBarMargins + titleClusterWidth + titleBarSpacing + actionButtonsWidth +
        cardMargins + logSidePanelMargins + safetyPadding;

    // The recording view has fixed numeric columns, so its minimum must reach
    // the splitter instead of allowing child labels to paint beyond the card.
    int recordingCardMinimumWidth = 0;
    if (state_->recording_status_view_)
    {
        recordingCardMinimumWidth = state_->recording_status_view_->minimumWidth();
        for (QWidget *container = state_->recording_status_view_->parentWidget();
             container && container != state_->log_side_panel_;
             container = container->parentWidget())
        {
            if (QLayout *layout = container->layout())
            {
                const QMargins margins = layout->contentsMargins();
                recordingCardMinimumWidth += margins.left() + margins.right();
            }
        }
        if (state_->log_side_panel_ && state_->log_side_panel_->layout())
        {
            const QMargins margins = state_->log_side_panel_->layout()->contentsMargins();
            recordingCardMinimumWidth += margins.left() + margins.right();
        }
    }

    return std::max(logTitleMinimumWidth, recordingCardMinimumWidth);
}

int MainWindow::appSidebarIconOnlyWidth() const
{
    return std::max(scalePixels(kAppSidebarCompactButtonSize) + 2 * scalePixels(kAppSidebarVisualPadding) + 2,
                    scalePixels(kAppSidebarIconOnlyBaseWidth));
}

int MainWindow::appSidebarDefaultWidth() const
{
    return std::max(96, scalePixels(kAppSidebarFullBaseWidth));
}

int MainWindow::currentAppSidebarWidth() const
{
    if (!state_->app_layout_splitter_)
    {
        return appSidebarDefaultWidth();
    }

    const QList<int> sizes = state_->app_layout_splitter_->sizes();
    return sizes.isEmpty() ? appSidebarDefaultWidth() : std::max(0, sizes.at(0));
}

bool MainWindow::isAppSidebarCollapsed() const
{
    return currentAppSidebarWidth() == 0 ||
           appSidebarModeForWidth(currentAppSidebarWidth()) == AppSidebarMode::Collapsed;
}

void MainWindow::saveAppSidebarWidth() const
{
    QSettings settings("VaporView", "MainWindow");
    VaporView::setPersistentSetting(settings, QStringLiteral("app_sidebar_width"), currentAppSidebarWidth());
}

void MainWindow::setAppSidebarWidth(int width)
{
    if (!state_->app_layout_splitter_)
    {
        return;
    }

    const int sidebarWidth = std::max(0, width);
    if (state_->app_sidebar_)
    {
        state_->app_sidebar_->setMinimumWidth(sidebarWidth);
        state_->app_sidebar_->setMaximumWidth(sidebarWidth);
    }
    const int splitterWidth = state_->app_layout_splitter_->width();
    const int handleWidth = state_->app_layout_splitter_->handleWidth();
    const int contentWidth = splitterWidth > sidebarWidth + handleWidth
        ? std::max(1, splitterWidth - sidebarWidth - handleWidth)
        : 1600;

    const QSignalBlocker blocker(state_->app_layout_splitter_);
    state_->app_sidebar_adjusting_ = true;
    state_->app_layout_splitter_->setSizes({sidebarWidth, contentWidth});
    state_->app_sidebar_adjusting_ = false;
    if (state_->app_sidebar_)
    {
        state_->app_sidebar_->setMinimumWidth(0);
        state_->app_sidebar_->setMaximumWidth(
            state_->app_sidebar_mode_ == AppSidebarMode::Full ? QWIDGETSIZE_MAX : sidebarWidth);
    }
}

void MainWindow::updateAppSidebarButtonTexts()
{
    const bool compact = state_->app_sidebar_mode_ != AppSidebarMode::Full;
    auto *sidebarLayout = state_->app_sidebar_ ? qobject_cast<QVBoxLayout *>(state_->app_sidebar_->layout()) : nullptr;
    auto applyButtonText = [this, compact, sidebarLayout](QPushButton *button, const QString& label,
                                          const QString& compactLabel = QString()) {
        if (!button)
        {
            return;
        }
        if (sidebarLayout)
            sidebarLayout->setAlignment(button, compact ? Qt::AlignHCenter : Qt::Alignment());
        button->setText(compact && !compactLabel.isEmpty() ? compactLabel : label);
        button->setToolTip(label);
        button->setAccessibleName(label);
        button->setProperty(kSidebarCompactProperty, compact);
        if (compact)
        {
            const int buttonSize = scalePixels(kAppSidebarCompactButtonSize);
            button->setFixedSize(buttonSize, scalePixels(kAppSidebarCompactButtonHeight));
            button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        }
        else
        {
            button->setMinimumWidth(0);
            button->setMaximumWidth(QWIDGETSIZE_MAX);
            button->setFixedHeight(scalePixels(kAppSidebarButtonHeight));
            button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        }
        const int iconSize = scalePixels(compact ? kAppSidebarCompactIconSize : kAppSidebarFullIconSize);
        button->setIconSize(QSize(iconSize, iconSize));
        if (button->style())
        {
            button->style()->unpolish(button);
            button->style()->polish(button);
        }
        if (compact)
            button->setFixedWidth(std::max(button->minimumWidth(), button->fontMetrics().horizontalAdvance(button->text()) + 4));
        button->update();
    };

    applyButtonText(state_->waveform_nav_btn_, state_->is_english_ ? QStringLiteral("Waveforms") : QStringLiteral("波形"),
                    state_->is_english_ ? QStringLiteral("Waves") : QString());
    applyButtonText(state_->home_nav_btn_, state_->is_english_ ? QStringLiteral("Home") : QStringLiteral("首页"));
    applyButtonText(state_->temperature_nav_btn_, state_->is_english_ ? QStringLiteral("Thermal") : QStringLiteral("温控"));
    if (state_->device_config_.attenuator_tab) {
        state_->device_config_.attenuator_tab->setText(state_->is_english_ ? QStringLiteral("EM-FWC3") : QStringLiteral("EM-FWC3 衰减片电机"));
        state_->device_config_.attenuator_tab->setToolTip(state_->is_english_ ? QStringLiteral("EM-FWC3 Attenuator Motor") : QStringLiteral("EM-FWC3 衰减片电机"));
        state_->device_config_.stepper_tab->setText(state_->is_english_ ? QStringLiteral("Stepper Motor") : QStringLiteral("步进电机"));
    }
    if (state_->device_config_.motion_title_lbl)
        state_->device_config_.motion_title_lbl->setText(state_->is_english_
            ? QStringLiteral("Motion control") : QStringLiteral("运动控制"));
    if (state_->motion_page_) state_->motion_page_->setLanguage(state_->is_english_);
    if (state_->home_motion_panel_) {
        state_->home_motion_panel_->setLanguage(state_->is_english_);
        auto *card = state_->home_motion_card_->findChild<QWidget *>(QStringLiteral("homeEmMotorCard"));
        if (auto *title = card->findChild<QLabel *>(QStringLiteral("epsilonSectionLabel"))) {
            title->setText(state_->is_english_ ? QStringLiteral("Attenuator\nmotor") : QStringLiteral("衰\n减\n片\n电\n机"));
        }
    }
    applyButtonText(state_->rtk_config_nav_btn_, state_->is_english_ ? QStringLiteral("Combination Navigation") : QStringLiteral("组合导航"),
                    state_->is_english_ ? QStringLiteral("Nav") : QString());
    applyButtonText(state_->device_config_nav_btn_, state_->is_english_ ? QStringLiteral("Device") : QStringLiteral("设备配置"));
    applyButtonText(state_->fpga_nav_btn_, QStringLiteral("FPGA"));
    applyButtonText(state_->water_calibration_nav_btn_, state_->is_english_ ? QStringLiteral("Calibration") : QStringLiteral("定标"),
                    state_->is_english_ ? QStringLiteral("Calib.") : QString());
    updateRtkConfigIcon();
    updateCustomTitleBarTexts();
}

MainWindow::AppSidebarMode MainWindow::appSidebarModeForWidth(int width) const
{
    const int normalizedWidth = std::max(0, width);
    const int iconOnlyWidth = appSidebarIconOnlyWidth();
    const int fullWidth = appSidebarDefaultWidth();
    const int collapsedThreshold = std::max(8, iconOnlyWidth / 2);
    const int fullThreshold = (iconOnlyWidth + fullWidth) / 2;

    if (normalizedWidth <= collapsedThreshold)
    {
        return AppSidebarMode::Collapsed;
    }
    if (normalizedWidth < fullThreshold)
    {
        return AppSidebarMode::IconsOnly;
    }
    return AppSidebarMode::Full;
}

int MainWindow::snappedAppSidebarWidth(int width) const
{
    const int normalizedWidth = std::max(0, width);
    switch (appSidebarModeForWidth(width))
    {
    case AppSidebarMode::Collapsed:
        return 0;
    case AppSidebarMode::IconsOnly:
        return appSidebarIconOnlyWidth();
    case AppSidebarMode::Full:
        return std::max(normalizedWidth, appSidebarDefaultWidth());
    }
    return appSidebarDefaultWidth();
}

void MainWindow::updateAppSidebarForWidth(int width, bool snapToNearest)
{
    const int normalizedWidth = std::max(0, width);
    const AppSidebarMode mode = appSidebarModeForWidth(normalizedWidth);
    if (!snapToNearest)
    {
        state_->app_sidebar_drag_width_ = normalizedWidth;
        state_->app_sidebar_drag_width_valid_ = true;
        if (normalizedWidth > 0)
        {
            state_->last_app_sidebar_visible_width_ = normalizedWidth;
        }
        const AppSidebarMode dragMode = mode == AppSidebarMode::Collapsed
            ? AppSidebarMode::IconsOnly
            : mode;
        if (state_->app_sidebar_mode_ != dragMode)
        {
            state_->app_sidebar_mode_ = dragMode;
            updateAppSidebarButtonTexts();
        }
        return;
    }

    if (state_->app_sidebar_mode_ != mode)
    {
        state_->app_sidebar_mode_ = mode;
        updateAppSidebarButtonTexts();
    }

    const int snapWidth = snappedAppSidebarWidth(normalizedWidth);
    if (snapWidth > 0)
    {
        state_->last_app_sidebar_visible_width_ = snapWidth;
    }
    setAppSidebarWidth(snapWidth);
    updateCustomLogoPixmap();
    updateCustomLogoTooltip();
}

void MainWindow::finishAppSidebarResize()
{
    const int targetWidth = state_->app_sidebar_drag_width_valid_
        ? state_->app_sidebar_drag_width_
        : currentAppSidebarWidth();

    state_->app_sidebar_drag_width_valid_ = false;
    updateAppSidebarForWidth(targetWidth, true);
    saveAppSidebarWidth();
}

void MainWindow::toggleAppSidebarFromLogo()
{
    if (!state_->app_layout_splitter_)
    {
        return;
    }

    if (isAppSidebarCollapsed())
    {
        int restoreWidth = state_->last_app_sidebar_visible_width_ > 0
            ? state_->last_app_sidebar_visible_width_
            : appSidebarDefaultWidth();
        restoreWidth = snappedAppSidebarWidth(restoreWidth);
        if (restoreWidth <= 0)
        {
            restoreWidth = appSidebarIconOnlyWidth();
        }
        state_->app_sidebar_mode_ = appSidebarModeForWidth(restoreWidth);
        updateAppSidebarButtonTexts();
        setAppSidebarWidth(restoreWidth);
        state_->last_app_sidebar_visible_width_ = restoreWidth;
    }
    else
    {
        const int currentWidth = currentAppSidebarWidth();
        const int rememberedWidth = snappedAppSidebarWidth(currentWidth);
        if (rememberedWidth > 0)
        {
            state_->last_app_sidebar_visible_width_ = rememberedWidth;
        }
        state_->app_sidebar_mode_ = AppSidebarMode::Collapsed;
        updateAppSidebarButtonTexts();
        setAppSidebarWidth(0);
    }

    saveAppSidebarWidth();
    updateCustomLogoPixmap();
    updateCustomLogoTooltip();
    queueResponsiveHomeLayoutRefresh();
}

void MainWindow::setCustomLogoHovered(bool hovered)
{
    if (state_->custom_logo_hovered_ == hovered)
    {
        return;
    }

    state_->custom_logo_hovered_ = hovered;
    updateCustomLogoPixmap();
    updateCustomLogoTooltip();
}

void MainWindow::updateCustomLogoPixmap()
{
    if (!state_->custom_logo_label_)
    {
        return;
    }

    const int logoSize = scalePixels(44);
    state_->custom_logo_label_->setFixedSize(logoSize, logoSize);
    const bool collapsed = isAppSidebarCollapsed();
    const QString logoState = state_->custom_logo_hovered_
        ? (collapsed ? QStringLiteral("open-sidebar") : QStringLiteral("close-sidebar"))
        : QStringLiteral("logo");
    const QSize sidebarIconSize(scalePixels(24), scalePixels(24));
    const QPixmap pixmap = state_->custom_logo_hovered_
        ? createAppSidebarToggleIcon(collapsed).pixmap(sidebarIconSize)
        : renderVaporViewLogo(state_->dark_theme_enabled_, logoSize, state_->custom_logo_label_->devicePixelRatioF());
    state_->custom_logo_label_->setPixmap(pixmap);
    state_->custom_logo_label_->setProperty(kCustomLogoStateProperty, logoState);
    state_->custom_logo_label_->setProperty("titleBarHover", state_->custom_logo_hovered_);
    if (state_->custom_logo_label_->style())
    {
        state_->custom_logo_label_->style()->unpolish(state_->custom_logo_label_);
        state_->custom_logo_label_->style()->polish(state_->custom_logo_label_);
    }
    state_->custom_logo_label_->update();
}

void MainWindow::updateCustomLogoTooltip()
{
    if (!state_->custom_logo_label_)
    {
        return;
    }

    const QString tooltip = isAppSidebarCollapsed()
        ? (state_->is_english_ ? QStringLiteral("Show left sidebar") : QStringLiteral("展开左侧栏"))
        : (state_->is_english_ ? QStringLiteral("Hide left sidebar") : QStringLiteral("收起左侧栏"));
    state_->custom_logo_label_->setToolTip(tooltip);
    state_->custom_logo_label_->setAccessibleName(tooltip);
}

void MainWindow::setLogSidePanelToMinimumWidth()
{
    if (!state_->main_content_splitter_ || state_->log_side_panel_collapsed_)
    {
        return;
    }

    const int minimumLogWidth = minimumLogSidePanelWidth();
    const int totalWidth = state_->main_content_splitter_->width();
    if (totalWidth <= minimumLogWidth + state_->main_content_splitter_->handleWidth())
    {
        return;
    }

    const int leftWidth = std::max(1, totalWidth - minimumLogWidth - state_->main_content_splitter_->handleWidth());
    state_->main_content_splitter_->setSizes({leftWidth, minimumLogWidth});
    state_->last_log_side_panel_width_ = minimumLogWidth;
    state_->log_side_panel_width_initialized_ = true;
}

void MainWindow::toggleLogSidePanel()
{
    setLogSidePanelCollapsed(!state_->log_side_panel_collapsed_);
}

void MainWindow::setLogSidePanelCollapsed(bool collapsed)
{
    state_->log_side_panel_collapsed_ = collapsed;

    if (!state_->log_side_panel_ || !state_->main_content_splitter_)
    {
        updateLogSidePanelToggleButton();
        return;
    }

    const int minimumLogWidth = minimumLogSidePanelWidth();
    const QList<int> sizes = state_->main_content_splitter_->sizes();
    if (collapsed)
    {
        if (state_->log_side_panel_width_initialized_ && sizes.size() >= 2 && sizes.at(1) >= minimumLogWidth)
        {
            state_->last_log_side_panel_width_ = sizes.at(1);
        }
        const int totalWidth = std::max(1, state_->main_content_splitter_->width() > 1
            ? state_->main_content_splitter_->width()
            : state_->base_window_size_.width());
        state_->log_side_panel_->hide();
        state_->main_content_splitter_->setSizes({totalWidth, 0});
        updateLogSidePanelToggleButton();
        queueResponsiveHomeLayoutRefresh();
        return;
    }

    state_->log_side_panel_->setMinimumWidth(minimumLogWidth);
    state_->log_side_panel_->show();
    state_->log_side_panel_->setMaximumWidth(QWIDGETSIZE_MAX);
    if (isLogViewNearBottom())
    {
        clearLogUnreadState();
    }

    const QRect availableGeometry = currentScreenAvailableGeometry();
    const int totalWidth = std::max(1, state_->main_content_splitter_->width() > 1
        ? state_->main_content_splitter_->width()
        : (availableGeometry.isValid() ? availableGeometry.width() : state_->base_window_size_.width()));
    const int maxLogWidth = std::max(minimumLogWidth, totalWidth - state_->main_content_splitter_->handleWidth() - 1);
    const int rememberedWidth = state_->last_log_side_panel_width_ > 0 ? state_->last_log_side_panel_width_ : minimumLogWidth;
    const int logWidth = std::min(std::max(rememberedWidth, minimumLogWidth), maxLogWidth);
    const int leftWidth = std::max(1, totalWidth - logWidth - state_->main_content_splitter_->handleWidth());
    state_->main_content_splitter_->setSizes({leftWidth, std::max(minimumLogWidth, totalWidth - leftWidth)});
    state_->log_side_panel_width_initialized_ = true;
    updateLogSidePanelToggleButton();
    queueResponsiveHomeLayoutRefresh();
}

void MainWindow::updateLogSidePanelToggleButton()
{
    if (!state_->log_side_panel_toggle_btn_)
    {
        return;
    }

    state_->log_side_panel_toggle_btn_->setIcon(createLogSidePanelToggleIcon(state_->log_side_panel_collapsed_));
    state_->log_side_panel_toggle_btn_->setToolTip(state_->log_side_panel_collapsed_
        ? (state_->is_english_ ? QStringLiteral("Show right panel") : QStringLiteral("展开右侧栏"))
        : (state_->is_english_ ? QStringLiteral("Hide right panel") : QStringLiteral("收起右侧栏")));
}

void MainWindow::applyScaledUiMetrics()
{
    auto applyWidgetMetrics = [this](QWidget *widget) {
        // FPGA icon actions and plots scale their fixed sizes in FpgaControlPage::setTheme().
        if (!widget || widget->property("_vv_sidebar_caption").toBool() || widget->property("fpgaIconOnly").toBool() || widget->property("fpgaFixedPlot").toBool() ||
            widget->property("deviceTelemetryDynamicMetrics").toBool())
        {
            return;
        }

        const bool fontMetricsManagedWidth = widget->property("fontMetricsManagedWidth").toBool();
        const int minimumWidth = widget->minimumWidth();
        const bool usesDynamicHomeOverviewWidth = widget == state_->config_group_ && state_->data_telemetry_summary_card_;
        if (!fontMetricsManagedWidth && minimumWidth > 0 && !usesDynamicHomeOverviewWidth)
        {
            rememberBaseMetric(widget, kBaseMinWidthProperty, minimumWidth);
            widget->setMinimumWidth(std::max(1, scalePixels(widget->property(kBaseMinWidthProperty).toInt())));
        }

        // The scaled stylesheet already sets these heights and reapplies them on repolish.
        const bool styleSheetManagedHeight = widget->property("styleSheetManagedHeight").toBool();
        const int minimumHeight = widget->minimumHeight();
        if (!styleSheetManagedHeight && minimumHeight > 0)
        {
            rememberBaseMetric(widget, kBaseMinHeightProperty, minimumHeight);
            widget->setMinimumHeight(std::max(1, scalePixels(widget->property(kBaseMinHeightProperty).toInt())));
        }

        const int maximumWidth = widget->maximumWidth();
        if (!fontMetricsManagedWidth && maximumWidth > 0 && maximumWidth < QWIDGETSIZE_MAX)
        {
            rememberBaseMetric(widget, kBaseMaxWidthProperty, maximumWidth);
            widget->setMaximumWidth(std::max(1, scalePixels(widget->property(kBaseMaxWidthProperty).toInt())));
        }

        const int maximumHeight = widget->maximumHeight();
        if (!styleSheetManagedHeight && maximumHeight > 0 && maximumHeight < QWIDGETSIZE_MAX)
        {
            rememberBaseMetric(widget, kBaseMaxHeightProperty, maximumHeight);
            widget->setMaximumHeight(std::max(1, scalePixels(widget->property(kBaseMaxHeightProperty).toInt())));
        }

        if (auto *label = qobject_cast<QLabel *>(widget))
        {
            const QStringList textWidthCandidates = label->property(kTextWidthCandidatesProperty).toStringList();
            if (!textWidthCandidates.isEmpty())
            {
                const int padding = label->property(kTextWidthPaddingProperty).toInt();
                applyFixedTextLabelWidth(label, textWidthCandidates, std::max(0, scalePixels(padding)));
            }

            const QStringList widthCandidates = label->property(kNumericWidthCandidatesProperty).toStringList();
            if (!widthCandidates.isEmpty())
            {
                const int padding = label->property(kNumericWidthPaddingProperty).toInt();
                applyFixedNumericLabelWidth(label, widthCandidates, std::max(0, scalePixels(padding)));
            }
        }
    };

    applyWidgetMetrics(this);
    // Keep the default desktop viewport available when users enlarge the text.
    setMinimumSize(minimumSize().boundedTo(QSize(kDefaultMainWindowWidth, kDefaultMainWindowHeight)));
    for (QWidget *widget : findChildren<QWidget*>())
    {
        applyWidgetMetrics(widget);
    }

    auto applyLayoutMetrics = [this](QLayout *layout) {
        if (!layout)
        {
            return;
        }

        if (layout->spacing() >= 0)
        {
            rememberBaseMetric(layout, kBaseSpacingProperty, layout->spacing());
            layout->setSpacing(std::max(0, scalePixels(layout->property(kBaseSpacingProperty).toInt())));
        }

        // FPGA card outer margins include its scaled scrollbar and shadow insets.
        if (layout->property("fpgaCardOuterMargins").toBool()) return;
        const QMargins margins = layout->contentsMargins();
        rememberBaseMetric(layout, kBaseMarginsLeftProperty, margins.left());
        rememberBaseMetric(layout, kBaseMarginsTopProperty, margins.top());
        rememberBaseMetric(layout, kBaseMarginsRightProperty, margins.right());
        rememberBaseMetric(layout, kBaseMarginsBottomProperty, margins.bottom());
        layout->setContentsMargins(
            std::max(0, scalePixels(layout->property(kBaseMarginsLeftProperty).toInt())),
            std::max(0, scalePixels(layout->property(kBaseMarginsTopProperty).toInt())),
            std::max(0, scalePixels(layout->property(kBaseMarginsRightProperty).toInt())),
            std::max(0, scalePixels(layout->property(kBaseMarginsBottomProperty).toInt()))
        );
    };

    if (layout())
    {
        applyLayoutMetrics(layout());
    }

    for (QLayout *layout : findChildren<QLayout*>())
    {
        applyLayoutMetrics(layout);
    }

    qApp->setProperty("navigationFontScale", state_->font_scale_percent_);
    VaporView::Ground::Widgets::scaleNavigation(this, state_->font_scale_percent_);
}

bool MainWindow::shouldUseCompactHomeLayout() const
{
    const QRect availableGeometry = currentScreenAvailableGeometry();
    const QSize availableSize = availableGeometry.isValid() ? availableGeometry.size() : QSize();
    const int viewportWidth = state_->main_cards_scroll_area_ && state_->main_cards_scroll_area_->viewport()
        ? state_->main_cards_scroll_area_->viewport()->width()
        : width();
    if (viewportWidth > 0)
    {
        return viewportWidth <= kCompactHomeViewportWidth;
    }
    return availableSize.isValid() && availableSize.width() <= kCompactHomeScreenWidth;
}

void MainWindow::updateResponsiveHomeLayout()
{
    if (!state_->sensor_layout_ || !state_->sensor_row_widget_ ||
        !state_->sensor_card_splitter_ || !state_->data_group_)
    {
        return;
    }

    if (state_->updating_home_layout_ || (isVisible() && state_->home_page_ && !state_->home_page_->isVisible()))
        return;
    QScopedValueRollback guard(state_->updating_home_layout_, true);
    QSplitter *sensorCardSplitter = state_->sensor_card_splitter_;
    const auto setSensorCardSplitterSizes = [sensorCardSplitter](const QList<int>& sizes) {
        if (!sensorCardSplitter || sizes.size() < 2)
        {
            return;
        }
        const QList<int> currentSizes = sensorCardSplitter->sizes();
        if (currentSizes.size() == sizes.size() &&
            std::abs(currentSizes.at(0) - sizes.at(0)) <= 1 &&
            std::abs(currentSizes.at(1) - sizes.at(1)) <= 1)
        {
            return;
        }
        sensorCardSplitter->setProperty(kHomeSensorSplitterProgrammaticResizeProperty, true);
        sensorCardSplitter->setSizes(sizes);
        sensorCardSplitter->setProperty(kHomeSensorSplitterProgrammaticResizeProperty, false);
    };

    const bool compact = shouldUseCompactHomeLayout();
    bool environmentInOverview = state_->home_overview_splitter_ &&
        state_->home_overview_splitter_->indexOf(state_->env_group_) >= 0;
    bool environmentRowChanged = false;
    const bool layoutChanged = state_->compact_home_layout_ != compact;
    state_->compact_home_layout_ = compact;
    const int currentDataCardHeight = state_->data_group_->height();
    const bool dataCardDragging =
        state_->data_group_->property(kMainCardResizeDraggingProperty).toBool();
    const bool preserveDataCardHeight = dataCardDragging ||
        state_->data_group_->property(kMainCardUserResizedHeightProperty).toBool();

    if (state_->epsilon_panel_)
    {
        state_->epsilon_panel_->setCompactLayout(compact);
    }
    if (state_->tcp_wave_panel_)
    {
        state_->tcp_wave_panel_->setCompactLayout(compact);
    }
    if (state_->tcp_wave_group_ && state_->tcp_wave_panel_)
    {
        const int preferredTcpWaveHeight = state_->tcp_wave_panel_->preferredPanelHeight();
        const bool useExpandedTcpWaveHeight = state_->tcp_wave_panel_->usesExpandedPanelHeight();
        const int expandedMinimumHeight = state_->tcp_wave_panel_->isFpgaMode()
            ? kTcpWaveCardMinHeight
            : (compact ? kCompactTcpWaveCardMinHeight : kTcpWaveCardMinHeight);
        const int tcpWaveMinimumHeight = std::max(
            useExpandedTcpWaveHeight ? expandedMinimumHeight : preferredTcpWaveHeight,
            preferredTcpWaveHeight);
        state_->tcp_wave_group_->setFixedHeight(tcpWaveMinimumHeight);
    }
    if (state_->main_cards_scroll_area_ && state_->main_cards_scroll_area_->widget() && state_->main_cards_scroll_area_->viewport())
    {
        updateHomeDeviceOverviewMinimumWidth();
        QLayout *contentLayout = state_->main_cards_scroll_area_->widget()->layout();
        QMargins contentMargins = contentLayout ? contentLayout->contentsMargins() : QMargins();
        if (contentLayout)
        {
            const qreal shadowScale = std::max<qreal>(
                0.5,
                state_->font_scale_percent_ / 100.0);
            const int shadowSafeRightInset =
                static_cast<int>(std::ceil(
                    VaporView::kTopLevelCardShadowBlurRadius * shadowScale * 0.6)) + 1;
            const int targetRightMargin = shadowSafeRightInset;
            if (contentMargins.right() != targetRightMargin)
            {
                contentMargins.setRight(targetRightMargin);
                contentLayout->setContentsMargins(contentMargins);
            }
        }
        const int viewportWidth = std::max(0, state_->main_cards_scroll_area_->viewport()->width());
        const int viewportContentWidth =
            std::max(0, viewportWidth - contentMargins.left() - contentMargins.right());
        const int environmentMinimumWidth = state_->env_group_
            ? std::max(state_->env_group_->minimumWidth(), state_->env_group_->minimumSizeHint().width()) : 0;
        if (state_->home_overview_splitter_ && state_->config_group_ && state_->home_temperature_overview_column_ && state_->env_group_)
        {
            const int threeColumnMinimumWidth = state_->config_group_->minimumWidth() +
                state_->home_temperature_overview_column_->minimumWidth() + environmentMinimumWidth +
                2 * state_->home_overview_splitter_->handleWidth();
            state_->home_overview_splitter_->setProperty(kHomeOverviewColumnMinimaProperty,
                QVariant::fromValue(QList<int>{state_->config_group_->minimumWidth(),
                    state_->home_temperature_overview_column_->minimumWidth(), environmentMinimumWidth}));
            const bool useThreeColumns = viewportContentWidth >= threeColumnMinimumWidth;
            if (useThreeColumns != environmentInOverview)
            {
                // Move the existing card so its plots, controls and data stay intact.
                if (useThreeColumns)
                    state_->home_overview_splitter_->addWidget(state_->env_group_);
                else
                    sensorCardSplitter->insertWidget(0, state_->env_group_);
                state_->env_group_->show();
                environmentInOverview = useThreeColumns;
                environmentRowChanged = true;
                state_->home_overview_splitter_->setProperty(kHomeOverviewSplitterInitializedProperty, false);
                state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceAutoManagedWidthProperty, true);
                sensorCardSplitter->setProperty(kHomeSensorSplitterUserResizedProperty, false);
                state_->home_overview_splitter_->setStretchFactor(0, 0);
                state_->home_overview_splitter_->setStretchFactor(1, 1);
                if (useThreeColumns)
                    state_->home_overview_splitter_->setStretchFactor(2, 1);
                else
                {
                    sensorCardSplitter->setStretchFactor(0, kSensorEnvironmentStretch);
                    sensorCardSplitter->setStretchFactor(1, kSensorNavigationStretch);
                    sensorCardSplitter->handle(1)->installEventFilter(this);
                }
            }
        }
        const int horizontalOverviewWidth = state_->home_overview_splitter_ && state_->config_group_ && state_->home_temperature_overview_column_
            ? state_->config_group_->minimumWidth() + state_->home_temperature_overview_column_->minimumWidth() +
                state_->home_overview_splitter_->handleWidth() +
                (environmentInOverview ? environmentMinimumWidth + state_->home_overview_splitter_->handleWidth() : 0)
            : (state_->config_group_ ? state_->config_group_->minimumWidth() : 0);
        auto *overview = state_->home_overview_splitter_;
        const bool stackOverview = overview && !environmentInOverview && viewportContentWidth > 0 &&
            viewportContentWidth < horizontalOverviewWidth;
        const bool orientationChanged = overview && overview->orientation() !=
            (stackOverview ? Qt::Vertical : Qt::Horizontal);
        if (orientationChanged) {
            overview->setOrientation(stackOverview ? Qt::Vertical : Qt::Horizontal);
            overview->setProperty(kHomeOverviewSplitterInitializedProperty, false);
        }
        const int overviewMinimumWidth = stackOverview
            ? std::max(state_->config_group_->minimumWidth(), state_->home_temperature_overview_column_->minimumWidth())
            : horizontalOverviewWidth;
        const bool widthConstrained = overviewMinimumWidth > 0 && viewportWidth > 0 &&
            viewportContentWidth < overviewMinimumWidth;
        const int contentMinimumWidth = overviewMinimumWidth + contentMargins.left() + contentMargins.right();
        const int contentWidth = widthConstrained ? contentMinimumWidth : viewportWidth;
        const int overviewWidth = widthConstrained ? overviewMinimumWidth : viewportContentWidth;
        state_->main_cards_scroll_area_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        state_->main_cards_scroll_area_->widget()->setSizePolicy(widthConstrained ? QSizePolicy::Preferred : QSizePolicy::Ignored,
                                                         QSizePolicy::Preferred);
        state_->main_cards_scroll_area_->widget()->setMinimumWidth(widthConstrained ? contentMinimumWidth : 0);
        state_->main_cards_scroll_area_->widget()->setMaximumWidth(widthConstrained ? QWIDGETSIZE_MAX : viewportWidth);
        state_->main_cards_scroll_area_->widget()->resize(contentWidth, state_->main_cards_scroll_area_->widget()->height());
        if (state_->home_overview_splitter_)
        {
            state_->home_overview_splitter_->setMinimumWidth(overviewWidth);
            state_->home_overview_splitter_->setMaximumWidth(overviewWidth);
        }
        if (contentLayout)
        {
            contentLayout->invalidate();
            contentLayout->activate();
        }
        updateHomeDeviceOverviewMinimumWidth();
        if (!stackOverview && state_->home_overview_splitter_ && state_->config_group_ && state_->home_temperature_overview_column_)
        {
            const QList<int> sizes = state_->home_overview_splitter_->sizes();
            const bool initialized = state_->home_overview_splitter_->property(kHomeOverviewSplitterInitializedProperty).toBool();
            const int leftMinimum = state_->config_group_->minimumWidth();
            const int rightMinimum = state_->home_temperature_overview_column_->minimumWidth();
            const bool invalidSizes = sizes.size() < 2 || (sizes.at(0) + sizes.at(1)) <= 0;
            const int totalWidth =
                overviewWidth > 0 ? overviewWidth : std::max(overviewMinimumWidth, state_->home_overview_splitter_->width());
            const int availableWidth = std::max(0, totalWidth - state_->home_overview_splitter_->handleWidth() *
                (environmentInOverview ? 2 : 1));
            const bool sizeTooNarrow = sizes.size() >= 2 && availableWidth >= leftMinimum + rightMinimum &&
                (sizes.at(0) < leftMinimum || sizes.at(1) < rightMinimum);
            if (environmentInOverview)
            {
                // Keep the device card compact; share surplus width between the other columns.
                const int leftWidth = leftMinimum;
                const int remainingMinimum = rightMinimum + environmentMinimumWidth;
                const int rightWidth = qRound((availableWidth - leftWidth) *
                    (double(rightMinimum) / remainingMinimum));
                const QList<int> targetSizes{leftWidth, rightWidth, availableWidth - leftWidth - rightWidth};
                if (sizes != targetSizes && state_->home_overview_splitter_
                        ->property(kHomeOverviewDeviceAutoManagedWidthProperty).toBool())
                {
                    state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, true);
                    state_->home_overview_splitter_->setSizes(targetSizes);
                    state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, false);
                }
                state_->home_overview_splitter_->setProperty(kHomeOverviewSplitterInitializedProperty, true);
            }
            else if ((!initialized || invalidSizes || sizeTooNarrow) && viewportWidth > 0)
            {
                const int maxLeftWidth = std::max(leftMinimum, availableWidth - rightMinimum);
                const int leftWidth = std::min(leftMinimum, maxLeftWidth);
                const int rightWidth = std::max(rightMinimum, availableWidth - leftWidth);
                state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, true);
                state_->home_overview_splitter_->setSizes({leftWidth, rightWidth});
                state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceProgrammaticResizeProperty, false);
                state_->home_overview_splitter_->setProperty(kHomeOverviewDeviceAutoManagedWidthProperty, true);
                state_->home_overview_splitter_->setProperty(kHomeOverviewSplitterInitializedProperty, true);
            }
        }
        const bool temperatureContentGrew = state_->ai8_temperature_overview_group_ &&
            state_->ai8_temperature_overview_group_->minimumHeight() <
                std::max(state_->ai8_temperature_overview_group_->sizeHint().height(),
                         state_->ai8_temperature_overview_group_->minimumSizeHint().height());
        if (orientationChanged || environmentInOverview || environmentRowChanged || temperatureContentGrew)
            updateConfigCardHeightForSourceMode();
    }

    // Decide wrapping after the viewport width and panel metrics have settled.
    // The previous row geometry can still describe the narrow, stacked layout.
    const QMargins epsilonGroupMargins = state_->epsilon_group_ && state_->epsilon_group_->layout()
        ? state_->epsilon_group_->layout()->contentsMargins() + state_->epsilon_group_->contentsMargins()
        : QMargins();
    const int compactEpsilonContentWidth = state_->epsilon_panel_
        ? state_->epsilon_panel_->preferredWrappedWidth() + epsilonGroupMargins.left() + epsilonGroupMargins.right()
        : (state_->epsilon_group_ ? state_->epsilon_group_->minimumSizeHint().width() : 0);
    const int epsilonMinimumWidth = state_->epsilon_group_ ? state_->epsilon_group_->minimumSizeHint().width() : 0;
    const int motionMinimumWidth = state_->home_motion_card_
        ? std::max(state_->home_motion_card_->minimumWidth(),
                   state_->home_motion_card_->minimumSizeHint().width()) : 0;
    const int navigationMinimumWidth = std::max(compactEpsilonContentWidth, epsilonMinimumWidth);
    const int compactEpsilonMinimumWidth = std::max(navigationMinimumWidth, motionMinimumWidth);
    state_->home_navigation_motion_content_width_ = navigationMinimumWidth + motionMinimumWidth;
    const int compactEpsilonTargetWidth = std::max(compactEpsilonMinimumWidth,
                                                    compactEpsilonContentWidth + scalePixels(16));
    const int environmentMinimumWidth = state_->env_group_
        ? std::max(state_->env_group_->minimumWidth(), state_->env_group_->minimumSizeHint().width())
        : 0;
    int sensorAvailableWidth = std::max(0, state_->sensor_row_widget_->contentsRect().width());
    if (sensorAvailableWidth <= 1 && state_->data_group_)
    {
        sensorAvailableWidth = std::max(0, state_->data_group_->contentsRect().width());
    }
    // The overview's minimum width may make the scroll content wider than the
    // visible page. Wrap sensor cards against the space the user can see.
    if (state_->main_cards_scroll_area_ && state_->main_cards_scroll_area_->viewport() &&
        state_->main_cards_scroll_area_->widget())
    {
        QLayout *contentLayout = state_->main_cards_scroll_area_->widget()->layout();
        const QMargins margins = contentLayout ? contentLayout->contentsMargins() : QMargins();
        sensorAvailableWidth = std::min(sensorAvailableWidth,
            std::max(0, state_->main_cards_scroll_area_->viewport()->width() - margins.left() - margins.right()));
    }
    const int sensorCardGap = std::max(0, sensorCardSplitter->handleWidth());
    const bool compactCardsFitSideBySide =
        sensorAvailableWidth > 0 &&
        sensorAvailableWidth >= compactEpsilonMinimumWidth + sensorCardGap + environmentMinimumWidth;
    const bool stackSensorCards = !environmentInOverview && !compactCardsFitSideBySide;
    auto *navigationMotionLayout = state_->home_sensor_column_
        ? qobject_cast<QBoxLayout *>(state_->home_sensor_column_->layout()) : nullptr;
    const int navigationMotionGap = navigationMotionLayout ? std::max(0, navigationMotionLayout->spacing()) : 0;
    const bool navigationMotionSideBySide = environmentInOverview &&
        sensorAvailableWidth >= state_->home_navigation_motion_content_width_ + navigationMotionGap;
    if (navigationMotionLayout) {
        // Reserve the two status panels' width before sharing the remaining
        // space. A previously stacked grid has a narrower minimum size hint.
        state_->epsilon_group_->setMinimumWidth(navigationMotionSideBySide ? compactEpsilonContentWidth : 0);
        navigationMotionLayout->setDirection(navigationMotionSideBySide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        navigationMotionLayout->setStretch(0, navigationMotionSideBySide ? 1 : 0);
        navigationMotionLayout->invalidate();
    }

    const Qt::Orientation sensorOrientation =
        stackSensorCards ? Qt::Vertical : Qt::Horizontal;
    if (sensorCardSplitter->orientation() != sensorOrientation)
    {
        sensorCardSplitter->setProperty(kHomeSensorSplitterProgrammaticResizeProperty, true);
        sensorCardSplitter->setOrientation(sensorOrientation);
        sensorCardSplitter->setProperty(kHomeSensorSplitterProgrammaticResizeProperty, false);
        sensorCardSplitter->setProperty(kHomeSensorSplitterUserResizedProperty, false);
    }
    if (QWidget *handle = sensorCardSplitter->handle(1))
    {
        handle->setEnabled(!stackSensorCards);
        handle->setCursor(stackSensorCards ? Qt::SplitVCursor : Qt::SplitHCursor);
    }
    state_->sensor_layout_->setSpacing(0);

    if (state_->home_sensor_column_)
    {
        if (stackSensorCards || environmentInOverview)
        {
            // A card on its own row must also release the vertical splitter's width cap.
            state_->home_sensor_column_->setMaximumWidth(QWIDGETSIZE_MAX);
            state_->home_sensor_column_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }
        else if (!sensorCardSplitter->property(kHomeSensorSplitterUserResizedProperty).toBool())
        {
            // In the automatic layout, keep the navigation card at its readable
            // content width so all additional viewport space goes to the
            // environment and lidar card.
            state_->home_sensor_column_->setMaximumWidth(compactEpsilonTargetWidth);
            state_->home_sensor_column_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
        }
        else
        {
            state_->home_sensor_column_->setMaximumWidth(QWIDGETSIZE_MAX);
            state_->home_sensor_column_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }
    }
    if (state_->env_group_)
    {
        state_->env_group_->setMaximumWidth(QWIDGETSIZE_MAX);
        state_->env_group_->setMaximumHeight(!environmentInOverview && !stackSensorCards
            ? QWIDGETSIZE_MAX : state_->env_group_->minimumHeight());
        state_->env_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    }
    if (!environmentInOverview && !stackSensorCards && sensorAvailableWidth > sensorCardGap)
    {
        const bool userResized = sensorCardSplitter
            ->property(kHomeSensorSplitterUserResizedProperty)
            .toBool();
        const int availableCardWidth = std::max(0, sensorAvailableWidth - sensorCardGap);
        const int desiredEpsilonWidth = std::max(
            compactEpsilonMinimumWidth,
            std::min(compactEpsilonTargetWidth,
                     std::max(0, availableCardWidth - environmentMinimumWidth)));
        const int desiredEnvironmentWidth = std::max(
            environmentMinimumWidth,
            availableCardWidth - desiredEpsilonWidth);
        if (!userResized)
        {
            setSensorCardSplitterSizes({desiredEnvironmentWidth, desiredEpsilonWidth});
        }
    }

    auto clearFixedHeight = [](QWidget *widget) {
        if (!widget)
        {
            return;
        }
        widget->setMinimumHeight(0);
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        if (QLayout *widgetLayout = widget->layout())
        {
            widgetLayout->activate();
        }
    };
    auto contentHeightFor = [](QWidget *widget) {
        if (!widget)
        {
            return 0;
        }
        return std::max(widget->minimumSizeHint().height(), widget->sizeHint().height());
    };

    clearFixedHeight(state_->epsilon_group_);
    clearFixedHeight(state_->home_motion_card_);
    clearFixedHeight(state_->home_sensor_column_);
    clearFixedHeight(state_->sensor_row_widget_);
    if (!preserveDataCardHeight)
    {
        clearFixedHeight(state_->data_group_);
    }
    if (state_->sensor_layout_)
    {
        state_->sensor_layout_->invalidate();
        state_->sensor_layout_->activate();
    }

    // Splitter changes can wrap the child controls without another window resize.
    VaporView::activateLayoutChain(state_->epsilon_panel_);
    if (state_->home_motion_panel_) state_->home_motion_panel_->updateControlsLayout();
    VaporView::activateLayoutChain(state_->home_motion_panel_);
    const int epsilonHeight = contentHeightFor(state_->epsilon_group_);
    state_->epsilon_content_height_ = epsilonHeight;
    const int motionHeight = contentHeightFor(state_->home_motion_card_);
    if (state_->home_motion_card_)
        state_->home_motion_card_->setProperty("homeMotionContentHeight", motionHeight);
    const int sensorColumnHeight = navigationMotionSideBySide ? std::max(epsilonHeight, motionHeight) : epsilonHeight + std::max(0, motionHeight) +
        (state_->home_sensor_column_ && state_->home_sensor_column_->layout()
             ? state_->home_sensor_column_->layout()->spacing() : 0);
    const int envHeight = !environmentInOverview && state_->env_group_
        ? state_->env_group_->minimumHeight() : 0;
    int targetHeight = std::max(sensorColumnHeight, envHeight);
    if (stackSensorCards && sensorColumnHeight > 0 && envHeight > 0)
    {
        targetHeight = sensorColumnHeight + envHeight + sensorCardGap;
    }

    bool hadStoredDataMinimumHeight = false;
    const int storedDataMinimumHeight = state_->data_group_
        ? state_->data_group_->property(kMainCardMinimumHeightProperty).toInt(&hadStoredDataMinimumHeight)
        : 0;
    const int dataMinimumHeight =
        preserveDataCardHeight && hadStoredDataMinimumHeight
            ? std::max(0, storedDataMinimumHeight)
            : targetHeight;
    const int dataCardHeight =
        preserveDataCardHeight
            ? std::max(currentDataCardHeight, dataMinimumHeight)
            : targetHeight;

    if (targetHeight > 0)
    {
        if (stackSensorCards)
        {
            if (state_->home_sensor_column_)
            {
                state_->home_sensor_column_->setMinimumHeight(sensorColumnHeight);
            }
        }
        else
        {
            if (state_->home_sensor_column_)
            {
                state_->home_sensor_column_->setFixedHeight(dataCardHeight);
            }
        }
        state_->sensor_row_widget_->setMinimumHeight(dataMinimumHeight);
        state_->data_group_->setProperty(kMainCardMinimumHeightProperty, dataMinimumHeight);
        state_->data_group_->setMinimumHeight(dataMinimumHeight);
        state_->data_group_->setFixedHeight(dataCardHeight);
        if (stackSensorCards && sensorColumnHeight > 0 && envHeight > 0)
        {
            setSensorCardSplitterSizes({envHeight, sensorColumnHeight});
        }
    }

    if (state_->log_side_panel_)
    {
        const int minimumLogWidth = minimumLogSidePanelWidth();
        state_->log_side_panel_->setMinimumWidth(minimumLogWidth);
        state_->log_side_panel_->setMaximumWidth(QWIDGETSIZE_MAX);
    }

    if (state_->main_content_splitter_ && !state_->log_side_panel_collapsed_)
    {
        const QRect availableGeometry = currentScreenAvailableGeometry();
        const int totalWidth = std::max(1, state_->main_content_splitter_->width() > 1
            ? state_->main_content_splitter_->width()
            : (availableGeometry.isValid() ? availableGeometry.width() : state_->base_window_size_.width()));
        const int minimumLogWidth = minimumLogSidePanelWidth();
        const int logWidth = minimumLogWidth;
        const QList<int> sizes = state_->main_content_splitter_->sizes();
        const bool logPanelTooNarrow = sizes.size() >= 2 && sizes.at(1) < minimumLogWidth;
        const int initialLeftWidth = std::max(scalePixels(320), minimumLogWidth);
        const bool splitterHasRealWidth = state_->main_content_splitter_->isVisible() && state_->main_content_splitter_->width() > 1;
        const bool canInitializeLogWidth =
            splitterHasRealWidth &&
            totalWidth >= minimumLogWidth + state_->main_content_splitter_->handleWidth() + initialLeftWidth;
        if (state_->log_side_panel_width_initialized_ && sizes.size() >= 2 && sizes.at(1) >= minimumLogWidth)
        {
            state_->last_log_side_panel_width_ = sizes.at(1);
        }
        if ((!state_->log_side_panel_width_initialized_ && canInitializeLogWidth) ||
            (logPanelTooNarrow && totalWidth > minimumLogWidth + state_->main_content_splitter_->handleWidth()))
        {
            const int leftWidth = std::max(1, totalWidth - logWidth - state_->main_content_splitter_->handleWidth());
            state_->main_content_splitter_->setSizes({leftWidth, std::max(1, totalWidth - leftWidth)});
            if (canInitializeLogWidth)
            {
                state_->last_log_side_panel_width_ = minimumLogWidth;
                state_->log_side_panel_width_initialized_ = true;
            }
        }
    }

    // QSplitter owns its children's geometry outside QLayout. Apply the new
    // column limits before the scroll content consumes the row's size hint.
    sensorCardSplitter->refresh();
    VaporView::activateLayoutChain(state_->home_sensor_column_);
    if (compact && layoutChanged)
    {
        queueResponsiveHomeLayoutRefresh();
    }
}

void MainWindow::queueResponsiveHomeLayoutRefresh()
{
    if (state_->responsive_home_layout_refresh_pending_)
    {
        return;
    }

    state_->responsive_home_layout_refresh_pending_ = true;
    QTimer::singleShot(0, this, [this]() {
        state_->responsive_home_layout_refresh_pending_ = false;
        updateResponsiveHomeLayout();
    });
}

void MainWindow::syncDeviceConfigNumericColumnFonts()
{
    const QList<QWidget *> controls = {
        state_->device_config_.epsilon_baud_combo,
        state_->device_config_.ptb_baud_combo,
        state_->device_config_.hc2a_baud_combo,
        state_->device_config_.lidar_baud_combo,
        state_->device_config_.temperature_baud_combo,
        state_->device_config_.tec_remote_baud_combo,
        state_->device_config_.ai8_temperature_baud_combo,
        state_->device_config_.tcp_wave_port_spin,
    };

    QFont columnFont;
    bool hasColumnFont = false;
    for (QWidget *control : controls)
    {
        if (control)
        {
            columnFont = control->font();
            hasColumnFont = true;
            break;
        }
    }
    if (!hasColumnFont)
    {
        return;
    }

    const int centeredTextAlignment = static_cast<int>(Qt::AlignCenter);
    for (QWidget *control : controls)
    {
        if (!control)
        {
            continue;
        }
        control->setFont(columnFont);
        if (auto *combo = qobject_cast<QComboBox *>(control))
        {
            for (int index = 0; index < combo->count(); ++index)
            {
                if (combo->itemData(index, Qt::TextAlignmentRole).toInt() != centeredTextAlignment)
                {
                    combo->setItemData(index, centeredTextAlignment, Qt::TextAlignmentRole);
                }
            }
            if (QLineEdit *editor = combo->lineEdit())
            {
                editor->setFont(columnFont);
                if (editor->alignment() != Qt::AlignCenter)
                {
                    editor->setAlignment(Qt::AlignCenter);
                }
            }
        }
        else if (auto *spin = qobject_cast<QSpinBox *>(control))
        {
            if (spin->alignment() != Qt::AlignCenter)
            {
                spin->setAlignment(Qt::AlignCenter);
            }
            if (QLineEdit *editor = spin->findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly))
            {
                editor->setFont(columnFont);
                if (editor->alignment() != Qt::AlignCenter)
                {
                    editor->setAlignment(Qt::AlignCenter);
                }
            }
        }
    }
}

void MainWindow::applyStyleConfiguration()
{
    if (state_->fpga_page_) state_->fpga_page_->setTheme(state_->dark_theme_enabled_, state_->font_scale_percent_);
    if (state_->water_calibration_page_) state_->water_calibration_page_->setTheme(state_->dark_theme_enabled_, state_->font_scale_percent_);
    if (state_->motion_page_) state_->motion_page_->setTheme(state_->dark_theme_enabled_, state_->font_scale_percent_);
    if (state_->home_motion_panel_) state_->home_motion_panel_->setTheme(state_->dark_theme_enabled_, state_->font_scale_percent_);
    QFont appFont = qApp->font();
    appFont.setPointSizeF(state_->base_font_point_size_ * state_->font_scale_percent_ / 100.0);
    qApp->setPalette(appThemePalette(state_->dark_theme_enabled_));
    qApp->setFont(appFont);
    VaporView::setAppStyleSheet(scaledStyleSheet(themedStyleSheet()));
    syncDeviceConfigNumericColumnFonts();
    updateTopLevelCardShadows(this, state_->font_scale_percent_ / 100.0);
    configureComboPopupsIn(this);
    setWindowsTitleBarDark(this, state_->dark_theme_enabled_);
    applyScaledUiMetrics();
    if (state_->recording_status_view_)
    {
        state_->recording_status_view_->refreshLayoutMetrics();
    }
    updateTemperatureControllerTitleText();
    updateAi8TemperatureTitlePortAppearance();
    if (state_->temperature_controller_panel_)
    {
        state_->temperature_controller_panel_->refreshTopControlsLayout();
    }
    if (state_->rtk_config_dialog_)
    {
        state_->rtk_config_dialog_->setFontScale(state_->font_scale_percent_);
    }
    if (state_->app_layout_splitter_)
    {
        updateAppSidebarForWidth(currentAppSidebarWidth(), true);
    }
    updateAppSidebarButtonTexts();
    updateThemedIcons();
    updateCustomTitleBarStyle();
    updateWindowBorderFrames();
    updateResponsiveHomeLayout();
    QTimer::singleShot(0, this, [this]() {
        if (!state_->log_side_panel_width_initialized_)
        {
            setLogSidePanelToMinimumWidth();
        }
    });

    if (!isFullScreen() && !isMaximized())
    {
        const QSize targetSize = size().expandedTo(minimumSize()).expandedTo(minimumSizeHint());
        if (targetSize != size())
        {
            resize(targetSize);
        }
    }

    // 主题切换会触发多次异步重算（同步 1 次 + resizeEvent 1 次 + singleShot 若干），
    // 早期重算发生时 qApp 的字体度量/样式尚未完全传播，viewport 宽度也未必稳定，
    // 可能算出偏大的 data_group 目标高度并被 setFixedHeight 锁住，把下方的 TCP
    // 波形卡片压下去后无法回弹。这里在 resize 完成、度量稳定后，解除卡片固定高度
    // 并按最新布局重测一次，使其收敛到正确值。
    auto releaseFixedHeight = [](QWidget *widget) {
        if (!widget)
        {
            return;
        }
        widget->setMinimumHeight(0);
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        if (QLayout *layout = widget->layout())
        {
            layout->invalidate();
            layout->activate();
        }
    };
    releaseFixedHeight(state_->data_group_);
    releaseFixedHeight(state_->tcp_wave_group_);
    updateRemoteTelemetrySummaryLabel();
    reflowDeviceTelemetryData();
    updateResponsiveHomeLayout();
    QTimer::singleShot(0, this, [this]() {
        updateRemoteTelemetrySummaryLabel();
        updateResponsiveHomeLayout();
        QTimer::singleShot(0, this, [this]() {
            updateHomeDeviceOverviewMinimumWidth();
            updateResponsiveHomeLayout();
        });
    });
}

void MainWindow::configureComboPopup(QComboBox *combo) const
{
    configureComboBoxPopup(combo, state_->dark_theme_enabled_);
}

void MainWindow::configureComboPopupsIn(QWidget *scope) const
{
    if (!scope)
    {
        return;
    }

    if (auto *combo = qobject_cast<QComboBox *>(scope))
    {
        configureComboPopup(combo);
    }
    const QList<QComboBox*> combos = scope->findChildren<QComboBox *>();
    for (QComboBox *combo : combos)
    {
        configureComboPopup(combo);
    }
}

void MainWindow::setFontScale(int percent)
{
    if (percent < 60 || percent > 180 || state_->font_scale_percent_ == percent)
    {
        return;
    }

    QSize targetSize = size();
    if (!isFullScreen() && !isMaximized())
    {
        targetSize = QSize(
            std::max(1, static_cast<int>(std::lround(state_->base_window_size_.width() * percent / 100.0))),
            std::max(1, static_cast<int>(std::lround(state_->base_window_size_.height() * percent / 100.0)))
        );
    }

    state_->font_scale_percent_ = percent;
    discardTitleApplicationMenuPanel();
    applyStyleConfiguration();
    updateSourceModeUi();
    if (!isFullScreen() && !isMaximized())
    {
        targetSize = targetSize.expandedTo(minimumSize()).expandedTo(minimumSizeHint());
        if (targetSize != size())
        {
            resize(targetSize);
        }
    }
    if (state_->rtk_config_dialog_)
    {
        state_->rtk_config_dialog_->setFontScale(state_->font_scale_percent_);
    }

    QSettings settings("VaporView", "MainWindow");
    VaporView::setPersistentSetting(settings, QStringLiteral("font_scale_percent"), state_->font_scale_percent_);
}

void MainWindow::rebuildRecordingRateMenu()
{
    if (!state_->recording_rate_menu_ || state_->custom_title_bar_)
    {
        return;
    }

    state_->recording_rate_menu_->clear();
    auto buildSubmenu = [this](QMenu *parent,
                               const QString& title,
                               const QVector<int>& standardRates,
                               int currentRate,
                               bool allowUnlimited,
                               const QString& unlimitedEnglish,
                               const QString& unlimitedChinese,
                               auto setter) {
        QMenu *submenu = parent->addMenu(title);

        auto addAction = [this, submenu, currentRate, &setter](int rate, const QString& text) {
            QAction *action = submenu->addAction(text);
            action->setIcon(rate == currentRate ? createMenuCheckIcon(state_->dark_theme_enabled_) : QIcon());
            connect(action, &QAction::triggered, this, [this, rate, setter]() {
                setter(rate);
            });
        };

        if (allowUnlimited)
        {
            addAction(0, state_->is_english_ ? unlimitedEnglish : unlimitedChinese);
        }

        if (currentRate > 0 && !standardRates.contains(currentRate))
        {
            addAction(currentRate,
                      QStringLiteral("%1 Hz%2").arg(currentRate).arg(state_->is_english_ ? QStringLiteral(" (Custom)") : QStringLiteral("（当前）")));
        }

        for (int rate : standardRates)
        {
            addAction(rate, QStringLiteral("%1 Hz").arg(rate));
        }
    };

    buildSubmenu(state_->recording_rate_menu_,
                 state_->is_english_ ? QStringLiteral("TCP wave raw recording") : QStringLiteral("TCP波形原始记录"),
                 {},
                 0,
                 true,
                 QStringLiteral("Record every complete TCP frame"),
                 QStringLiteral("记录完整TCP原始帧"),
                 [this](int) { setWaveformRecordingRateHz(0); });

    buildSubmenu(state_->recording_rate_menu_,
                 state_->is_english_ ? QStringLiteral("EPSILON raw recording") : QStringLiteral("EPSILON原始记录"),
                 {},
                 0,
                 true,
                 QStringLiteral("Record verified FDILink raw frames"),
                 QStringLiteral("记录已校验FDILink原始帧"),
                 [this](int) { setImuRecordingRateHz(0); });

    buildSubmenu(state_->recording_rate_menu_,
                 state_->is_english_ ? QStringLiteral("Device CSV recording rate") : QStringLiteral("设备CSV记录频率"),
                 QVector<int>{1, 2, 5, 10, 20, 50, 100, 200},
                 std::clamp(state_->recording_export_rate_hz_, 1, 200),
                 false,
                 QString(),
                 QString(),
                 [this](int rate) { setRecordingExportRateHz(rate); });
}

void MainWindow::setRecordingExportRateHz(int rate, bool should_log)
{
    const int normalizedRate = std::clamp(rate, 1, 200);
    const bool changed = state_->recording_export_rate_hz_ != normalizedRate;
    state_->recording_export_rate_hz_ = normalizedRate;
    rebuildRecordingRateMenu();
    discardTitleApplicationMenuPanel();
    saveRememberedInputState();

    if (changed && should_log)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("recording_csv_rate_updated"),
                         QStringLiteral("其余设备记录频率已更新。"),
                         {{QStringLiteral("recording_rate_hz"), state_->recording_export_rate_hz_},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::setImuRecordingRateHz(int rate, bool should_log)
{
    Q_UNUSED(rate);
    const int normalizedRate = 0;
    const bool changed = state_->imu_recording_rate_hz_ != normalizedRate;
    state_->imu_recording_rate_hz_ = normalizedRate;
    rebuildRecordingRateMenu();
    discardTitleApplicationMenuPanel();
    saveRememberedInputState();

    if (changed && should_log)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("epsilon_raw_recording_full_frames_enabled"),
                         QStringLiteral("EPSILON 原始记录固定保存完整已校验 FDILink 帧。"),
                         {{QStringLiteral("device"), QStringLiteral("EPSILON")},
                          {QStringLiteral("recording_mode"), QStringLiteral("full_verified_fdilink_frames")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::setWaveformRecordingRateHz(int rate, bool should_log)
{
    Q_UNUSED(rate);
    const int normalizedRate = 0;
    const bool changed = state_->waveform_recording_rate_hz_ != normalizedRate;
    state_->waveform_recording_rate_hz_ = normalizedRate;
    rebuildRecordingRateMenu();
    discardTitleApplicationMenuPanel();
    saveRememberedInputState();

    if (changed && should_log)
    {
        publishGroundLog(VaporView::LogLevel::Info,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("tcp_wave_raw_recording_full_frames_enabled"),
                         QStringLiteral("TCP 波形原始记录固定保存每组完整 TCP 帧。"),
                         {{QStringLiteral("device"), QStringLiteral("Wave TCP")},
                          {QStringLiteral("recording_mode"), QStringLiteral("full_tcp_frames")},
                          {QStringLiteral("ui_visibility"), QStringLiteral("details")}});
    }
}

void MainWindow::loadLocalDeviceEnabledState()
{
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    for(auto it=state_->device_config_.internal_sensor_rows.begin();it!=state_->device_config_.internal_sensor_rows.end();++it) {
        auto &config=it.key()==0x43?state_->local_device_config_.bmp390:state_->local_device_config_.sht45;
        const auto prefix=QStringLiteral("internal/")+(it.key()==0x43?QStringLiteral("bmp390/"):QStringLiteral("sht45/"));
        config.port=settings.value(prefix+"port",config.port).toString();
        config.baudText=settings.value(prefix+"baud",config.baudText).toString();
        config.sampleRateHz=qBound(1,settings.value(prefix+"rate",1).toInt(),20);
        config.enabled=settings.value(prefix+"enabled",false).toBool();
        const auto &row=it.value();
        const QSignalBlocker p(row[1]),b(row[2]),r(row[4]),e(row[5]);
        refreshLocalSerialPortComboOptions(qobject_cast<QComboBox*>(row[1]),getAvailablePorts(),config.port);
        VaporView::setSerialBaudRateComboText(qobject_cast<QComboBox*>(row[2]),config.baudText);
        qobject_cast<QComboBox*>(row[4])->setCurrentText(QString::number(config.sampleRateHz));
        qobject_cast<QCheckBox*>(row[5])->setChecked(config.enabled);
    }

    auto loadCheck = [&settings](QCheckBox *check, const QString& key, bool &enabled) {
        enabled = settings.value(key, true).toBool();
        if (!check)
        {
            return;
        }
        const QSignalBlocker blocker(check);
        check->setChecked(enabled);
    };
    auto &config = state_->local_device_config_;
    loadCheck(state_->device_config_.epsilon_enabled_check, QStringLiteral("local_enabled/epsilon"), config.epsilon.enabled);
    loadCheck(state_->device_config_.ptb_enabled_check, QStringLiteral("local_enabled/ptb"), config.ptb.enabled);
    loadCheck(state_->device_config_.hc2a_enabled_check, QStringLiteral("local_enabled/hc2a"), config.hc2a.enabled);
    loadCheck(state_->device_config_.lidar_enabled_check, QStringLiteral("local_enabled/lidar"), config.lidar.enabled);
    loadCheck(state_->device_config_.temperature_enabled_check, QStringLiteral("local_enabled/temperature"), config.temperatureController.enabled);
    loadCheck(state_->device_config_.tec_remote_enabled_check, QStringLiteral("local_enabled/tec_remote"),
              config.tecRemote.enabled);
    loadCheck(state_->device_config_.ai8_temperature_enabled_check, QStringLiteral("local_enabled/ai8_temperature"), config.ai8TemperatureController.enabled);
    loadCheck(state_->device_config_.tcp_wave_enabled_check, QStringLiteral("local_enabled/wave_tcp"), config.waveTcpEnabled);
    if (isFpgaRelayPath()) syncFpgaDeviceConfigUi();
}

void MainWindow::saveLocalDeviceEnabledState() const
{
    if (state_->restoring_persistent_settings_)
    {
        return;
    }
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));

    auto saveCheck = [&settings](const QString& key, bool enabled) {
        VaporView::setPersistentSetting(settings, key, enabled);
    };
    const auto &config = state_->local_device_config_;
    saveCheck(QStringLiteral("local_enabled/epsilon"), config.epsilon.enabled);
    saveCheck(QStringLiteral("local_enabled/ptb"), config.ptb.enabled);
    saveCheck(QStringLiteral("local_enabled/hc2a"), config.hc2a.enabled);
    saveCheck(QStringLiteral("local_enabled/lidar"), config.lidar.enabled);
    saveCheck(QStringLiteral("local_enabled/temperature"), config.temperatureController.enabled);
    saveCheck(QStringLiteral("local_enabled/tec_remote"), config.tecRemote.enabled);
    saveCheck(QStringLiteral("local_enabled/ai8_temperature"), config.ai8TemperatureController.enabled);
    saveCheck(QStringLiteral("local_enabled/wave_tcp"), config.waveTcpEnabled);
}

void MainWindow::loadRememberedInputState()
{
    QSettings settings = VaporView::applicationConfigSettings();
    settings.beginGroup(QStringLiteral("MainWindow"));
    {
        VaporView::SensorTransportPath sensorPath = state_->local_device_config_.sensorTransportPath;
        const QString storedPath = settings.value(
            QStringLiteral("sensor/transport_path"),
            VaporView::sensorTransportPathToString(sensorPath)).toString();
        if (VaporView::parseSensorTransportPath(storedPath, sensorPath))
        {
            state_->local_device_config_.sensorTransportPath = sensorPath;
        }
    }
    auto loadCombo = [this, &settings](QComboBox *combo, const QString& key, const QString& fallbackKey = QString()) {
        if (!combo)
        {
            return;
        }
        QVariant fallback = combo->currentText();
        if (!fallbackKey.isEmpty())
        {
            fallback = settings.value(fallbackKey, fallback);
        }
        const QString value = settings.value(key, fallback).toString();
        if (combo->property(kLocalSerialPortComboProperty).toBool())
        {
            refreshLocalSerialPortComboOptions(
                combo,
                getAvailablePorts(),
                value.trimmed().isEmpty() ? QStringLiteral("") : value);
        }
        else
        {
            applyComboText(combo, value);
        }
    };

    loadCombo(state_->device_config_.epsilon_port_combo, QStringLiteral("serial/epsilon_port"), QStringLiteral("serial/gnss_port"));
    loadCombo(state_->device_config_.ptb_port_combo, QStringLiteral("serial/ptb_port"));
    loadCombo(state_->device_config_.hc2a_port_combo, QStringLiteral("serial/hc2a_port"));
    loadCombo(state_->device_config_.lidar_port_combo, QStringLiteral("serial/lidar_port"));
    loadCombo(state_->device_config_.temperature_port_combo, QStringLiteral("serial/temperature_port"));
    loadCombo(state_->device_config_.tec_remote_port_combo, QStringLiteral("serial/tec_remote_port"),
              QStringLiteral("serial/temperature_remote_port"));
    loadCombo(state_->device_config_.ai8_temperature_port_combo,
              QStringLiteral("serial/ai8_temperature_port"));
    const QString ai8BaudKey = QStringLiteral("serial/ai8_temperature_baud");
    const QString ai8FallbackBaud = QString::number(
        VaporView::Ai8TemperatureControllerProtocol::kDefaultBaudRate);
    const QString savedAi8Baud = settings.value(ai8BaudKey, ai8FallbackBaud).toString();
    if (!VaporView::setSerialBaudRateComboText(
            state_->device_config_.ai8_temperature_baud_combo, savedAi8Baud))
    {
        VaporView::setSerialBaudRateComboText(
            state_->device_config_.ai8_temperature_baud_combo, ai8FallbackBaud);
        VaporView::setPersistentSetting(settings, ai8BaudKey, ai8FallbackBaud);
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("ai8_persisted_baud_rejected"),
                         QStringLiteral("已忽略 AI-8288 的无效已保存波特率，并恢复默认值。"),
                         {{QStringLiteral("device"), QStringLiteral("AI-8288")},
                          {QStringLiteral("configured_baud"), savedAi8Baud},
                          {QStringLiteral("fallback_baud"), ai8FallbackBaud},
                          {QStringLiteral("error_code"), QStringLiteral("UNSUPPORTED_BAUD_RATE")},
                          {QStringLiteral("reason_code"), QStringLiteral("UNSUPPORTED_BAUD_RATE")}});
    }
    loadCombo(state_->device_config_.ai8_temperature_rate_combo,
              QStringLiteral("rate/ai8_temperature"));
    refreshAi8TemperatureTitlePortOptions(
        getAvailablePorts(),
        localSerialPortComboValue(state_->device_config_.ai8_temperature_port_combo));

    loadCombo(state_->device_config_.epsilon_baud_combo, QStringLiteral("serial/epsilon_baud"), QStringLiteral("serial/gnss_baud"));
    const QString lidarBaudKey = QStringLiteral("serial/lidar_baud");
    const QString lidarFallbackBaud = state_->device_config_.lidar_baud_combo
        ? state_->device_config_.lidar_baud_combo->currentText()
        : QStringLiteral("460800");
    const QString savedLidarBaud = settings.value(lidarBaudKey, lidarFallbackBaud).toString();
    if (!VaporView::setSerialBaudRateComboText(
            state_->device_config_.lidar_baud_combo, savedLidarBaud))
    {
        VaporView::setSerialBaudRateComboText(
            state_->device_config_.lidar_baud_combo, lidarFallbackBaud);
        VaporView::setPersistentSetting(settings, lidarBaudKey, lidarFallbackBaud);
        publishGroundLog(VaporView::LogLevel::Warning,
                         QStringLiteral("configuration.apply"),
                         QStringLiteral("lidar_persisted_baud_rejected"),
                         QStringLiteral("已忽略 SDFM300 的无效已保存波特率，并恢复默认值。"),
                         {{QStringLiteral("device"), QStringLiteral("SDFM300")},
                          {QStringLiteral("configured_baud"), savedLidarBaud},
                          {QStringLiteral("fallback_baud"), lidarFallbackBaud},
                          {QStringLiteral("error_code"), QStringLiteral("UNSUPPORTED_BAUD_RATE")},
                          {QStringLiteral("reason_code"), QStringLiteral("UNSUPPORTED_BAUD_RATE")}});
    }
    loadCombo(state_->device_config_.temperature_baud_combo, QStringLiteral("serial/temperature_baud"));
    loadCombo(state_->device_config_.tec_remote_baud_combo, QStringLiteral("serial/tec_remote_baud"), QStringLiteral("serial/temperature_remote_baud"));

    loadCombo(state_->device_config_.ptb_rate_combo, QStringLiteral("rate/ptb"));
    loadCombo(state_->device_config_.hc2a_rate_combo, QStringLiteral("rate/hc2a"));
    loadCombo(state_->device_config_.lidar_rate_combo, QStringLiteral("rate/lidar"));
    loadCombo(state_->device_config_.temperature_rate_combo, QStringLiteral("rate/temperature"));
    loadCombo(state_->device_config_.tec_remote_rate_combo, QStringLiteral("rate/tec_remote"), QStringLiteral("rate/temperature_remote"));
    loadLocalDeviceEnabledState();
    QString pressureSource = QStringLiteral("ptb210");
    if (state_->device_config_.ptb_source_combo)
    {
        const int index = state_->device_config_.ptb_source_combo->findData(
            settings.value(QStringLiteral("sensor/pressure_source"), QStringLiteral("ptb210")).toString());
        const QSignalBlocker blocker(state_->device_config_.ptb_source_combo);
        state_->device_config_.ptb_source_combo->setCurrentIndex(index >= 0 ? index : 0);
        pressureSource = state_->device_config_.ptb_source_combo->currentData().toString();
        state_->device_config_.ptb_source_combo->setProperty(kSensorBaudSourceProperty, pressureSource);
    }
    QString humiditySource = QStringLiteral("hc2a");
    if (state_->device_config_.hc2a_source_combo)
    {
        const int index = state_->device_config_.hc2a_source_combo->findData(
            settings.value(QStringLiteral("sensor/humidity_source"), QStringLiteral("hc2a")).toString());
        const QSignalBlocker blocker(state_->device_config_.hc2a_source_combo);
        state_->device_config_.hc2a_source_combo->setCurrentIndex(index >= 0 ? index : 0);
        humiditySource = state_->device_config_.hc2a_source_combo->currentData().toString();
        state_->device_config_.hc2a_source_combo->setProperty(kSensorBaudSourceProperty, humiditySource);
    }
    const QString pressureBaud = rememberedSensorBaud(
        settings, pressureSource, QStringLiteral("serial/ptb_baud"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.ptb_baud_combo,
        VaporView::pressureSensorBaudCapabilities(pressureSource),
        pressureBaud);
    setLocalSerialPortComboText(
        state_->device_config_.ptb_port_combo,
        rememberedSensorPort(settings, pressureSource, QStringLiteral("serial/ptb_port")));
    applyComboText(state_->device_config_.ptb_baud_combo, pressureBaud);
    const QString humidityBaud = rememberedSensorBaud(
        settings, humiditySource, QStringLiteral("serial/hc2a_baud"));
    VaporView::configureSerialBaudRateCombo(
        state_->device_config_.hc2a_baud_combo,
        VaporView::humiditySensorBaudCapabilities(humiditySource),
        humidityBaud);
    setLocalSerialPortComboText(
        state_->device_config_.hc2a_port_combo,
        rememberedSensorPort(settings, humiditySource, QStringLiteral("serial/hc2a_port")));
    applyComboText(state_->device_config_.hc2a_baud_combo, humidityBaud);
    // Capture the local profile before the device page can switch to Remote.
    updateLocalDeviceConfigFromUi();
    if (state_->data_source_mode_combo_)
    {
        const QSignalBlocker blocker(state_->data_source_mode_combo_);
        if (!state_->virtual_fpga_port_ && !state_->developer_options_action_->isChecked())
        {
            state_->data_source_mode_combo_->setCurrentIndex(1);
        }
        else
        {
            const QString value = settings.value(
                QStringLiteral("source/mode"),
                sourceModeStorageValue(state_->data_source_mode_combo_->currentIndex())).toString();
            const int index = sourceModeIndexFromStoredValue(value);
            if (index >= 0)
            {
                state_->data_source_mode_combo_->setCurrentIndex(index);
            }
        }
    }
    auto& skyLink = state_->remote_sky_link_config_;
    // The device header only offers TCP. Keep explicit command-line overrides below.
    skyLink.transport = VaporView::TelemetryTransportType::Tcp;
    skyLink.serialPort = settings.value(QStringLiteral("telemetry/sky_port"),
                                        skyLink.serialPort).toString().trimmed();
    if (!skyLink.serialPort.isEmpty())
    {
        VaporView::rememberSerialPort(skyLink.serialPort);
    }
    const auto savedSkyBaud = VaporView::parseSerialBaudRate(settings.value(
        QStringLiteral("telemetry/sky_baud"), skyLink.serialBaudRate).toString());
    if (savedSkyBaud)
    {
        skyLink.serialBaudRate = *savedSkyBaud;
    }
    skyLink.tcpHost = settings.value(QStringLiteral("telemetry/tcp_host"),
                                     skyLink.tcpHost).toString().trimmed();
    skyLink.tcpPort = std::clamp(
        settings.value(QStringLiteral("telemetry/tcp_port"), skyLink.tcpPort).toInt(),
        1,
        65535);

    state_->recording_export_rate_hz_ = std::clamp(settings.value("recording_export_rate_hz", state_->recording_export_rate_hz_).toInt(), 1, 200);
    state_->imu_recording_rate_hz_ = std::clamp(settings.value("imu_recording_rate_hz", state_->imu_recording_rate_hz_).toInt(), 0, 1000);
    state_->waveform_recording_rate_hz_ = 0;
    rebuildRecordingRateMenu();

    const QStringList args = QCoreApplication::arguments();
    const int sourceIndex = args.indexOf(QStringLiteral("--source"));
    if (sourceIndex >= 0 && sourceIndex + 1 < args.size() &&
        args.at(sourceIndex + 1).compare(QStringLiteral("remote"), Qt::CaseInsensitive) == 0 &&
        state_->data_source_mode_combo_)
    {
        state_->data_source_mode_combo_->setCurrentIndex(1);
    }
    const int portIndex = args.indexOf(QStringLiteral("--telemetry-port"));
    if (portIndex >= 0 && portIndex + 1 < args.size())
    {
        const QString port = args.at(portIndex + 1).trimmed();
        VaporView::rememberSerialPort(port);
        skyLink.serialPort = port;
    }
    const int baudIndex = args.indexOf(QStringLiteral("--telemetry-baud"));
    if (baudIndex >= 0 && baudIndex + 1 < args.size())
    {
        const auto baud = VaporView::parseSerialBaudRate(args.at(baudIndex + 1));
        if (baud)
        {
            skyLink.serialBaudRate = *baud;
        }
    }
    const int transportIndex = args.indexOf(QStringLiteral("--telemetry-transport"));
    if (transportIndex >= 0 && transportIndex + 1 < args.size())
    {
        VaporView::TelemetryTransportType commandLineTransport = skyLink.transport;
        if (VaporView::parseTelemetryTransport(args.at(transportIndex + 1),
                                                commandLineTransport))
        {
            skyLink.transport = commandLineTransport;
        }
    }
    const int hostIndex = args.indexOf(QStringLiteral("--telemetry-host"));
    if (hostIndex >= 0 && hostIndex + 1 < args.size())
    {
        skyLink.tcpHost = args.at(hostIndex + 1).trimmed();
    }
    const int tcpPortIndex = args.indexOf(QStringLiteral("--telemetry-tcp-port"));
    if (tcpPortIndex >= 0 && tcpPortIndex + 1 < args.size())
    {
        skyLink.tcpPort = std::clamp(args.at(tcpPortIndex + 1).toInt(), 1, 65535);
    }
    refreshDeviceConfigUiFromRemoteSkyLinkModel();
    onDataSourceModeChanged(state_->data_source_mode_combo_ ? state_->data_source_mode_combo_->currentIndex() : 0);
}

void MainWindow::saveRememberedInputState() const
{
    if (state_->restoring_persistent_settings_)
    {
        return;
    }
    QSettings settings = VaporView::applicationConfigSettings();
    updateLocalDeviceConfigFromUi();
    updateRemoteSkyLinkConfigFromUi();
    settings.beginGroup(QStringLiteral("MainWindow"));
    for(const auto &entry:{qMakePair(QStringLiteral("bmp390"),state_->local_device_config_.bmp390),
                          qMakePair(QStringLiteral("sht45"),state_->local_device_config_.sht45)}) {
        const auto prefix=QStringLiteral("internal/")+entry.first+"/";
        VaporView::setPersistentSetting(settings,prefix+"port",entry.second.port);
        VaporView::setPersistentSetting(settings,prefix+"baud",entry.second.baudText);
        VaporView::setPersistentSetting(settings,prefix+"rate",entry.second.sampleRateHz);
        VaporView::setPersistentSetting(settings,prefix+"enabled",entry.second.enabled);
    }
    VaporView::setPersistentSetting(
        settings,
        QStringLiteral("sensor/transport_path"),
        VaporView::sensorTransportPathToString(state_->local_device_config_.sensorTransportPath));

    auto saveCombo = [this, &settings](const QString& key, QComboBox *combo) {
        if (combo)
        {
            if (combo->property(kLocalSerialPortComboProperty).toBool())
            {
                if (combo->property(kLocalSerialPortManualEntryProperty).toBool())
                {
                    return;
                }
                const QString port = localSerialPortComboValue(combo);
                VaporView::rememberSerialPort(port);
                VaporView::setPersistentSetting(settings, key, port);
                return;
            }
            if (VaporView::isSerialBaudRateCombo(combo))
            {
                const QString baud = VaporView::normalizedSerialBaudRateText(combo->currentText());
                if (!baud.isEmpty())
                {
                    VaporView::setPersistentSetting(settings, key, baud);
                }
                return;
            }
            VaporView::setPersistentSetting(settings, key, combo->currentText().trimmed());
        }
    };

    if (!isRemoteSkyMode())
    {
        saveCombo(QStringLiteral("serial/epsilon_port"), state_->device_config_.epsilon_port_combo);
        saveCombo(QStringLiteral("serial/ptb_port"), state_->device_config_.ptb_port_combo);
        saveCombo(QStringLiteral("serial/hc2a_port"), state_->device_config_.hc2a_port_combo);
        saveCombo(QStringLiteral("serial/lidar_port"), state_->device_config_.lidar_port_combo);
        saveCombo(QStringLiteral("serial/temperature_port"), state_->device_config_.temperature_port_combo);
        saveCombo(QStringLiteral("serial/tec_remote_port"), state_->device_config_.tec_remote_port_combo);
        saveCombo(QStringLiteral("serial/ai8_temperature_port"),
                  state_->device_config_.ai8_temperature_port_combo);
        saveCombo(QStringLiteral("serial/ai8_temperature_baud"),
                  state_->device_config_.ai8_temperature_baud_combo);
        saveCombo(QStringLiteral("rate/ai8_temperature"),
                  state_->device_config_.ai8_temperature_rate_combo);

        saveCombo(QStringLiteral("serial/epsilon_baud"), state_->device_config_.epsilon_baud_combo);
        saveCombo(QStringLiteral("serial/ptb_baud"), state_->device_config_.ptb_baud_combo);
        saveCombo(QStringLiteral("serial/hc2a_baud"), state_->device_config_.hc2a_baud_combo);
        saveCombo(QStringLiteral("serial/lidar_baud"), state_->device_config_.lidar_baud_combo);
        saveCombo(QStringLiteral("serial/temperature_baud"), state_->device_config_.temperature_baud_combo);
        saveCombo(QStringLiteral("serial/tec_remote_baud"), state_->device_config_.tec_remote_baud_combo);
        saveRememberedSensorBaud(
            settings,
            state_->device_config_.ptb_source_combo
                ? state_->device_config_.ptb_source_combo->currentData().toString()
                : QStringLiteral("ptb210"),
            state_->device_config_.ptb_baud_combo);
        saveRememberedSensorBaud(
            settings,
            state_->device_config_.hc2a_source_combo
                ? state_->device_config_.hc2a_source_combo->currentData().toString()
                : QStringLiteral("hc2a"),
            state_->device_config_.hc2a_baud_combo);

        const auto saveSensorProfiles = [&settings](
                const std::map<QString, VaporView::Ground::Devices::LocalSerialDeviceSettings>& profiles) {
            for (const auto& [source, profile] : profiles)
            {
                const QString portKey = sensorPortSettingsKey(source);
                const QString baudKey = sensorBaudSettingsKey(source);
                if (!portKey.isEmpty())
                {
                    VaporView::setPersistentSetting(settings, portKey, profile.port);
                }
                if (!baudKey.isEmpty() && !profile.baudText.isEmpty())
                {
                    VaporView::setPersistentSetting(settings, baudKey, profile.baudText);
                }
            }
        };
        saveSensorProfiles(state_->local_device_config_.pressureBySource);
        saveSensorProfiles(state_->local_device_config_.humidityBySource);

        saveCombo(QStringLiteral("rate/ptb"), state_->device_config_.ptb_rate_combo);
        saveCombo(QStringLiteral("rate/hc2a"), state_->device_config_.hc2a_rate_combo);
        saveCombo(QStringLiteral("rate/lidar"), state_->device_config_.lidar_rate_combo);
        saveCombo(QStringLiteral("rate/temperature"), state_->device_config_.temperature_rate_combo);
        saveCombo(QStringLiteral("rate/tec_remote"), state_->device_config_.tec_remote_rate_combo);
        saveLocalDeviceEnabledState();
        if (state_->device_config_.ptb_source_combo)
        {
            VaporView::setPersistentSetting(settings, QStringLiteral("sensor/pressure_source"), state_->device_config_.ptb_source_combo->currentData());
        }
        if (state_->device_config_.hc2a_source_combo)
        {
            VaporView::setPersistentSetting(settings, QStringLiteral("sensor/humidity_source"), state_->device_config_.hc2a_source_combo->currentData());
        }
    }
    if (state_->data_source_mode_combo_)
    {
        VaporView::setPersistentSetting(settings, QStringLiteral("source/mode"), sourceModeStorageValue(state_->data_source_mode_combo_->currentIndex()));
    }
    const auto& skyLink = state_->remote_sky_link_config_;
    VaporView::rememberSerialPort(skyLink.serialPort);
    VaporView::setPersistentSetting(settings, QStringLiteral("telemetry/sky_port"),
                                    skyLink.serialPort);
    VaporView::setPersistentSetting(settings, QStringLiteral("telemetry/sky_baud"),
                                    QString::number(skyLink.serialBaudRate));
    VaporView::setPersistentSetting(settings, QStringLiteral("telemetry/transport"),
                                    VaporView::telemetryTransportName(skyLink.transport));
    VaporView::setPersistentSetting(settings, QStringLiteral("telemetry/tcp_host"),
                                    skyLink.tcpHost);
    VaporView::setPersistentSetting(settings, QStringLiteral("telemetry/tcp_port"),
                                    skyLink.tcpPort);
    VaporView::setPersistentSetting(settings, QStringLiteral("recording_export_rate_hz"), state_->recording_export_rate_hz_);
    VaporView::setPersistentSetting(settings, QStringLiteral("imu_recording_rate_hz"), state_->imu_recording_rate_hz_);
    VaporView::setPersistentSetting(settings, QStringLiteral("waveform_recording_rate_hz"), state_->waveform_recording_rate_hz_);
}

void MainWindow::bindRememberedInputState()
{
    auto bindCombo = [this](QComboBox *combo) {
        if (!combo)
        {
            return;
        }
        connect(combo, &QComboBox::currentTextChanged, this, [this](const QString&) {
            saveRememberedInputState();
            updateHomeDeviceStatusCapsules();
            updateDeviceConfigState();
            updateTemperatureControllerTitleText();
            updateTemperatureTitleButtonsState();
        });
    };

    bindCombo(state_->device_config_.epsilon_port_combo);
    bindCombo(state_->device_config_.ptb_port_combo);
    bindCombo(state_->device_config_.hc2a_port_combo);
    bindCombo(state_->device_config_.lidar_port_combo);
    bindCombo(state_->device_config_.temperature_port_combo);
    bindCombo(state_->device_config_.tec_remote_port_combo);
    bindCombo(state_->device_config_.ai8_temperature_port_combo);
    bindCombo(state_->device_config_.ai8_temperature_baud_combo);
    bindCombo(state_->device_config_.ai8_temperature_rate_combo);
    bindCombo(state_->device_config_.epsilon_baud_combo);
    bindCombo(state_->device_config_.ptb_baud_combo);
    bindCombo(state_->device_config_.hc2a_baud_combo);
    bindCombo(state_->device_config_.lidar_baud_combo);
    bindCombo(state_->device_config_.temperature_baud_combo);
    bindCombo(state_->device_config_.tec_remote_baud_combo);
    bindCombo(state_->device_config_.ptb_rate_combo);
    bindCombo(state_->device_config_.hc2a_rate_combo);
    bindCombo(state_->device_config_.lidar_rate_combo);
    bindCombo(state_->device_config_.temperature_rate_combo);
    bindCombo(state_->device_config_.tec_remote_rate_combo);
    bindCombo(state_->device_config_.ptb_source_combo);
    bindCombo(state_->device_config_.hc2a_source_combo);
    bindCombo(state_->data_source_mode_combo_);
    const auto persistSkyLink = [this](bool transportChanged) {
        updateRemoteSkyLinkConfigFromUi();
        saveRememberedInputState();
        if (transportChanged)
        {
            updateSourceModeUi();
        }
        else
        {
            updateRemoteTelemetrySummaryLabel();
        }
    };
    if (state_->device_config_.sky_telemetry_transport_combo)
    {
        connect(state_->device_config_.sky_telemetry_transport_combo,
                QOverload<int>::of(&QComboBox::currentIndexChanged),
                this,
                [persistSkyLink](int) { persistSkyLink(true); });
    }
    if (state_->device_config_.sky_telemetry_port_combo)
    {
        connect(state_->device_config_.sky_telemetry_port_combo,
                &QComboBox::currentTextChanged,
                this,
                [persistSkyLink](const QString&) { persistSkyLink(false); });
    }
    if (state_->device_config_.sky_telemetry_baud_combo)
    {
        connect(state_->device_config_.sky_telemetry_baud_combo,
                &QComboBox::currentTextChanged,
                this,
                [persistSkyLink](const QString&) { persistSkyLink(false); });
    }
    if (state_->device_config_.sky_telemetry_tcp_host_combo)
    {
        connect(state_->device_config_.sky_telemetry_tcp_host_combo,
                &QComboBox::currentTextChanged,
                this,
                [persistSkyLink](const QString&) { persistSkyLink(false); });
    }
    if (state_->device_config_.sky_telemetry_tcp_port_spin)
    {
        connect(state_->device_config_.sky_telemetry_tcp_port_spin,
                QOverload<int>::of(&QSpinBox::valueChanged),
                this,
                [persistSkyLink](int) { persistSkyLink(false); });
    }

}
