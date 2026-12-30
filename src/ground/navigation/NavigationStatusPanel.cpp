#include "ground/navigation/NavigationStatusPanel.h"

#include "ground/main/GroundMainWindowSupport.h"
#include "shared/theme/AppTheme.h"
#include "shared/theme/TopLevelCardStyle.h"

#include <QBoxLayout>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLocale>
#include <QResizeEvent>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace VaporView::Ground::Navigation
{
namespace
{
constexpr int kCardGap = 12;
constexpr int kCompactWidth = 700;

void prepareStyledBackground(QWidget *widget)
{
    if (!widget)
    {
        return;
    }
    widget->setAttribute(Qt::WA_StyledBackground, true);
    widget->setAutoFillBackground(true);
}

QLabel *createSectionTitle(QWidget *parent, const QString& objectName)
{
    auto *label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setProperty("navigationStatusSectionTitle", true);
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    return label;
}

bool usablePosition(const NavigationStatusSnapshot& snapshot)
{
    return snapshot.positionAvailable &&
        std::isfinite(snapshot.longitudeDeg) &&
        std::isfinite(snapshot.latitudeDeg) &&
        snapshot.longitudeDeg >= -180.0 && snapshot.longitudeDeg <= 180.0 &&
        snapshot.latitudeDeg >= -90.0 && snapshot.latitudeDeg <= 90.0;
}

bool usableSpeed(const NavigationStatusSnapshot& snapshot)
{
    return snapshot.speedAvailable &&
        std::isfinite(snapshot.speedMps) &&
        snapshot.speedMps >= 0.0;
}

bool usableAttitude(const NavigationStatusSnapshot& snapshot)
{
    return snapshot.attitudeAvailable &&
        std::isfinite(snapshot.rollDeg) &&
        std::isfinite(snapshot.pitchDeg) &&
        std::isfinite(snapshot.headingDeg);
}

bool isUsableGnssFixCode(int code)
{
    return code >= 2 && code <= 9;
}

QString positioningStatusFromGnssFixCode(int code, bool english)
{
    switch (code)
    {
    case 0:
        return english ? QStringLiteral("No GPS") : QStringLiteral("无GPS");
    case 1:
        return english ? QStringLiteral("No fix") : QStringLiteral("未定位");
    case 2:
        return english ? QStringLiteral("2D fix") : QStringLiteral("2D定位");
    case 3:
        return english ? QStringLiteral("3D fix") : QStringLiteral("3D定位");
    case 4:
        return english ? QStringLiteral("Differential positioning") : QStringLiteral("差分定位");
    case 5:
        return english ? QStringLiteral("RTK float") : QStringLiteral("RTK浮点解");
    case 6:
        return english ? QStringLiteral("RTK fixed") : QStringLiteral("RTK固定解");
    case 7:
        return english ? QStringLiteral("Static") : QStringLiteral("静态定点");
    case 8:
        return english ? QStringLiteral("Precise point positioning") : QStringLiteral("精密单点定位");
    case 9:
        return english ? QStringLiteral("RTK dual fixed") : QStringLiteral("双天线RTK固定解");
    default:
        return QString();
    }
}

QString positioningStatusText(const NavigationStatusSnapshot& snapshot,
                              bool positionUsable,
                              bool fixUsable,
                              bool english,
                              const QString& unavailableText)
{
    if (!snapshot.epsilonDataFresh)
    {
        return unavailableText;
    }

    if (fixUsable)
    {
        const QString fixStatus = positioningStatusFromGnssFixCode(snapshot.gnssFixCode, english);
        if (!fixStatus.isEmpty())
        {
            return fixStatus;
        }
    }

    const bool gpsPositionUpdateActive = (snapshot.updateStatusBits & ((1u << 2) | (1u << 9))) != 0;
    const bool gpsVelocityUpdateActive = (snapshot.updateStatusBits & ((1u << 3) | (1u << 10))) != 0;
    const bool navigationFilterInitialized = (snapshot.filterStatusBits & (1u << 1)) != 0;

    if (positionUsable)
    {
        if (snapshot.filterStatusAvailable &&
            (navigationFilterInitialized || gpsPositionUpdateActive || gpsVelocityUpdateActive))
        {
            return english ? QStringLiteral("Fusion active") : QStringLiteral("定位融合中");
        }
        return english ? QStringLiteral("Position available") : QStringLiteral("位置可用");
    }

    if (snapshot.filterStatusAvailable)
    {
        if (snapshot.filterStatusBits == 0)
        {
            return english ? QStringLiteral("Not initialized") : QStringLiteral("未初始化");
        }
        if (navigationFilterInitialized)
        {
            return english ? QStringLiteral("Navigation initialized") : QStringLiteral("导航已初始化");
        }
    }

    if (fixUsable)
    {
        return english ? QStringLiteral("GNSS available") : QStringLiteral("GNSS可用");
    }

    return unavailableText;
}

} // namespace

NavigationStatusPanel::NavigationStatusPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("navigationStatusPanel"));
    prepareStyledBackground(this);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(kCardGap);

    QVBoxLayout *summaryLayout = nullptr;
    summary_card_ = createCard(
        this,
        QStringLiteral("navigationStatusSummaryCard"),
        QStringLiteral("navigationStatusSummaryTitle"),
        QStringLiteral("activity"),
        &summary_title_,
        &summaryLayout);
    auto *summaryGrid = new QGridLayout();
    summaryGrid->setContentsMargins(0, 0, 0, 0);
    summaryGrid->setHorizontalSpacing(24);
    summaryGrid->setVerticalSpacing(10);
    summaryGrid->setColumnStretch(1, 1);
    summaryGrid->setColumnStretch(3, 1);
    epsilon_status_ = addField(
        summaryGrid, 0, 0, summary_card_, QStringLiteral("navigationStatusEpsilonValue"));
    gnss_status_ = addField(
        summaryGrid, 0, 2, summary_card_, QStringLiteral("navigationStatusGnssValue"));
    ins_status_ = addField(
        summaryGrid, 1, 0, summary_card_, QStringLiteral("navigationStatusInsValue"));
    positioning_mode_ = addField(
        summaryGrid, 1, 2, summary_card_, QStringLiteral("navigationStatusFixValue"));
    data_freshness_ = addField(
        summaryGrid, 2, 0, summary_card_, QStringLiteral("navigationStatusFreshnessValue"));
    rtk_status_ = addField(
        summaryGrid, 2, 2, summary_card_, QStringLiteral("navigationStatusRtkServiceValue"));
    summaryLayout->addLayout(summaryGrid);
    rootLayout->addWidget(summary_card_);

    details_row_ = new QWidget(this);
    details_row_->setObjectName(QStringLiteral("navigationStatusDetailsRow"));
    prepareStyledBackground(details_row_);
    details_layout_ = new QBoxLayout(QBoxLayout::LeftToRight, details_row_);
    details_layout_->setObjectName(QStringLiteral("navigationStatusDetailsLayout"));
    details_layout_->setContentsMargins(0, 0, 0, 0);
    details_layout_->setSpacing(kCardGap);

    QVBoxLayout *positionLayout = nullptr;
    position_card_ = createCard(
        details_row_,
        QStringLiteral("navigationStatusPositionCard"),
        QStringLiteral("navigationStatusPositionTitle"),
        QStringLiteral("locate-fixed"),
        &position_title_,
        &positionLayout);
    auto *positionGrid = new QGridLayout();
    positionGrid->setContentsMargins(0, 0, 0, 0);
    positionGrid->setHorizontalSpacing(20);
    positionGrid->setVerticalSpacing(9);
    positionGrid->setColumnStretch(1, 1);
    longitude_ = addField(
        positionGrid, 0, 0, position_card_, QStringLiteral("navigationStatusLongitudeValue"));
    latitude_ = addField(
        positionGrid, 1, 0, position_card_, QStringLiteral("navigationStatusLatitudeValue"));
    height_ = addField(
        positionGrid, 2, 0, position_card_, QStringLiteral("navigationStatusHeightValue"));
    speed_ = addField(
        positionGrid, 3, 0, position_card_, QStringLiteral("navigationStatusSpeedValue"));
    hdop_ = addField(positionGrid, 4, 0, position_card_, QStringLiteral("navigationStatusHdopValue"));
    hdop_.name->hide();
    hdop_.value->hide();
    positionLayout->addLayout(positionGrid);
    details_layout_->addWidget(position_card_, 1);

    QVBoxLayout *attitudeLayout = nullptr;
    attitude_card_ = createCard(
        details_row_,
        QStringLiteral("navigationStatusAttitudeCard"),
        QStringLiteral("navigationStatusAttitudeTitle"),
        QStringLiteral("compass"),
        &attitude_title_,
        &attitudeLayout);
    auto *attitudeGrid = new QGridLayout();
    attitudeGrid->setContentsMargins(0, 0, 0, 0);
    attitudeGrid->setHorizontalSpacing(20);
    attitudeGrid->setVerticalSpacing(9);
    attitudeGrid->setColumnStretch(1, 1);
    roll_ = addField(
        attitudeGrid, 0, 0, attitude_card_, QStringLiteral("navigationStatusRollValue"));
    pitch_ = addField(
        attitudeGrid, 1, 0, attitude_card_, QStringLiteral("navigationStatusPitchValue"));
    heading_ = addField(
        attitudeGrid, 2, 0, attitude_card_, QStringLiteral("navigationStatusHeadingValue"));
    utc_ = addField(attitudeGrid, 3, 0, attitude_card_, QStringLiteral("navigationStatusUtcValue"));
    utc_.name->hide();
    utc_.value->hide();
    course_ = addField(attitudeGrid, 1, 0, attitude_card_, QStringLiteral("navigationStatusCourseValue"));
    course_.name->hide();
    course_.value->hide();
    attitudeLayout->addLayout(attitudeGrid);
    details_layout_->addWidget(attitude_card_, 1);
    rootLayout->addWidget(details_row_);

    quality_row_ = new QWidget(this);
    quality_row_->setObjectName(QStringLiteral("navigationStatusQualityRow"));
    prepareStyledBackground(quality_row_);
    quality_layout_ = new QBoxLayout(QBoxLayout::LeftToRight, quality_row_);
    quality_layout_->setObjectName(QStringLiteral("navigationStatusQualityLayout"));
    quality_layout_->setContentsMargins(0, 0, 0, 0);
    quality_layout_->setSpacing(kCardGap);

    QVBoxLayout *gnssLayout = nullptr;
    gnss_card_ = createCard(
        quality_row_,
        QStringLiteral("navigationStatusGnssCard"),
        QStringLiteral("navigationStatusGnssTitle"),
        QStringLiteral("satellite"),
        &gnss_title_,
        &gnssLayout);
    auto *gnssGrid = new QGridLayout();
    gnssGrid->setContentsMargins(0, 0, 0, 0);
    gnssGrid->setHorizontalSpacing(20);
    gnssGrid->setVerticalSpacing(9);
    gnssGrid->setColumnStretch(1, 1);
    gnss_fix_ = addField(
        gnssGrid, 0, 0, gnss_card_, QStringLiteral("navigationStatusGnssFixValue"));
    satellites_ = addField(
        gnssGrid, 1, 0, gnss_card_, QStringLiteral("navigationStatusSatellitesValue"));
    horizontal_accuracy_ = addField(
        gnssGrid, 2, 0, gnss_card_, QStringLiteral("navigationStatusHorizontalAccuracyValue"));
    gnssLayout->addLayout(gnssGrid);
    quality_layout_->addWidget(gnss_card_, 1);

    QVBoxLayout *differentialLayout = nullptr;
    differential_card_ = createCard(
        quality_row_,
        QStringLiteral("navigationStatusDifferentialCard"),
        QStringLiteral("navigationStatusDifferentialTitle"),
        QStringLiteral("radar"),
        &differential_title_,
        &differentialLayout);
    auto *differentialGrid = new QGridLayout();
    differentialGrid->setContentsMargins(0, 0, 0, 0);
    differentialGrid->setHorizontalSpacing(20);
    differentialGrid->setVerticalSpacing(9);
    differentialGrid->setColumnStretch(1, 1);
    ntrip_status_ = addField(
        differentialGrid, 0, 0, differential_card_, QStringLiteral("navigationStatusNtripValue"));
    rtcm_status_ = addField(
        differentialGrid, 1, 0, differential_card_, QStringLiteral("navigationStatusRtcmValue"));
    differential_age_ = addField(
        differentialGrid, 2, 0, differential_card_, QStringLiteral("navigationStatusDifferentialAgeValue"));
    rtcm_age_ = addField(
        differentialGrid, 3, 0, differential_card_, QStringLiteral("navigationStatusRtcmAgeValue"));
    rtcm_rate_ = addField(
        differentialGrid, 4, 0, differential_card_, QStringLiteral("navigationStatusRtcmRateValue"));
    rtcm_link_loss_ = addField(
        differentialGrid, 5, 0, differential_card_, QStringLiteral("navigationStatusRtcmLinkLossValue"));
    rtcm_sky_drops_ = addField(
        differentialGrid, 6, 0, differential_card_, QStringLiteral("navigationStatusRtcmSkyDropsValue"));
    differentialLayout->addLayout(differentialGrid);
    quality_layout_->addWidget(differential_card_, 1);
    rootLayout->addWidget(quality_row_);

    empty_state_ = new QFrame(this);
    empty_state_->setObjectName(QStringLiteral("navigationStatusEmptyState"));
    empty_state_->setProperty("navigationStatusEmptyState", true);
    empty_state_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *emptyStateLayout = new QVBoxLayout(empty_state_);
    emptyStateLayout->setContentsMargins(16, 14, 16, 14);
    emptyStateLayout->setSpacing(4);
    empty_state_title_ = new QLabel(empty_state_);
    empty_state_title_->setObjectName(QStringLiteral("navigationStatusEmptyStateTitle"));
    empty_state_title_->setProperty("navigationStatusEmptyStateTitle", true);
    empty_state_detail_ = new QLabel(empty_state_);
    empty_state_detail_->setObjectName(QStringLiteral("navigationStatusEmptyStateDetail"));
    empty_state_detail_->setProperty("navigationStatusEmptyStateDetail", true);
    empty_state_detail_->setWordWrap(true);
    emptyStateLayout->addWidget(empty_state_title_);
    emptyStateLayout->addWidget(empty_state_detail_);
    rootLayout->addWidget(empty_state_);
    rootLayout->addStretch(1);

    updateTexts();
    applyAppearance();
    setSnapshot(NavigationStatusSnapshot{});
}

