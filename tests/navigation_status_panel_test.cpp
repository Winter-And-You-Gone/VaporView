#include "test_settings_sandbox.h"
#include "ground/navigation/CombinationNavigationPage.h"
#include "ground/navigation/NavigationStatusPanel.h"
#include "ground/navigation/SatelliteSignalPanel.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/TopLevelCardStyle.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QTableWidget>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QPixmap>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QSet>
#include <QSize>

#include <cstdlib>
#include <algorithm>
#include <array>
#include <iostream>
#include <limits>

namespace
{
using VaporView::Ground::Navigation::NavigationStatusPanel;
using VaporView::Ground::Navigation::NavigationStatusSnapshot;

void require(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void processEventsFor(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

NavigationStatusSnapshot reliableSnapshot()
{
    NavigationStatusSnapshot snapshot;
    snapshot.epsilonOnline = true;
    snapshot.epsilonDataFresh = true;
    snapshot.epsilonDataAgeMs = 32;
    snapshot.navigationDataAvailable = true;
    snapshot.gnssFixText = QStringLiteral("RTK_FIXED");
    snapshot.gnssFixCode = 6;
    snapshot.filterStatusAvailable = true;
    snapshot.filterStatusBits = 0x0062;
    snapshot.updateStatusBits = 0x000c;
    snapshot.gnssQualityAvailable = true;
    snapshot.satelliteCount = 24;
    snapshot.horizontalAccuracyM = 0.015;
    snapshot.positionAvailable = true;
    snapshot.longitudeDeg = 120.14530;
    snapshot.latitudeDeg = 30.24620;
    snapshot.heightM = 42.5;
    snapshot.speedAvailable = true;
    snapshot.speedMps = 1.8;
    snapshot.attitudeAvailable = true;
    snapshot.rollDeg = 1.25;
    snapshot.pitchDeg = -0.75;
    snapshot.headingDeg = 128.5;
    snapshot.rtkServiceRunning = true;
    return snapshot;
}

QLabel *label(NavigationStatusPanel& panel, const char *objectName)
{
    return panel.findChild<QLabel *>(QString::fromLatin1(objectName));
}

QFrame *card(NavigationStatusPanel& panel, const char *objectName)
{
    return panel.findChild<QFrame *>(QString::fromLatin1(objectName));
}

void applyTheme(QApplication& app, bool dark)
{
    app.setProperty(VaporView::kAppDarkThemeProperty, dark);
    app.setPalette(VaporView::appThemePalette(dark));
    processEventsFor(30);
}

void requireHealthyStatusColor(NavigationStatusPanel& panel, bool dark)
{
    const QString expectedColor =
        VaporView::appThemeColorName(VaporView::AppThemeColor::HomeDeviceSuccess, dark);
    require(panel.styleSheet().contains(
                QStringLiteral("QLabel[navigationStatusKind=\"healthy\"] { color: %1; }")
                    .arg(expectedColor)),
            "status overview healthy values use the bright success color for the active theme");
}

void requireGrabHasContent(const QPixmap& pixmap, const char *message)
{
    require(!pixmap.isNull() && pixmap.width() > 0 && pixmap.height() > 0, message);
    const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
    QSet<QRgb> colors;
    const int xStep = std::max(1, image.width() / 80);
    const int yStep = std::max(1, image.height() / 60);
    for (int y = 0; y < image.height(); y += yStep)
    {
        for (int x = 0; x < image.width(); x += xStep)
        {
            colors.insert(image.pixel(x, y));
        }
    }
    require(colors.size() >= 8, message);
}

void saveOptionalGrab(const QPixmap& pixmap, const QString& fileName)
{
    const QString outputDirectory = qEnvironmentVariable("VAPORVIEW_NAV_STATUS_GRAB_DIR");
    if (outputDirectory.isEmpty())
    {
        return;
    }
    require(QDir().mkpath(outputDirectory), "grab output directory can be created");
    require(pixmap.save(QDir(outputDirectory).filePath(fileName)), "grab image can be saved");
}

void testBtCombinedPage()
{
    using Page = VaporView::Ground::Navigation::CombinationNavigationPage;
    auto *rtk = new QWidget;
    auto *outer = new QVBoxLayout(rtk);
    auto *scroll = new QScrollArea(rtk);
    scroll->setObjectName(QStringLiteral("rtkConfigScrollArea"));
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    auto *content = new QWidget;
    auto *rows = new QVBoxLayout(content);
    auto *controls = new QWidget(content);
    controls->setMinimumHeight(600);
    rows->addWidget(controls);
    scroll->setWidget(content);
    Page page(rtk);
    auto *panel = page.findChild<QWidget *>(QStringLiteral("navigationStatusPanel"));
    auto *tabs = page.findChild<QWidget *>(QStringLiteral("combinationNavigationNavigationRow"));
    page.resize(620, 420);
    page.show();
    for (auto section : {Page::Section::Differential, Page::Section::Satellites})
    {
        page.setCurrentSection(section);
        page.setBt982Mode(true);
        processEventsFor(60);
        require(tabs && !tabs->isVisible() && panel && panel->isVisible() && controls->isVisible() &&
                    rows->count() == 2 && rows->itemAt(0)->widget() == panel &&
                    page.findChildren<QWidget *>(QStringLiteral("navigationStatusPanel")).size() == 1,
                "BT reuses one status panel above the original RTK controls without tabs");
        page.showDifferentialPage();
        require(page.currentSection() == Page::Section::Status && scroll->verticalScrollBar()->value() > 0,
                "the differential shortcut scrolls the combined page instead of switching pages");
        page.showStatusPage();
        require(scroll->verticalScrollBar()->value() == 0, "the status shortcut scrolls back to the top");
        page.setBt982Mode(false);
        require(tabs->isVisible() && rows->count() == 1 && page.differentialPage() == rtk,
                "EPSILON restores the original controls and navigation");
        page.showDifferentialPage();
        require(page.currentSection() == Page::Section::Differential && !panel->isVisible(),
                "EPSILON differential shortcut still switches pages");
    }
}

void testStateVisibilityAndFormatting()
{
    NavigationStatusPanel panel;
    panel.resize(1100, 680);
    panel.show();
    processEventsFor(60);
    requireHealthyStatusColor(panel, false);

    QFrame *summaryCard = card(panel, "navigationStatusSummaryCard");
    QFrame *positionCard = card(panel, "navigationStatusPositionCard");
    QFrame *attitudeCard = card(panel, "navigationStatusAttitudeCard");
    QFrame *gnssCard = card(panel, "navigationStatusGnssCard");
    QFrame *differentialCard = card(panel, "navigationStatusDifferentialCard");
    QFrame *emptyState = card(panel, "navigationStatusEmptyState");
    require(summaryCard && positionCard && attitudeCard && gnssCard && differentialCard,
            "status dashboard exposes stable semantic card names");
    require(summaryCard->property(VaporView::kTopLevelCardProperty).toBool() &&
                positionCard->property(VaporView::kTopLevelCardProperty).toBool() &&
                attitudeCard->property(VaporView::kTopLevelCardProperty).toBool() &&
                gnssCard->property(VaporView::kTopLevelCardProperty).toBool() &&
                differentialCard->property(VaporView::kTopLevelCardProperty).toBool(),
            "status dashboard uses the shared top-level card system");
    require(positionCard->isVisible() && attitudeCard->isVisible() &&
                gnssCard->isVisible() && differentialCard->isVisible(),
            "no-data state keeps the four dashboard regions visible with unavailable values");
    require(emptyState != nullptr && emptyState->isVisible(),
            "no-data state provides an explicit compact trust boundary instead of a blank canvas");
    require(label(panel, "navigationStatusFixValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusNtripValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusRtcmValue")->text() == QStringLiteral("未启用"),
            "no-data RTCM is explicitly disabled while navigation values remain unavailable");
    require(panel.findChildren<QAbstractButton *>().isEmpty(),
            "read-only dashboard does not introduce interactive controls");

    const NavigationStatusSnapshot reliable = reliableSnapshot();
    panel.setSnapshot(reliable);
    processEventsFor(60);
    require(positionCard->isVisible() && attitudeCard->isVisible() && gnssCard->isVisible(),
            "reliable fields reveal their corresponding detail cards");
    require(emptyState->isHidden(),
            "reliable detail data removes the no-data state");
    require(differentialCard->isVisible() &&
                label(panel, "navigationStatusNtripValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusRtcmValue")->text() == QStringLiteral("未启用"),
            "differential card stays visible and does not infer enabled RTCM");
    require(label(panel, "navigationStatusLongitudeValue")->text().endsWith(QStringLiteral("°")) &&
                label(panel, "navigationStatusHeightValue")->text().endsWith(QStringLiteral(" m")) &&
                label(panel, "navigationStatusSpeedValue")->text().endsWith(QStringLiteral(" m/s")) &&
                label(panel, "navigationStatusHorizontalAccuracyValue")->text().endsWith(QStringLiteral(" m")),
            "navigation values use stable units and precision formatting");
    require(label(panel, "navigationStatusFreshnessValue")->text().contains(QStringLiteral("32 ms")) &&
                label(panel, "navigationStatusGnssValue")->text() == QStringLiteral("RTK_FIXED") &&
                label(panel, "navigationStatusFixValue")->text() == QStringLiteral("RTK固定解") &&
                label(panel, "navigationStatusGnssFixValue")->text() == QStringLiteral("RTK_FIXED") &&
                label(panel, "navigationStatusSatellitesValue")->text() == QStringLiteral("24"),
            "overview separates positioning status from the explicit GNSS fix state");

    auto displayed = reliable;
    displayed.positionSource = NavigationStatusSnapshot::PositionSource::Ins;
    panel.setSnapshot(displayed);
    auto *title = label(panel, "navigationStatusPositionTitle");
    require(title->text().contains(QStringLiteral("INS 融合定位")), "identify fused position");
    displayed.positionSource = NavigationStatusSnapshot::PositionSource::RawGnss;
    displayed.heightM = std::numeric_limits<double>::quiet_NaN();
    displayed.speedAvailable = false;
    panel.setSnapshot(displayed);
    require(title->text().contains(QStringLiteral("GNSS 原始定位")) &&
            label(panel, "navigationStatusLongitudeValue")->text().endsWith(QStringLiteral("°")) &&
            label(panel, "navigationStatusLatitudeValue")->text().endsWith(QStringLiteral("°")) &&
            label(panel, "navigationStatusHeightValue")->text() == QStringLiteral("--") &&
            label(panel, "navigationStatusSpeedValue")->text() == QStringLiteral("--"),
            "raw coordinates remain visible without altitude or speed");
    panel.setEnglish(true);
    require(title->text().contains(QStringLiteral("Raw GNSS")), "translate position source");
    panel.setEnglish(false);
    NavigationStatusSnapshot stale = displayed;
    stale.epsilonDataFresh = false;
    panel.setSnapshot(stale);
    require(title->text() == QStringLiteral("位置"), "stale source is cleared");
    processEventsFor(30);
    require(label(panel, "navigationStatusEpsilonValue")->text() == QStringLiteral("○ 离线") &&
                label(panel, "navigationStatusFreshnessValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusGnssValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusLongitudeValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusRollValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusGnssFixValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusSatellitesValue")->text() == QStringLiteral("--") &&
                positionCard->isVisible() && attitudeCard->isVisible() && gnssCard->isVisible(),
            "stale snapshots never render cached navigation values");

    panel.setBt982Mode(true);
    NavigationStatusSnapshot heading;
    heading.epsilonOnline = heading.epsilonDataFresh = heading.trueHeadingAvailable = true;
    heading.headingDeg = 127.25;
    heading.gnssUtc = QStringLiteral("2026-12-30 07:21:00.005");
    panel.setSnapshot(heading);
    require(!gnssCard->isVisible() && !differentialCard->isVisible() &&
                !label(panel, "navigationStatusInsValue")->isVisible() &&
                !label(panel, "navigationStatusPitchValue")->isVisible() &&
                label(panel, "navigationStatusSpeedValue")->text() == "--" &&
                label(panel, "navigationStatusHeadingValue")->text().endsWith(QStringLiteral("°")) &&
                label(panel, "navigationStatusUtcValue")->text() == heading.gnssUtc &&
                !emptyState->isVisible(),
            "BT heading and RMC time need no INS, pitch, satellite or velocity packets");
    const auto requireBtMetrics = [&](bool available) {
        for (auto *name : {"navigationStatusSatellitesValue", "navigationStatusHdopValue",
                           "navigationStatusDifferentialAgeValue", "navigationStatusSpeedValue",
                           "navigationStatusCourseValue"})
        {
            auto *value = label(panel, name);
            require(value && value->isVisible() && (value->text() != "--") == available,
                    "BT fields stay visible and only show fresh, valid measurements");
        }
    };
    processEventsFor(30);
    requireBtMetrics(false);
    heading.satelliteCount = 18;
    heading.hdop = 0.85;
    heading.differentialAgeS = 1.5;
    heading.speedAvailable = true;
    heading.speedMps = 2.5;
    heading.courseDeg = 0;
    panel.setSnapshot(heading);
    requireBtMetrics(true);
    const QLocale locale;
    require(label(panel, "navigationStatusSatellitesValue")->text() == "18" &&
                label(panel, "navigationStatusHdopValue")->text() == locale.toString(0.85, 'f', 2) &&
                label(panel, "navigationStatusDifferentialAgeValue")->text() == locale.toString(1.5, 'f', 1) + " s" &&
                label(panel, "navigationStatusSpeedValue")->text() == locale.toString(2.5, 'f', 3) + " m/s" &&
                label(panel, "navigationStatusCourseValue")->text() == locale.toString(0.0, 'f', 2) + QStringLiteral("°") &&
                label(panel, "navigationStatusHeadingValue")->text() == locale.toString(127.25, 'f', 2) + QStringLiteral("°"),
            "RMC course and ground speed are distinct from true heading and GGA quality");
    auto invalidBt = heading;
    invalidBt.satelliteCount = -1;
    invalidBt.hdop = 0;
    invalidBt.differentialAgeS = -1;
    invalidBt.speedAvailable = false;
    invalidBt.courseDeg = 360;
    panel.setSnapshot(invalidBt);
    requireBtMetrics(false);
    heading.epsilonDataFresh = false;
    panel.setSnapshot(heading);
    requireBtMetrics(false);
    require(emptyState->isVisible() && label(panel, "navigationStatusHeadingValue")->text() == "--" &&
                label(panel, "navigationStatusUtcValue")->text() == "--", "stale BT values clear independently");
    panel.setBt982Mode(false);
    processEventsFor(30);
    require(!label(panel, "navigationStatusHdopValue")->isVisible() &&
                !label(panel, "navigationStatusCourseValue")->isVisible() &&
                gnssCard->isAncestorOf(label(panel, "navigationStatusSatellitesValue")) &&
                differentialCard->isAncestorOf(label(panel, "navigationStatusDifferentialAgeValue")) &&
                positionCard->isAncestorOf(label(panel, "navigationStatusSpeedValue")),
            "switching back restores EPSILON field ownership");
    require(gnssCard->isVisible() && differentialCard->isVisible() && !label(panel, "navigationStatusUtcValue")->isVisible(),
            "EPSILON status cards are restored without retaining BT-only fields");
    stale.epsilonConfigurationPaused = true;
    panel.setSnapshot(stale);
    require(label(panel, "navigationStatusEpsilonValue")->text().contains(QStringLiteral("导航暂停")) &&
                label(panel, "navigationStatusLongitudeValue")->text() == QStringLiteral("--"),
            "configuration pause is not a disconnect or a fresh position");
    stale.epsilonConfigurationPaused = false;
    NavigationStatusSnapshot partial;
    partial.epsilonOnline = true;
    partial.epsilonDataFresh = true;
    partial.navigationDataAvailable = true;
    partial.gnssFixText = QStringLiteral("3D");
    partial.gnssFixCode = 3;
    panel.setSnapshot(partial);
    processEventsFor(30);
    require(gnssCard->isVisible() &&
                label(panel, "navigationStatusGnssValue")->text() == QStringLiteral("3D") &&
                label(panel, "navigationStatusFixValue")->text() == QStringLiteral("3D定位") &&
                label(panel, "navigationStatusGnssFixValue")->text() == QStringLiteral("3D") &&
                label(panel, "navigationStatusSatellitesValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusHorizontalAccuracyValue")->text() == QStringLiteral("--"),
            "partial GNSS data renders explicit fix state without inferring quality fields");

    const struct
    {
        int code;
        QString text;
        QString expectedStatus;
    } statusCases[] = {
        {0, QStringLiteral("NO_GPS"), QStringLiteral("无GPS")},
        {1, QStringLiteral("NO_FIX"), QStringLiteral("未定位")},
        {2, QStringLiteral("2D"), QStringLiteral("2D定位")},
        {3, QStringLiteral("3D"), QStringLiteral("3D定位")},
        {4, QStringLiteral("DGPS"), QStringLiteral("差分定位")},
        {5, QStringLiteral("RTK_FLOAT"), QStringLiteral("RTK浮点解")},
        {6, QStringLiteral("RTK_FIXED"), QStringLiteral("RTK固定解")},
        {7, QStringLiteral("STATIC"), QStringLiteral("静态定点")},
        {8, QStringLiteral("PPP"), QStringLiteral("精密单点定位")},
        {9, QStringLiteral("RTK_DUAL"), QStringLiteral("双天线RTK固定解")},
    };
    for (const auto& statusCase : statusCases)
    {
        NavigationStatusSnapshot statusSnapshot = reliable;
        statusSnapshot.gnssFixCode = statusCase.code;
        statusSnapshot.gnssFixText = statusCase.text;
        statusSnapshot.positionAvailable = statusCase.code >= 2;
        panel.setSnapshot(statusSnapshot);
        processEventsFor(5);
        require(label(panel, "navigationStatusGnssValue")->text() == statusCase.text &&
                    label(panel, "navigationStatusFixValue")->text() == statusCase.expectedStatus,
                "positioning status maps every GNSS fix code to a distinct readable state");
    }

    NavigationStatusSnapshot invalid = reliable;
    invalid.positionAvailable = true;
    invalid.longitudeDeg = std::numeric_limits<double>::quiet_NaN();
    invalid.attitudeAvailable = true;
    invalid.rollDeg = std::numeric_limits<double>::infinity();
    invalid.speedAvailable = true;
    invalid.speedMps = -1.0;
    panel.setSnapshot(invalid);
    processEventsFor(30);
    require(positionCard->isVisible() && attitudeCard->isVisible() &&
                label(panel, "navigationStatusLongitudeValue")->text() == QStringLiteral("--") &&
                label(panel, "navigationStatusRollValue")->text() == QStringLiteral("--"),
            "invalid and non-finite navigation groups remain explicit unavailable placeholders");
    for (QLabel *value : panel.findChildren<QLabel *>())
    {
        if (!value->objectName().startsWith(QStringLiteral("navigationStatus")))
        {
            continue;
        }
        const QString lower = value->text().toLower();
        require(!lower.contains(QStringLiteral("nan")) &&
                    !lower.contains(QStringLiteral("inf")),
                "non-finite values never leak into dashboard text");
    }

    NavigationStatusSnapshot differential;
    differential.differentialAvailable = true;
    differential.ntripStatusText = QStringLiteral("Connected");
    panel.setSnapshot(differential);
    processEventsFor(30);
    require(differentialCard->isVisible() &&
                label(panel, "navigationStatusNtripValue")->text() == QStringLiteral("Connected") &&
                label(panel, "navigationStatusRtcmValue")->text() == QStringLiteral("未启用") &&
                label(panel, "navigationStatusDifferentialAgeValue")->text() == QStringLiteral("--"),
            "differential card supports partial explicit state without inferring missing health");
    differential.differentialAvailable = false;
    differential.epsilonDataFresh = true;
    differential.rtcm.available = true;
    differential.rtcm.ageMs = 8500;
    const auto checkAge = [&](double age, const QString& expected) {
        differential.differentialAgeS = age;
        panel.setSnapshot(differential);
        require(label(panel, "navigationStatusDifferentialAgeValue")->text() == expected,
                "GNSS differential age follows fresh EPSILON data independently of RTCM delivery");
    };
    checkAge(0.0, QStringLiteral("0.0 s"));
    checkAge(1.24, QStringLiteral("1.2 s"));
    checkAge(-1.0, QStringLiteral("--"));
    differential.epsilonDataFresh = false;
    checkAge(1.2, QStringLiteral("--"));
}

void testRtcmStatus(QApplication& app)
{
    using VaporView::Ground::Devices::RtcmHealth;
    for (bool dark : {false, true})
    {
        applyTheme(app, dark);
        for (bool english : {false, true})
        {
            NavigationStatusPanel panel;
            panel.setEnglish(english);
            auto snapshot = reliableSnapshot();
            snapshot.rtcm.remote = true;
            snapshot.rtcm.available = true;
            snapshot.rtcm.health = RtcmHealth::Normal;
            snapshot.rtcm.ageMs = 85;
            snapshot.rtcm.bytesPerSecond = 1600;
            snapshot.rtcm.lossAvailable = true;
            snapshot.rtcm.lossPercent = 0.1;
            snapshot.rtcm.droppedChunks = 3;
            panel.setSnapshot(snapshot);
            panel.resize(1180, 800);
            panel.show();
            processEventsFor(80);
            require(label(panel, "navigationStatusRtcmValue")->property("navigationStatusKind") == QStringLiteral("healthy") &&
                    label(panel, "navigationStatusRtcmAgeValue")->text() == QStringLiteral("85 ms") &&
                    label(panel, "navigationStatusRtcmRateValue")->text().contains(QStringLiteral("kB/s")) &&
                    label(panel, "navigationStatusRtcmLinkLossValue")->text().contains(QLatin1Char('%')) &&
                    label(panel, "navigationStatusRtcmSkyDropsValue")->text() == QStringLiteral("3"),
                    "Remote RTCM renders measured age, rate, link loss and separate Sky drops");
            for (RtcmHealth health : {RtcmHealth::Warning, RtcmHealth::Delayed, RtcmHealth::Interrupted, RtcmHealth::LinkDisconnected})
            {
                snapshot.rtcm.health = health;
                snapshot.rtcm.ageMs = 12400;
                snapshot.rtcm.bytesPerSecond = 0;
                snapshot.rtcm.lossAvailable = false;
                panel.setSnapshot(snapshot);
                require(label(panel, "navigationStatusRtcmValue")->property("navigationStatusKind") ==
                        (health == RtcmHealth::Warning || health == RtcmHealth::Delayed
                            ? QStringLiteral("warning") : QStringLiteral("critical")), "RTCM health uses theme semantic colors");
                require(label(panel, "navigationStatusRtcmLinkLossValue")->text() == QStringLiteral("—") &&
                        label(panel, "navigationStatusRtcmRateValue")->text() == QStringLiteral("0 B/s"),
                        "disconnected/unmeasured loss is a dash, rate is zero");
            }
            snapshot.rtcm.remote = false;
            snapshot.rtcm.health = RtcmHealth::Local;
            panel.setSnapshot(snapshot);
            require(label(panel, "navigationStatusRtcmLinkLossValue")->text() == QStringLiteral("—") &&
                    label(panel, "navigationStatusRtcmSkyDropsValue")->text() == QStringLiteral("—"),
                    "Local has no fictional Sky loss or drop counters");
            snapshot.rtcm.remote = true;
            snapshot.rtcm.ageMs = -1;
            snapshot.rtcm.health = RtcmHealth::Waiting;
            panel.setSnapshot(snapshot);
            require(label(panel, "navigationStatusRtcmAgeValue")->text() ==
                    (english ? QStringLiteral("Never received") : QStringLiteral("未收到")), "never received is explicit in both languages");
            QFont scaled = panel.font();
            scaled.setPointSizeF(scaled.pointSizeF() * 1.3);
            panel.setFont(scaled);
            panel.resize(620, 1200);
            processEventsFor(80);
            require(panel.width() == 620, "headings preserve the narrow dashboard width");
            const auto icons = panel.findChildren<QLabel *>(QStringLiteral("sectionTitleIcon"));
            require(icons.size() == 5, "all five status cards have heading icons");
            for (auto *icon : icons) {
                require(!icon->pixmap().isNull() && icon->size() == QSize(18, 18), "each heading renders its compact icon");
                for (auto *title : icon->parentWidget()->findChildren<QLabel *>()) {
                    if (title->property("navigationStatusSectionTitle").toBool())
                        require(!title->wordWrap() && title->width() >= title->fontMetrics().horizontalAdvance(title->text()), "status heading fits a single line");
                }
            }
            for (const char *name : {"navigationStatusRtcmAgeValue", "navigationStatusRtcmRateValue",
                                    "navigationStatusRtcmLinkLossValue", "navigationStatusRtcmSkyDropsValue"})
            {
                auto *value = label(panel, name);
                require(value->rect().width() >= value->fontMetrics().horizontalAdvance(value->text()),
                        "RTCM values fit narrow layout at 130 percent font");
            }
        }
    }
    applyTheme(app, false);
}

void testResponsiveGeometry()
{
    NavigationStatusPanel panel;
    panel.setSnapshot(reliableSnapshot());
    panel.resize(1100, 720);
    panel.show();
    processEventsFor(80);
    QFrame *positionCard = card(panel, "navigationStatusPositionCard");
    QFrame *attitudeCard = card(panel, "navigationStatusAttitudeCard");
    QFrame *gnssCard = card(panel, "navigationStatusGnssCard");
    require(positionCard->geometry().top() == attitudeCard->geometry().top(),
            "wide dashboard keeps position and attitude side by side");

    panel.resize(620, 820);
    processEventsFor(80);
    require(attitudeCard->geometry().top() > positionCard->geometry().bottom() &&
                gnssCard->width() >= 500,
            "narrow dashboard stacks detail cards without clipping their content");
}

void testGrabs(QApplication& app)
{
    const std::array<bool, 2> themes{{false, true}};
    for (bool dark : themes)
    {
        applyTheme(app, dark);
        for (bool withData : themes)
        {
            NavigationStatusPanel panel;
            requireHealthyStatusColor(panel, dark);
            panel.setSnapshot(withData ? reliableSnapshot() : NavigationStatusSnapshot{});
            panel.resize(withData ? QSize(1180, 700) : QSize(820, 560));
            panel.show();
            processEventsFor(100);
            const QPixmap pixmap = panel.grab();
            requireGrabHasContent(pixmap, "QWidget grab contains rendered dashboard pixels");
            saveOptionalGrab(
                pixmap,
                QStringLiteral("navigation-status-%1-%2.png")
                    .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"),
                         withData ? QStringLiteral("data") : QStringLiteral("no-data")));
        }
    }
    applyTheme(app, false);
}

void testSatelliteSignals(QApplication& app)
{
    using namespace VaporView::Ground::Navigation;
    using Source = SatelliteSignalFeed::Source;
    SatelliteSignalFeed feed;
    auto source = Source::Direct;
    VaporView::Ppk::RawSatelliteEpoch epoch;
    epoch.receiver = 1;
    epoch.unixSeconds = 1700000000;
    epoch.observations = {
        {1, 8, 50, 105, 0, 0, 0, 0, 0, 32},
        {1, 2, 28, 30, 0, 0xab, 1234.125, 23786123.25, -35.5f, 36},
        {1, 2, 28, 30, 1, 0, 0, 0, 0, 42},
        {1, 2, 28, 30, 4, 0, 0, 0, 0, 31},
        {1, 8, 50, 105, 7, 0, 0, 0, 0, 0},
        {3, 9, 70, 198, 0, 0, 0, 0, 0, 44},
        {3, 9, 70, 198, 4, 0, 0, 0, 0, 38},
        {3, 9, 70, 198, 7, 0, 0, 0, 0, 35},
        {4, 3, 45, 260, 99, 0, 0, 0, 0, 32},
    };
    feed.publish(source, epoch);
    epoch.receiver = 2;
    epoch.observations = {{4, 5, 45, 130, 8, 0, 0, 0, 0, 45}};
    feed.publish(source, epoch);
    epoch.observations[0].frequency = 7;
    feed.publish(Source::Fpga, epoch);
    SatelliteSignalPanel panel;
    panel.setProvider(&feed, [&] { return source; });
    panel.resize(1100, 720);
    panel.show();
    processEventsFor(60);
    auto *counts = panel.findChild<QLabel *>("satelliteCounts");
    auto *hint = panel.findChild<QLabel *>("satelliteHint");
    auto *receivers = panel.findChild<QComboBox *>("satelliteReceiver");
    auto *bands = panel.findChild<QTableWidget *>("satelliteBands");
    auto *details = panel.findChild<QTableWidget *>("satelliteDetails");
    require(counts && hint && receivers && bands && details && receivers->count() == 2,
            "satellite panel distinguishes both receivers");
    require(counts->text() == QStringLiteral("已识别卫星 3    单频 1    双频 1    三频及以上 1"),
            "count physical bands per satellite, excluding zero SNR and unknown IDs");
    require(bands->rowCount() == 5 && bands->item(0, 0)->text() == "GPS" && bands->item(0, 1)->text() == "L1" &&
                bands->item(0, 2)->text() == "2" && bands->item(0, 3)->text() == "37.0" &&
                bands->item(4, 1)->text() == "B3I", "average the strongest signal per satellite and carrier");
    require(details->rowCount() == 9 && details->item(0, 0)->text() == "G02" &&
                details->item(0, 6)->text() == "0xAB" && details->item(0, 7)->text() == "1234.125" &&
                details->item(0, 8)->text() == "23786123.250" && details->item(0, 9)->text() == "-35.50" &&
                details->item(8, 1)->text() == "#99" && details->item(8, 2)->text() == "99",
            "preserve raw values and unmapped observations");
    auto *title = panel.findChild<QLabel *>("satelliteSource");
    require(title && title->width() >= title->fontMetrics().horizontalAdvance(title->text()) &&
                details->item(0, 3)->data(Qt::UserRole) != details->item(2, 3)->data(Qt::UserRole),
            "use the full title row and distinguish L1 and L2 by color");
    applyTheme(app, true);
    panel.setEnglish(true);
    panel.resize(780, 600);
    processEventsFor(50);
    require(!panel.grab().isNull() && counts->text().contains("Dual 1"), "draw narrow dark satellite view in English");
    receivers->setCurrentIndex(1);
    require(details->rowCount() == 1 && details->item(0, 1)->text() == "E5b", "receiver selection updates immediately");
    source = Source::Fpga;
    panel.refresh();
    require(receivers->count() == 1 && details->item(0, 1)->text() == "E5a", "FPGA uses a separate observation stream");
    for (const auto unavailable : {Source::Remote, Source::Replay, Source::Offline}) {
        source = unavailable;
        panel.refresh();
        require(!counts->isVisible() && hint->isVisible() && !hint->text().isEmpty() &&
                    details->rowCount() == 0 && bands->rowCount() == 0, "unavailable sources clear previous results");
    }
    source = Source::Fpga;
    panel.refresh();
    feed.publish(source, epoch, SatelliteSignalFeed::Clock::now() - std::chrono::seconds(4));
    processEventsFor(650);
    require(details->rowCount() == 0 && hint->text().contains("0x77"), "timer clears stale signals and explains how to resume");
    panel.hide();
    applyTheme(app, false);
}

} // namespace

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("VaporViewNavigationStatusPanelTest"));
    app.setApplicationName(QStringLiteral("navigation_status_panel_test"));
    applyTheme(app, false);

    testBtCombinedPage();
    testStateVisibilityAndFormatting();
    testRtcmStatus(app);
    testResponsiveGeometry();
    testGrabs(app);
    testSatelliteSignals(app);

    std::cout << "navigation_status_panel_test passed\n";
    return 0;
}
