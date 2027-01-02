#include <QMap>
#include "ground/devices/DeviceRatePolicy.h"
#include "ground/navigation/EpsilonConfigPanel.h"
#include "shared/theme/AppTheme.h"
#include "test_ui_helpers.h"
#include "test_settings_sandbox.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QStackedWidget>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QGridLayout>
#include <QSet>
#include <QScreen>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <vector>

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

QList<QComboBox *> packetRateCombos(
    VaporView::Ground::Navigation::EpsilonConfigPanel& panel)
{
    QList<QComboBox *> result;
    for (QComboBox *combo : panel.findChildren<QComboBox *>())
    {
        if (combo && combo->property("epsilonPacketId").isValid())
        {
            result.append(combo);
        }
    }
    return result;
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    if(app.arguments().value(1)=="--dpi-check")
        require(std::abs(app.primaryScreen()->devicePixelRatio()-app.arguments().value(2).toDouble())<0.02,
                "EPSILON rendering uses the requested actual DPI");
    using VaporView::Ground::Navigation::EpsilonConfigPanel;
    using namespace VaporView::Ground::DeviceRates;

    EpsilonConfigPanel panel;
    panel.resize(1100, 420);
    panel.show();
    VaporViewTest::processEventsFor(60);

    int sectionCardCount = 0;
    auto *communicationPage = panel.findChild<QWidget *>(QStringLiteral("epsilonCommunicationPage"));
    require(communicationPage != nullptr, "communication page exists");
    for (QFrame *card : communicationPage->findChildren<QFrame *>())
    {
        if (card->property("epsilonConfigCard").toBool() &&
            !card->property("epsilonParameterCard").toBool())
        {
            ++sectionCardCount;
        }
    }
    require(panel.findChild<QFrame *>(QStringLiteral("epsilonStatusCard")) != nullptr &&
                panel.findChild<QFrame *>(QStringLiteral("epsilonLivePacketRateCard")) != nullptr &&
                panel.findChild<QFrame *>(QStringLiteral("epsilonOutputCard")) != nullptr &&
                panel.findChild<QFrame *>(QStringLiteral("epsilonDeviceSettingsCard")) != nullptr &&
                sectionCardCount == 4,
            "panel exposes the summary, live-rate, output, and device-settings cards");
    require(panel.findChild<QWidget *>(QStringLiteral("epsilonActionsContainer")) != nullptr,
            "panel keeps a separate primary action container");
    auto *outputCard = panel.findChild<QFrame *>(QStringLiteral("epsilonOutputCard"));
    auto *outputTitleBar = outputCard
        ? outputCard->findChild<QWidget *>(QStringLiteral("sectionTitleBar"))
        : nullptr;
    auto *hintLabel = panel.findChild<QLabel *>(QStringLiteral("epsilonConfigHint"));
    auto *recommendedButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonRecommendedConfigButton"));
    require(outputTitleBar != nullptr && hintLabel != nullptr && recommendedButton != nullptr &&
                outputTitleBar->isAncestorOf(hintLabel) && outputTitleBar->isAncestorOf(recommendedButton) &&
                panel.findChild<QFrame *>(QStringLiteral("epsilonStatusCard"))->findChild<QLabel *>(
                    QStringLiteral("epsilonConfigHint")) == nullptr,
            "packet-rate hint and recommended action live in the packet communication title bar");
    require(hintLabel->isVisible() && !hintLabel->text().isEmpty() && hintLabel->width() > 0,
            "packet-rate hint remains visible beside the title-bar action");
    const QRect recommendedGeometry(recommendedButton->mapTo(outputTitleBar, QPoint(0, 0)),
                                    recommendedButton->size());
    require(recommendedButton->height() <= outputTitleBar->height() - 8 &&
                recommendedGeometry.top() >= 4 &&
                recommendedGeometry.bottom() <= outputTitleBar->height() - 5 &&
                outputTitleBar->rect().contains(recommendedGeometry),
            "recommended action fits fully inside the title bar");
    const QString panelStyle = panel.styleSheet();
    require(panel.testAttribute(Qt::WA_StyledBackground) &&
                panelStyle.contains(QStringLiteral(
                    "QFrame#epsilonSectionCard { background-color:")) &&
                panelStyle.contains(QStringLiteral(
                    "QWidget[epsilonConfigCardBody=\"true\"] { background-color:")) &&
                panelStyle.contains(QStringLiteral(
                    "QPushButton#epsilonRecommendedConfigButton { min-height: 28px; max-height: 28px;")) &&
                !panelStyle.contains(QStringLiteral("QFrame#epsilonSectionCard { background-color: transparent")),
            "panel root, card bodies, and action footer resolve to the shared theme surfaces");
    for (QWidget *body : panel.findChildren<QWidget *>())
    {
        if (body->property("epsilonConfigCardBody").toBool())
        {
            require(body->testAttribute(Qt::WA_StyledBackground),
                    "each EPSILON card body paints its raised theme surface");
        }
    }

    const auto &options = epsilonPacketConfigOptions();
    const QList<QComboBox *> combos = packetRateCombos(panel);
    require(options.size() == 12, "EPSILON policy exposes 12 packet options including PPK");
    require(combos.size() == 12, "panel exposes all 12 packet-rate controls");
    auto *rtcmDevicePortCombo = panel.findChild<QComboBox *>(QStringLiteral("epsilonRtcmDevicePortCombo"));
    require(rtcmDevicePortCombo != nullptr &&
                rtcmDevicePortCombo->property("epsilonRtcmDevicePortControl").toBool() &&
                !rtcmDevicePortCombo->property("epsilonPacketId").isValid(),
            "RTCM input port selector lives in the device settings card, not the packet-rate grid");
    VaporViewTest::requireComboPopupStyled(rtcmDevicePortCombo,
                                           "EPSILON RTCM input selector has the shared popup highlight",
                                           require);
    require(rtcmDevicePortCombo->count() == 4 &&
                rtcmDevicePortCombo->itemData(0).toInt() == 2 &&
                rtcmDevicePortCombo->itemText(0).contains(QStringLiteral("（默认）")) &&
                rtcmDevicePortCombo->itemData(3).toInt() == 5 &&
                panel.rtcmDevicePortIndex() == 2,
            "RTCM input selector exposes COMM2-COMM5 with COMM2 as the default");
    for (QComboBox *combo : combos)
    {
        VaporViewTest::requireComboPopupStyled(combo,
                                               "EPSILON packet-rate selector has the shared popup highlight",
                                               require);
    }
    panel.setRtcmDevicePortIndex(3);
    require(panel.rtcmDevicePortIndex() == 3,
            "RTCM input selector setter and getter preserve the selected device port");

    struct PacketGroupExpectation
    {
        const char *objectName;
        const char *title;
        std::set<uint8_t> packetIds;
    };
    const std::vector<PacketGroupExpectation> packetGroups = {
        {"epsilonPacketGroupSystemDiagnostics", "系统与诊断", {0x50, 0x53}},
        {"epsilonPacketGroupAttitudeRepresentation", "姿态表示", {0x63, 0x64}},
        {"epsilonPacketGroupInertialFusion", "惯导与融合", {0x40, 0x41, 0x42}},
        {"epsilonPacketGroupGnssPosition", "GNSS 与位置", {0x59, 0x5A, 0x5C, 0x5D, 0x77}},
    };
    for (int groupIndex = 0; groupIndex < static_cast<int>(packetGroups.size()); ++groupIndex)
    {
        const PacketGroupExpectation& group = packetGroups.at(groupIndex);
        auto *groupLabel = panel.findChild<QLabel *>(QString::fromLatin1(group.objectName));
        require(groupLabel != nullptr && groupLabel->text() == QString::fromUtf8(group.title) &&
                    groupLabel->property("epsilonPacketGroupHeader").toBool() &&
                    groupLabel->accessibleName() == groupLabel->text(),
                "EPSILON packet group header is visible, named, and accessible");
    }

    require(outputCard != nullptr, "EPSILON output card exists for packet group geometry");
    std::vector<QRect> groupRects(packetGroups.size());
    std::vector<int> groupFieldBottoms(packetGroups.size(), -1);
    std::vector<std::map<std::pair<int, int>, QRect>> groupFieldCells(packetGroups.size());
    std::map<int, int> inputColumnLefts;
    for (int groupIndex = 0; groupIndex < static_cast<int>(packetGroups.size()); ++groupIndex)
    {
        const PacketGroupExpectation& group = packetGroups.at(groupIndex);
        auto *groupLabel = panel.findChild<QLabel *>(QString::fromLatin1(group.objectName));
        const QRect groupRect(groupLabel->mapTo(outputCard, QPoint(0, 0)), groupLabel->size());
        groupRects.at(groupIndex) = groupRect;
        int firstPacketTop = std::numeric_limits<int>::max();
        for (QComboBox *combo : combos)
        {
            const auto packetId = static_cast<uint8_t>(combo->property("epsilonPacketId").toUInt());
            if (combo->property("epsilonPacketGroup").toInt() != groupIndex)
            {
                continue;
            }
            const QRect comboRect(combo->mapTo(outputCard, QPoint(0, 0)), combo->size());
            const int visualColumn = combo->property("epsilonPacketGridColumn").toInt();
            const auto [columnLeft, inserted] = inputColumnLefts.emplace(visualColumn, comboRect.left());
            if (!inserted)
            {
                require(std::abs(columnLeft->second - comboRect.left()) <= 2,
                        "wide packet-rate input controls align within each visual column");
            }
            firstPacketTop = std::min(firstPacketTop, comboRect.top());
            groupFieldBottoms.at(groupIndex) = std::max(groupFieldBottoms.at(groupIndex), comboRect.bottom());
            const int groupFieldRow = combo->property("epsilonPacketGroupFieldRow").toInt();
            const int groupFieldColumn = combo->property("epsilonPacketGroupFieldColumn").toInt();
            require(groupFieldRow >= 0 && groupFieldColumn >= 0 && groupFieldColumn <= 1,
                    "wide packet-rate controls expose compact in-group row and column positions");
            require(groupFieldCells.at(groupIndex)
                        .emplace(std::make_pair(groupFieldRow, groupFieldColumn), comboRect)
                        .second,
                    "wide packet-rate controls occupy unique in-group grid cells");
            require(group.packetIds.find(packetId) != group.packetIds.end(),
                    "packet group geometry contains only its assigned packet controls");
        }
        require(firstPacketTop > groupRect.bottom(),
                "EPSILON packet group header precedes its fields");
    }
    for (int groupIndex = 0; groupIndex < static_cast<int>(packetGroups.size()); ++groupIndex)
    {
        const auto& cells = groupFieldCells.at(groupIndex);
        const int expectedRows = (static_cast<int>(packetGroups.at(groupIndex).packetIds.size()) + 1) / 2;
        require(static_cast<int>(cells.size()) == static_cast<int>(packetGroups.at(groupIndex).packetIds.size()),
                "wide packet group keeps every assigned packet in its compact subgrid");
        for (int row = 0; row < expectedRows; ++row)
        {
            const auto left = cells.find(std::make_pair(row, 0));
            require(left != cells.end(), "wide packet group fills the left cell of each internal row");
            const auto right = cells.find(std::make_pair(row, 1));
            if (right != cells.end())
            {
                require(right->second.left() > left->second.right(),
                        "wide packet group places two fields side-by-side inside the category");
                require(std::abs(right->second.top() - left->second.top()) <= 2,
                        "wide packet group aligns paired internal fields on the same row");
            }
            if (row > 0)
            {
                const auto previous = cells.find(std::make_pair(row - 1, 0));
                require(previous != cells.end() && left->second.top() > previous->second.bottom(),
                        "wide packet group wraps internal fields onto a second row");
            }
        }
    }
    require(std::abs(groupRects.at(0).top() - groupRects.at(1).top()) <= 2 &&
                groupRects.at(1).left() > groupRects.at(0).right(),
            "wide EPSILON packet groups place system/diagnostics and attitude representation on the first row");
    require(std::abs(groupRects.at(2).top() - groupRects.at(3).top()) <= 2 &&
                groupRects.at(3).left() > groupRects.at(2).right(),
            "wide EPSILON packet groups place inertial/fusion and GNSS/position on the second row");
    require(groupRects.at(2).top() > std::max(groupFieldBottoms.at(0), groupFieldBottoms.at(1)) &&
                std::abs(groupRects.at(0).left() - groupRects.at(2).left()) <= 2 &&
                std::abs(groupRects.at(1).left() - groupRects.at(3).left()) <= 2,
            "wide EPSILON packet group columns align as a two-by-two layout");

    QSet<int> wideColumns;
    for (QComboBox *combo : combos)
    {
        wideColumns.insert(combo->property("epsilonPacketGridColumn").toInt());
    }
    require(wideColumns == QSet<int>{0, 1, 2, 3},
            "wide panel lays packet-rate fields out in four compact visual columns");

    std::set<uint8_t> packetIds;
    std::set<QString> objectNames;
    for (QComboBox *combo : combos)
    {
        const auto packetId = static_cast<uint8_t>(combo->property("epsilonPacketId").toUInt());
        const auto optionIt = std::find_if(options.begin(), options.end(), [packetId](const auto& option) {
            return option.packet_id == packetId;
        });
        require(optionIt != options.end(), "packet-rate control maps to a policy option");
        require(packetIds.insert(packetId).second, "packet-rate control packet id is unique");
        require(combo->count() == static_cast<int>(optionIt->supported_rates_hz.size()),
                "packet-rate control preserves every supported rate");
        for (int i = 0; i < combo->count(); ++i)
        {
            require(combo->itemData(i).toInt() == optionIt->supported_rates_hz.at(i),
                    "packet-rate control preserves supported rate order and value");
        }
        require(!combo->objectName().isEmpty() && objectNames.insert(combo->objectName()).second,
                "packet-rate control objectName is non-empty and unique");
        require(!combo->accessibleName().isEmpty(), "packet-rate control has accessibleName");
        require(combo->focusPolicy() == Qt::TabFocus, "packet-rate control uses TabFocus");
        const int groupIndex = combo->property("epsilonPacketGroup").toInt();
        require(groupIndex >= 0 && groupIndex < static_cast<int>(packetGroups.size()) &&
                    packetGroups.at(groupIndex).packetIds.find(packetId) !=
                        packetGroups.at(groupIndex).packetIds.end(),
                "packet-rate control belongs to its documented output category");
    }

    const std::map<uint8_t, int> defaults = defaultEpsilonPacketRates();
    panel.setPacketRates(defaults);
    panel.setAvailable(true, true);
    require(hintLabel->text().contains(QStringLiteral("重启 EPSILON")) && panel.packetRates().at(0x77) == 0,
            "FPGA output defaults to PPK off with an explicit restart reminder");
    panel.setAvailable(true);
    require(!hintLabel->text().contains(QStringLiteral("重启 EPSILON")), "direct mode restores its own apply instructions");
    require(panel.packetRates() == defaults, "semantic packet-rate setter and getter preserve all 12 values");
    VaporView::EpsilonData liveData;
    liveData.valid = true;
    liveData.imu_packet_rate_hz = 250.0;
    liveData.ahrs_packet_rate_hz = 50.0;
    liveData.insgps_packet_rate_hz = 100.0;
    liveData.sys_state_packet_rate_hz = 100.0;
    liveData.raw_gnss_packet_rate_hz = 10.0;
    liveData.satellite_packet_rate_hz = 1.0;
    liveData.geodetic_packet_rate_hz = 10.0;
    liveData.ecef_packet_rate_hz = 10.0;
    liveData.euler_orien_packet_rate_hz = 50.0;
    liveData.quat_orien_packet_rate_hz = 50.0;
    liveData.raw_satellite_epoch_rate_hz = 5.0;
    panel.setLivePacketRates(liveData);
    VaporViewTest::processEventsFor(40);
    auto *liveRateCard = panel.findChild<QFrame *>(QStringLiteral("epsilonLivePacketRateCard"));
    auto *liveRateTitle = liveRateCard->findChild<QLabel *>(QStringLiteral("sectionTitleLabel"));
    require(liveRateCard != nullptr && liveRateTitle != nullptr &&
                liveRateTitle->text() == QStringLiteral("实时数据包频率"),
            "live packet-rate card uses the shared card title");
    auto *summaryCard = panel.findChild<QFrame *>(QStringLiteral("epsilonStatusCard"));
    const QRect summaryRect(summaryCard->mapTo(&panel, QPoint(0, 0)), summaryCard->size());
    const QRect liveRateRect(liveRateCard->mapTo(&panel, QPoint(0, 0)), liveRateCard->size());
    require(liveRateRect.top() == summaryRect.top() && liveRateRect.bottom() == summaryRect.bottom() &&
                liveRateRect.left() - summaryRect.right() - 1 == communicationPage->layout()->spacing() &&
                liveRateRect.width() > summaryRect.width(),
            "summary and live packet rates share one row with more space for the rates");
    require(summaryRect.width() <= summaryCard->sizeHint().width() + 1,
            "configuration summary stays at its content width instead of consuming spare row space");
    require(liveRateTitle->font() == summaryCard->findChild<QLabel *>(QStringLiteral("sectionTitleLabel"))->font(),
            "summary and live packet-rate titles use the same font");
    int liveRateValueCount = 0;
    QSet<int> liveRateColumns;
    std::map<std::pair<int, int>, QRect> liveRateCells;
    std::map<int, int> liveRateColumnLefts;
    for (const auto &option : options)
    {
        const QString packetId = QStringLiteral("%1").arg(
            option.packet_id, 2, 16, QLatin1Char('0')).toUpper();
        auto *field = panel.findChild<QWidget *>(
            QStringLiteral("epsilonLivePacketRateField_%1").arg(packetId));
        auto *label = panel.findChild<QLabel *>(
            QStringLiteral("epsilonLivePacketRateLabel_%1").arg(packetId));
        auto *value = panel.findChild<QLabel *>(
            QStringLiteral("epsilonLivePacketRateValue_%1").arg(packetId));
        require(field != nullptr && label != nullptr && value != nullptr && !label->text().isEmpty() &&
                    !value->text().isEmpty(),
                "live packet-rate card exposes every configured packet");
        const int row = field->property("epsilonLivePacketGridRow").toInt();
        const int column = field->property("epsilonLivePacketGridColumn").toInt();
        require(row >= 0 && column >= 0 && column <= 3 &&
                    label->property("epsilonLivePacketGridRow").toInt() == row &&
                    label->property("epsilonLivePacketGridColumn").toInt() == column &&
                    value->property("epsilonLivePacketGridRow").toInt() == row &&
                    value->property("epsilonLivePacketGridColumn").toInt() == column,
                "live packet-rate fields expose their responsive grid position");
        for (QLabel *text : {label, value})
        {
            require(field->rect().contains(QRect(text->mapTo(field, QPoint()), text->size())) &&
                        text->width() >= text->fontMetrics().horizontalAdvance(text->text()),
                    "every live packet-rate label and value fits inside its field");
        }
        const QRect fieldRect(field->mapTo(liveRateCard, QPoint(0, 0)), field->size());
        require(liveRateCard->rect().contains(fieldRect), "live packet-rate fields fit inside the card");
        liveRateColumns.insert(column);
        const auto [columnLeft, inserted] = liveRateColumnLefts.emplace(column, fieldRect.left());
        if (!inserted)
        {
            require(std::abs(columnLeft->second - fieldRect.left()) <= 2,
                    "live packet-rate fields align within their visual column");
        }
        require(liveRateCells.emplace(std::make_pair(row, column), fieldRect).second,
                "live packet-rate fields occupy unique cells");
        ++liveRateValueCount;
    }
    require(liveRateValueCount == 12, "live packet-rate card exposes all 12 packet rates");
    require(liveRateColumns.size() >= 2 && liveRateColumns.size() <= 4,
            "live packet-rate card uses multiple columns within its allocated width");
    for (const auto& [cell, rect] : liveRateCells)
    {
        if (cell.first == 0)
        {
            continue;
        }
        const auto previous = liveRateCells.find(std::make_pair(cell.first - 1, cell.second));
        require(previous == liveRateCells.end() || rect.top() > previous->second.bottom(),
                "live packet-rate fields wrap downward within each column");
    }
    require(panel.findChild<QLabel *>(QStringLiteral("epsilonLivePacketRateValue_40"))->text() ==
                QStringLiteral("250.0 Hz") &&
                panel.findChild<QLabel *>(QStringLiteral("epsilonLivePacketRateValue_53"))->text().contains(
                    QStringLiteral("未收到")),
            "live packet-rate card shows measured rates and explicitly marks missing packets");
    auto *profileSummary = panel.findChild<QLabel *>(QStringLiteral("epsilonProfileSummaryValue"));
    require(profileSummary != nullptr && profileSummary->text() == QStringLiteral("逐项设置"),
            "configuration summary reflects the packet-rate editor state");

    struct ActionProbe
    {
        const char *objectName;
        bool emitted = false;
    };
    ActionProbe recommended{"epsilonRecommendedConfigButton"};
    ActionProbe save{"epsilonSaveButton"};
    ActionProbe rtcm{"epsilonRtcmPortButton"};
    ActionProbe reconfigure{"epsilonReconfigureButton"};
    QObject::connect(&panel, &EpsilonConfigPanel::recommendedProfileRequested,
                     &panel, [&recommended]() { recommended.emitted = true; });
    QObject::connect(&panel, &EpsilonConfigPanel::saveRequested,
                     &panel, [&save]() { save.emitted = true; });
    QObject::connect(&panel, &EpsilonConfigPanel::rtcmPortRequested,
                     &panel, [&rtcm]() { rtcm.emitted = true; });
    QObject::connect(&panel, &EpsilonConfigPanel::reconfigureRequested,
                     &panel, [&reconfigure]() { reconfigure.emitted = true; });

    for (ActionProbe *probe : {&recommended, &save, &rtcm, &reconfigure})
    {
        auto *button = panel.findChild<QPushButton *>(QString::fromLatin1(probe->objectName));
        require(button != nullptr, "EPSILON operation button exists");
        require(button->focusPolicy() == Qt::TabFocus && !button->accessibleName().isEmpty(),
                "EPSILON operation button is accessible and keyboard focusable");
        require(objectNames.insert(button->objectName()).second,
                "EPSILON operation button objectName is unique");
        button->click();
        require(probe->emitted, "EPSILON operation button emits its semantic request");
    }
    require(panel.findChild<QPushButton *>(QStringLiteral("epsilonRtkConfigButton")) == nullptr &&
                panel.findChild<QLabel *>(QStringLiteral("epsilonRtkSettingName")) == nullptr &&
                panel.findChild<QLabel *>(QStringLiteral("epsilonRtkSettingDescription")) == nullptr,
            "EPSILON device settings route differential positioning through the navigation bar");
    auto *reconfigureName = panel.findChild<QLabel *>(QStringLiteral("epsilonReconfigureSettingName"));
    auto *reconfigureDescription = panel.findChild<QLabel *>(QStringLiteral("epsilonReconfigureSettingDescription"));
    require(reconfigureName != nullptr && reconfigureName->text() == QStringLiteral("应用已保存配置") &&
                reconfigureDescription != nullptr &&
                reconfigureDescription->text().contains(QStringLiteral("本机已保存")) &&
                reconfigureDescription->text().contains(QStringLiteral("不会保存")),
            "EPSILON saved-configuration action explains its local source and unsaved-change behavior");
    auto *deviceSettingsCard = panel.findChild<QFrame *>(QStringLiteral("epsilonDeviceSettingsCard"));
    auto *rtcmDescription = panel.findChild<QLabel *>(QStringLiteral("epsilonRtcmSettingDescription"));
    auto *reconfigureButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonReconfigureButton"));
    require(deviceSettingsCard != nullptr && rtcmDescription != nullptr && reconfigureButton != nullptr,
            "EPSILON device settings exposes labels and actions for geometry checks");
    const QRect rtcmDescriptionRect(rtcmDescription->mapTo(deviceSettingsCard, QPoint(0, 0)),
                                    rtcmDescription->size());
    const QRect rtcmDevicePortRect(rtcmDevicePortCombo->mapTo(deviceSettingsCard, QPoint(0, 0)),
                                   rtcmDevicePortCombo->size());
    const QRect reconfigureDescriptionRect(
        reconfigureDescription->mapTo(deviceSettingsCard, QPoint(0, 0)),
        reconfigureDescription->size());
    const QRect reconfigureButtonRect(reconfigureButton->mapTo(deviceSettingsCard, QPoint(0, 0)),
                                      reconfigureButton->size());
    const int reconfigureDescriptionRequiredHeight =
        reconfigureDescription->heightForWidth(reconfigureDescription->width());
    require(reconfigureDescriptionRect.width() > rtcmDescriptionRect.width() + 120 &&
                reconfigureDescriptionRect.right() >= rtcmDevicePortRect.right() - 2 &&
                reconfigureDescriptionRect.right() < reconfigureButtonRect.left() &&
                (reconfigureDescriptionRequiredHeight <= 0 ||
                 reconfigureDescriptionRequiredHeight <= reconfigureDescriptionRect.height()),
            "EPSILON saved-configuration description uses the empty selector column without clipping wrapped text");
    auto *rtcmButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonRtcmPortButton"));
    require(rtcmButton != nullptr &&
                !rtcmButton->toolTip().contains(QStringLiteral("port 2"), Qt::CaseInsensitive) &&
                !rtcmButton->toolTip().contains(QStringLiteral("第二通信")),
            "RTCM input action no longer hardcodes COMM2 in user-facing help text");
    require(rtcmDevicePortCombo->focusPolicy() == Qt::TabFocus &&
                !rtcmDevicePortCombo->accessibleName().isEmpty() &&
                !rtcmDevicePortCombo->toolTip().isEmpty(),
            "RTCM input selector is accessible and keyboard focusable");

    panel.setAvailable(false);
    auto *availabilitySummary = panel.findChild<QLabel *>(
        QStringLiteral("epsilonAvailabilitySummaryValue"));
    require(!combos.front()->isEnabled(),
            "panel unavailable state disables interactive controls");
    require(!rtcmDevicePortCombo->isEnabled(),
            "panel unavailable state disables the RTCM input selector");
    require(availabilitySummary != nullptr && availabilitySummary->text() == QStringLiteral("不可用"),
            "configuration summary reports unavailable operations without fabricating device state");
    panel.setAvailable(true);
    require(combos.front()->isEnabled(),
            "panel available state re-enables interactive controls");

    panel.resize(560, 900);
    QApplication::processEvents();
    // The standalone panel has no scroll area; give the one-column content its natural height.
    panel.resize(560, std::max(900, panel.sizeHint().height()));
    VaporViewTest::processEventsFor(40);
    require(panel.width() < 980, "wide grid minimum does not prevent the narrow layout breakpoint");
    for (QFrame *card : {summaryCard, liveRateCard})
        require(panel.rect().contains(QRect(card->mapTo(&panel, QPoint()), card->size())),
                "narrow overview cards remain fully inside the panel");
    for (QWidget *field : panel.findChildren<QWidget *>())
        if (field->property("epsilonLivePacketRateField").toBool())
        {
            require(field->property("epsilonLivePacketGridColumn").toInt() < 2,
                    "narrow live packet rates reflow into two columns");
            for (QLabel *label : field->findChildren<QLabel *>())
                require(label->width() >= label->fontMetrics().horizontalAdvance(label->text()),
                        "narrow live rate labels and values remain fully visible");
        }
    QSet<int> packetColumnCounts;
    for (int width = 360; width <= 1320; width += 60)
    {
        panel.resize(width, 1800);
        VaporViewTest::processEventsFor(40);
        require(VaporViewTest::processEventsUntil(2000, [&] {
            return std::all_of(combos.cbegin(), combos.cend(), [&](QComboBox *combo) {
                const QRect rect(combo->mapTo(&panel, QPoint()), combo->size());
                return panel.rect().contains(rect) && rect.right() < width;
            });
        }), "packet combos settle inside the requested width");
        QMap<int, int> lefts;
        for (auto *combo : combos)
        {
            const int col = combo->property("epsilonPacketGridColumn").toInt();
            const QRect rect(combo->mapTo(&panel, QPoint()), combo->size());
            require(panel.rect().contains(rect) && rect.right() < width, "packet combo fits the requested width");
            require(lefts.value(col, rect.left()) == rect.left(), "packet combos align within each column");
            lefts.insert(col, rect.left());
            auto *label = combo->parentWidget()->findChild<QLabel *>();
            require(label && label->width() >= label->fontMetrics().horizontalAdvance(label->text()),
                    "packet labels fit at each breakpoint");
        }
        packetColumnCounts.insert(lefts.size());
    }
    require(packetColumnCounts == QSet<int>{1, 2, 3, 4},
            "packet categories reflow across all four column counts");
    panel.setEnglish(true);
    require(panel.accessibleName() == QStringLiteral("EPSILON Configuration"),
            "English accessible name follows panel language");
    require(rtcmDevicePortCombo->currentData().toInt() == 3 &&
                rtcmDevicePortCombo->currentText().contains(QStringLiteral("COMM3")) &&
                rtcmDevicePortCombo->itemText(0).contains(QStringLiteral("(default)")) &&
                rtcmDevicePortCombo->accessibleName() == QStringLiteral("EPSILON RTCM input port"),
            "English RTCM input selector keeps the selected device port on the visible card");
    require(panel.findChild<QLabel *>(QStringLiteral("epsilonPacketGroupInertialFusion"))->text() ==
                QStringLiteral("Inertial and Fusion") &&
                panel.findChild<QLabel *>(QStringLiteral("epsilonPacketGroupGnssPosition"))->text() ==
                    QStringLiteral("GNSS and Position"),
            "EPSILON packet group titles follow the active language");
    require(liveRateTitle->text() == QStringLiteral("Live Packet Rates") &&
                panel.findChild<QLabel *>(QStringLiteral("epsilonLivePacketRateValue_53"))->text().contains(
                    QStringLiteral("no packets")),
            "live packet-rate card follows the active language");
    require(rtcmButton->toolTip().contains(QStringLiteral("communication port")) &&
                !rtcmButton->toolTip().contains(QStringLiteral("port 2"), Qt::CaseInsensitive),
            "English RTCM action help keeps the selectable device-port wording");
    panel.setEnglish(false);
    require(!panel.accessibleName().isEmpty(), "Chinese accessible name remains available");

    auto *pages = panel.findChild<QStackedWidget *>(QStringLiteral("epsilonSettingsPages"));
    auto *installationTab = panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_1"));
    auto *fusionTab = panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_2"));
    auto *communicationTab = panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_0"));
    auto *readButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsReadButton"));
    auto *saveButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonSaveButton"));
    auto *restartButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonDeviceRestartButton"));
    auto *settingsStatus = panel.findChild<QLabel *>(QStringLiteral("epsilonSettingsStatus"));
    auto *settingsTabs = panel.findChild<QFrame *>(QStringLiteral("epsilonSettingsTabs"));
    auto *settingsTrack = panel.findChild<QFrame *>(QStringLiteral("epsilonSettingsTabTrack"));
    auto *advancedFeatures = panel.findChild<QPushButton *>(QStringLiteral("epsilonAdvancedFeaturesButton"));
    require(pages && pages->count() == 4 && installationTab && fusionTab && communicationTab &&
            readButton && saveButton && restartButton && settingsStatus,
            "EPSILON exposes four internal pages and shared read/save/restart actions");
    auto *maintenanceCard = panel.findChild<QFrame *>(QStringLiteral("epsilonMaintenanceCard"));
    auto *advancedTab = advancedFeatures;
    require(advancedFeatures && advancedFeatures->isVisible() && advancedFeatures->isCheckable() &&
            !panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_3")) &&
            !panel.findChild<QPushButton *>(QStringLiteral("epsilonSettingsTab_4")),
            "advanced features is one permanent page entry without extra navigation tabs");
    advancedFeatures->click();
    QApplication::processEvents();
    require(pages->currentIndex() == 3 && advancedFeatures->isChecked() &&
            maintenanceCard && maintenanceCard->isVisible() && maintenanceCard->parentWidget() == pages->currentWidget() &&
            panel.findChild<QStackedWidget *>(QStringLiteral("epsilonAdvancedGroupPages"))->isVisible(),
            "advanced features shows settings and maintenance together on one page");
    require(maintenanceCard && panel.findChildren<QPushButton *>(QStringLiteral("epsilonMaintenanceButton_0")).size() == 1,
            "calibration maintenance page exposes concrete vendor backed actions");
    for (auto *icon : panel.findChildren<QLabel *>(QStringLiteral("sectionTitleIcon")))
        require(!icon->pixmap().isNull(), "each EPSILON heading resolves its icon");
    auto *maintenanceHeading = maintenanceCard->findChild<QLabel *>(QStringLiteral("sectionTitleLabel"));
    auto *maintenanceIcon = maintenanceCard->findChild<QLabel *>(QStringLiteral("sectionTitleIcon"));
    require(maintenanceHeading && maintenanceHeading->text() == QStringLiteral("校准与维护") &&
            maintenanceIcon && !maintenanceIcon->pixmap().isNull(),
            "maintenance card preserves the shared heading name and a supported rendered icon");
    auto *levelButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonMaintenanceButton_0"));
    auto *accelerometerButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonMaintenanceButton_1"));
    auto *gyroButton = panel.findChild<QPushButton *>(QStringLiteral("epsilonMaintenanceButton_2"));
    require(levelButton && gyroButton && !levelButton->isEnabled() && !gyroButton->isEnabled() &&
            accelerometerButton && !accelerometerButton->isEnabled() &&
            accelerometerButton->text() == QStringLiteral("加表静态零偏"),
            "maintenance actions start disabled and acceleration is a static bias tare");
    require(settingsTabs && settingsTabs->height() == 36 && settingsTrack &&
            settingsTrack->parentWidget() == settingsTabs &&
            communicationTab->parentWidget() == settingsTrack &&
            advancedFeatures->parentWidget() == settingsTrack &&
            communicationTab->height() == installationTab->height() &&
            installationTab->height() == fusionTab->height() &&
            fusionTab->height() == advancedFeatures->height() &&
            std::abs(communicationTab->width() - installationTab->width()) <= 1 &&
            std::abs(installationTab->width() - fusionTab->width()) <= 1 &&
            std::abs(fusionTab->width() - advancedFeatures->width()) <= 1,
            "parameter navigation uses one equal-height four-segment capsule geometry");
    {
        auto *selector = panel.findChild<QComboBox *>(QStringLiteral("epsilonAdvancedGroupCombo"));
        auto *groupPages = panel.findChild<QStackedWidget *>(QStringLiteral("epsilonAdvancedGroupPages"));
        require(selector && groupPages, "advanced parameter groups expose their forms");
        const QSize originalSize = panel.size();
        const QFont originalFont = panel.font();
        int wideCommunicationHeight = 0;
        for (bool english : {false, true})
        {
            QFont font = originalFont;
            if (english) font.setPointSizeF(originalFont.pointSizeF() * 1.3);
            panel.setFont(font);
            panel.setEnglish(english);
            for (int width : {1250, 1000, 760, 520})
            {
                panel.resize(width, 1000);
                for (int group = 0; group < selector->count(); ++group)
                {
                    selector->setCurrentIndex(group);
                    require(VaporViewTest::processEventsUntil(1500, [&]() {
                        auto *activePage = groupPages->currentWidget();
                        auto *activeGrid = activePage->findChild<QGridLayout *>();
                        if (groupPages->currentIndex() != group || !activePage->isVisible() || !activeGrid)
                            return false;
                        for (int index = 0; index < activeGrid->count(); ++index)
                            if (auto *field = activeGrid->itemAt(index)->widget())
                                for (auto *label : field->findChildren<QLabel *>())
                                    if (label->isVisible() &&
                                        label->heightForWidth(label->width()) > label->height())
                                        return false;
                        return true;
                    }), "advanced wrapped labels finish layout after font, width and group changes");
                    auto *card = groupPages->currentWidget()->findChild<QFrame *>();
                    require(card != nullptr, "every advanced group has its parameter card");
                    require(card->isVisible() && maintenanceCard->isVisible(), "selected group and adjacent maintenance remain visible");
                    for(int page=0;page<groupPages->count();++page)
                        require(groupPages->widget(page)->isVisible()==(page==group), "only the selected group contributes visible fields");
                    auto *grid = card->findChild<QGridLayout *>();
                    require(grid != nullptr, "every advanced group has a compact field grid");
                    int columns = 0;
                    std::vector<QRect> fieldRects;
                    for (int i = 0; i < grid->count(); ++i)
                    {
                        int row, column, rowSpan, columnSpan;
                        grid->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
                        columns = std::max(columns, column + 1);
                        auto *field = grid->itemAt(i)->widget();
                        const QRect rect(field->mapTo(card, QPoint()), field->size());
                        require(card->rect().contains(rect), "advanced fields remain inside their card at every width");
                        for (const QRect& previous : fieldRects)
                            require(!rect.intersects(previous), "advanced field cells never overlap");
                        fieldRects.push_back(rect);
                        for (auto *label : field->findChildren<QLabel *>())
                            if (label->isVisible()) {
                                if (label->heightForWidth(label->width()) > label->height()) {
                                    std::cerr << "label clip: width=" << width << " actual=" << panel.width()
                                              << " english=" << english << " group=" << group
                                              << " label=" << label->text().toStdString()
                                              << " size=" << label->width() << 'x' << label->height()
                                              << " hfw=" << label->heightForWidth(label->width())
                                              << " field=" << field->width() << 'x' << field->height()
                                              << " card=" << card->width() << 'x' << card->height() << '\n';
                                }
                                require(label->heightForWidth(label->width()) <= label->height(),
                                        "wrapped advanced labels retain their full height");
                            }
                    }
                    require(columns >= 1 && columns <= 4 && (width < 1000 || columns >= 2),
                            "advanced groups use multiple columns when space permits");
                    if (!english && group == 0)
                    {
                        if (width == 1250)
                        {
                            require(columns == 4, "wide advanced communication form uses four columns");
                            wideCommunicationHeight = card->height();
                        }
                        if (width == 1000) require(columns == 3, "medium advanced form uses three columns");
                        if (width == 760) require(columns == 2, "compact advanced form uses two columns");
                        if (width == 520)
                            require(columns == 1 && wideCommunicationHeight < card->height() * 0.6,
                                    "narrow form reflows to one column and wide form is substantially shorter");
                    }
                    const int gap = maintenanceCard->mapTo(&panel, QPoint()).y() -
                        (card->mapTo(&panel, QPoint()).y() + card->height());
                    if (gap < 0 || gap > 16) {
                        std::cerr << "gap=" << gap << " width=" << width << " actual=" << panel.width()
                                  << " english=" << english << " group=" << group
                                  << " stack=" << groupPages->height() << " hint=" << groupPages->sizeHint().height()
                                  << " hfw=" << groupPages->heightForWidth(groupPages->width())
                                  << " page=" << groupPages->currentWidget()->height() << " card=" << card->height() << '\n';
                        std::cerr << "outer=" << pages->height() << " hfw=" << pages->heightForWidth(pages->width())
                                  << " pageHint=" << pages->currentWidget()->sizeHint().height()
                                  << " pageMin=" << pages->currentWidget()->minimumSizeHint().height() << '\n';
                    }
                    require(gap >= 0 && gap <= 16,
                            "hidden longer parameter groups cannot leave a blank gap before maintenance");
                    const auto rendered=panel.grab();
                    require(!rendered.isNull() && rendered.width()==qRound(panel.width()*panel.devicePixelRatioF()),
                            "real Qt paint completes after each resize and group switch");
                }
                auto *buttons = maintenanceCard->findChild<QGridLayout *>(QStringLiteral("epsilonMaintenanceButtonGrid"));
                require(buttons && (width < 1000 || buttons->itemAt(0)->widget()->y() == buttons->itemAt(4)->widget()->y()),
                        "wide calibration actions share one compact row");
            }
        }
        panel.setFont(originalFont);
        panel.setEnglish(false);
        selector->setCurrentIndex(0);
        panel.resize(originalSize);
        QApplication::processEvents();
    }
    installationTab->click();
    panel.setSettingsAvailable(true);
    QApplication::processEvents();
    auto *firstInstallationRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_BODY_TO_VEHICLE_ALGN_ROLL"));
    require(firstInstallationRow != nullptr, "installation has a first parameter row");
    const int firstInstallationTop = firstInstallationRow->mapTo(&panel, QPoint()).y();
    for (auto *button : {readButton, saveButton, restartButton})
        require(button->mapTo(&panel, QPoint()).y() + button->height() <= firstInstallationTop,
                "parameter read/save/restart actions precede the first field");
    require(settingsStatus->mapTo(&panel, QPoint()).y() + settingsStatus->height() <= firstInstallationTop,
            "parameter operation status appears above the form");
    bool installationHasSecondColumn = false;
    for (QWidget *row : panel.findChild<QWidget *>(QStringLiteral("epsilonInstallationPage"))->findChildren<QWidget *>())
        installationHasSecondColumn |= row->property("epsilonSettingsFieldColumn").toInt() == 1;
    require(installationHasSecondColumn, "wide installation form uses two compact columns");
    auto *parametersCard = panel.findChild<QFrame *>(QStringLiteral("epsilonParameterActionsCard"));
    auto requireAlignedParameterCards = [&](int group, bool wide) {
        const QRect outer(parametersCard->mapTo(&panel, QPoint()), parametersCard->size());
        const int count = group == 0 ? 3 : 4;
        for (int i = 0; i < count; ++i)
        {
            auto *card = panel.findChild<QFrame *>(QStringLiteral("epsilonParameterCard_%1_%2").arg(group).arg(i));
            require(card != nullptr, "parameter card exists for edge alignment");
            const QRect rect(card->mapTo(&panel, QPoint()), card->size());
            if (!wide || i % 2 == 0)
                require(rect.left() == outer.left(), "parameter cards share the standard left page inset");
            if (!wide || i % 2 == 1 || (group == 0 && i == 2))
                require(rect.right() == outer.right(), "parameter cards share the standard right page inset");
        }
    };
    require(parametersCard && parametersCard->property("epsilonParameterCard").toBool() &&
            parametersCard->isAncestorOf(readButton) && parametersCard->isAncestorOf(saveButton) &&
            parametersCard->isAncestorOf(restartButton) && parametersCard->isAncestorOf(settingsStatus),
            "device actions, status, and guidance share the standard parameter card");
    requireAlignedParameterCards(0, true);
    for (int i = 0; i < 3; ++i)
        require(panel.findChild<QFrame *>(QStringLiteral("epsilonParameterCard_0_%1").arg(i)) != nullptr,
                "installation uses three standard grouped cards");
    for (int i = 0; i < 4; ++i)
        require(panel.findChild<QFrame *>(QStringLiteral("epsilonParameterCard_1_%1").arg(i)) != nullptr,
                "fusion uses four standard grouped cards");
    auto *leverCard = panel.findChild<QFrame *>(QStringLiteral("epsilonParameterCard_0_1"));
    int previousBottom = -1;
    for (const auto *axis : {"X", "Y", "Z"})
    {
        auto *axisRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_GNSS_L_IMU_ANT1_%1").arg(QString::fromLatin1(axis)));
        require(axisRow && leverCard->isAncestorOf(axisRow), "XYZ lever-arm fields remain in their common card");
        const QRect rect(axisRow->mapTo(leverCard, QPoint()), axisRow->size());
        require(rect.top() > previousBottom, "XYZ fields are ordered vertically without overlaps");
        previousBottom = rect.bottom();
    }
    require(pages->currentIndex() == 1 && readButton->isVisible() && !saveButton->isEnabled(),
            "unread settings cannot be saved");
    require(firstInstallationRow->findChildren<QLabel *>().last()->isHidden(),
            "ordinary unread fields omit repetitive visible status lines");
    auto *dualXRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_GNSS_L_ANT2_ANT1_X"));
    auto *dualYRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_GNSS_L_ANT2_ANT1_Y"));
    auto *dualHeadingRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_GNSS_ANTS_HEADING_BIAS"));
    require(dualXRow && dualYRow && dualHeadingRow &&
            dualYRow->geometry().top() > dualXRow->geometry().bottom() &&
            dualHeadingRow->geometry().left() > dualXRow->geometry().right(),
            "wide dual antenna card keeps XYZ on the left and heading/baseline on the right");
    for (QWidget *editor : panel.findChildren<QWidget *>())
        if (editor->property("epsilonParameterName").isValid())
            require(!editor->isEnabled(), "unread parameter editors remain disabled");

    const auto& installationDescriptors = VaporView::epsilonParameterDescriptors(VaporView::EpsilonSettingsGroup::Installation);
    const auto editable = std::find_if(installationDescriptors.begin(), installationDescriptors.end(),
        [](const auto& descriptor) { return descriptor.writable && descriptor.kind == VaporView::EpsilonParameterKind::Real; });
    require(editable != installationDescriptors.end(), "installation has a verified editable real parameter");
    const auto *unsupportedDescriptor = &installationDescriptors.back();
    if (unsupportedDescriptor->name == editable->name)
        unsupportedDescriptor = &installationDescriptors.front();
    VaporView::EpsilonSettingsSnapshot snapshot;
    snapshot.group = VaporView::EpsilonSettingsGroup::Installation;
    snapshot.values[editable->name] = 0;
    snapshot.values[installationDescriptors[1].name] = 0;
    snapshot.unsupported.push_back(unsupportedDescriptor->name);
    panel.setSettingsSnapshot(snapshot);
    auto *editor = panel.findChild<QDoubleSpinBox *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(editable->name)));
    auto *unsupportedEditor = panel.findChild<QWidget *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(unsupportedDescriptor->name)));
    require(editor && editor->isEnabled() && unsupportedEditor && !unsupportedEditor->isEnabled() &&
            !saveButton->isEnabled(), "successful reads enable only supported fields and start clean");
    const QByteArray exportedSnapshot = panel.exportSettingsJson();
    require(!exportedSnapshot.isEmpty() && exportedSnapshot.contains("schema_version"), "successfully read values export in a versioned snapshot");
    QByteArray importedSnapshot = exportedSnapshot;
    importedSnapshot.replace("\"BODY_TO_VEHICLE_ALGN_ROLL\": 0", "\"BODY_TO_VEHICLE_ALGN_ROLL\": 2");
    VaporView::EpsilonSettingsOperation importedChanges;
    QString importError;
    require(panel.previewSettingsImport(importedSnapshot, importedChanges, importError) && importedChanges.values.size() == 1,
            "import preview produces only editable current-group differences");
    auto importJson = [](double version, double group, const QByteArray& values) {
        return QByteArray("{\"device\":\"EPSILON\",\"schema_version\":") + QByteArray::number(version) +
            ",\"groups\":[{\"group\":" + QByteArray::number(group) + ",\"values\":" + values + "}]}";
    };
    VaporView::EpsilonSettingsOperation rejectedChanges;
    for (const QByteArray& invalid : {QByteArray("malformed"), importJson(1.5, 0, "{}"), importJson(1, 0.5, "{}"),
        importJson(1, 0, "{\"DYNAMICS_MODEL\":1}"), importJson(1, 0, "{\"BODY_TO_VEHICLE_ALGN_ROLL\":999}"),
        importJson(1, 0, "{\"BODY_TO_VEHICLE_ALGN_ROLL\":\"2\"}"), QByteArray(1024 * 1024 + 1, ' '),
        QByteArray("{\"device\":\"EPSILON\",\"schema_version\":1,\"groups\":[{\"group\":0,\"values\":{}},{\"group\":0,\"values\":{}}]}")})
        require(!panel.previewSettingsImport(invalid, rejectedChanges, importError) && rejectedChanges.values.empty(),
                "malformed, fractional, repeated, oversized and cross-group imports are rejected without edits");
    require(!panel.previewSettingsImport(importJson(1, 0, "{\"BODY_TO_VEHICLE_ALGN_YAW\":5}"), rejectedChanges, importError),
            "unread target values cannot be filled by importing a snapshot");
    require(!panel.previewSettingsImport(importJson(1, 0, "{\"GNSS_L_ANTS_BASE_LINE\":5}"), rejectedChanges, importError),
            "read-only and unsupported values never become imported differences");
    require(panel.previewSettingsImport(importedSnapshot, importedChanges, importError), "valid differences remain usable after invalid imports");
    panel.applyImportedSettings(importedChanges);
    require(editor->value() == 2, "confirmed import fills editors without issuing a device operation");
    editor->setValue(0);
    require(editor->width() <= 170, "numeric device values use compact editors instead of full-width fields");
    require(settingsStatus->text().contains(QStringLiteral("已读取 2 项")) &&
            settingsStatus->text().contains(QStringLiteral("2 项可编辑")) &&
            settingsStatus->text().contains(QStringLiteral("1 项不支持")) &&
            !settingsStatus->text().contains(QStringLiteral("后才能编辑")),
            "read completion status reports current group values and unsupported fields");
    auto *unsupportedRow = panel.findChild<QWidget *>(QStringLiteral("epsilonParameterRow_%1").arg(QString::fromStdString(unsupportedDescriptor->name)));
    bool explainsUnsupported = false;
    for (auto *label : unsupportedRow->findChildren<QLabel *>())
        explainsUnsupported |= label->text().contains(QStringLiteral("不支持"));
    require(explainsUnsupported, "unsupported firmware parameters have a visible explanation");
    editor->setValue(1);
    require(saveButton->isEnabled(), "a supported changed field enables saving");
    fusionTab->click();
    QApplication::processEvents();
    requireAlignedParameterCards(1, true);
    require(panel.currentSettingsGroup() == VaporView::EpsilonSettingsGroup::Fusion && !saveButton->isEnabled(),
            "unread fusion page has independent save eligibility");
    installationTab->click();
    require(editor->value() == 1 && saveButton->isEnabled(), "switching internal pages preserves edits");
    VaporView::EpsilonSettingsOperation captured;
    int settingsApplyCount = 0;
    QObject::connect(&panel, &EpsilonConfigPanel::settingsApplyRequested, [&captured, &settingsApplyCount](const auto& operation) {
        captured = operation;
        ++settingsApplyCount;
    });
    save.emitted = false;
    saveButton->click();
    require(settingsApplyCount == 1 && captured.values.size() == 1 && captured.values.at(editable->name) == 1,
            "parameter save submits only changed successfully read values");
    require(!save.emitted, "device parameter saving does not emit the legacy local packet-profile save signal");
    panel.setSettingsOperationPending(true);
    require(!editor->isEnabled() && !saveButton->isEnabled() && !readButton->isEnabled() &&
            settingsStatus->text().contains(QStringLiteral("正在")), "pending operation disables device actions with visible busy state");
    panel.setSettingsError(QStringLiteral("测试读取失败"));
    panel.setSettingsOperationPending(false);
    require(readButton->isEnabled() && settingsStatus->text() == QStringLiteral("测试读取失败"),
            "failure restores read eligibility while exposing its reason");
    snapshot.values[editable->name] = 1;
    snapshot.values.erase(installationDescriptors[1].name);
    snapshot.saved = true;
    snapshot.readback_verified = true;
    snapshot.restart_required = true;
    panel.setSettingsSnapshot(snapshot, true);
    auto *unchangedEditor = panel.findChild<QWidget *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(installationDescriptors[1].name)));
    require(!saveButton->isEnabled() && restartButton->isEnabled() &&
            settingsStatus->text().contains(QStringLiteral("回读确认")) && unchangedEditor && unchangedEditor->isEnabled(),
            "saved ACK confirms changed values and preserves previously read unchanged editors");
    snapshot.saved = false;
    snapshot.restart_required = false;
    panel.setSettingsSnapshot(snapshot, true);
    require(restartButton->isEnabled() && unchangedEditor->isEnabled(),
            "no-op apply partial snapshot preserves unchanged editors and pending restart");
    require(!settingsStatus->text().contains(QStringLiteral("后才能编辑")),
            "no-op apply does not revert the status to an unread instruction");
    panel.resize(620, 900);
    panel.setEnglish(true);
    QApplication::processEvents();
    requireAlignedParameterCards(0, false);
    for (auto *button : {communicationTab, installationTab, fusionTab})
        require(button->fontMetrics().horizontalAdvance(button->text()) + 20 <= button->width(),
                "equal navigation segments retain enough room for their complete English labels");
    require(dualHeadingRow->geometry().left() == dualXRow->geometry().left() &&
            dualHeadingRow->geometry().top() > dualYRow->geometry().bottom(),
            "narrow dual antenna card restores the continuous single-column parameter order");
    require(installationTab->text().contains(QStringLiteral("Installation")) &&
            settingsStatus->text().contains(QStringLiteral("readback confirmed")), "parameter pages translate labels and confirmation state");
    for (auto *button : {installationTab, fusionTab, communicationTab, readButton, saveButton, restartButton})
    {
        const QRect rect(button->mapTo(&panel, QPoint()), button->size());
        require(panel.rect().contains(rect), "narrow English page keeps navigation and action buttons inside the panel");
    }
    for (QWidget *row : panel.findChild<QWidget *>(QStringLiteral("epsilonInstallationPage"))->findChildren<QWidget *>())
    {
        if (!row->property("epsilonSettingsFieldColumn").isValid()) continue;
        require(row->property("epsilonSettingsFieldColumn").toInt() == 0,
                "narrow installation form collapses to one column");
        const QRect rect(row->mapTo(&panel, QPoint()), row->size());
        require(rect.left() >= 0 && rect.right() < panel.width(), "narrow parameter field rows fit the available width");
    }
    fusionTab->click();
    QApplication::processEvents();
    requireAlignedParameterCards(1, false);
    auto *unreadDynamics = panel.findChild<QComboBox *>(QStringLiteral("epsilonParameter_DYNAMICS_MODEL"));
    require(unreadDynamics && unreadDynamics->currentIndex() == -1 && unreadDynamics->width() >= 190,
            "unread dynamics combo retains a visible input without inventing a selected value");
    const QRect dynamicsRect(unreadDynamics->geometry());
    for (auto *label : unreadDynamics->parentWidget()->findChildren<QLabel *>())
        if (label->property("epsilonParameterLabel").toBool())
            require(!label->geometry().intersects(dynamicsRect), "dynamics label and stable-width input do not overlap");
    for (auto *check : panel.findChild<QWidget *>(QStringLiteral("epsilonFusionPage"))->findChildren<QCheckBox *>())
        require(check->text() == QStringLiteral("Not read"), "unknown fusion booleans do not look like enabled values");
    VaporView::EpsilonSettingsSnapshot fusionSnapshot;
    fusionSnapshot.group = VaporView::EpsilonSettingsGroup::Fusion;
    const auto& fusionDescriptors = VaporView::epsilonParameterDescriptors(fusionSnapshot.group);
    const auto boolean = std::find_if(fusionDescriptors.begin(), fusionDescriptors.end(), [](const auto& descriptor) {
        return descriptor.writable && descriptor.kind == VaporView::EpsilonParameterKind::Boolean;
    });
    const auto enumeration = std::find_if(fusionDescriptors.begin(), fusionDescriptors.end(), [](const auto& descriptor) {
        return descriptor.writable && descriptor.kind == VaporView::EpsilonParameterKind::Enumeration;
    });
    require(boolean != fusionDescriptors.end() && enumeration != fusionDescriptors.end(), "fusion exposes boolean and enum parameters");
    fusionSnapshot.values[boolean->name] = 0;
    fusionSnapshot.values[enumeration->name] = enumeration->options.front().value;
    panel.setSettingsSnapshot(fusionSnapshot);
    auto *booleanEditor = panel.findChild<QCheckBox *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(boolean->name)));
    auto *enumEditor = panel.findChild<QComboBox *>(QStringLiteral("epsilonParameter_%1").arg(QString::fromStdString(enumeration->name)));
    require(booleanEditor && enumEditor && booleanEditor->isEnabled() && enumEditor->isEnabled(), "read boolean and enum editors become available");
    require(!panel.previewSettingsImport(importJson(1, 1, "{\"DYNAMICS_MODEL\":99}"), rejectedChanges, importError),
            "imported unknown enum options are rejected");
    require(booleanEditor->property("epsilonThemedIndicator").toBool() && booleanEditor->testAttribute(Qt::WA_Hover) &&
            booleanEditor->styleSheet().contains(QStringLiteral("image: none")),
            "fusion checkbox uses a local theme-painted indicator instead of the dark native glyph");
    QApplication::processEvents();
    auto *firstFusionRow = booleanEditor->parentWidget();
    for (auto *button : {readButton, saveButton, restartButton})
        require(button->mapTo(&panel, QPoint()).y() + button->height() <= firstFusionRow->mapTo(&panel, QPoint()).y(),
                "fusion operation actions remain above the first field after switching pages");
    require(!saveButton->isEnabled() && !booleanEditor->isTristate() && !booleanEditor->isChecked(),
            "reading an unchecked boolean clears unknown state without creating a dirty value");
    booleanEditor->setChecked(true);
    enumEditor->setCurrentIndex(1);
    saveButton->click();
    require(captured.group == fusionSnapshot.group && captured.values.size() == 2 &&
            captured.values.at(boolean->name) == 1 && captured.values.at(enumeration->name) == enumeration->options[1].value,
            "fusion submission preserves typed boolean and enumeration values");
    fusionSnapshot.values[enumeration->name] = 99;
    fusionSnapshot.values[boolean->name] = 7;
    panel.setSettingsSnapshot(fusionSnapshot);
    const int applyCountBeforeUnknown = settingsApplyCount;
    saveButton->click();
    require(!saveButton->isEnabled() && settingsApplyCount == applyCountBeforeUnknown &&
            !enumEditor->isEnabled() && enumEditor->currentText().contains(QStringLiteral("99")) &&
            !booleanEditor->isEnabled() && booleanEditor->checkState() == Qt::PartiallyChecked,
            "unknown enum and boolean device values stay visible, read only, and cannot create a submission");
    installationTab->click();
    VaporView::EpsilonSettingsSnapshot outOfRange;
    outOfRange.group = VaporView::EpsilonSettingsGroup::Installation;
    outOfRange.values[editable->name] = editable->maximum + 10;
    outOfRange.values[installationDescriptors[1].name] = 0;
    panel.setSettingsSnapshot(outOfRange);
    const int applyCountBeforeRange = settingsApplyCount;
    saveButton->click();
    require(editor->value() == editable->maximum + 10 && !editor->isEnabled() &&
            !saveButton->isEnabled() && settingsApplyCount == applyCountBeforeRange,
            "out of range device values are displayed without clamping or automatically becoming dirty");
    auto *otherEditor = qobject_cast<QDoubleSpinBox *>(unchangedEditor);
    require(otherEditor && otherEditor->isEnabled(), "an unrelated supported parameter remains editable");
    otherEditor->setValue(1);
    saveButton->click();
    require(captured.values.size() == 1 && captured.values.count(editable->name) == 0 &&
            captured.values.at(installationDescriptors[1].name) == 1,
            "saving a different parameter never writes a clamped out of range device value");
    panel.setSettingsAvailable(false);
    require(!readButton->isEnabled() && !restartButton->isEnabled() && !editor->isEnabled(),
            "offline parameter operations remain disabled independently of packet-rate editing");
    panel.invalidateSettings();
    panel.setSettingsAvailable(true);
    require(!editor->isEnabled() && editor->text() == QStringLiteral("--") && !restartButton->isEnabled(),
            "device invalidation clears current values and pending restart state");
    panel.setAvailable(true, true, true);
    require(restartButton->isEnabled(), "modern FPGA supports explicit restart without pending edits");
    panel.setAvailable(true, true, false);
    require(!restartButton->isEnabled(), "legacy FPGA does not offer restart");
    panel.setAvailable(true);
    VaporView::EpsilonMaintenanceResult maintenanceResult;
    maintenanceResult.status = VaporView::EpsilonMaintenanceStatus::SentUnverified;
    maintenanceResult.saved = true;
    maintenanceResult.restart_required = true;
    panel.setMaintenanceResult(maintenanceResult);
    require(!levelButton->isEnabled() && !accelerometerButton->isEnabled() && !gyroButton->isEnabled(),
            "ambiguous maintenance result blocks repeated actions until restart");
    panel.invalidateSettings(true);
    require(!levelButton->isEnabled() && !accelerometerButton->isEnabled() && !gyroButton->isEnabled() && restartButton->isEnabled(),
            "same device recovery invalidation preserves maintenance lock and pending restart");
    panel.setRestartResult(false);
    require(!levelButton->isEnabled(), "failed restart preserves maintenance verification lock");
    panel.setRestartResult(true);
    require(levelButton->isEnabled() && accelerometerButton->isEnabled() && gyroButton->isEnabled(),
            "successful restart releases maintenance repeat lock");
    panel.setMaintenanceResult(maintenanceResult);
    panel.invalidateSettings();
    require(levelButton->isEnabled() && accelerometerButton->isEnabled() && gyroButton->isEnabled() && !restartButton->isEnabled(),
            "new device invalidation clears previous maintenance lock and pending restart");
    auto *advancedSelector = panel.findChild<QComboBox *>(QStringLiteral("epsilonAdvancedGroupCombo"));
    require(advancedTab && advancedSelector && advancedSelector->count() == 7,
            "D4G is an advanced subpage without creating another navigation tab");
    advancedTab->click();
    advancedSelector->setCurrentIndex(6);
    auto *accountEditor = panel.findChild<QLineEdit *>(QStringLiteral("epsilonDgnssField_NTRIP_ACCOUNT"));
    auto *passwordEditor = panel.findChild<QLineEdit *>(QStringLiteral("epsilonDgnssField_NTRIP_PASSWORD"));
    auto *typeEditor = panel.findChild<QLineEdit *>(QStringLiteral("epsilonDgnssField_RTCM_TYPE"));
    require(panel.isDgnssPage() && VaporView::isValidEpsilonSettingsGroup(panel.currentSettingsGroup()) &&
            accountEditor && !accountEditor->isEnabled() && passwordEditor->echoMode() == QLineEdit::Password,
            "unread D4G strings remain disabled and passwords are masked without an invented group");
    int dgnssReads = 0;
    VaporView::EpsilonDgnssOperation dgnssApplied;
    QObject::connect(&panel, &EpsilonConfigPanel::dgnssReadRequested, [&]() { ++dgnssReads; });
    QObject::connect(&panel, &EpsilonConfigPanel::dgnssApplyRequested, [&](const auto& operation) { dgnssApplied = operation; });
    readButton->click();
    require(dgnssReads == 1, "D4G read dispatches independently of numeric settings");
    VaporView::EpsilonDgnssSnapshot dgnssSnapshot;
    dgnssSnapshot.values = {{"RTCM_TYPE", "3"}, {"NTRIP_ACCOUNT", "private-account"}, {"NTRIP_PASSWORD", "private-password"}};
    dgnssSnapshot.unsupported = {"FDI_AUTH"};
    panel.setDgnssSnapshot(dgnssSnapshot);
    require(accountEditor->isEnabled() && !typeEditor->isEnabled() && typeEditor->text() == QStringLiteral("3") &&
            !saveButton->isEnabled(), "D4G reads preserve raw RTCM values and never become dirty");
    auto *authEditor = panel.findChild<QLineEdit *>(QStringLiteral("epsilonDgnssField_FDI_AUTH"));
    require(authEditor && !authEditor->isEnabled() && authEditor->echoMode() == QLineEdit::Password,
            "unsupported authorization is disabled and masked");
    accountEditor->setText(QStringLiteral("edited-account"));
    saveButton->click();
    require(dgnssApplied.values.size() == 1 && dgnssApplied.values.at("NTRIP_ACCOUNT") == "edited-account" &&
            !panel.exportSettingsJson().contains("private-account") && !panel.exportSettingsJson().contains("private-password"),
            "D4G save sends only read writable differences and ordinary snapshots omit credentials");
    VaporView::EpsilonDgnssSnapshot dgnssPartial;
    dgnssPartial.values = {{"NTRIP_ACCOUNT", "edited-account"}};
    panel.setDgnssSnapshot(dgnssPartial, true);
    require(passwordEditor->text() == QStringLiteral("private-password") && !saveButton->isEnabled(),
            "D4G partial acknowledgement preserves untouched fields without dirty values");
    accountEditor->setText(QStringLiteral("invalid account"));
    saveButton->click();
    require(dgnssApplied.values.at("NTRIP_ACCOUNT") == "edited-account" && settingsStatus->text().contains(QStringLiteral("Invalid")),
            "D4G invalid string is rejected with the backend validator error");
    panel.setMaintenanceResult(maintenanceResult);
    panel.invalidateSettings(true);
    panel.setDgnssSnapshot(VaporView::EpsilonDgnssSnapshot{}, true);
    require(accountEditor->text().isEmpty() && passwordEditor->text().isEmpty() && !accountEditor->isEnabled() &&
            !passwordEditor->isEnabled() && restartButton->isEnabled(),
            "empty failed D4G partial clears old credentials while preserving maintenance restart state");
    panel.invalidateSettings();
    require(accountEditor->text().isEmpty() && passwordEditor->text().isEmpty() && !accountEditor->isEnabled(),
            "target invalidation clears D4G credentials and read eligibility");
    auto *deviceInfo = panel.findChild<QLabel *>(QStringLiteral("epsilonDeviceInfo"));
    require(deviceInfo && deviceInfo->text().contains(QStringLiteral("Version packet not received")),
            "device information stays unknown until the real version packet arrives");
    VaporView::EpsilonData versionData;
    versionData.device_info_valid = true;
    versionData.hardware_name = "EPSILON";
    versionData.firmware_name = "vendor-fw";
    versionData.hardware_version = 123456;
    versionData.firmware_version = 654321;
    versionData.serial_number = {1, 2, 3, 4};
    panel.setLivePacketRates(versionData);
    require(deviceInfo->text().contains(QStringLiteral("123456")) && deviceInfo->text().contains(QStringLiteral("654321")) &&
            deviceInfo->text().contains(QStringLiteral("00000001-00000002-00000003-00000004")) &&
            deviceInfo->textInteractionFlags().testFlag(Qt::TextSelectableByMouse),
            "device versions remain raw numbers and serial number text is copyable");
    panel.invalidateSettings();
    require(deviceInfo->text().contains(QStringLiteral("Version packet not received")) && deviceInfo->toolTip().isEmpty(),
            "new target clears prior device information");
    advancedFeatures->click();
    VaporView::EpsilonMaintenanceResult magneticResult;
    magneticResult.action = VaporView::EpsilonMaintenanceAction::Magnetic2D;
    magneticResult.status = VaporView::EpsilonMaintenanceStatus::Running;
    panel.setMaintenanceResult(magneticResult);
    auto *progress = panel.findChild<QProgressBar *>(QStringLiteral("epsilonMaintenanceProgress"));
    auto *cancelMaintenance = panel.findChild<QPushButton *>(QStringLiteral("epsilonMaintenanceCancelButton"));
    require(progress && progress->maximum() == 0 && cancelMaintenance && cancelMaintenance->isEnabled() && !levelButton->isEnabled(),
            "unknown magnetic progress is indeterminate and blocks other operations");
    panel.resize(620, 800);
    QApplication::processEvents();
    const QRect restartRect(restartButton->mapTo(restartButton->parentWidget(), QPoint()), restartButton->size());
    require(restartButton->parentWidget()->rect().contains(restartRect),
            "narrow maintenance actions reserve the full restart button height without clipping");
    require(settingsStatus->text().contains(QStringLiteral("restart are disabled")) &&
            !settingsStatus->text().contains(QStringLiteral("Restart is available")),
            "running maintenance explains that restart stays disabled");
    require(panel.styleSheet().contains(QStringLiteral("QProgressBar#epsilonMaintenanceProgress::chunk")),
            "magnetic progress uses the panel theme rather than the native blue progress chunk");
    panel.setSettingsOperationPending(false);
    require(!readButton->isEnabled() && !restartButton->isEnabled(),
            "generic pending updates cannot unlock an active magnetic calibration");
    magneticResult.progress_known = true;
    magneticResult.progress_percent = 37;
    panel.setMaintenanceResult(magneticResult);
    require(progress->maximum() == 100 && progress->value() == 37, "magnetic progress displays the actual device percentage");
    cancelMaintenance->click();
    panel.setMaintenanceResult(magneticResult);
    require(!cancelMaintenance->isEnabled() && !levelButton->isEnabled(), "cancel request does not claim device stop or unlock edits");
    magneticResult.status = VaporView::EpsilonMaintenanceStatus::Completed;
    magneticResult.restart_required = true;
    magneticResult.saved = true;
    magneticResult.fit_error_known = true;
    magneticResult.fit_error = 2.1;
    magneticResult.algorithm = "High";
    panel.setMaintenanceResult(magneticResult);
    require(!levelButton->isEnabled() && restartButton->isEnabled() && settingsStatus->text().contains(QStringLiteral("High")),
            "final magnetic result shows device fit grade and retains verification lock with restart available");
    require(settingsStatus->text().contains(QStringLiteral("Device auto-save: reported")) && !settingsStatus->text().contains(QStringLiteral("Save ACK")),
            "magnetic completion reports device auto-save without inventing an fsave acknowledgement");
    panel.invalidateSettings();
    magneticResult.status = VaporView::EpsilonMaintenanceStatus::Running;
    magneticResult.restart_required = false;
    magneticResult.saved = false;
    panel.setMaintenanceResult(magneticResult);
    magneticResult.status = VaporView::EpsilonMaintenanceStatus::Failed;
    panel.setMaintenanceResult(magneticResult);
    require(!levelButton->isEnabled() && restartButton->isEnabled(),
            "unverified magnetic failure offers a verification restart even without a required restart flag");
    magneticResult.status = VaporView::EpsilonMaintenanceStatus::Cancelled;
    panel.setMaintenanceResult(magneticResult);
    require(settingsStatus->text().contains(QStringLiteral("Exit requested; device stop is unverified")),
            "cancelled maintenance never claims the device has stopped");
    panel.invalidateSettings();
    advancedFeatures->click();
    require(advancedFeatures->isChecked() && pages->currentIndex() == 3 && advancedFeatures->isVisible(),
            "clicking the active advanced entry keeps the merged page selected");
    communicationTab->click();
    QApplication::processEvents();
    require(saveButton->isEnabled() && !readButton->isVisible(), "communication page retains offline save semantics");
    require(VaporViewTest::processEventsUntil(500, [&]() {
        return saveButton->mapTo(&panel, QPoint()).y() >=
            deviceSettingsCard->mapTo(&panel, QPoint()).y() + deviceSettingsCard->height();
    }),
            "communication save action remains below its existing four cards");
    panel.setEnglish(false);
    panel.resize(1100, 420);
    std::cout << "epsilon config panel tests passed\n";
    return 0;
}