void NavigationStatusPanel::setBt982Mode(bool enabled)
{
    if (bt982_mode_ == enabled) return;
    bt982_mode_ = enabled;
    // On the combined page the RTK form follows the last status row, not the viewport bottom.
    setSizePolicy(QSizePolicy::Expanding, enabled ? QSizePolicy::Fixed : QSizePolicy::Preferred);
    for (auto *field : {&ins_status_, &positioning_mode_, &roll_, &pitch_})
    {
        field->name->setVisible(!enabled);
        field->value->setVisible(!enabled);
    }
    for (auto *field : {&utc_, &hdop_, &course_})
    {
        field->name->setVisible(enabled);
        field->value->setVisible(enabled);
    }
    quality_row_->setVisible(!enabled);
    // Allow the scroll content to shrink past the three-card minimum and trigger a reflow.
    details_row_->setSizePolicy(enabled ? QSizePolicy::Ignored : QSizePolicy::Preferred, QSizePolicy::Preferred);
    if (!enabled) details_row_->setMinimumWidth(0);

    // BT uses three short cards in one row. Return the same labels to EPSILON on exit.
    if (enabled)
        details_layout_->insertWidget(0, summary_card_, 1);
    else
        static_cast<QVBoxLayout *>(layout())->insertWidget(0, summary_card_);
    summary_card_->show();
    auto *summary = epsilon_status_.originalGrid;
    auto *position = longitude_.originalGrid;
    auto *attitude = heading_.originalGrid;
    auto place = [enabled](FieldWidgets& field, QGridLayout *btGrid, int btRow, int row, int col = 0) {
        auto *grid = enabled ? btGrid : field.originalGrid;
        grid->addWidget(field.name, enabled ? btRow : row, enabled ? 0 : col, Qt::AlignLeft | Qt::AlignVCenter);
        grid->addWidget(field.value, enabled ? btRow : row, enabled ? 1 : col + 1, Qt::AlignRight | Qt::AlignVCenter);
    };
    summary->setColumnStretch(3, enabled ? 0 : 1);
    place(gnss_status_, summary, 1, 0, 2);
    place(rtk_status_, summary, 3, 2, 2);
    place(differential_age_, summary, 4, 2);
    place(speed_, attitude, 0, 3);
    place(satellites_, position, 3, 1);
    for (auto *card : {summary_card_, position_card_, attitude_card_})
    {
        card->layout()->setContentsMargins(enabled ? QMargins(12, 8, 12, 8) : QMargins(16, 14, 16, 16));
        card->layout()->setSpacing(enabled ? 6 : 11);
    }
    summary->setVerticalSpacing(enabled ? 5 : 10);
    position->setVerticalSpacing(enabled ? 5 : 9);
    attitude->setVerticalSpacing(enabled ? 5 : 9);
    updateResponsiveLayout();
    updateTexts();
    setSnapshot(snapshot_);
}

void NavigationStatusPanel::setEnglish(bool english)
{
    is_english_ = english;
    updateTexts();
    setSnapshot(snapshot_);
}

void NavigationStatusPanel::setSnapshot(const NavigationStatusSnapshot& snapshot)
{
    snapshot_ = snapshot;
    const QLocale locale;
    const bool realtimeDataFresh = snapshot.epsilonDataFresh;
    const bool positionUsable = realtimeDataFresh && usablePosition(snapshot);
    const bool speedUsable = realtimeDataFresh && usableSpeed(snapshot);
    const bool attitudeUsable = realtimeDataFresh && usableAttitude(snapshot);
    const QString fixText = snapshot.gnssFixText.trimmed();
    const bool navigationDataUsable = realtimeDataFresh && snapshot.navigationDataAvailable;
    const bool fixUsable = navigationDataUsable && !fixText.isEmpty();
    const bool satellitesUsable = realtimeDataFresh && (bt982_mode_ || snapshot.gnssQualityAvailable) &&
        snapshot.satelliteCount >= 0 && (!bt982_mode_ || snapshot.satelliteCount <= 99);
    const bool hdopUsable = bt982_mode_ && realtimeDataFresh && std::isfinite(snapshot.hdop) &&
        snapshot.hdop > 0 && snapshot.hdop < 9999;
    const bool courseUsable = bt982_mode_ && realtimeDataFresh && std::isfinite(snapshot.courseDeg) &&
        snapshot.courseDeg >= 0 && snapshot.courseDeg < 360;
    const bool accuracyUsable = realtimeDataFresh && snapshot.gnssQualityAvailable &&
        std::isfinite(snapshot.horizontalAccuracyM) && snapshot.horizontalAccuracyM >= 0.0;
    const QString ntripText = snapshot.ntripStatusText.trimmed();
    const QString rtcmText = snapshot.rtcmStatusText.trimmed();
    const bool differentialAgeUsable = realtimeDataFresh &&
        std::isfinite(snapshot.differentialAgeS) && snapshot.differentialAgeS >= 0.0;
    const bool differentialUsable = differentialAgeUsable ||
        (snapshot.differentialAvailable && (!ntripText.isEmpty() || !rtcmText.isEmpty()));

    applyStatusLabel(
        epsilon_status_.value,
        snapshot.epsilonConfigurationPaused
            ? (is_english_ ? QStringLiteral("Configuring · Paused") : QStringLiteral("配置中 · 导航暂停"))
            : (snapshot.epsilonOnline && realtimeDataFresh)
            ? (is_english_ ? QStringLiteral("● Online") : QStringLiteral("● 在线"))
            : (is_english_ ? QStringLiteral("○ Offline") : QStringLiteral("○ 离线")),
        (snapshot.epsilonOnline && realtimeDataFresh) ? QStringLiteral("healthy") : QStringLiteral("inactive"));
    applyStatusLabel(
        gnss_status_.value,
        fixUsable ? fixText : unavailableText(),
        fixUsable && (snapshot.gnssFixCode < 0 || isUsableGnssFixCode(snapshot.gnssFixCode))
            ? QStringLiteral("healthy") : QStringLiteral("inactive"));
    applyStatusLabel(ins_status_.value,
        attitudeUsable ? (is_english_ ? QStringLiteral("● Available") : QStringLiteral("● 可用")) : unavailableText(),
        attitudeUsable ? QStringLiteral("healthy") : QStringLiteral("inactive"));
    applyValueLabel(
        positioning_mode_.value,
        positioningStatusText(snapshot, positionUsable, fixUsable, is_english_, unavailableText()));

    QString freshnessText = unavailableText();
    if (snapshot.epsilonDataFresh)
    {
        freshnessText = is_english_ ? QStringLiteral("● Fresh") : QStringLiteral("● 新鲜");
        if (snapshot.epsilonDataAgeMs >= 0)
        {
            freshnessText += QStringLiteral(" (%1 ms)").arg(snapshot.epsilonDataAgeMs);
        }
    }
    applyStatusLabel(
        data_freshness_.value,
        freshnessText,
        snapshot.epsilonDataFresh ? QStringLiteral("healthy") : QStringLiteral("inactive"));
    applyStatusLabel(
        rtk_status_.value,
        snapshot.rtkServiceRunning
            ? (is_english_ ? QStringLiteral("● Running") : QStringLiteral("● 运行中"))
            : (is_english_ ? QStringLiteral("○ Stopped") : QStringLiteral("○ 未启动")),
        snapshot.rtkServiceRunning ? QStringLiteral("active") : QStringLiteral("inactive"));

    QString positionTitle = is_english_ ? QStringLiteral("Position") : QStringLiteral("位置");
    if (positionUsable && snapshot.positionSource == NavigationStatusSnapshot::PositionSource::Ins)
        positionTitle += is_english_ ? QStringLiteral(" · Fused INS") : QStringLiteral(" · INS 融合定位");
    else if (positionUsable && snapshot.positionSource == NavigationStatusSnapshot::PositionSource::RawGnss)
        positionTitle += is_english_ ? QStringLiteral(" · Raw GNSS") : QStringLiteral(" · GNSS 原始定位");
    position_title_->setText(positionTitle);
    applyValueLabel(longitude_.value, positionUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.longitudeDeg, 'f', 8))
        : unavailableText());
    applyValueLabel(latitude_.value, positionUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.latitudeDeg, 'f', 8))
        : unavailableText());
    applyValueLabel(height_.value, realtimeDataFresh && snapshot.positionAvailable && std::isfinite(snapshot.heightM)
        ? QStringLiteral("%1 m").arg(locale.toString(snapshot.heightM, 'f', 3))
        : unavailableText());
    applyValueLabel(speed_.value, speedUsable
        ? QStringLiteral("%1 m/s").arg(locale.toString(snapshot.speedMps, 'f', 3))
        : unavailableText());

    applyValueLabel(roll_.value, attitudeUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.rollDeg, 'f', 2))
        : unavailableText());
    applyValueLabel(pitch_.value, attitudeUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.pitchDeg, 'f', 2))
        : unavailableText());
    const bool headingUsable = bt982_mode_ ? realtimeDataFresh && snapshot.trueHeadingAvailable &&
        std::isfinite(snapshot.headingDeg) && snapshot.headingDeg >= 0 && snapshot.headingDeg < 360 : attitudeUsable;
    applyValueLabel(utc_.value, realtimeDataFresh && !snapshot.gnssUtc.isEmpty() ? snapshot.gnssUtc : unavailableText());
    applyValueLabel(heading_.value, headingUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.headingDeg, 'f', 2))
        : unavailableText());

    applyValueLabel(gnss_fix_.value, fixUsable ? fixText : unavailableText());
    applyValueLabel(satellites_.value, satellitesUsable
        ? locale.toString(snapshot.satelliteCount)
        : unavailableText());
    applyValueLabel(hdop_.value, hdopUsable ? locale.toString(snapshot.hdop, 'f', 2) : unavailableText());
    applyValueLabel(course_.value, courseUsable
        ? QStringLiteral("%1°").arg(locale.toString(snapshot.courseDeg, 'f', 2)) : unavailableText());
    applyValueLabel(horizontal_accuracy_.value, accuracyUsable
        ? QStringLiteral("%1 m").arg(locale.toString(snapshot.horizontalAccuracyM, 'f', 3))
        : unavailableText());

    applyValueLabel(ntrip_status_.value,
                    snapshot.differentialAvailable && !ntripText.isEmpty()
                        ? ntripText : unavailableText());
    using Devices::RtcmHealth;
    const auto& rtcm = snapshot.rtcm;
    QString rtcmHealthText, rtcmKind = QStringLiteral("inactive");
    switch (rtcm.health)
    {
    case RtcmHealth::Normal:
        rtcmHealthText = is_english_ ? QStringLiteral("● Normal") : QStringLiteral("● 正常");
        rtcmKind = QStringLiteral("healthy"); break;
    case RtcmHealth::Warning:
        rtcmHealthText = is_english_ ? QStringLiteral("● Unstable") : QStringLiteral("● 不稳定");
        rtcmKind = QStringLiteral("warning"); break;
    case RtcmHealth::Delayed:
        rtcmHealthText = is_english_ ? QStringLiteral("● Delayed") : QStringLiteral("● 严重延迟");
        rtcmKind = QStringLiteral("warning"); break;
    case RtcmHealth::Interrupted:
        rtcmHealthText = is_english_ ? QStringLiteral("● Interrupted") : QStringLiteral("● 中断");
        rtcmKind = QStringLiteral("critical"); break;
    case RtcmHealth::LinkDisconnected:
        rtcmHealthText = is_english_ ? QStringLiteral("● Link disconnected") : QStringLiteral("● 链路断开");
        rtcmKind = QStringLiteral("critical"); break;
    case RtcmHealth::Waiting:
        rtcmHealthText = is_english_ ? QStringLiteral("Waiting") : QStringLiteral("未收到"); break;
    case RtcmHealth::StatusUnavailable:
        rtcmHealthText = is_english_ ? QStringLiteral("Status unavailable") : QStringLiteral("状态不可用"); break;
    case RtcmHealth::Local:
        rtcmHealthText = is_english_ ? QStringLiteral("Local output") : QStringLiteral("本地输出"); break;
    case RtcmHealth::Disabled:
        rtcmHealthText = is_english_ ? QStringLiteral("Disabled") : QStringLiteral("未启用"); break;
    }
    applyStatusLabel(rtcm_status_.value, rtcmHealthText, rtcmKind);
    applyValueLabel(rtcm_age_.value, !rtcm.remote ? QStringLiteral("—")
        : !rtcm.available ? QStringLiteral("—")
        : rtcm.ageMs < 0 ? (is_english_ ? QStringLiteral("Never received") : QStringLiteral("未收到"))
        : rtcm.ageMs < 1000 ? QStringLiteral("%1 ms").arg(rtcm.ageMs)
        : QStringLiteral("%1 s").arg(locale.toString(rtcm.ageMs / 1000.0, 'f', 1)));
    applyValueLabel(rtcm_rate_.value, !rtcm.remote || !rtcm.available ? QStringLiteral("—")
        : rtcm.bytesPerSecond >= 1000.0
            ? QStringLiteral("%1 kB/s").arg(locale.toString(rtcm.bytesPerSecond / 1000.0, 'f', 1))
            : QStringLiteral("%1 B/s").arg(locale.toString(rtcm.bytesPerSecond, 'f', 0)));
    applyValueLabel(rtcm_link_loss_.value, rtcm.remote && rtcm.lossAvailable
        ? QStringLiteral("%1%").arg(locale.toString(rtcm.lossPercent, 'f', 1)) : QStringLiteral("—"));
    applyValueLabel(rtcm_sky_drops_.value, rtcm.remote && rtcm.available
        ? locale.toString(rtcm.droppedChunks) : QStringLiteral("—"));
    rtcm_link_loss_.value->setToolTip(is_english_
        ? QStringLiteral("Last 10 s; missing RTCM telemetry frames between observed frames. Received: %1; lost: %2.")
            .arg(rtcm.linkFramesReceived).arg(rtcm.linkFramesLost)
        : QStringLiteral("最近 10 秒；已观测帧之间缺失的 RTCM 数传帧。已接收：%1；丢失：%2。")
            .arg(rtcm.linkFramesReceived).arg(rtcm.linkFramesLost));
    rtcm_sky_drops_.value->setToolTip(is_english_
        ? QStringLiteral("Sky local forwarding drops: %1 chunks / %2 B. Received: %3 chunks / %4 B.")
            .arg(rtcm.droppedChunks).arg(rtcm.droppedBytes).arg(rtcm.receivedChunks).arg(rtcm.receivedBytes)
        : QStringLiteral("天空端本地转发丢弃：%1 chunks / %2 B。已接收：%3 chunks / %4 B。")
            .arg(rtcm.droppedChunks).arg(rtcm.droppedBytes).arg(rtcm.receivedChunks).arg(rtcm.receivedBytes));
    applyValueLabel(differential_age_.value, differentialAgeUsable
        ? QStringLiteral("%1 s").arg(locale.toString(snapshot.differentialAgeS, 'f', 1))
        : unavailableText());

    const bool anyFieldDataUsable = positionUsable || headingUsable || fixUsable ||
        speedUsable || satellitesUsable || hdopUsable || courseUsable || differentialAgeUsable ||
        (bt982_mode_ ? realtimeDataFresh && !snapshot.gnssUtc.isEmpty() : accuracyUsable || differentialUsable);
    empty_state_->setVisible(!anyFieldDataUsable);
    if (bt982_mode_) updateResponsiveLayout();
    scheduleShadowUpdate();
}

const NavigationStatusSnapshot& NavigationStatusPanel::snapshot() const
{
    return snapshot_;
}

void NavigationStatusPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event &&
        (event->type() == QEvent::ApplicationPaletteChange ||
         event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
    {
        QTimer::singleShot(0, this, [this]() { applyAppearance(); });
    }
}

void NavigationStatusPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateResponsiveLayout();
}

QFrame *NavigationStatusPanel::createCard(
    QWidget *parent,
    const QString& objectName,
    const QString& titleObjectName,
    const QString& iconName,
    QLabel **titleOut,
    QVBoxLayout **layoutOut)
{
    auto *card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("navigationStatusCard", true);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    VaporView::configureTopLevelCard(card);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 16);
    layout->setSpacing(11);
    QLabel *title = createSectionTitle(card, titleObjectName);
    auto *heading = new QHBoxLayout();
    heading->setSpacing(6);
    auto *icon = new QLabel(card);
    icon->setObjectName(QStringLiteral("sectionTitleIcon"));
    icon->setProperty("navigationIconName", iconName);
    // The RTK host refreshes descendant section icons on resize too.
    icon->setProperty("_vv_section_title_icon_name", iconName);
    icon->setFixedSize(18, 18);
    heading->addWidget(icon);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    heading->addWidget(title, 1);
    layout->addLayout(heading);
    if (titleOut)
    {
        *titleOut = title;
    }
    if (layoutOut)
    {
        *layoutOut = layout;
    }
    return card;
}

NavigationStatusPanel::FieldWidgets NavigationStatusPanel::addField(
    QGridLayout *layout,
    int row,
    int column,
    QWidget *parent,
    const QString& valueObjectName)
{
    FieldWidgets field;
    field.originalGrid = layout;
    field.name = new QLabel(parent);
    field.name->setProperty("navigationStatusFieldName", true);
    field.name->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    field.name->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    layout->addWidget(field.name, row, column, Qt::AlignLeft | Qt::AlignVCenter);

    field.value = new QLabel(QStringLiteral("--"), parent);
    field.value->setObjectName(valueObjectName);
    field.value->setProperty("navigationStatusValue", true);
    field.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    field.value->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(field.value, row, column + 1, Qt::AlignRight | Qt::AlignVCenter);
    return field;
}

void NavigationStatusPanel::updateTexts()
{
    const QString pageName = is_english_
        ? QStringLiteral("Combination Navigation Status")
        : QStringLiteral("组合导航状态");
    setAccessibleName(pageName);

    summary_title_->setText(is_english_ ? QStringLiteral("Status Overview") : QStringLiteral("状态总览"));
    attitude_title_->setText(is_english_ ? QStringLiteral("Attitude") : QStringLiteral("姿态"));
    gnss_title_->setText(is_english_ ? QStringLiteral("GNSS Quality") : QStringLiteral("GNSS 质量"));
    differential_title_->setText(is_english_ ? QStringLiteral("RTCM Corrections") : QStringLiteral("RTCM 差分"));
    empty_state_title_->setText(is_english_
        ? QStringLiteral("No confirmed field-level navigation data")
        : QStringLiteral("暂无可确认的字段级导航数据"));
    empty_state_detail_->setText(is_english_
        ? QStringLiteral("Position, attitude, and GNSS quality stay at -- until their validity and freshness are confirmed.")
        : QStringLiteral("字段有效性与新鲜度确认前，位置、姿态与 GNSS 质量均保持为 --。"));

    epsilon_status_.name->setText(is_english_ ? QStringLiteral("Navigation") : QStringLiteral("组合导航"));
    gnss_status_.name->setText(QStringLiteral("GNSS"));
    ins_status_.name->setText(QStringLiteral("INS"));
    positioning_mode_.name->setText(is_english_ ? QStringLiteral("Positioning Status") : QStringLiteral("定位状态"));
    data_freshness_.name->setText(is_english_ ? QStringLiteral("Data") : QStringLiteral("数据"));
    rtk_status_.name->setText(is_english_ ? QStringLiteral("RTK Service") : QStringLiteral("RTK 服务"));
    longitude_.name->setText(is_english_ ? QStringLiteral("Longitude") : QStringLiteral("经度"));
    latitude_.name->setText(is_english_ ? QStringLiteral("Latitude") : QStringLiteral("纬度"));
    height_.name->setText(is_english_ ? QStringLiteral("Height") : QStringLiteral("高度"));
    speed_.name->setText(is_english_ ? QStringLiteral("Speed") : QStringLiteral("速度"));
    roll_.name->setText(QStringLiteral("Roll"));
    pitch_.name->setText(QStringLiteral("Pitch"));
    heading_.name->setText(QStringLiteral("Heading"));
    gnss_fix_.name->setText(is_english_ ? QStringLiteral("Fix") : QStringLiteral("定位类型"));
    satellites_.name->setText(is_english_ ? QStringLiteral("Satellites") : QStringLiteral("卫星数"));
    horizontal_accuracy_.name->setText(is_english_ ? QStringLiteral("H. Accuracy") : QStringLiteral("水平精度"));
    ntrip_status_.name->setText(QStringLiteral("NTRIP"));
    rtcm_status_.name->setText(QStringLiteral("RTCM"));
    differential_age_.name->setText(is_english_ ? QStringLiteral("Age") : QStringLiteral("差分龄期"));
    rtcm_age_.name->setText(is_english_ ? QStringLiteral("Last data") : QStringLiteral("最近数据"));
    rtcm_rate_.name->setText(is_english_ ? QStringLiteral("Receive rate") : QStringLiteral("接收速率"));
    rtcm_link_loss_.name->setText(is_english_ ? QStringLiteral("Link loss (10 s)") : QStringLiteral("天地链路丢失"));
    rtcm_sky_drops_.name->setText(is_english_ ? QStringLiteral("Sky local drops") : QStringLiteral("天空端丢弃"));

    hdop_.name->setText(QStringLiteral("HDOP"));
    course_.name->setText(is_english_ ? QStringLiteral("Course over ground") : QStringLiteral("地面航迹角"));
    utc_.name->setText(QStringLiteral("UTC"));
    if (bt982_mode_)
    {
        empty_state_title_->setText(is_english_ ? QStringLiteral("Waiting for BT982-K2 data")
                                                : QStringLiteral("等待 BT982-K2 导航数据"));
        epsilon_status_.name->setText(QStringLiteral("BT982-K2"));
        gnss_status_.name->setText(is_english_ ? QStringLiteral("GNSS fix") : QStringLiteral("定位解"));
        attitude_title_->setText(is_english_ ? QStringLiteral("Heading and time") : QStringLiteral("航向与时间"));
        speed_.name->setText(is_english_ ? QStringLiteral("Ground speed") : QStringLiteral("地速"));
        differential_age_.name->setText(is_english_ ? QStringLiteral("Diff. age") : QStringLiteral("差分龄期"));
        heading_.name->setText(is_english_ ? QStringLiteral("True heading") : QStringLiteral("双天线真航向"));
        empty_state_detail_->setText(is_english_
            ? QStringLiteral("Waiting for GGA / RMC position or THS / HEADINGA true heading.")
            : QStringLiteral("等待 GGA / RMC 定位报文或 THS / HEADINGA 真航向报文。"));
    }
    const std::array<FieldWidgets *, 26> fields{{
        &hdop_, &course_,
        &epsilon_status_, &gnss_status_, &ins_status_, &positioning_mode_,
        &data_freshness_, &rtk_status_, &longitude_, &latitude_, &height_, &speed_,
        &utc_, &roll_, &pitch_, &heading_, &gnss_fix_, &satellites_, &horizontal_accuracy_,
        &ntrip_status_, &rtcm_status_, &differential_age_,
        &rtcm_age_, &rtcm_rate_, &rtcm_link_loss_, &rtcm_sky_drops_,
    }};
    for (FieldWidgets *field : fields)
    {
        const QString accessibleName = QStringLiteral("%1 %2").arg(pageName, field->name->text());
        field->name->setAccessibleName(accessibleName);
        field->value->setAccessibleName(accessibleName);
    }
}

void NavigationStatusPanel::applyAppearance()
{
    const bool dark = VaporView::isDarkThemeEnabled();
    const QColor color = dark ? VaporView::appThemeColor(VaporView::AppThemeColor::TextTitle, dark) : QColor(Qt::black);
    for (auto *icon : findChildren<QLabel *>(QStringLiteral("sectionTitleIcon")))
    {
        const auto graphic = VaporView::Ground::MainSupport::createLucideIcon(icon->property("navigationIconName").toString(), color);
        icon->setPixmap(graphic.pixmap(icon->size(), icon->devicePixelRatioF()));
    }
    const QString style = QStringLiteral(
        "QWidget#navigationStatusPanel, QWidget#navigationStatusDetailsRow, "
        "QWidget#navigationStatusQualityRow { background-color: @vv-window; border: none; }"
        "QFrame[navigationStatusCard=\"true\"] { background-color: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 12px; }"
        "QLabel[navigationStatusSectionTitle=\"true\"] { color: @vv-text-strong; font-weight: 600; }"
        "QLabel[navigationStatusFieldName=\"true\"] { color: @vv-text-secondary; font-weight: 500; }"
        "QLabel[navigationStatusValue=\"true\"] { color: @vv-text-strong; font-weight: 600; }"
        "QFrame[navigationStatusEmptyState=\"true\"] { background-color: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
        "QLabel[navigationStatusEmptyStateTitle=\"true\"] { color: @vv-text-strong; font-weight: 600; }"
        "QLabel[navigationStatusEmptyStateDetail=\"true\"] { color: @vv-text-muted; font-weight: 400; }"
        "QLabel[navigationStatusKind=\"healthy\"] { color: @vv-hd-ok; }"
        "QLabel[navigationStatusKind=\"active\"] { color: @vv-primary; }"
        "QLabel[navigationStatusKind=\"warning\"] { color: @vv-warning; }"
        "QLabel[navigationStatusKind=\"critical\"] { color: @vv-danger; }"
        "QLabel[navigationStatusKind=\"inactive\"] { color: @vv-text-muted; }");
    const QString resolvedStyle =
        VaporView::applyAppThemeTokens(style, VaporView::isDarkThemeEnabled());
    if (styleSheet() != resolvedStyle)
    {
        setStyleSheet(resolvedStyle);
    }
    scheduleShadowUpdate();
}

void NavigationStatusPanel::applyStatusLabel(
    QLabel *label,
    const QString& text,
    const QString& kind)
{
    if (!label)
    {
        return;
    }
    const bool propertyChanged = label->property("navigationStatusKind").toString() != kind;
    label->setText(text);
    if (!propertyChanged)
    {
        return;
    }
    label->setProperty("navigationStatusKind", kind);
    if (label->style())
    {
        label->style()->unpolish(label);
        label->style()->polish(label);
    }
    label->update();
}

void NavigationStatusPanel::applyValueLabel(QLabel *label, const QString& text)
{
    applyStatusLabel(label, text, QStringLiteral("normal"));
}

void NavigationStatusPanel::updateResponsiveLayout()
{
    int rowWidth = kCompactWidth;
    if (bt982_mode_)
    {
        const int summary = summary_card_->minimumSizeHint().width();
        const int position = position_card_->minimumSizeHint().width();
        const int attitude = attitude_card_->minimumSizeHint().width();
        const int minimum = std::max({summary, position, attitude});
        if (details_row_->minimumWidth() != minimum) details_row_->setMinimumWidth(minimum);
        rowWidth = summary + position + attitude + 2 * kCardGap;
    }
    const QBoxLayout::Direction direction =
        width() < rowWidth ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (details_layout_->direction() != direction)
    {
        details_layout_->setDirection(direction);
    }
    if (quality_layout_->direction() != direction)
    {
        quality_layout_->setDirection(direction);
    }
}

void NavigationStatusPanel::scheduleShadowUpdate()
{
    QTimer::singleShot(0, this, [this]() {
        VaporView::updateTopLevelCardShadows(this);
    });
}

QString NavigationStatusPanel::unavailableText() const
{
    return QStringLiteral("--");
}

} // namespace VaporView::Ground::Navigation
