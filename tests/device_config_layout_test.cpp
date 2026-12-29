#include "first_frame_layout.h"
#include "ground/widgets/NavigationTabs.h"
#include "ground/widgets/StorageManagerDialog.h"
#include <QButtonGroup>
#include <QSplitter>
#include "ground/main/HomeRadioLinkCard.h"
#include "ground/main/SkyHostHistory.h"
#include "ground/main/MainWindow.h"
#include "ground/main/GroundMainWindowSupport.h"
#include "ground/main/UiLogModel.h"
#include "ground/devices/RemoteSkyController.h"
#include "ground/navigation/CombinationNavigationPage.h"
#include "ground/widgets/SegmentedSwitchButton.h"
#include "shared/config/ApplicationConfig.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "BaudRateComboSupport.h"
#include "SkyConfig.h"
#include "TelemetryCodec.h"
#include "test_settings_sandbox.h"
#include "test_ui_helpers.h"
#include "shared/theme/SingleLevelPopupMenu.h"
#include <QMouseEvent>
#include "ground/motion/MotionControlPage.h"
#include <QStyleOptionComboBox>
#include <QListView>

#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QFontMetrics>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QJsonObject>
#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpacerItem>
#include <QStackedWidget>
#include <QVariantAnimation>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextLayout>
#include <QToolButton>
#include <QVector>

#include <algorithm>
#include <tuple>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{

[[noreturn]] void fail(const char *message)
{
    std::cerr << "FAIL: " << message << '\n';
    VaporView::setSettingsWritesSuspended(false);
    std::exit(1);
}

void require(bool condition, const char *message)
{
    if (!condition)
    {
        fail(message);
    }
}

void activateLayouts(QWidget *widget)
{
    if (!widget)
    {
        return;
    }
    if (QLayout *layout = widget->layout())
    {
        layout->invalidate();
        layout->activate();
    }
    const QList<QWidget *> children = widget->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
    for (QWidget *child : children)
    {
        activateLayouts(child);
    }
}

QPushButton *findSidebarNav(MainWindow& window, const QStringList& accessibleNames)
{
    for (QPushButton *button : window.findChildren<QPushButton *>())
    {
        if (!button)
        {
            continue;
        }
        if (accessibleNames.contains(button->accessibleName()))
        {
            return button;
        }
    }
    return nullptr;
}

QPushButton *findDeviceConfigNav(MainWindow& window)
{
    return findSidebarNav(window, {
        QStringLiteral("设备配置"),
        QStringLiteral("Device"),
    });
}

QPushButton *findCombinationNavigationNav(MainWindow& window)
{
    return findSidebarNav(window, {
        QStringLiteral("组合导航"),
        QStringLiteral("Combination Navigation"),
    });
}

QFrame *findLinkStatusCard(QWidget *deviceConfigPage)
{
    for (QFrame *card : deviceConfigPage->findChildren<QFrame *>(QStringLiteral("epsilonSectionCard")))
    {
        if (!card || !card->isVisible())
        {
            continue;
        }
        for (QLabel *label : card->findChildren<QLabel *>())
        {
            const QString text = label->text();
            if (text.contains(QStringLiteral("数据源与天地链路")) ||
                text.contains(QStringLiteral("Data Source / Sky Link")))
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

QRect rectInPage(QWidget *widget, QWidget *page)
{
    return QRect(widget->mapTo(page, QPoint(0, 0)), widget->size());
}

bool cardHasAnyLabel(QWidget *card, const QStringList& candidates)
{
    if (!card)
    {
        return false;
    }
    for (QLabel *label : card->findChildren<QLabel *>())
    {
        if (candidates.contains(label->text()))
        {
            return true;
        }
    }
    return false;
}

QLabel *findExactLabel(QWidget *parent, const QString& text)
{
    if (!parent)
    {
        return nullptr;
    }
    for (QLabel *label : parent->findChildren<QLabel *>())
    {
        if (label && label->text() == text)
        {
            return label;
        }
    }
    return nullptr;
}

QLabel *findSubsectionLabel(QWidget *parent, const QString& sectionKey)
{
    if (!parent)
    {
        return nullptr;
    }
    for (QLabel *label : parent->findChildren<QLabel *>(QStringLiteral("epsilonSectionLabel")))
    {
        if (label && label->property("deviceConfigSubsection").toString() == sectionKey)
        {
            return label;
        }
    }
    return nullptr;
}

void requireLabelFits(QLabel *label, const char *message)
{
    require(label != nullptr, message);
    int textWidth = 0;
    for (const QString& line : label->text().split(QLatin1Char('\n')))
        textWidth = std::max(textWidth, label->fontMetrics().horizontalAdvance(line));
    require(label->contentsRect().height() >= label->fontMetrics().boundingRect(label->contentsRect(), Qt::TextExpandTabs, label->text()).height(), message);
    if (textWidth > label->width() + 1)
    {
        std::cerr << "Label clipped: text='"
                  << label->text().toStdString()
                  << "' textWidth=" << textWidth
                  << " labelWidth=" << label->width() << '\n';
    }
    require(textWidth <= label->width() + 1, message);
}

void requireHeaderAboveWidget(QWidget *container, QLabel *header, QWidget *widget, const char *message)
{
    require(container != nullptr && header != nullptr && widget != nullptr, message);
    const QRect headerRect(header->mapTo(container, QPoint(0, 0)), header->size());
    const QRect widgetRect(widget->mapTo(container, QPoint(0, 0)), widget->size());
    if (headerRect.bottom() >= widgetRect.top())
    {
        std::cerr << "Column header is not above widget: header='"
                  << header->text().toStdString()
                  << "' headerBottom=" << headerRect.bottom()
                  << " widgetTop=" << widgetRect.top() << '\n';
    }
    require(headerRect.bottom() < widgetRect.top(), message);
    require(headerRect.center().x() >= widgetRect.left() - 8 &&
                headerRect.center().x() <= widgetRect.right() + 8,
            message);
}

void selectComboData(QComboBox *combo, const QString& data, const char *message)
{
    require(combo != nullptr, message);
    const int index = combo->findData(data);
    require(index >= 0, message);
    combo->setCurrentIndex(index);
}

void selectComboText(QComboBox *combo, const QString& text, const char *message)
{
    require(combo != nullptr, message);
    int index = combo->findText(text);
    if (index < 0)
    {
        combo->addItem(text, text);
        index = combo->findText(text);
    }
    require(index >= 0, message);
    combo->setCurrentIndex(index);
}

QString pillName(QFrame *pill)
{
    QLabel *nameLabel =
        pill ? pill->findChild<QLabel *>(QStringLiteral("homeTelemetrySummaryNameLabel")) : nullptr;
    return nameLabel ? nameLabel->text() : QString();
}

QList<QList<QFrame *>> pillRows(QFrame *subCard)
{
    QList<QFrame *> pills =
        subCard ? subCard->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill")) : QList<QFrame *>();
    std::sort(pills.begin(), pills.end(), [subCard](QFrame *left, QFrame *right) {
        const QRect leftRect(left->mapTo(subCard, QPoint(0, 0)), left->size());
        const QRect rightRect(right->mapTo(subCard, QPoint(0, 0)), right->size());
        if (std::abs(leftRect.top() - rightRect.top()) > 2)
        {
            return leftRect.top() < rightRect.top();
        }
        return leftRect.left() < rightRect.left();
    });

    QList<QList<QFrame *>> rows;
    QList<int> rowTops;
    for (QFrame *pill : pills)
    {
        const QRect rect(pill->mapTo(subCard, QPoint(0, 0)), pill->size());
        if (rows.isEmpty() || std::abs(rect.top() - rowTops.last()) > 2)
        {
            rows << QList<QFrame *>();
            rowTops << rect.top();
        }
        rows.last() << pill;
    }
    return rows;
}

QStringList pillNames(const QList<QFrame *>& row)
{
    QStringList names;
    for (QFrame *pill : row)
    {
        names << pillName(pill);
    }
    return names;
}

void requireAlignedColumns(QFrame *subCard, int columnCount, const char *message)
{
    const QList<QList<QFrame *>> rows = pillRows(subCard);
    QVector<int> lefts(columnCount, -1);
    QVector<int> widths(columnCount, -1);
    for (const QList<QFrame *>& row : rows)
    {
        require(row.size() <= columnCount, message);
        for (int column = 0; column < row.size(); ++column)
        {
            const QRect rect(row.at(column)->mapTo(subCard, QPoint(0, 0)), row.at(column)->size());
            if (lefts.at(column) < 0)
            {
                lefts[column] = rect.left();
                widths[column] = rect.width();
                continue;
            }
            require(std::abs(rect.left() - lefts.at(column)) <= 2 &&
                        std::abs(rect.width() - widths.at(column)) <= 2,
                    message);
        }
    }
}

void requirePillsUseWidestColumnWidth(QFrame *subCard, const char *message, bool checkWidestNameGap = false)
{
    const QList<QList<QFrame *>> rows = pillRows(subCard);
    require(!rows.isEmpty(), message);
    QVector<int> widths;
    for (const auto& row : rows) {
        widths.resize(std::max(widths.size(), row.size()));
        for (int i = 0; i < row.size(); ++i)
            widths[i] = std::max(widths[i], row[i]->property("summaryNaturalWidth").toInt());
    }
    QVector<int> widestNames(widths.size(), -1);
    QVector<int> extraGaps(widths.size());
    QVector<int> rightEdges(widths.size(), -1);
    for (const auto& row : rows)
        for (int i = 0; i < row.size(); ++i) {
            require(std::abs(row[i]->width() - widths[i]) <= 2, message);
            auto *name = row[i]->findChild<QLabel *>("homeTelemetrySummaryNameLabel");
            auto *value = row[i]->findChild<QLabel *>("homeTelemetrySummaryValueLabel");
            require(name && value && (name->alignment() & Qt::AlignLeft) &&
                (value->alignment() & Qt::AlignRight), "capsule name/value alignment");
            auto *layout = row[i]->layout();
            auto *spacer = layout && layout->count() > 1 ? layout->itemAt(1)->spacerItem() : nullptr;
            require(spacer && (subCard->property("dataColumns").isValid() ? spacer->sizeHint().width() >= 2 :
                spacer->sizeHint().width() == name->fontMetrics().horizontalAdvance(QStringLiteral("汉"))) &&
                value->x() - name->geometry().right() - 1 >= spacer->sizeHint().width(),
                "capsule reserves space between name and value");
            if (name->width() > widestNames[i]) {
                widestNames[i] = name->width();
                extraGaps[i] = value->x() - name->geometry().right() - 1 - spacer->sizeHint().width();
            }
            const int right = value->mapTo(subCard, QPoint(value->width(), 0)).x();
            if (rightEdges[i] < 0) rightEdges[i] = right;
            require(std::abs(rightEdges[i] - right) <= 2, "capsule values align to the right within each column");
        }
    if (checkWidestNameGap)
        for (int gap : extraGaps) require(std::abs(gap) <= 2, "widest rate label reserves exactly one character");
}

void requirePillLabelsFit(QFrame *subCard, const char *message)
{
    const QList<QFrame *> pills =
        subCard ? subCard->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill")) : QList<QFrame *>();
    require(!pills.isEmpty(), message);
    for (QFrame *pill : pills)
    {
        QWidget *parent = pill->parentWidget();
        if (!parent || !parent->rect().contains(pill->geometry()))
            std::cerr << "Pill outside row: " << pillName(pill).toStdString()
                      << " pill=" << pill->geometry().x() << ',' << pill->geometry().y() << ','
                      << pill->width() << ',' << pill->height() << " row="
                      << (parent ? parent->width() : -1) << ',' << (parent ? parent->height() : -1) << '\n';
        require(parent && parent->rect().contains(pill->geometry()), message);
        const QRect pillRect(pill->mapTo(subCard, QPoint(0, 0)), pill->size());
        if (!subCard->rect().contains(pillRect))
            std::cerr << "Pill outside card: " << pillName(pill).toStdString()
                      << " pill=" << pillRect.x() << ',' << pillRect.y() << ',' << pillRect.width() << ',' << pillRect.height()
                      << " card=" << subCard->width() << ',' << subCard->height() << '\n';
        require(subCard->rect().contains(pillRect), message);
        for (QFrame *other : pills)
        {
            if (other == pill) continue;
            const QRect otherRect(other->mapTo(subCard, QPoint(0, 0)), other->size());
            if (pillRect.intersects(otherRect))
                std::cerr << "Pills overlap: " << pillName(pill).toStdString() << " and "
                          << pillName(other).toStdString() << " first=" << pillRect.x() << ',' << pillRect.y() << ','
                          << pillRect.width() << ',' << pillRect.height() << " second=" << otherRect.x() << ','
                          << otherRect.y() << ',' << otherRect.width() << ',' << otherRect.height()
                          << " row=" << parent->width() << ',' << parent->height()
                          << " card=" << subCard->width() << ',' << subCard->height() << '\n';
            require(!pillRect.intersects(otherRect), message);
        }
        const QList<QLabel *> labels = pill->findChildren<QLabel *>();
        for (QLabel *label : labels)
        {
            if (!label || label->text().isEmpty())
            {
                continue;
            }
            const QRect labelRect(label->mapTo(pill, QPoint(0, 0)), label->size());
            if (!pill->rect().contains(labelRect))
                std::cerr << "Label outside pill: " << label->text().toStdString()
                          << " label=" << labelRect.x() << ',' << labelRect.y() << ',' << labelRect.width() << ',' << labelRect.height()
                          << " pill=" << pill->width() << ',' << pill->height() << '\n';
            require(pill->rect().contains(labelRect), message);
            const int textWidth = label->fontMetrics().horizontalAdvance(label->text());
            if (textWidth > label->width() + 1)
            {
                std::cerr << "Telemetry pill label clipped: text='"
                          << label->text().toStdString()
                          << "' textWidth=" << textWidth
                          << " labelWidth=" << label->width()
                          << " pillWidth=" << pill->width() << '\n';
            }
            require(textWidth <= label->width() + 1, message);
        }
    }
}

void checkNavigation(MainWindow &window, QPushButton *deviceNav, int scale)
{
    using namespace VaporView::Ground::Widgets;
    const auto px = [scale](int n) { return qRound(n * scale / 100.0); };
    auto checkItem = [&](QWidget *bar, QRect item, QString text, QFont font, bool selected, int &next) {
        QFont bold = font;
        bold.setWeight(QFont::DemiBold);
        const int spare = item.width() - QFontMetrics(bold).horizontalAdvance(text);
        require(bar->height() == px(36) && item.height() == px(28) &&
                item.top() == (px(36) - px(28)) / 2 && item.left() == next &&
                bar->rect().contains(item), "navigation geometry and spacing");
        const bool fits = font.pixelSize() == px(14) && font.weight() == (selected ? 600 : 500) &&
                font.families() == QStringList{"Segoe UI", "Microsoft YaHei", "PingFang SC", "sans-serif"} &&
                (bar->objectName() == "h300TargetTrack" ? spare >= 2 * px(12) : spare == 2 * px(12)) &&
                QFontMetrics(font).height() <= item.height();
        if (!fits)
            std::cerr << bar->objectName().toStdString() << " scale=" << scale << " label=" << text.toStdString()
                      << " size=" << font.pixelSize() << " weight=" << font.weight() << " spare=" << spare << '\n';
        require(fits, "navigation text fits with shared weight, size and padding");
        next = item.right() + 1 + px(4);
    };
    auto buttons = [&](const char *name) {
        const auto tracks = window.findChildren<QFrame *>(name);
        require(!tracks.isEmpty(), "navigation button track exists");
        for (auto *track : tracks) {
            auto *bar = track->property("nestedNavigationTrack").toBool() ? track->parentWidget() : track;
            int next = px(1) + px(4);
            require(track->layout()->count() >= 2, "navigation contains multiple entries");
            if (bar->objectName() == "deviceMotorTabs" || bar->objectName() == "h300TargetTrack") {
                auto *title = bar->parentWidget();
                require(title->rect().contains(bar->geometry()) &&
                        (scale != 100 || (title->height() == 44 && bar->y() == 4)),
                        "device navigation fits and is centered in its title bar");
            }
            for (int i = 0; i < track->layout()->count(); ++i) {
                auto *button = dynamic_cast<NavigationButton *>(track->layout()->itemAt(i)->widget());
                require(button, "shared navigation button");
                // Dual TEC103 uses a device selector instead of the RD105 second channel.
                if (button->isHidden()) {
                    require(button->objectName() == "temperatureChannelSelectorButton2", "only the unused second channel is hidden");
                    continue;
                }
                checkItem(bar, rectInPage(button, bar), button->text(), button->labelFont(), button->isChecked(), next);
            }
            require(next + px(1) == bar->width(), "navigation right inset");
        }
    };
    auto tabs = [&](QWidget *parent, const char *name) {
        auto *widget = parent->findChild<QTabWidget *>(name);
        auto *bar = widget ? dynamic_cast<NavigationTabBar *>(widget->tabBar()) : nullptr;
        require(bar && bar->count() >= 2, "shared navigation tab bar");
        int next = px(1) + px(4);
        for (int i = 0; i < bar->count(); ++i)
            checkItem(bar, bar->segment(i), bar->tabText(i), bar->labelFont(i), i == bar->currentIndex(), next);
        require(next + px(1) == bar->width(), "tab bar right inset");
    };
    auto *stack = window.findChild<QStackedWidget *>("mainPageStack");
    require(stack && deviceNav->group(), "main page navigation exists");
    auto showPage = [&](int index) {
        deviceNav->group()->button(index)->click();
        stack->setCurrentIndex(index);
        VaporViewTest::processEventsFor(180);
        activateLayouts(&window);
        VaporViewTest::processEventsFor(80);
    };
    window.resize(1280, 800);
    showPage(1);
    buttons("deviceMotorTabs");
    buttons("h300TargetTrack");
    showPage(2);
    buttons("temperatureChannelTopBar");
    for (const char *name : {"temperatureChannelSelectorButton1", "temperatureChannelSelectorButton2",
                             "temperatureCommonSettingsButton"}) {
        auto *selector = window.findChild<QPushButton *>(name);
        require(selector, "temperature channel selector exists");
        if (selector->isHidden()) continue;
        selector->click();
        VaporViewTest::processEventsFor(100);
        buttons(QString(name).contains("Common") ? "temperatureCommonSettingsSubTopBar" : "temperatureChannelSubTopBar");
    }
    window.findChild<QPushButton *>("temperatureChannelSelectorButton1")->click();
    buttons("ai8NavigationBar");
    showPage(3);
    buttons("combinationNavigationNavigationTrack");
    showPage(4);
    auto *fpga = window.findChild<QTabWidget *>("fpgaTabs");
    require(fpga && fpga->count() > 2, "FPGA channel tab exists");
    const int previous = fpga->currentIndex();
    for (int index : {1, 2}) {
        fpga->setCurrentIndex(index);
        VaporViewTest::processEventsFor(180);
        if (scale == 100) {
            auto *scroll = qobject_cast<QScrollArea *>(fpga->currentWidget());
            require(scroll && scroll->verticalScrollBar()->maximum() == 0,
                    "FPGA common and channel pages fit without vertical scrolling at 1280x800");
        }
    }
    tabs(&window, "fpgaTabs");
    tabs(&window, "fpgaParameterTabs");
    fpga->setCurrentIndex(previous);
    showPage(5);
    buttons("calibrationSectionNavigation");
    buttons("calibrationNavigationBar");
    VaporView::StorageManagerDialog storage({}, nullptr, false, &window);
    storage.resize(1280, 800);
    storage.show();
    VaporViewTest::processEventsFor(180);
    tabs(&storage, "storageManagerTabs");
    storage.hide();
    showPage(1);
}

} // namespace

static void checkFirstFrames(MainWindow &window)
{
    using namespace VaporViewTest;
    using VaporView::Ground::Navigation::CombinationNavigationPage;
    auto *stack = window.findChild<QStackedWidget *>("mainPageStack");
    auto *navigation = window.findChild<CombinationNavigationPage *>();
    require(stack && navigation, "responsive pages exist");
    bool stable = true;
    for (int width : {1580, 1060}) {
        stack->setCurrentIndex(3);
        navigation->showStatusPage();
        window.resize(width, 760);
        processEventsFor(100);
        auto *home = qobject_cast<QScrollArea *>(stack->widget(0));
        stable &= stableFirstFrame("home", home->widget(), [&] { stack->setCurrentIndex(0); }, [&] {
            auto *overview = home->findChild<QSplitter *>("homeOverviewSplitter");
            auto metrics = cardGeometry(home, {overview, home->findChild<QWidget *>("homeMotionCard")});
            return metrics << overview->count() << int(overview->orientation());
        });
        auto *device = stack->widget(1)->findChild<QScrollArea *>("mainCardsScrollArea");
        const auto deviceMetrics = [scroll = device] {
            auto *summary = scroll->findChild<QWidget *>("deviceTelemetryResponsiveColumns");
            auto *serial = scroll->widget()->findChild<QGroupBox *>("sensorGroupBox", Qt::FindDirectChildrenOnly);
            auto *motion = scroll->findChild<QWidget *>("deviceMotionCard");
            auto metrics = cardGeometry(scroll, {summary, serial, motion});
            metrics << int(serial->y() == motion->y()) << scroll->widget()->layout()->contentsMargins().right();
            for (auto *card : summary->findChildren<QFrame *>("homeTelemetrySectionCard"))
                metrics << card->property("dataColumns").toInt();
            return metrics;
        };
        stable &= stableFirstFrame("device", device->widget(), [&] { stack->setCurrentIndex(1); }, deviceMetrics);
        const auto rightInset = [&] { return device->widget()->layout()->contentsMargins().right(); };
        const int visibleInset = rightInset();
        require(device->verticalScrollBar()->isVisible(), "device starts with a vertical scrollbar");
        stable &= stableFirstFrame("device hide scrollbar", device->widget(),
                                   [&] { window.resize(width, 3000); }, deviceMetrics);
        require(!device->verticalScrollBar()->isVisible() && rightInset() == visibleInset + 8,
                "hidden scrollbar reserves its eight pixel rail");
        stable &= stableFirstFrame("device show scrollbar", device->widget(),
                                   [&] { window.resize(width, 760); }, deviceMetrics);
        require(device->verticalScrollBar()->isVisible() && rightInset() == visibleInset,
                "visible scrollbar releases the reserved rail");
        auto *temp = stack->widget(2)->findChild<QScrollArea *>("mainCardsScrollArea");
        const auto temperature = [scroll = temp] {
            auto *row = scroll->findChild<QWidget *>("temperatureChannelSelectorRow");
            auto metrics = cardGeometry(scroll, {row, scroll->findChild<QWidget *>("temperatureChannelStack"),
                                                 scroll->findChild<QWidget *>("ai8PlotViewStack")});
            for (const char *stackName : {"temperatureChannelConfigSubStackChannel1", "ai8ParameterStack"}) {
                auto *pages = scroll->findChild<QStackedWidget *>(stackName);
                metrics << pages->currentIndex();
                int fields = 0;
                for (auto *field : pages->currentWidget()->findChildren<QWidget *>()) {
                    if (field->isVisible() && (field->objectName() == "temperatureConfigFieldColumn" ||
                                               field->objectName() == "temperatureConfigFieldRow" ||
                                               field->objectName() == "ai8ParameterField")) {
                        metrics.append(cardGeometry(scroll, {field}));
                        ++fields;
                    }
                }
                require(fields > 0, "current temperature tab contains visible parameter fields");
            }
            return metrics << int(static_cast<QBoxLayout *>(row->layout())->direction());
        };
        stable &= stableFirstFrame("temperature", temp->widget(), [&] { stack->setCurrentIndex(2); }, temperature);
        for (const char *name : {"temperatureChannelSensorConfigButton1", "temperatureChannelCommonParamsButton1",
                                 "ai8PageSelectorButton2", "ai8PageSelectorButton1"}) {
            auto *button = stack->currentWidget()->findChild<QAbstractButton *>(name);
            require(button && button->isVisible(), "temperature tab exists");
            temp->ensureWidgetVisible(button);
            processEventsFor(40);
            require(!button->isChecked(), "temperature test switches to a different page");
            stable &= stableFirstFrame(name, temp->widget(), [&] { button->click(); }, temperature);
            require(button->isChecked(), "temperature tab became active");
        }
        stack->setCurrentIndex(3);
        auto *scroll = navigation->findChild<QScrollArea *>("epsilonConfigScrollArea");
        stable &= stableFirstFrame("epsilon", scroll->widget(), [&] {
            navigation->setCurrentSection(CombinationNavigationPage::Section::Epsilon);
        }, [&] {
            auto *grid = scroll->findChild<QWidget *>("epsilonPacketGrid");
            auto metrics = cardGeometry(scroll, {grid});
            int columns = 0;
            for (auto *combo : grid->findChildren<QComboBox *>())
                columns = std::max(columns, combo->property("epsilonPacketGridColumn").toInt() + 1);
            require(columns > 0, "packet fields exist");
            return metrics << columns;
        });
    }
    require(stable, "first-frame card geometry, columns and scroll positions must be stable");
    window.resize(1280, 760);
    stack->setCurrentIndex(0);
}

int main(int argc, char **argv)
{
    const QString frequentHost = QStringLiteral("192.0.2.1");
    QVariantList rankedHosts = VaporView::recordSkyHostUse({}, frequentHost, 0);
    rankedHosts = VaporView::recordSkyHostUse(rankedHosts, frequentHost, 1);
    for (int i = 2; i <= 6; ++i)
        rankedHosts = VaporView::recordSkyHostUse(rankedHosts, QStringLiteral("192.0.2.%1").arg(i), i);
    require(VaporView::skyHostNames(rankedHosts) ==
                QStringList{"192.0.2.1", "192.0.2.6", "192.0.2.5", "192.0.2.4", "192.0.2.3"},
            "host history merges repeat uses and retains the five highest ranked hosts");
    require(VaporView::skyHostOptions(VaporView::recordSkyHostUse(rankedHosts, "127.0.0.1", 7)) ==
                VaporView::kFixedSkyHosts + VaporView::skyHostNames(rankedHosts),
            "using a fixed IP preserves five additional ranked hosts without a duplicate");
    const QString recentHost = QStringLiteral("192.0.2.7");
    rankedHosts = VaporView::recordSkyHostUse(rankedHosts, recentHost, 8LL * 24 * 60 * 60 * 1000);
    require(VaporView::skyHostNames(rankedHosts).first() == recentHost,
            "recency can outweigh an older host's higher use count");

    QTemporaryDir settingsDirectory;
    require(settingsDirectory.isValid(), "temporary settings directory created");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDirectory.path());

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("VaporView"));
    app.setOrganizationName(QStringLiteral("VaporView"));
    QSettings historySettings(QSettings::defaultFormat(),
                              QSettings::UserScope,
                              QStringLiteral("VaporView"),
                              QStringLiteral("SerialPortHistory"));
    historySettings.setValue(QStringLiteral("ports"),
                             QStringList{QStringLiteral("COM7"),
                                         QStringLiteral("COM11"),
                                         QStringLiteral("COM12"),
                                         QStringLiteral("COM42")});
    historySettings.sync();
    QSettings legacySettings(QSettings::defaultFormat(),
                             QSettings::UserScope,
                             QStringLiteral("VaporView"),
                             QStringLiteral("MainWindow"));
    legacySettings.setValue(QStringLiteral("serial/epsilon_port"), QStringLiteral("COM7"));
    legacySettings.setValue(QStringLiteral("serial/epsilon_baud"), QStringLiteral("460800"));
    legacySettings.setValue(QStringLiteral("serial/ptb_port"), QStringLiteral("COM11"));
    legacySettings.setValue(QStringLiteral("serial/ptb_baud"), QStringLiteral("9600"));
    legacySettings.setValue(QStringLiteral("serial/hc2a_port"), QStringLiteral("COM12"));
    legacySettings.setValue(QStringLiteral("serial/hc2a_baud"), QStringLiteral("19200"));
    legacySettings.setValue(QStringLiteral("serial/lidar_baud"), QStringLiteral("500000"));
    legacySettings.setValue(QStringLiteral("sensor/pressure_source"), QStringLiteral("ptb210"));
    legacySettings.setValue(QStringLiteral("sensor/humidity_source"), QStringLiteral("hc2a"));
    if (app.arguments().contains("--device-popups-only"))
        QSettings("VaporView", "MainWindow").setValue("dark_theme_enabled", app.arguments().contains("--dark-popups"));
    legacySettings.sync();
    const bool motionWidthOnly = app.arguments().contains(QStringLiteral("--motion-width-only"));
    if (motionWidthOnly) {
        QSettings settings("VaporView", "MainWindow");
        settings.setValue("dark_theme_enabled", false);
        settings.setValue("font_scale_percent", 100);
        settings.setValue("app_sidebar_width", 62);
    }
    if (!motionWidthOnly)
        QSettings(QStringLiteral("VaporView"), QStringLiteral("MainWindow"))
            .setValue(QStringLiteral("developer_options_enabled"), true);
    const bool h300Layout = app.arguments().contains("--h300-config");
    if (h300Layout) {
        QSettings settings("VaporView", "MainWindow");
        settings.setValue("font_scale_percent", 100);
        settings.setValue("app_sidebar_width", 62);
        settings.setValue("dark_theme_enabled", false);
    }

    MainWindow window;
    VaporView::setSettingsWritesSuspended(true);
    window.resize(motionWidthOnly ? 1480 : 1280, motionWidthOnly ? 920 : 760);
    window.show();
    require(VaporViewTest::waitForWindowExposed(&window),
            "main window becomes exposed for device configuration layout test");

    QPushButton *deviceConfigNav = findDeviceConfigNav(window);
    require(deviceConfigNav != nullptr, "device configuration nav button exists");
    QPushButton *combinationNavigationNav = findCombinationNavigationNav(window);
    require(combinationNavigationNav != nullptr,
            "combination navigation nav button exists");
    if (!motionWidthOnly && !h300Layout && !app.arguments().contains("--device-popups-only"))
        checkFirstFrames(window);
    deviceConfigNav->click();
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);

    QWidget *deviceConfigPage = window.findChild<QWidget *>(QStringLiteral("deviceConfigPage"));
    require(deviceConfigPage != nullptr && deviceConfigPage->isVisible(),
            "device configuration page is visible");
    QWidget *homeOverviewBody =
        window.findChild<QWidget *>(QStringLiteral("homeOverviewDeviceBody"));
    require(homeOverviewBody != nullptr,
            "home device overview body exists");
    require(window.findChild<QWidget *>(QStringLiteral("homeSkyTelemetryRow")) == nullptr &&
                window.findChild<QComboBox *>(QStringLiteral("skyTelemetryPortCombo")) == nullptr &&
                homeOverviewBody->findChildren<QComboBox *>().isEmpty() &&
                homeOverviewBody->findChildren<QLineEdit *>().isEmpty() &&
                homeOverviewBody->findChildren<QSpinBox *>().isEmpty(),
            "home device overview does not create Sky Link configuration widgets");
    QScrollArea *scrollArea =
        deviceConfigPage->findChild<QScrollArea *>(QStringLiteral("mainCardsScrollArea"));
    require(scrollArea != nullptr && scrollArea->widget() != nullptr,
            "device configuration scroll area exists");
    const int horizontalMaximum = scrollArea->horizontalScrollBar()
        ? scrollArea->horizontalScrollBar()->maximum()
        : -1;
    if (horizontalMaximum != 0)
    {
        std::cerr << "Device configuration horizontal overflow: max=" << horizontalMaximum
                  << " viewport=" << scrollArea->viewport()->width()
                  << " content=" << scrollArea->widget()->width()
                  << " contentMin=" << scrollArea->widget()->minimumWidth()
                  << '\n';
    }
    require(scrollArea->horizontalScrollBar() != nullptr &&
                horizontalMaximum == 0,
            "device configuration page has no horizontal overflow");

    if (h300Layout) {
        for (auto *action : window.findChildren<QAction *>())
            if (action->data().toInt() == 100) { action->trigger(); break; }
        auto *panel = window.findChild<QFrame *>("h300ConfigPanel");
        require(panel && panel->isVisible(), "H300 configuration panel is visible");
        const auto fields = panel->findChildren<QComboBox *>();
        require(fields.size() == 4, "H300 has four independent fields");
        auto *home = static_cast<HomeRadioLinkCard *>(window.findChild<QFrame *>("homeRadioLinkCard"));
        require(home, "home H300 monitor is available");
        H300RadioLinkSnapshot online;
        online.hasAp = online.hasSta = true;
        online.ap.connected = online.sta.connected = true;
        online.ap.connStateKnown = online.sta.connStateKnown = true;
        online.ap.rssiValid = online.sta.rssiValid = true;
        online.ap.rssiDbm = -12;
        online.sta.rssiDbm = -11;
        online.ap.parameters = online.sta.parameters = {8, 16, 255, {}, 80};
        home->monitor()->setOverrideSnapshot(online);
        require(window.findChild<QLabel *>("h300ApRssi")->text() == "-12 dBm" &&
                    window.findChild<QLabel *>("h300StaRssi")->text() == "-11 dBm" &&
                    window.findChild<QComboBox *>("h300Bandwidth")->currentData().toInt() == 8 &&
                    window.findChild<QComboBox *>("h300Power")->currentData().toInt() == 16 &&
                    window.findChild<QComboBox *>("h300Mcs")->currentData().toInt() == 255 &&
                    window.findChild<QComboBox *>("h300Ack")->currentData().toInt() == 80,
                "online AP and STA sample populates both signal and configuration fields");
        for (int scale : {100, 130}) {
            for (auto *action : window.findChildren<QAction *>())
                if (action->data().toInt() == scale) { action->trigger(); break; }
            checkNavigation(window, deviceConfigNav, scale);
            for (bool english : {false, true}) {
                if (english) require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "toggle H300 language");
                for (bool dark : {false, true}) {
                    if (dark) require(QMetaObject::invokeMethod(&window, "onToggleTheme"), "toggle H300 theme");
                    window.resize(1280, 800);
                    VaporViewTest::processEventsFor(200);
                    activateLayouts(&window);
                    VaporViewTest::processEventsFor(60);
                    activateLayouts(&window);
                    require(window.size() == QSize(1280, 800) && !scrollArea->horizontalScrollBar()->maximum(),
                            "H300 fits without horizontal scrolling at 1280x800");
                    auto *card = findLinkStatusCard(deviceConfigPage);
                    require(card && card->parentWidget() == panel->parentWidget() &&
                            panel->property("vaporViewTopLevelCard").toBool(), "H300 is a separate top-level card");
                    auto *standard = deviceConfigPage->findChild<QPushButton *>("deviceConfigAutoDetectPortsButton");
                    auto *combo = deviceConfigPage->findChild<QComboBox *>("devicePressureBaudCombo");
                    auto *motor = deviceConfigPage->findChild<QPushButton *>("deviceAttenuatorTab");
                    auto *motorPort = deviceConfigPage->findChild<QComboBox *>("emFwc3Port");
                    auto *refresh = deviceConfigPage->findChild<QPushButton *>("emFwc3RefreshPorts");
                    require(motorPort && motorPort->isVisible() && motorPort->lineEdit() && refresh && refresh->isVisible(),
                            "motor port and refresh button are visible");
                    auto *editor = motorPort->lineEdit();
                    const int textWidth = refresh->fontMetrics().horizontalAdvance(refresh->text());
                    const int available = editor->contentsRect().width() - editor->textMargins().left() - editor->textMargins().right();
                    std::cout << "motor " << scale << " en=" << english << " dark=" << dark << " combo=" << motorPort->width()
                              << " available=" << available << " refresh=" << refresh->width() << " text=" << textWidth
                              << " hint=" << refresh->sizeHint().width() << std::endl;
                    require(refresh->width() >= textWidth + 12 && refresh->width() >= refresh->sizeHint().width() &&
                            motorPort->geometry().right() < refresh->x() && refresh->parentWidget()->rect().contains(refresh->geometry()),
                            "refresh button fits its full label, padding and borders beside the motor port");
                    require(motorPort->width() >= qRound(120 * scale / 100.0) &&
                            motorPort->width() <= qRound(200 * scale / 100.0) &&
                            available >= editor->fontMetrics().horizontalAdvance(QStringLiteral("未选择串口")) + 4,
                            "compact motor selector fits its placeholder at 1280x800");
                    auto *read = panel->findChild<QPushButton *>("h300Read");
                    auto *apply = panel->findChild<QPushButton *>("h300Apply");
                    auto *bar = panel->findChild<QWidget *>("sectionTitleBar");
                    const auto margins = panel->layout()->contentsMargins();
                    auto *track = panel->findChild<QFrame *>("h300TargetTrack");
                    require(track && panel->rect().marginsRemoved(margins).contains(rectInPage(track, panel)),
                            "target switch clears the outer panel border");
                    require(bar && bar->rect().contains(track->geometry()), "target fits title bar");
                    auto *title = bar->findChild<QLabel *>("sectionTitleLabel");
                    require(title && title->width() >= title->fontMetrics().horizontalAdvance(title->text()) &&
                            rectInPage(title, bar).right() < track->x(), "H300 title fits beside the target switch");
                    const auto targets = track->findChildren<QPushButton *>();
                    require(targets.size() == 3 && (scale != 100 || track->width() == 186),
                            "H300 target track fits three segments at standard width");
                    int previousRight = -1;
                    for (auto *target : targets) {
                        require(target->size() == QSize(qRound(56 * scale / 100.0), qRound(28 * scale / 100.0)) &&
                                target->width() >= target->fontMetrics().horizontalAdvance(target->text()) + 2 * qRound(12 * scale / 100.0),
                                "H300 target segments scale equally with room on both sides of the text");
                        require(track->rect().contains(target->geometry()) && target->x() > previousRight,
                                "H300 target segments fit without overlap");
                        previousRight = target->geometry().right();
                    }
                    auto *selected = targets.last();
                    require(selected->isChecked(), "dual target is selected");
                    auto *thumb = track->findChild<QFrame *>("h300TargetTrackSelectionThumb");
                    require(thumb && thumb->geometry() == selected->geometry(), "H300 thumb follows the selected target");
                    const QImage buttonImage = track->grab(selected->geometry()).toImage();
                    const QColor accent(dark ? "#D97757" : "#236ABD");
                    const QColor raised = VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceRaised, dark);
                    int accentPixels = 0, raisedPixels = 0;
                    for (int y = buttonImage.height() / 4; y < buttonImage.height() * 3 / 4; ++y)
                        for (int x = buttonImage.width() / 6; x < buttonImage.width() * 5 / 6; ++x) {
                            const QColor pixel = buttonImage.pixelColor(x, y);
                            if (pixel == accent) ++accentPixels;
                            if (pixel == raised) ++raisedPixels;
                        }
                    require(accentPixels > 0 && raisedPixels > accentPixels, "selected target renders accent text on a raised thumb");
                    const auto *summaryBody = card->findChild<QWidget *>("homeTelemetrySummaryContainer");
                    auto *dataSection = summaryBody->findChild<QWidget *>("deviceTelemetryLeftColumn")
                        ->findChild<QFrame *>("homeTelemetrySectionCard", Qt::FindDirectChildrenOnly);
                    auto *signalWidget = panel->findChild<QWidget *>("h300RadioSignals");
                    const auto matches = [](QWidget *a, QWidget *b) {
                        return a && b && a->height() == b->height() && a->font().pixelSize() == b->font().pixelSize();
                    };
                    require(matches(read, standard) && matches(apply, standard) && matches(selected, motor),
                            "H300 actions and tabs match standard heights and font sizes");
                    require(signalWidget && !card->geometry().intersects(panel->geometry()) &&
                            !rectInPage(signalWidget, panel).intersects(rectInPage(read, panel)), "top cards do not overlap");
                    if (scale == 100 && !english) {
                        // Dual TEC103 labels can require a four-column grid in the compact card.
                        const int columns = dataSection ? dataSection->property("dataColumns").toInt() : 0;
                        require((columns == 4 || columns == 6) && dataSection->width() <= 540,
                                "compact telemetry fits the available card width");
                        requireAlignedColumns(dataSection, columns, "compact telemetry aligns each column");
                        requirePillLabelsFit(dataSection, "compact telemetry labels fit");
                        window.resize(2400, 800);
                        VaporViewTest::processEventsFor(250);
                        activateLayouts(&window);
                        require(dataSection->property("dataColumns").toInt() == 6,
                                "wide telemetry keeps six columns");
                        window.resize(1280, 800);
                        VaporViewTest::processEventsFor(250);
                        activateLayouts(&window);
                        auto *path = deviceConfigPage->findChild<QComboBox *>("deviceSensorTransportPathCombo");
                        require(path, "sensor transport selector exists");
                        const auto initialPath = path->currentData().toString();
                        for (const auto &transportPath : {QStringLiteral("fpga_relay"), QStringLiteral("direct_devices")}) {
                            selectComboData(path, transportPath, "switch transport during device layout checks");
                            require(QMetaObject::invokeMethod(&window, "onToggleTheme"), "toggle theme after transport switch");
                            VaporViewTest::processEventsFor(300);
                            activateLayouts(&window);
                            require(panel->x() > card->geometry().right() && panel->y() == card->y(),
                                    "transport and theme changes keep H300 beside telemetry");
                        }
                        selectComboData(path, initialPath, "restore sensor transport");
                        auto *mode = window.findChild<QPushButton *>("sourceModeOverviewSwitch");
                        auto *host = card->findChild<QComboBox *>("deviceSkyTelemetryTcpHostCombo");
                        auto *port = card->findChild<QSpinBox *>("deviceSkyTelemetryTcpPortSpin");
                        auto *transport = card->findChild<QComboBox *>("deviceSkyTelemetryTransportCombo");
                        require(mode && host && port && transport, "device header controls exist");
                        for (bool remote : {false, true}) {
                            if (remote) mode->click();
                            VaporViewTest::processEventsFor(300);
                            activateLayouts(&window);
                            require(host->isVisible() == remote && port->isVisible() == remote && transport->isHidden(),
                                    "only remote mode shows the TCP endpoint without a transport selector");
                            require(card->width() == 538 && panel->width() == 390 &&
                                    card->height() == panel->height() && card->height() >= 209 &&
                                    panel->x() > card->geometry().right() && panel->y() == card->y() &&
                                    bar->y() == card->findChild<QWidget *>("sectionTitleBar")->y(),
                                    "standard local and remote cards align on one row");
                            for (auto *widget : {card, panel}) {
                                const auto r = rectInPage(widget, &window);
                                std::cout << (remote ? "remote" : "local") << (dark ? " dark" : " light")
                                          << " card " << r.x() << ',' << r.y() << ' ' << r.width() << 'x' << r.height() << '\n';
                                require(scrollArea->viewport()->rect().contains(rectInPage(widget, scrollArea->viewport())),
                                        "both cards fit entirely in the viewport");
                            }
                            if (remote) {
                                require(window.testRemoteSkyLinkConfigSnapshot().value("transport").toString() == "tcp",
                                        "remote mode defaults to TCP");
                                int right = -1;
                                auto *row = host->parentWidget();
                                auto *header = row->parentWidget();
                                auto *heading = header->findChild<QLabel *>("sectionTitleLabel");
                                require(heading && heading->width() >= heading->fontMetrics().horizontalAdvance(heading->text()) &&
                                        rectInPage(heading, header).right() < row->x() && header->rect().contains(row->geometry()),
                                        "remote title and TCP row fit side by side");
                                int labels = 0;
                                for (int i = 0; i < row->layout()->count(); ++i) {
                                    auto *field = row->layout()->itemAt(i)->widget();
                                    if (!field || !field->isVisible()) continue;
                                    require(row->rect().contains(field->geometry()) && field->x() > right &&
                                            card->rect().contains(rectInPage(field, card)), "remote fields fit without overlap");
                                    right = field->geometry().right();
                                    if (auto *label = qobject_cast<QLabel *>(field)) {
                                        ++labels;
                                        require(label->width() >= label->fontMetrics().horizontalAdvance(label->text()),
                                                "remote labels fit");
                                    }
                                }
                                require(labels == 2, "remote header only labels the IP and port");
                            }
                        }
                        mode->click();
                        VaporViewTest::processEventsFor(300);
                        const auto deviceRect = rectInPage(standard, deviceConfigPage);
                        const auto motorRect = rectInPage(motor, deviceConfigPage);
                        require(deviceRect.right() < motorRect.left() && deviceRect.contains(deviceRect.center().x(), motorRect.center().y()),
                                "device and motion controls stay side by side");
                    }
                    require(panel->x() > card->geometry().right() && panel->y() == card->y(),
                            "H300 stays beside telemetry at every scale");
                    if (scale == 130 && !dark) {
                        for (int width : {1920, 1280}) {
                            window.resize(width, 800);
                            VaporViewTest::processEventsFor(250);
                            activateLayouts(&window);
                            require(panel->x() > card->geometry().right() && panel->y() == card->y() &&
                                    !scrollArea->horizontalScrollBar()->maximum(),
                                    "resizing keeps H300 on the right without horizontal scrolling");
                        }
                    }
                    for (auto *label : signalWidget->findChildren<QLabel *>())
                        require(label->width() >= label->fontMetrics().horizontalAdvance(label->text()),
                                "H300 signal text fits");
                    for (auto *button : panel->findChildren<QPushButton *>())
                        require(button->width() >= button->fontMetrics().horizontalAdvance(button->text()) &&
                                panel->rect().contains(rectInPage(button, panel)), "H300 button label fits");
                    for (auto *field : fields) {
                        require(matches(field, combo), "H300 combos match standard height and font size");
                        require(std::abs(field->width() - fields.first()->width()) <= 1, "H300 fields have equal width");
                        QStyleOptionComboBox option;
                        option.initFrom(field);
                        const QRect edit = field->style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                                          QStyle::SC_ComboBoxEditField, field);
                        for (int i = 0; i < field->count(); ++i)
                            require(edit.width() >= field->fontMetrics().horizontalAdvance(field->itemText(i)),
                                    "H300 combo text fits");
                    }
                }
                require(QMetaObject::invokeMethod(&window, "onToggleTheme"), "restore H300 theme");
            }
            require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "restore H300 language");
        }
        H300RadioLinkSnapshot sample;
        sample.hasAp = sample.hasSta = true;
        sample.ap.rssiValid = sample.sta.rssiValid = true;
        sample.ap.rssiDbm = -53;
        sample.sta.rssiDbm = -82;
        sample.ap.parameters = sample.sta.parameters = {4, 12, 255, {}, 77};
        home->monitor()->setOverrideSnapshot(sample);
        auto *ack = panel->findChild<QComboBox *>("h300Ack");
        require(ack && ack->currentData().toInt() == 77, "custom ACK readback is preserved");
        require(window.findChild<QLabel *>("h300ApRssi")->text() == "-53 dBm" &&
                window.findChild<QLabel *>("h300StaRssi")->text() == "-82 dBm", "independent AP and STA readouts");
        ack->setCurrentIndex(ack->findData(50));
        ack->activated(ack->currentIndex());
        sample.sta.parameters.ackTimeoutUs = 80;
        home->monitor()->setOverrideSnapshot(sample);
        require(ack->currentData().toInt() == 50, "background refresh preserves edits");
        auto targets = panel->findChildren<QPushButton *>("h300Target");
        require(targets.size() == 3 && targets[2]->isChecked(), "dual mode is the default");
        targets[1]->click();
        auto *motion = panel->findChild<QVariantAnimation *>("h300TargetTrackSelectionAnimation");
        require(motion && motion->state() == QAbstractAnimation::Running, "H300 selection slides between targets");
        require(ack->currentData().toInt() == 80, "STA selection replaces pending edit");
        targets[0]->click();
        require(ack->currentData().toInt() == 77, "AP selection refreshes independently");
        targets[2]->click();
        require(ack->currentIndex() < 0, "dual mode requires explicit choice for mismatched values");
        targets[0]->click();
        ack->setCurrentIndex(ack->findData(50));
        ack->activated(ack->currentIndex());
        {
            // The simulated monitor completes synchronously. Deliver its completion
            // below to exercise snapshots received between Apply and readback.
            const QSignalBlocker holdCompletion(home->monitor());
            panel->findChild<QPushButton *>("h300Apply")->click();
        }
        home->monitor()->setOverrideSnapshot(sample);
        require(!panel->isEnabled() && ack->currentData().toInt() == 50,
                "an old snapshot cannot replace the submitted value during readback");
        sample.ap.parameters.ackTimeoutUs = 80;
        home->monitor()->setOverrideSnapshot(sample);
        home->monitor()->applyFinished(true, "OK");
        require(panel->isEnabled() && ack->currentData().toInt() == 80,
                "completion unlocks the panel and displays the device readback");
        home->monitor()->clearOverrideSnapshot();
        return 0;
    }
    QFrame *linkStatusCard = findLinkStatusCard(deviceConfigPage);
    QGroupBox *serialCard = deviceConfigPage->findChild<QGroupBox *>(QStringLiteral("sensorGroupBox"));
    QWidget *motionCard = deviceConfigPage->findChild<QWidget *>(QStringLiteral("deviceMotionCard"));
    require(linkStatusCard != nullptr, "link-status card can be identified");
    require(serialCard != nullptr, "serial configuration card can be identified");
    require(motionCard != nullptr, "motion control card can be identified");
    if (app.arguments().contains(QStringLiteral("--device-popups-only")))
    {
        auto *relayRate = serialCard->findChild<QComboBox *>("devicePressureRateComboFpgaEditor");
        const auto numericPresets = [](QComboBox *combo) {
            QStringList result;
            for (int i = 0; i < combo->count(); ++i) {
                bool numeric;
                combo->itemText(i).toDouble(&numeric);
                if (numeric) result.append(combo->itemText(i));
            }
            return result;
        };
        const QStringList commonRates{"1", "2", "5", "10", "20", "50"};
        require(relayRate && numericPresets(relayRate) == commonRates, "FPGA polling presets use the common rates");
        selectComboData(deviceConfigPage->findChild<QComboBox *>("deviceSensorTransportPathCombo"),
                        "direct_devices", "enable local serial selectors");
        require(VaporView::isDarkThemeEnabled() == app.arguments().contains("--dark-popups"), "requested popup theme is active");
        auto *port = motionCard->findChild<QComboBox *>("emFwc3Port");
        auto *baud = serialCard->findChild<QComboBox *>("devicePressureBaudCombo");
        require(port && port->isEditable() && baud && baud->count() >= 3, "actual device selectors exist");
        auto *motor = motionCard->findChild<VaporView::Ground::Motion::MotionControlPage *>();
        require(motor, "motor configuration page exists");
        motor->setUiTestMode(true);
        motor->session()->disconnectDevice();
        port->addItem("STALE", "STALE");
        auto click = [](QWidget *widget, QPoint point) {
            for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent event(type, point, widget->mapToGlobal(point), Qt::LeftButton,
                                  type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(widget, &event);
            }
        };
        auto *history = serialCard->findChild<QComboBox *>("devicePressurePortCombo");
        auto *rate = serialCard->findChild<QComboBox *>("devicePressureRateCombo");
        require(history && history->itemDelegate()->property("vaporViewSerialPortHistoryDelegate").toBool() && rate,
                "actual device port and frequency selectors exist");
        auto *lidar = serialCard->findChild<QComboBox *>("deviceLidarRateCombo");
        require(numericPresets(rate) == commonRates && lidar && numericPresets(lidar) == commonRates + QStringList{"100"},
                "direct rate presets add only the device-specific refresh default");
        const QSignalBlocker block(history);
        history->clear();
        history->addItems({"COM7", "COM11", "COM42"});
        history->setItemData(1, true, Qt::UserRole + 1);
        for (auto *combo : {port, baud, history, rate}) {
            scrollArea->ensureWidgetVisible(combo, 20, 60);
            VaporViewTest::processEventsFor(100);
            if (combo == port) {
                click(port, QPoint(port->width() - 12, port->height() / 2));
                require(port->count() == 1 && port->itemText(0) == "UI-TEST-MOTOR",
                        "opening the motor selector refreshes stale serial options");
                port->hidePopup();
            }
            const QRect fieldGeometry = combo->geometry();
            for (int index : {0, combo->count() / 2, combo->count() - 1}) {
                combo->setCurrentIndex(index);
                click(combo, QPoint(combo->width() - 12, combo->height() / 2));
                auto *menu = qobject_cast<VaporView::SingleLevelPopupMenu *>(QApplication::activePopupWidget());
                require(menu && menu->isVisible(), "click opens the device selector");
                auto rows = menu->rows();
                require(rows.size() == combo->count() && rows[index]->isChecked(), "selected row is marked");
                if (rows.size() > 1)
                    require(!rows[(index + 1) % rows.size()]->mask().isEmpty(), "reveal starts at current row");
                VaporViewTest::processEventsFor(250);
                require(menu->mask().isEmpty(), "composited popup window stays unmasked");
                require(!menu->graphicsEffect(), "only the painted dropdown shadow is active");
                require(combo->geometry() == fieldGeometry, "opening a wider popup preserves the form layout");
                for (auto *row : rows) {
                    require(row->isVisible() && row->mask().isEmpty(), "every option is fully revealed");
                    auto *label = row->textLabel();
                    require(label->isHidden() ? row->width() >= row->sizeHint().width()
                                              : label->width() >= label->fontMetrics().horizontalAdvance(row->text()),
                            "each option fits alongside its badge and checkmark");
                }
                const int next = (index + 1) % rows.size();
                click(rows[next], rows[next]->rect().center());
                require(!menu->isVisible() && combo->currentIndex() == next, "click selects the row and closes popup");
            }
        }
        history->clear();
        for (int i = 0; i < 300; ++i) {
            history->addItem(QStringLiteral("COM%1").arg(i));
            history->setItemData(i, true, Qt::UserRole + 1);
        }
        const QString longestPort = QStringLiteral("COM299 (Virtual serial port for calibration)");
        history->setItemText(299, longestPort);
        history->setCurrentIndex(150);
        scrollArea->ensureWidgetVisible(history);
        history->showPopup();
        auto *menu = qobject_cast<VaporView::SingleLevelPopupMenu *>(QApplication::activePopupWidget());
        auto *list = menu ? menu->findChild<QListView *>("comboScrollList") : nullptr;
        require(list && list->model() == history->model() && list->currentIndex().row() == 150,
                "300 ports open on the selected model row without allocating per-port buttons");
        require(list->viewport()->width() >= history->fontMetrics().horizontalAdvance(longestPort) + 42,
                "an offscreen port fits with both history badge and checkmark");
        const QRect firstClip = list->mask().boundingRect();
        const QRect selectedRect = list->visualRect(list->currentIndex()).translated(list->viewport()->pos());
        require(firstClip.top() == selectedRect.top() && firstClip.height() == selectedRect.height(),
                "long port list also reveals only the selected row on the first frame");
        const auto initial = menu->geometry();
        VaporViewTest::processEventsFor(240);
        require(initial == menu->geometry() && list->mask().isEmpty() && list->verticalScrollBar()->maximum() > 0,
                "scrollable menu stays in place through reveal");
        const QRect field(history->mapToGlobal(QPoint()), history->size());
        const QRect viewport(list->viewport()->mapToGlobal(QPoint()), list->viewport()->size());
        require(!field.intersects(viewport) && list->viewport()->rect().contains(list->visualRect(list->currentIndex())),
                "scrollable menu keeps the selected port visible without covering the trigger");
        const int beforeWheel = list->verticalScrollBar()->value();
        const QPoint center = list->viewport()->rect().center();
        QWheelEvent wheel(center, list->viewport()->mapToGlobal(center), {}, QPoint(0, -120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(list->viewport(), &wheel);
        require(list->verticalScrollBar()->value() > beforeWheel, "wheel scrolls the model viewport");
        for (int key : {Qt::Key_End, Qt::Key_Return}) {
            QKeyEvent e(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(list, &e);
        }
        require(history->currentIndex() == 299 && !menu->isVisible(), "keyboard can select the last offscreen port");
        window.close();
        VaporView::setSettingsWritesSuspended(false);
        return 0;
    }
    if (motionWidthOnly)
    {
        auto *transportSwitch = window.findChild<QWidget *>(QStringLiteral("titleSensorTransportSwitch"));
        auto *path = deviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSensorTransportPathCombo"));
        require(transportSwitch && transportSwitch->isHidden() && path && path->currentData() == QStringLiteral("fpga_relay"),
                "default FPGA layout keeps developer controls hidden");
        auto *emFwc3 = motionCard->findChild<QWidget *>(QStringLiteral("emFwc3ConnectionPanel"));
        auto *stepper = motionCard->findChild<QWidget *>(QStringLiteral("fpgaMotorRun"));
        auto *stepperHost = motionCard->findChild<QWidget *>(QStringLiteral("fpgaEmbeddedMotor"));
        require(emFwc3 && stepper && stepperHost && stepperHost->isAncestorOf(stepper),
                "motion control owns flat EM-FWC3 and FPGA stepper content");
        auto *fpgaPage = window.findChild<QWidget *>(QStringLiteral("fpgaControlPage"));
        require(fpgaPage && !fpgaPage->findChild<QWidget *>(QStringLiteral("fpgaMotorRun")),
                "the stepper controls have moved out of the advanced FPGA tab");
        const int minimumWidth = motionCard->minimumWidth();
        int previousWidth = 0;
        for (const int width : {1280, 1480, 2000, 2400}) {
            window.resize(width, 800);
            VaporViewTest::processEventsFor(180);
            activateLayouts(&window);
            VaporViewTest::processEventsFor(100);
            const QRect serialBounds = rectInPage(serialCard, scrollArea->widget());
            const QRect motionBounds = rectInPage(motionCard, scrollArea->widget());
            const auto margins = scrollArea->widget()->layout()->contentsMargins();
            if (motionBounds.left() <= serialBounds.right())
                std::cerr << "Default FPGA motion layout at " << width << ": viewport=" << scrollArea->viewport()->width()
                          << " serial=" << serialBounds.width() << "/" << serialCard->sizeHint().width()
                          << " motion minimum=" << motionCard->minimumSizeHint().width() << '\n';
            require(motionBounds.left() > serialBounds.right() && motionBounds.top() == serialBounds.top(),
                    "default FPGA motion card sits alongside serial devices at desktop widths");
            if (width >= 2000)
                require(serialCard->width() > serialCard->sizeHint().width() + 20, "serial card expands on wide desktops");
            require(scrollArea->horizontalScrollBar()->maximum() == 0, "both cards fit horizontally");
            auto *emTab = motionCard->findChild<QPushButton *>("deviceAttenuatorTab");
            auto *fpgaTab = motionCard->findChild<QPushButton *>("deviceStepperTab");
            require(emTab && fpgaTab && emTab->isChecked() && emFwc3->isVisible() && !stepper->isVisible(),
                    "attenuator page opens first");
            if (width == 1280) {
                auto *baud = serialCard->findChild<QComboBox *>("deviceEpsilonBaudComboFpgaEditor");
                require(baud && baud->lineEdit() && baud->lineEdit()->placeholderText() == QStringLiteral("波特率"),
                        "baud editor displays the complete placeholder");
                auto *edit = baud->lineEdit();
                for (const auto &sample : {QStringLiteral("波特率"), QStringLiteral("921600"), QStringLiteral("460800")})
                    require(edit->contentsRect().width() - edit->textMargins().left() - edit->textMargins().right()
                                >= edit->fontMetrics().horizontalAdvance(sample) + 4, "baud editor fits complete baud values");
            }
            fpgaTab->click();
            auto *slider = motionCard->findChild<QFrame *>("deviceMotorTabsSelectionThumb");
            require(slider && VaporViewTest::processEventsUntil(1500, [&] {
                return slider->geometry() == fpgaTab->geometry();
            }), "motor slider settles on the stepper tab");
            require(!stepper->isEnabled() && motionCard->rect().contains(rectInPage(stepperHost, motionCard)),
                    "offline stepper actions stay disabled inside the embedded card");
            require(fpgaTab->isChecked() && !emTab->isChecked() && stepper->isVisible() && !emFwc3->isVisible(),
                    "stepper tab opens its motor controls");
            emTab->click();
            require(emFwc3->isVisible() && !stepper->isVisible(), "attenuator tab restores its controls");
            require(std::abs(motionBounds.right() - (scrollArea->widget()->width() - margins.right() - 1)) <= 2,
                    "motion card fills the remaining width");
            require(motionCard->minimumWidth() == minimumWidth, "motion card minimum width is unchanged");
            require(previousWidth == 0 || motionCard->width() > previousWidth, "motion card grows with the page");
            previousWidth = motionCard->width();
            if (width == 1280) {
                for (bool english : {false, true}) {
                    if (english) {
                        require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "switch to English");
                        VaporViewTest::processEventsFor(180);
                        activateLayouts(&window);
                        VaporViewTest::processEventsFor(100);
                    }
                    require(emTab->text() == (english ? QStringLiteral("EM-FWC3") : QStringLiteral("EM-FWC3 衰减片电机")) &&
                            fpgaTab->text() == (english ? QStringLiteral("Stepper Motor") : QStringLiteral("步进电机")),
                            "motor tabs use the complete device names");
                    require(emTab->icon().isNull() && fpgaTab->icon().isNull(), "both motor tabs use text only");
                    for (auto *tab : {emTab, fpgaTab})
                        require(tab->width() >= tab->sizeHint().width() && motionCard->rect().contains(rectInPage(tab, motionCard)),
                                "both motor tab labels fit inside the motion card");

                    require(rectInPage(motionCard, scrollArea->widget()).left() > rectInPage(serialCard, scrollArea->widget()).right() &&
                                scrollArea->horizontalScrollBar()->maximum() == 0, "both motor tab languages fit the side-by-side layout");
                }
                require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "restore Chinese");
                VaporViewTest::processEventsFor(100);
            }
        }
        for (bool english : {false, true}) {
            if (english) require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "switch motion controls to English");
            for (int scale : {100, 130}) {
                auto actions = window.findChildren<QAction *>();
                auto zoom = std::find_if(actions.begin(), actions.end(), [scale](QAction *action) {
                    return action->data().toInt() == scale;
                });
                require(zoom != actions.end(), "font scale action exists");
                (*zoom)->trigger();
                VaporViewTest::processEventsFor(180);
                activateLayouts(&window);
                window.resize(1280, 800);
                VaporViewTest::processEventsFor(120);
                activateLayouts(&window);
                require(window.size() == QSize(1280, 800), "motion controls fit the requested window size");
                auto *port = emFwc3->findChild<QComboBox *>("emFwc3Port");
                require(port && port->lineEdit(), "motor port has an editable field");
                auto *edit = port->lineEdit();
                for (bool dark : {false, true}) {
                    if (dark) require(QMetaObject::invokeMethod(&window, "onToggleTheme"), "toggle motion theme");
                    for (const char *tab : {"deviceAttenuatorTab", "deviceStepperTab"}) {
                        motionCard->findChild<QPushButton *>(tab)->click();
                        VaporViewTest::processEventsFor(120);
                        activateLayouts(motionCard);
                        VaporViewTest::processEventsFor(200);
                        require(VaporView::isDarkThemeEnabled() == dark, "motion theme is active");
                        if (port->isVisible()) {
                            const int available = edit->contentsRect().width() - edit->textMargins().left() - edit->textMargins().right();
                            auto *readback = emFwc3->findChild<QLabel *>("emFwc3SpeedReadback");
                            require(readback && readback->height() >= readback->heightForWidth(readback->width()),
                                    "motor speed readback fits when translated text wraps");
                            auto *caption = port->parentWidget()->findChild<QLabel *>("emFwc3PortLabel");
                            require(caption && caption->text() == (english ? QStringLiteral("Port") : QStringLiteral("串口")) &&
                                    caption->geometry().right() < port->x(), "translated port label precedes selector");
                            for (const auto &sample : {QStringLiteral("COM9"), QStringLiteral("COM12"), QStringLiteral("未选择串口"), QStringLiteral("无可用串口")})
                                require(available >= edit->fontMetrics().horizontalAdvance(sample) + 4, "motor port fits serial names and placeholders");
                        }
                        require(VaporViewTest::processEventsUntil(3000, [&] {
                            QList<QRect> occupied;
                            for (auto *button : motionCard->findChildren<QPushButton *>()) {
                                if (!button->isVisible()) continue;
                                const QRect bounds = rectInPage(button, motionCard);
                                const int padding = button->isCheckable() ? 8 : 10;
                                if (button->width() < button->fontMetrics().horizontalAdvance(button->text()) + padding ||
                                    button->height() < button->fontMetrics().height() || !motionCard->rect().contains(bounds))
                                    return false;
                                for (const auto &other : occupied)
                                    if (bounds.intersects(other)) return false;
                                occupied.append(bounds);
                            }
                            return true;
                        }), "motion button labels fit inside the card without overlap");
                    }
                    motionCard->findChild<QPushButton *>("deviceAttenuatorTab")->click();
                }
                require(QMetaObject::invokeMethod(&window, "onToggleTheme"), "restore motion theme");
            }
        }
        require(QMetaObject::invokeMethod(&window, "onSwitchLanguage"), "restore Chinese motion controls");
        for (auto *action : window.findChildren<QAction *>())
            if (action->data().toInt() == 100) { action->trigger(); break; }
        window.resize(window.minimumWidth(), 760);
        VaporViewTest::processEventsFor(180);
        activateLayouts(&window);
        VaporViewTest::processEventsFor(100);
        require(rectInPage(motionCard, scrollArea->widget()).top() > rectInPage(serialCard, scrollArea->widget()).bottom(),
                "narrow layout stacks motion below devices");
        require(motionCard->minimumWidth() == minimumWidth, "narrow layout preserves motion minimum width");
        const auto contentMargins = scrollArea->widget()->layout()->contentsMargins();
        const int summaryWidth = linkStatusCard->parentWidget()->minimumSizeHint().width() + contentMargins.left() + contentMargins.right();
        require(scrollArea->widget()->width() <= std::max(scrollArea->viewport()->width(), summaryWidth) + 2,
                "stacked cards do not make the page wider than the telemetry summary requires");
        motionCard->findChild<QPushButton *>("deviceStepperTab")->click();
        require(!stepperHost->findChild<QWidget *>(QStringLiteral("sectionTitleBar")), "embedded stepper has no nested title");
        auto *showReadbacks = stepperHost->findChild<QPushButton *>(QStringLiteral("fpgaMotorShowReadbacks"));
        auto *readback = stepperHost->findChild<QLabel *>(QStringLiteral("fpgaRegister6708"));
        auto *status = stepperHost->findChild<QLabel *>(QStringLiteral("fpgaMotorSafetyStatus"));
        auto *steps = stepperHost->findChild<QDoubleSpinBox *>(QStringLiteral("fpgaMotorSteps"));
        require(showReadbacks && showReadbacks->isVisible() && !showReadbacks->isChecked() &&
                readback && !readback->isVisible() && status && status->isVisible() && steps &&
                rectInPage(status, stepperHost).right() < rectInPage(showReadbacks, stepperHost).left(),
                "safety status and register toggle share a row above the motor controls");
        steps->setValue(-120);
        showReadbacks->click();
        require(showReadbacks->isChecked() && readback->isVisible() && !stepper->isVisible() && !steps->isVisible() && status->isVisible(),
                "register readbacks replace the controls and keep the title bar visible");
        showReadbacks->click();
        require(!showReadbacks->isChecked() && !readback->isVisible() && stepper->isVisible() && steps->isVisible() && steps->value() == -120,
                "returning to the controls preserves edited values");
        window.close();
        VaporView::setSettingsWritesSuspended(false);
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--summary-spacing-only")))
    {
        for (const int width : {1280, 2400, 800}) {
            window.resize(width, 760);
            VaporViewTest::processEventsFor(180);
            activateLayouts(&window);
            auto *summary = linkStatusCard->findChild<QWidget *>(QStringLiteral("homeTelemetrySummaryContainer"));
            require(summary, "device summary container exists");
            const auto sections = summary->findChildren<QFrame *>(QStringLiteral("homeTelemetrySectionCard"));
            require(sections.size() == 3, "device summary has three sections");
            for (auto *section : sections) {
                requirePillsUseWidestColumnWidth(section, "summary columns retain their aligned widths", section->parentWidget() != summary);
                requirePillLabelsFit(section, "summary labels fit after resizing");
            }
        }
        VaporView::setSettingsWritesSuspended(false);
        return 0;
    }
    auto *summaryRow = linkStatusCard->parentWidget();
    require(summaryRow->parentWidget() == serialCard->parentWidget(),
            "telemetry row and serial configuration card are siblings");
    require(!findTelemetrySummarySourcePill(linkStatusCard), "device summary title has no duplicate source pill");
    const auto capsules = serialCard->findChildren<QFrame *>(QStringLiteral("deviceConfigDeviceCapsule"));
    require(capsules.size() == 10, "each device has a status capsule");
    for (auto *capsule : capsules) {
        auto *label = capsule->findChild<QLabel *>();
        require(label && capsule->property("state").isValid() && capsule->property("state") == label->property("state"),
                "device labels share the status color of their capsule");
    }
    const auto oldTheme = qApp->property("vaporViewDarkTheme");
    for (bool dark : {false, true}) {
        qApp->setProperty("vaporViewDarkTheme", dark);
        using VaporView::Ground::MainSupport::deviceConfigRemoteIconColor;
        require(deviceConfigRemoteIconColor(VaporView::CommandId::ConnectDevice) == QColor("#40C977") &&
                    deviceConfigRemoteIconColor(VaporView::CommandId::DisconnectDevice) == QColor("#D24A30"),
                "connect and disconnect colors are theme invariant");
    }
    qApp->setProperty("vaporViewDarkTheme", oldTheme);

    const QMargins margins = scrollArea->widget()->layout()
        ? scrollArea->widget()->layout()->contentsMargins()
        : QMargins();
    const int expectedCardWidth = scrollArea->viewport()->width() - margins.left() - margins.right();
    const QRect linkRect = rectInPage(summaryRow, deviceConfigPage);
    const QRect serialRect = rectInPage(serialCard, deviceConfigPage);
    require(linkRect.top() < serialRect.top(),
            "link-status card is on the first row");
    require(serialRect.top() > linkRect.bottom(),
            "serial configuration card is on the second row");
    require(std::abs(linkRect.left() - serialRect.left()) <= 2,
            "device configuration cards share the same left edge");
    require(std::abs(summaryRow->width() - expectedCardWidth) <= 4,
            "telemetry row fills the main content width");
    require(serialCard->width() <= expectedCardWidth + 4,
            "serial configuration card stays within the available width");

    for (const auto& scenario : {std::pair<int, bool>{2400, true}, {window.minimumWidth(), false}, {2400, true}})
    {
        window.resize(scenario.first, 760);
        VaporViewTest::processEventsFor(180);
        activateLayouts(&window);
        VaporViewTest::processEventsFor(100);
        const QRect deviceBounds = rectInPage(serialCard, scrollArea->widget());
        const QRect motionBounds = rectInPage(motionCard, scrollArea->widget());
        require(!deviceBounds.intersects(motionBounds), "device and motion cards do not overlap");
        require(scrollArea->widget()->rect().contains(deviceBounds) &&
                    scrollArea->widget()->rect().contains(motionBounds),
                "device and motion cards stay within the page content");
        if (scenario.second)
        {
            require(motionBounds.left() > deviceBounds.right() &&
                        std::abs(motionBounds.top() - deviceBounds.top()) <= 2,
                    "wide page places motion control to the right of device configuration");
            require(std::abs(motionBounds.height() - deviceBounds.height()) <= 2,
                    "side-by-side device and motion cards share a height");
            require(scrollArea->horizontalScrollBar()->maximum() == 0,
                    "side-by-side cards fit without horizontal overflow");
        }
        else
        {
            require(motionBounds.top() > deviceBounds.bottom(),
                    "narrow page places motion control below device configuration");
        }
    }
    auto *continuousBody = motionCard->findChild<QWidget *>(QStringLiteral("emFwc3ContinuousBody1"));
    auto *continuousReverse = motionCard->findChild<QPushButton *>(QStringLiteral("emFwc3Reverse1"));
    auto *continuousForward = motionCard->findChild<QPushButton *>(QStringLiteral("emFwc3Forward1"));
    require(continuousBody && continuousReverse && continuousForward &&
                !continuousBody->isHidden() && !continuousReverse->isHidden() && !continuousForward->isHidden() &&
                motionCard->rect().contains(QRect(continuousBody->mapTo(motionCard, QPoint()), continuousBody->size())),
            "visible continuous controls stay inside motion card");
    require(std::abs(serialCard->height() - motionCard->height()) <= 2,
            "motion and device cards remain aligned in a wide window");
    const auto setFontScale = [&window](int scale) {
        for (QAction *action : window.findChildren<QAction *>())
        {
            if (action->data().toInt() == scale)
            {
                action->trigger();
                VaporViewTest::processEventsFor(180);
                activateLayouts(&window);
                return;
            }
        }
        require(false, "font scale action exists");
    };
    setFontScale(100);
    const qreal standardFontSize = QApplication::font().pointSizeF();
    setFontScale(130);
    window.resize(2400, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    VaporViewTest::processEventsFor(100);
    const qreal scaledFontSize = QApplication::font().pointSizeF();
    const QRect scaledSerial = rectInPage(serialCard, scrollArea->widget());
    const QRect scaledMotion = rectInPage(motionCard, scrollArea->widget());
    const bool scaledCardsAligned = scaledMotion.left() > scaledSerial.right() &&
        std::abs(scaledMotion.top() - scaledSerial.top()) <= 2 &&
        std::abs(scaledMotion.height() - scaledSerial.height()) <= 2;
    const int serialMinimumHeight = serialCard->minimumSizeHint().height();
    // The stepper status wraps. Compare against the required height at the actual column width.
    const int motionMinimumHeight = motionCard->heightForWidth(motionCard->width());
    const bool scaledCardsFit = scaledSerial.height() >= serialMinimumHeight &&
        scaledMotion.height() >= motionMinimumHeight;
    bool scaledControlsFit = true;
    for (const QString& name : {QStringLiteral("emFwc3Target1"), QStringLiteral("emFwc3Step1"),
                                 QStringLiteral("emFwc3Speed"), QStringLiteral("emFwc3StopAll")})
    {
        QWidget *control = motionCard->findChild<QWidget *>(name);
        if (!control || !motionCard->rect().contains(rectInPage(control, motionCard)))
        {
            scaledControlsFit = false;
            std::cerr << "130% motion control outside card: " << name.toStdString() << '\n';
        }
    }
    QLabel *lastDeviceLabel = findExactLabel(serialCard, QStringLiteral("SHT45"));
    scaledControlsFit = scaledControlsFit && lastDeviceLabel &&
        serialCard->rect().contains(rectInPage(lastDeviceLabel, serialCard));
    requireLabelFits(findExactLabel(serialCard, QStringLiteral("原位 TEC103")),
                     "two-line device label fits at 130 percent font scale");
    if (!scaledCardsAligned || !scaledCardsFit || !scaledControlsFit)
    {
        std::cerr << "130% layout: window=" << window.width() << 'x' << window.height()
                  << " viewport=" << scrollArea->viewport()->width() << 'x' << scrollArea->viewport()->height()
                  << " content=" << scrollArea->widget()->width() << 'x' << scrollArea->widget()->height()
                  << " serial=" << scaledSerial.x() << ',' << scaledSerial.y() << ','
                  << scaledSerial.width() << ',' << scaledSerial.height()
                  << " serialHint=" << serialCard->sizeHint().width() << 'x' << serialCard->sizeHint().height()
                  << " serialMinHeight=" << serialMinimumHeight
                  << " motion=" << scaledMotion.x() << ',' << scaledMotion.y() << ','
                  << scaledMotion.width() << ',' << scaledMotion.height()
                  << " motionHint=" << motionCard->sizeHint().width() << 'x' << motionCard->sizeHint().height()
                  << " motionMinHeight=" << motionMinimumHeight
                  << " font=" << standardFontSize << "->" << scaledFontSize << '\n';
    }
    setFontScale(100);
    const qreal restoredFontSize = QApplication::font().pointSizeF();
    require(scaledFontSize > standardFontSize * 1.2 &&
                std::abs(restoredFontSize - standardFontSize) < 0.1,
            "font scale changes to 130 percent and returns to 100 percent");
    require(scaledCardsAligned, "wide cards remain aligned at 130 percent font scale");
    require(scaledCardsFit, "wide cards fit their minimum content height at 130 percent font scale");
    require(scaledControlsFit, "wide cards keep their controls inside their bounds at 130 percent font scale");
    window.resize(1280, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    window.resize(1200, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    require(serialCard->width() <= scrollArea->viewport()->width() - margins.left() - margins.right() + 4,
            "serial configuration card stays within the narrower viewport");
    window.resize(1280, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    require(cardHasAnyLabel(linkStatusCard,
                            QStringList() << QStringLiteral("记录") << QStringLiteral("Record")),
            "link-status card includes the remote recording state field");
    require(cardHasAnyLabel(linkStatusCard,
                            QStringList() << QStringLiteral("空闲磁盘") << QStringLiteral("Free Disk")),
            "link-status card includes the remaining sky disk field");
    require(cardHasAnyLabel(linkStatusCard, QStringList() << QStringLiteral("CRC")),
            "link-status card includes the CRC error field");

    QWidget *summaryContainer =
        linkStatusCard->findChild<QWidget *>(QStringLiteral("homeTelemetrySummaryContainer"));
    require(summaryContainer != nullptr, "link-status card exposes its summary container");
    require(qobject_cast<QVBoxLayout *>(summaryContainer->layout()) != nullptr,
            "link-status summary stacks the rates row above device data");
    QList<QFrame *> subCards =
        summaryContainer->findChildren<QFrame *>(QStringLiteral("homeTelemetrySectionCard"));
    require(subCards.size() == 3,
            "link-status card keeps the three telemetry summary subcards");
    std::sort(subCards.begin(), subCards.end(), [summaryContainer](QFrame *left, QFrame *right) {
        const QPoint leftPos = left->mapTo(summaryContainer, QPoint());
        const QPoint rightPos = right->mapTo(summaryContainer, QPoint());
        return std::make_tuple(leftPos.y(), leftPos.x()) < std::make_tuple(rightPos.y(), rightPos.x());
    });
    const auto requireRateColumns = [&](const QStringList& expected) {
        QFrame *card = subCards.at(0);
        const auto rows = pillRows(card);
        require(rows.size() == 3, "data-rate subcard has three rows");
        for (int row = 0; row < rows.size(); ++row)
            require(pillNames(rows.at(row)) == expected.mid(2 * row, 2),
                    "data-rate rows pair telemetry on the left with waveform acquisition on the right");
        requireAlignedColumns(card, 2, "data-rate subcard keeps all rows aligned to two columns");
        requirePillsUseWidestColumnWidth(card, "data-rate subcard uses each column's widest pill", true);
        requirePillLabelsFit(card, "data-rate subcard pill labels fit without clipping");
    };
    const auto checkRateLanguages = [&](const QStringList& chinese, const QStringList& english) {
        const auto switchLanguage = [&]() {
            require(QMetaObject::invokeMethod(&window, "onSwitchLanguage", Qt::DirectConnection),
                    "device configuration can switch languages");
            VaporViewTest::processEventsFor(100);
            activateLayouts(&window);
        };
        requireRateColumns(chinese);
        switchLanguage();
        requireRateColumns(english);
        switchLanguage();
    };
    requirePillsUseWidestColumnWidth(subCards.at(1),
                                     "link-rate subcard uses each column's widest pill", true);
    requirePillLabelsFit(subCards.at(1),
                         "link-rate subcard pill labels fit without clipping");
    const QList<QFrame *> linkPills =
        subCards.at(1)->findChildren<QFrame *>(QStringLiteral("homeTelemetrySummaryPill"));
    require(linkPills.size() == 3,
            "link-rate subcard keeps only the three bitrate capsules");
    for (QFrame *pill : linkPills)
    {
        const QString name = pillName(pill);
        require(name != QStringLiteral("目标") && name != QStringLiteral("Target"),
                "link-rate subcard does not contain a target capsule");
    }

    const QList<QList<QFrame *>> dataRows = pillRows(subCards.at(2));
    const QStringList firstDataRow = dataRows.isEmpty() ? QStringList() : pillNames(dataRows.first());
    const bool chineseStatusRow =
        firstDataRow.mid(0, 3) == (QStringList() << QStringLiteral("空闲磁盘") << QStringLiteral("记录") << QStringLiteral("CRC"));
    const bool englishStatusRow =
        firstDataRow.mid(0, 3) == (QStringList() << QStringLiteral("Free Disk") << QStringLiteral("Record") << QStringLiteral("CRC"));
    const int dataColumns = firstDataRow.size();
    require((dataColumns == 6 || dataColumns == 4 || dataColumns == 3) &&
                dataRows.size() == 12 / dataColumns + 1 && dataRows.last().size() == 1 &&
                std::all_of(dataRows.cbegin(), dataRows.cend() - 1, [dataColumns](const auto& row) { return row.size() == dataColumns; }) &&
                (chineseStatusRow || englishStatusRow),
            "data subcard places disk, recording state, and CRC on the first row");
    requireAlignedColumns(subCards.at(2), dataColumns,
                          "data subcard keeps all rows aligned to the same columns");
    requirePillsUseWidestColumnWidth(subCards.at(2),
                                     "data subcard uses each column's widest pill");
    requirePillLabelsFit(subCards.at(2),
                         "data subcard pill labels fit without clipping");
    for (const auto& scenario : {std::pair<int, int>{2400, 6}, {800, 0}, {1280, dataColumns}})
    {
        window.resize(scenario.first, 760);
        VaporViewTest::processEventsFor(180);
        activateLayouts(&window);
        VaporViewTest::processEventsFor(100);
        const auto rows = pillRows(subCards.at(2));
        require(!rows.isEmpty() && (scenario.second ? rows.first().size() == scenario.second : rows.first().size() >= 2 && rows.first().size() <= dataColumns),
                "data subcard switches columns when the window width changes");
        requireAlignedColumns(subCards.at(2), rows.first().size(),
                              "data subcard columns remain aligned after resizing");
        requirePillLabelsFit(subCards.at(2), "data subcard labels fit after resizing");
    }
    window.resize(1280, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);

    const int summaryTop = summaryContainer->layout()->contentsMargins().top();
    const QRect rateRect = rectInPage(subCards.at(0), summaryContainer);
    const QRect linkRateRect = rectInPage(subCards.at(1), summaryContainer);
    const QRect dataRect = rectInPage(subCards.at(2), summaryContainer);
    require((linkRateRect.left() > rateRect.right() && std::abs(linkRateRect.top() - rateRect.top()) <= 2) ||
                (linkRateRect.top() > rateRect.bottom() && std::abs(linkRateRect.left() - rateRect.left()) <= 2),
            "link rate sits beside or directly below data frequency");
    require(dataRect.top() > std::max(rateRect.bottom(), linkRateRect.bottom()) &&
                std::abs(dataRect.left() - rateRect.left()) <= 2 && std::abs(rateRect.top() - summaryTop) <= 2,
            "data sits directly below both rates");
    for (QFrame *subCard : subCards)
    {
        const QRect subRect = rectInPage(subCard, summaryContainer);
        require(summaryContainer->rect().contains(subRect), "summary contains each telemetry subcard");
        require(subCard->property("dataColumns").isValid() ? subRect.width() == subCard->minimumWidth() :
                    (subCard->sizePolicy().horizontalPolicy() == QSizePolicy::Fixed &&
                     std::abs(subRect.width() - subCard->sizeHint().width()) <= 2),
                "link-status subcard width follows its widest content row");
    }

    const QStringList formattedDeviceLabels{
        QStringLiteral("EPSILON2-D4G\n组合导航"),
        QStringLiteral("PTB210\n气压计"),
        QStringLiteral("HC2A\n温湿度计"),
        QStringLiteral("SDFM300\n激光测距"),
        QStringLiteral("原位 TEC103"),
        QStringLiteral("遥测 TEC103"),
        QStringLiteral("AI-8288D92J0\n六路温控器"),
    };
    for (const QString& labelText : formattedDeviceLabels)
    {
        requireLabelFits(findExactLabel(serialCard, labelText),
                         "serial configuration uses model-plus-device labels without clipping");
        require((findExactLabel(serialCard, labelText)->alignment() & Qt::AlignHorizontal_Mask) == Qt::AlignHCenter,
                "serial configuration device names are horizontally centered");
    }
    int widestDeviceLabelText = 0;
    int deviceLabelWidth = -1;
    for (const QString& labelText : formattedDeviceLabels)
    {
        QLabel *label = findExactLabel(serialCard, labelText);
        require(label != nullptr, "serial configuration device label exists for width measurement");
        for (const QString& line : labelText.split(QLatin1Char('\n')))
            widestDeviceLabelText = std::max(widestDeviceLabelText,
                                             label->fontMetrics().horizontalAdvance(line));
        if (deviceLabelWidth < 0)
        {
            deviceLabelWidth = label->parentWidget()->width();
        }
        require(std::abs(label->parentWidget()->width() - deviceLabelWidth) <= 1,
                "serial configuration device labels share one content-driven column width");
    }
    require(deviceLabelWidth >= widestDeviceLabelText &&
                deviceLabelWidth <= widestDeviceLabelText + 20,
            "serial configuration device column uses the widest formatted label without extra width");
    const QStringList serialColumnHeaders{
        QStringLiteral("设备"),
        QStringLiteral("串口/主机"),
        QStringLiteral("波特率/端口"),
        QStringLiteral("频率/轮询"),
        QStringLiteral("启用"),
        QStringLiteral("操作"),
    };
    for (const QString& headerText : serialColumnHeaders)
    {
        requireLabelFits(findExactLabel(serialCard, headerText),
                         "serial configuration column headers are visible and fit");
    }
    auto *epsilonPacketRatesButton =
        serialCard->findChild<QPushButton *>(QStringLiteral("deviceEpsilonPacketRatesButton"));
    require(epsilonPacketRatesButton && epsilonPacketRatesButton->width() < 194 &&
                epsilonPacketRatesButton->width() >= epsilonPacketRatesButton->fontMetrics().horizontalAdvance(epsilonPacketRatesButton->text()) + 16,
            "packet-rate button fits its text without the old oversized minimum width");
    requireHeaderAboveWidget(serialCard,
                             findExactLabel(serialCard, QStringLiteral("设备")),
                             findExactLabel(serialCard, QStringLiteral("EPSILON2-D4G\n组合导航")),
                             "device column header sits above the device names");
    requireHeaderAboveWidget(serialCard,
                             findExactLabel(serialCard, QStringLiteral("串口/主机")),
                             serialCard->findChild<QWidget *>(QStringLiteral("deviceEpsilonPortCombo")),
                             "serial-port column header sits above port selectors");
    requireHeaderAboveWidget(serialCard,
                             findExactLabel(serialCard, QStringLiteral("波特率/端口")),
                             serialCard->findChild<QWidget *>(QStringLiteral("deviceEpsilonBaudCombo")),
                             "baud-rate column header sits above baud selectors");
    requireHeaderAboveWidget(serialCard,
                             findExactLabel(serialCard, QStringLiteral("频率/轮询")),
                             epsilonPacketRatesButton,
                             "rate column header sits above the EPSILON packet-rate entry");
    require(!findExactLabel(serialCard,QStringLiteral("来源")),"source column removed from independent devices");
    QLabel *actionHeader = findExactLabel(serialCard, QStringLiteral("操作"));
    require(actionHeader != nullptr, "link-action column header exists");
    int centeredActionCount = 0;
    QToolButton *temperatureActionButton = nullptr;
    QToolButton *remoteTecActionButton = nullptr;
    QToolButton *tcpWaveActionButton = nullptr;
    const QRect actionHeaderRect(actionHeader->mapTo(serialCard, QPoint(0, 0)), actionHeader->size());
    for (QToolButton *button : serialCard->findChildren<QToolButton *>())
    {
        if (!button->isVisible() || button->property("deviceConfigRemoteAction").toString().isEmpty())
        {
            continue;
        }
        const QRect buttonRect(button->mapTo(serialCard, QPoint(0, 0)), button->size());
        if (std::abs(buttonRect.center().x() - actionHeaderRect.center().x()) > 1)
        {
            std::cerr << "Link-action icon is not centered: headerCenter="
                      << actionHeaderRect.center().x()
                      << " buttonCenter=" << buttonRect.center().x() << '\n';
        }
        require(std::abs(buttonRect.center().x() - actionHeaderRect.center().x()) <= 1,
                "link-action icons are centered under the link-action column header");
        if (button->property("deviceConfigRemoteDevice").toInt() ==
            static_cast<int>(VaporView::SkyDeviceId::Tec103InSitu))
        {
            temperatureActionButton = button;
        }
        if (button->property("deviceConfigRemoteDevice").toInt() ==
            static_cast<int>(VaporView::SkyDeviceId::Tec103Remote))
        {
            remoteTecActionButton = button;
        }
        if (button->property("deviceConfigRemoteDevice").toInt() ==
            static_cast<int>(VaporView::SkyDeviceId::WaveTcp))
        {
            tcpWaveActionButton = button;
        }
        ++centeredActionCount;
    }
    require(centeredActionCount == 10,
            "serial configuration exposes ten centered link-action icons including internal sensors");
    require(temperatureActionButton && remoteTecActionButton && temperatureActionButton != remoteTecActionButton,
            "direct configuration binds distinct link actions to in-situ and remote TEC103 IDs");
    require(tcpWaveActionButton != nullptr,
            "serial configuration exposes the TCP waveform link-action icon");
    auto *pressureSourceCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("devicePressureSourceCombo"));
    auto *humiditySourceCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceHumiditySourceCombo"));
    require(!pressureSourceCombo && !humiditySourceCombo,"environmental source selectors are removed");
    requireLabelFits(findExactLabel(serialCard, QStringLiteral("PTB210\n气压计")),
                     "pressure device row restores the model-plus-device label");
    requireLabelFits(findExactLabel(serialCard, QStringLiteral("HC2A\n温湿度计")),
                     "humidity device row restores the model-plus-device label");
    QLabel *tcpWaveDeviceLabel = findExactLabel(serialCard, QStringLiteral("TCP 波形"));
    requireLabelFits(tcpWaveDeviceLabel,
                     "TCP waveform row label fits in the device configuration card");
    auto *deviceTcpWaveHostEdit =
        serialCard->findChild<QLineEdit *>(QStringLiteral("deviceTcpWaveHostEdit"));
    auto *deviceTcpWavePortSpin =
        serialCard->findChild<QSpinBox *>(QStringLiteral("deviceTcpWavePortSpin"));
    auto *deviceTcpWaveEnabledCheck =
        serialCard->findChild<QCheckBox *>(QStringLiteral("deviceTcpWaveEnabledCheck"));
    require(deviceTcpWaveHostEdit && deviceTcpWavePortSpin &&
                deviceTcpWaveHostEdit->isVisible() && deviceTcpWavePortSpin->isVisible(),
            "TCP waveform device row exposes visible host and port editors");
    require(deviceTcpWaveEnabledCheck && deviceTcpWaveEnabledCheck->isVisible() &&
                deviceTcpWaveEnabledCheck->isChecked(),
            "TCP waveform device row exposes a real enabled checkbox");
    auto *tcpWaveHostEdit = window.findChild<QLineEdit *>(QStringLiteral("tcpWaveHostEdit"));
    auto *tcpWavePortEdit = window.findChild<QLineEdit *>(QStringLiteral("tcpWavePortEdit"));
    require(tcpWaveHostEdit && tcpWavePortEdit,
            "home TCP wave source controls exist for endpoint synchronization");
    deviceTcpWaveHostEdit->setText(QStringLiteral("127.0.0.9"));
    deviceTcpWaveHostEdit->setFocus();
    require(QMetaObject::invokeMethod(deviceTcpWaveHostEdit,
                                      "editingFinished",
                                      Qt::DirectConnection),
            "device TCP host editor accepts the endpoint commit signal");
    deviceTcpWavePortSpin->setValue(9901);
    VaporViewTest::processEventsFor(60);
    require(tcpWaveHostEdit->text() == QStringLiteral("127.0.0.9") &&
                tcpWavePortEdit->text() == QStringLiteral("9901"),
            "local device-row endpoint edits synchronize to the home TCP wave card");

    auto *dataSourceModeSwitch =
        window.findChild<QPushButton *>(QStringLiteral("sourceModeOverviewSwitch"));
    auto *dataSourceModeSegmentedSwitch =
        qobject_cast<VaporView::Ground::Widgets::SegmentedSwitchButton *>(dataSourceModeSwitch);
    auto *titleBar = window.findChild<QWidget *>(QStringLiteral("customTitleBar"));
    auto *titleLayout = titleBar ? qobject_cast<QHBoxLayout *>(titleBar->layout()) : nullptr;
    const int sourceModeTitleIndex = titleLayout ? titleLayout->indexOf(dataSourceModeSwitch) : -1;
    int refreshPortsTitleIndex = -1;
    int connectTitleIndex = -1;
    if (titleLayout)
    {
        for (int index = 0; index < titleLayout->count(); ++index)
        {
            const QWidget *titleWidget = titleLayout->itemAt(index)->widget();
            if (!titleWidget)
            {
                continue;
            }
            const QString toolTip = titleWidget->toolTip();
            if (toolTip == QStringLiteral("刷新串口") || toolTip == QStringLiteral("Refresh ports"))
            {
                refreshPortsTitleIndex = index;
            }
            else if (toolTip == QStringLiteral("连接所有设备") || toolTip == QStringLiteral("Connect all devices"))
            {
                connectTitleIndex = index;
            }
        }
    }
    auto *epsilonPortCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceEpsilonPortCombo"));
    auto *epsilonBaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceEpsilonBaudCombo"));
    auto *epsilonRateCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceEpsilonRateCombo"));
    auto *pressurePortCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("devicePressurePortCombo"));
    auto *pressureBaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("devicePressureBaudCombo"));
    auto *humidityPortCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceHumidityPortCombo"));
    auto *humidityBaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceHumidityBaudCombo"));
    auto *lidarBaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceLidarBaudCombo"));
    auto *ai8DeviceLabel = findExactLabel(serialCard, QStringLiteral("AI-8288D92J0\n六路温控器"));
    require(tcpWaveDeviceLabel && ai8DeviceLabel &&
                tcpWaveDeviceLabel->mapTo(serialCard, QPoint(0, 0)).y() >
                    ai8DeviceLabel->mapTo(serialCard, QPoint(0, 0)).y(),
            "TCP waveform row is placed below the AI-8288 row");
    auto *remoteCard =
        deviceConfigPage->findChild<QGroupBox *>(QStringLiteral("deviceRemoteSkyConfigCard"));
    auto *remoteStatus =
        deviceConfigPage->findChild<QLabel *>(QStringLiteral("deviceRemoteSkyConfigStatus"));
    auto *remoteReadButton =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyReadButton"));
    auto *remoteApplyButton =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyApplyButton"));
    auto *remoteSaveButton =
        deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkySaveButton"));
    auto *rawJsonEdit =
        deviceConfigPage->findChild<QPlainTextEdit *>(QStringLiteral("deviceRemoteSkyRawJsonEdit"));
    auto *rd105SlaveSpin =
        deviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceRemoteSkyRd105SlaveSpin"));
    auto *ai8EnabledCheck =
        serialCard->findChild<QCheckBox *>(QStringLiteral("deviceRemoteAi8TemperatureEnabledCheck"));
    auto *temperatureEnabledCheck =
        serialCard->findChild<QCheckBox *>(QStringLiteral("deviceRemoteTemperatureEnabledCheck"));
    auto *temperaturePortCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperaturePortCombo"));
    auto *ai8PortCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceAi8TemperaturePortCombo"));
    auto *ai8BaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceAi8TemperatureBaudCombo"));
    auto *ai8RateCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceAi8TemperatureRateCombo"));
    auto *sensorTransportPathCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceSensorTransportPathCombo"));
    auto *skyTelemetryBaudCombo =
        deviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryBaudCombo"));
    require(dataSourceModeSwitch && dataSourceModeSegmentedSwitch && titleBar &&
                epsilonPortCombo && epsilonBaudCombo && epsilonRateCombo &&
                pressurePortCombo && pressureBaudCombo &&
                humidityPortCombo && humidityBaudCombo && lidarBaudCombo &&
                epsilonPacketRatesButton && sensorTransportPathCombo,
            "shared device config controls exist for target switching");
    require(epsilonPortCombo->currentText() == QStringLiteral("COM7") &&
                epsilonBaudCombo->currentText() == QStringLiteral("460800"),
            "legacy local serial settings load directly into the visible device page");
    require(lidarBaudCombo->currentText() == QStringLiteral("460800"),
            "legacy SDFM300 500000 setting falls back to the legal default");
    QSettings lidarFallbackSettings = VaporView::applicationConfigSettings();
    lidarFallbackSettings.beginGroup(QStringLiteral("MainWindow"));
    require(lidarFallbackSettings.value(QStringLiteral("serial/lidar_baud")).toString() ==
                QStringLiteral("460800"),
            "legacy SDFM300 baud setting is replaced by the legal default");
    lidarFallbackSettings.endGroup();
    bool foundLidarFallbackWarning = false;
    for (VaporView::Ground::Main::UiLogModel *model :
         window.findChildren<VaporView::Ground::Main::UiLogModel *>())
    {
        for (int row = 0; row < model->entryCount(); ++row)
        {
            const auto *entry = model->entryAt(row);
            if (entry && entry->record.fields.value(QStringLiteral("event")).toString() ==
                    QStringLiteral("lidar_persisted_baud_rejected"))
            {
                foundLidarFallbackWarning =
                    entry->record.level == VaporView::LogLevel::Warning &&
                    entry->record.fields.value(QStringLiteral("device")).toString() ==
                        QStringLiteral("SDFM300") &&
                    entry->record.fields.value(QStringLiteral("configured_baud")).toString() ==
                        QStringLiteral("500000") &&
                    entry->record.fields.value(QStringLiteral("fallback_baud")).toString() ==
                        QStringLiteral("460800");
            }
        }
    }
    require(foundLidarFallbackWarning,
            "legacy SDFM300 baud fallback emits a structured warning");
    QJsonObject localConfig = window.testLocalDeviceConfigSnapshot();
    require(localConfig.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("port")).toString() ==
                QStringLiteral("COM7") &&
                localConfig.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("baud")).toString() ==
                QStringLiteral("460800"),
            "legacy settings populate the non-UI local-device model");

    selectComboData(sensorTransportPathCombo,
                    QStringLiteral("fpga_relay"),
                    "local device config exposes the FPGA relay path");
    VaporViewTest::processEventsFor(60);
    auto *restore = serialCard->findChild<QPushButton *>(QStringLiteral("deviceConfigRestoreDefaultsButton"));
    auto *restoreHint = serialCard->findChild<QLabel *>(QStringLiteral("deviceConfigRestoreDefaultsHintLabel"));
    auto *tecTitlePort = window.findChild<QComboBox *>(QStringLiteral("temperatureTitlePortCombo"));
    auto *ai8TitlePort = window.findChild<QComboBox *>(QStringLiteral("ai8TitlePortCombo"));
    require(restore && restore->isVisible() && restore->isEnabled() && restoreHint && restoreHint->isHidden(),
            "disconnected sensors allow restoring defaults");
    auto *portHeader = findExactLabel(serialCard, QStringLiteral("串口/主机"));
    auto *autoDetect = serialCard->findChild<QPushButton *>(QStringLiteral("deviceConfigAutoDetectPortsButton"));
    require(autoDetect && autoDetect->isHidden() && portHeader && portHeader->isHidden() &&
                sensorTransportPathCombo->isHidden() && epsilonPortCombo->isHidden() &&
                pressurePortCombo->isHidden() && ai8PortCombo->isHidden(), "FPGA hides direct endpoints and transport selection");
    for (auto *combo : {tecTitlePort, ai8TitlePort})
        require(combo && !combo->isEnabled() && combo->currentText() == QStringLiteral("FPGA"), "temperature titles show the relay endpoint");
    require(!epsilonPortCombo->isEnabled() && !epsilonBaudCombo->isEnabled() &&
                !pressurePortCombo->isEnabled() && !pressureBaudCombo->isEnabled() &&
                !humidityPortCombo->isEnabled() && !humidityBaudCombo->isEnabled() &&
                !lidarBaudCombo->isEnabled() && !ai8PortCombo->isEnabled() &&
                !ai8BaudCombo->isEnabled() && !ai8RateCombo->isEnabled() &&
                !temperaturePortCombo->isEnabled() &&
                sensorTransportPathCombo->isEnabled(),
            "local FPGA relay prevents changes to the saved Direct serial and rate presets");
    selectComboData(sensorTransportPathCombo,
                    QStringLiteral("direct_devices"),
                    "local device config restores direct path after relay control check");
    VaporViewTest::processEventsFor(60);

    require(tecTitlePort->currentText() != QStringLiteral("FPGA") && ai8TitlePort->currentText() != QStringLiteral("FPGA"),
            "direct mode restores both serial port lists");
    epsilonBaudCombo->setCurrentText(QStringLiteral("123457"));
    VaporViewTest::processEventsFor(40);
    localConfig = window.testLocalDeviceConfigSnapshot();
    require(!epsilonBaudCombo->isEditable() &&
                epsilonBaudCombo->currentText() == QStringLiteral("460800") &&
                localConfig.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("baud")).toString() ==
                    QStringLiteral("460800"),
            "EPSILON connection rejects unsupported custom baud without changing the local model");

    const QJsonObject ai8BeforeInvalidDetection =
        localConfig.value(QStringLiteral("ai8")).toObject();
    window.testApplyLocalPortDetection(QStringLiteral("ai8"),
                                       QStringLiteral("COM42"),
                                       QStringLiteral("256000"));
    VaporViewTest::processEventsFor(40);
    localConfig = window.testLocalDeviceConfigSnapshot();
    require(localConfig.value(QStringLiteral("ai8")).toObject() == ai8BeforeInvalidDetection &&
                ai8BaudCombo->currentText() == QStringLiteral("19200"),
            "AI-8288 auto-detect rejects unsupported baud without polluting model or UI");

    VaporView::setSettingsWritesSuspended(false);
    selectComboText(pressurePortCombo,QStringLiteral("COM11"),"environmental PTB port remains editable");
    pressureBaudCombo->setCurrentText(QStringLiteral("19200"));
    selectComboText(humidityPortCombo,QStringLiteral("COM12"),"environmental HC2A port remains editable");
    humidityBaudCombo->setCurrentText(QStringLiteral("25600"));
    VaporView::setSettingsWritesSuspended(true);
    require(dataSourceModeSwitch->property("segmentedSwitchControl").toBool() &&
                dataSourceModeSwitch->text().contains(QStringLiteral("数据源")) &&
                dataSourceModeSwitch->focusPolicy() == Qt::TabFocus &&
                dataSourceModeSwitch->parentWidget() == titleBar &&
                sourceModeTitleIndex >= 0 &&
                refreshPortsTitleIndex > sourceModeTitleIndex &&
                connectTitleIndex == refreshPortsTitleIndex + 1 &&
                serialCard->findChild<QPushButton *>(
                    QStringLiteral("deviceConfigSourceModeOverviewSwitch")) == nullptr,
            "the refresh action sits immediately left of the title-bar connect action");
    const QList<QComboBox *> deviceConnectionBaudCombos = {
        epsilonBaudCombo,
        pressureBaudCombo,
        humidityBaudCombo,
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceLidarBaudCombo")),
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperatureBaudCombo")),
        ai8BaudCombo,
        skyTelemetryBaudCombo,
    };
    for (QComboBox *combo : deviceConnectionBaudCombos)
    {
        require(combo &&
                    combo->property("_vv_serial_baud_rate_combo").toBool() &&
                    combo->height() == epsilonBaudCombo->height() &&
                    combo->minimumHeight() == combo->height() &&
                    combo->maximumHeight() == combo->height() &&
                    combo->width() == epsilonBaudCombo->width() &&
                    combo->minimumWidth() == epsilonBaudCombo->minimumWidth() &&
                    combo->maximumWidth() == epsilonBaudCombo->maximumWidth() &&
                    combo->maxVisibleItems() == 15 &&
                    combo->focusPolicy() == epsilonBaudCombo->focusPolicy(),
                "device connection baud combos share the fixed size, focus, and popup item limit");
        VaporViewTest::requireComboPopupStyled(
            combo,
                "device connection baud combo uses the shared native popup style",
            require);
    }
    const QStringList expectedSkyTelemetryBauds = {
        QStringLiteral("9600"),
        QStringLiteral("19200"),
        QStringLiteral("38400"),
        QStringLiteral("57600"),
        QStringLiteral("115200"),
        QStringLiteral("230400"),
        QStringLiteral("460800"),
        QStringLiteral("500000"),
        QStringLiteral("921600"),
    };
    require(skyTelemetryBaudCombo->count() == expectedSkyTelemetryBauds.size() &&
                skyTelemetryBaudCombo->currentText() == QStringLiteral("921600"),
            "device Sky Link baud keeps its nine original choices and 921600 default");
    for (const QString& baud : expectedSkyTelemetryBauds)
    {
        require(skyTelemetryBaudCombo->findText(baud) >= 0,
                "device Sky Link baud keeps every original choice");
    }
    require(skyTelemetryBaudCombo->isEditable(),
            "host serial baud combo accepts custom values");
    const QStringList expectedHc2aBauds = {
        QStringLiteral("1200"), QStringLiteral("2400"), QStringLiteral("4800"),
        QStringLiteral("9600"), QStringLiteral("19200"), QStringLiteral("38400"),
        QStringLiteral("57600"), QStringLiteral("115200"),
    };
    require(humidityBaudCombo->isEditable() && humidityBaudCombo->count() == expectedHc2aBauds.size(),
            "HC2A offers its documented presets and bounded custom input");
    for (const QString& baud : expectedHc2aBauds)
        require(humidityBaudCombo->findText(baud) >= 0, "HC2A retains each supported baud preset");
    const QStringList expectedEpsilonBauds = {
        QStringLiteral("9600"), QStringLiteral("19200"), QStringLiteral("38400"),
        QStringLiteral("76800"), QStringLiteral("115200"), QStringLiteral("230400"),
        QStringLiteral("460800"), QStringLiteral("921600"),
    };
    const QStringList expectedPtbBauds = {
        QStringLiteral("1200"), QStringLiteral("2400"), QStringLiteral("4800"),
        QStringLiteral("9600"), QStringLiteral("19200"),
    };
    const QStringList expectedRd105Bauds = {
        QStringLiteral("4800"), QStringLiteral("9600"), QStringLiteral("19200"),
        QStringLiteral("38400"), QStringLiteral("57600"), QStringLiteral("115200"),
        QStringLiteral("230400"), QStringLiteral("460800"),
    };
    const auto requirePresetOnly = [](QComboBox *combo,
                                      const QStringList& expected,
                                      const char *message) {
        require(combo && !combo->isEditable() && combo->count() == expected.size(), message);
        for (const QString& baud : expected)
        {
            require(combo->findText(baud) >= 0, message);
        }
    };
    requirePresetOnly(epsilonBaudCombo,
                      expectedEpsilonBauds,
                      "EPSILON connection uses its documented fixed baud list");
    requirePresetOnly(pressureBaudCombo,
                      expectedPtbBauds,
                      "PTB210 connection uses its documented fixed baud list");
    requirePresetOnly(serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperatureBaudCombo")),
                      expectedRd105Bauds,
                      "RD105 connection uses its documented fixed baud list");
    const QStringList expectedAi8HostBauds = {
        QStringLiteral("4800"),
        QStringLiteral("9600"),
        QStringLiteral("19200"),
        QStringLiteral("38400"),
        QStringLiteral("57600"),
        QStringLiteral("115200"),
    };
    requirePresetOnly(ai8BaudCombo,
                      expectedAi8HostBauds,
                      "AI-8 connection keeps the protocol fixed preset set");
    for (const QString& baud : expectedAi8HostBauds)
    {
        require(ai8BaudCombo->findText(baud) >= 0,
                "AI-8 host serial combo keeps every original preset");
    }
    auto *ai8ParameterBaudCombo = window.findChild<QComboBox *>(QStringLiteral("ai8BaudCombo"));
    require(ai8ParameterBaudCombo &&
                !ai8ParameterBaudCombo->isEditable() &&
                ai8ParameterBaudCombo->property("usesSingleLevelPopupMenu").toBool() &&
                ai8ParameterBaudCombo->count() == expectedAi8HostBauds.size() &&
                ai8ParameterBaudCombo->currentData().toInt() == 19200,
            "AI-8 parameter bAud keeps its separate fixed-choice popup implementation");
    for (const QString& baud : expectedAi8HostBauds)
    {
        require(ai8ParameterBaudCombo->findText(baud) >= 0,
                "AI-8 parameter bAud keeps every documented fixed value");
    }
    ai8BaudCombo->setCurrentText(QStringLiteral("115200"));
    VaporViewTest::processEventsFor(40);
    localConfig = window.testLocalDeviceConfigSnapshot();
    require(localConfig.value(QStringLiteral("ai8")).toObject().value(QStringLiteral("baud")).toString() ==
                    QStringLiteral("115200") &&
                ai8ParameterBaudCombo->currentData().toInt() == 19200,
            "AI-8 host serial baud does not overwrite the fixed device bAud parameter");
    require(!VaporView::setSerialBaudRateComboText(
                ai8BaudCombo, QStringLiteral("256000")) &&
                ai8BaudCombo->currentText() == QStringLiteral("115200"),
            "AI-8 connection helper rejects an unsupported custom baud");
    ai8BaudCombo->setCurrentText(QStringLiteral("19200"));
    VaporViewTest::processEventsFor(40);
    auto lineEditForNumericControl = [](QWidget *control) -> QLineEdit * {
        if (auto *combo = qobject_cast<QComboBox *>(control))
        {
            return combo->lineEdit();
        }
        if (auto *spin = qobject_cast<QSpinBox *>(control))
        {
            return spin->findChild<QLineEdit *>(QString(), Qt::FindDirectChildrenOnly);
        }
        return nullptr;
    };
    const QList<QWidget *> numericColumnControls = {
        epsilonBaudCombo,
        serialCard->findChild<QComboBox *>(QStringLiteral("devicePressureBaudCombo")),
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceHumidityBaudCombo")),
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceLidarBaudCombo")),
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperatureBaudCombo")),
        ai8BaudCombo,
        deviceTcpWavePortSpin,
    };
    const int localNumericFontHeight = epsilonBaudCombo->fontMetrics().height();
    const int localNumericTextWidth =
        epsilonBaudCombo->fontMetrics().horizontalAdvance(QStringLiteral("8888"));
    const auto isHorizontallyCentered = [](Qt::Alignment alignment) {
        return (alignment & Qt::AlignHorizontal_Mask) == Qt::AlignHCenter;
    };
    for (QWidget *control : numericColumnControls)
    {
        require(control &&
                    control->fontMetrics().height() == localNumericFontHeight &&
                    control->fontMetrics().horizontalAdvance(QStringLiteral("8888")) ==
                        localNumericTextWidth,
                "local baud/port column controls share one font size");
        if (auto *combo = qobject_cast<QComboBox *>(control))
        {
            require(combo->count() > 0, "local baud combo has selectable values");
            for (int index = 0; index < combo->count(); ++index)
            {
                require(isHorizontallyCentered(static_cast<Qt::Alignment>(
                            combo->itemData(index, Qt::TextAlignmentRole).toUInt())),
                        "local baud combo items are horizontally centered");
            }
        }
        else if (auto *spin = qobject_cast<QSpinBox *>(control))
        {
            QLineEdit *editor = lineEditForNumericControl(control);
            require(isHorizontallyCentered(spin->alignment()) && editor &&
                        isHorizontallyCentered(editor->alignment()),
                    "local TCP port control text is horizontally centered");
        }
    }
    QPushButton *autoDetectButton = nullptr;
    for (QPushButton *button : serialCard->findChildren<QPushButton *>())
    {
        if (button->isVisible() &&
            (button->text().contains(QStringLiteral("自动识别")) ||
             button->text().contains(QStringLiteral("Auto Detect"))))
        {
            autoDetectButton = button;
            break;
        }
    }
    require(autoDetectButton != nullptr,
            "device configuration exposes the title-bar auto-detect button");
    require(dataSourceModeSwitch->parentWidget() == titleBar,
            "device configuration uses the shared title-bar source switch instead of a card-local copy");
    require(!epsilonRateCombo->isVisible() &&
                !epsilonRateCombo->isEnabled() &&
                epsilonPacketRatesButton->isVisible() &&
                epsilonPacketRatesButton->text() == QStringLiteral("包频率设置"),
            "EPSILON frequency column uses a packet-rate navigation button instead of a single rate selector");
    require(epsilonRateCombo->findText(QStringLiteral("No Set")) < 0 &&
                epsilonRateCombo->findText(QStringLiteral("不设定")) < 0,
            "EPSILON compatibility rate combo does not expose an unspecified option");
    auto *mainPageStackForEpsilonButton =
        window.findChild<QStackedWidget *>(QStringLiteral("mainPageStack"));
    auto *combinationPageForEpsilonButton =
        window.findChild<VaporView::Ground::Navigation::CombinationNavigationPage *>();
    require(mainPageStackForEpsilonButton && combinationPageForEpsilonButton,
            "combination navigation page is available for the EPSILON packet-rate jump");
    require(deviceConfigNav->isChecked() && !deviceConfigNav->icon().isNull(),
            "device configuration sidebar button starts selected with an icon");
    const qint64 selectedDeviceConfigIconKey =
        deviceConfigNav->icon().pixmap(deviceConfigNav->iconSize()).cacheKey();
    epsilonPacketRatesButton->click();
    VaporViewTest::processEventsFor(120);
    require(mainPageStackForEpsilonButton->currentWidget() == combinationPageForEpsilonButton &&
                combinationPageForEpsilonButton->currentSection() ==
                    VaporView::Ground::Navigation::CombinationNavigationPage::Section::Epsilon,
            "EPSILON packet-rate button jumps to Combination Navigation EPSILON settings");
    require(!deviceConfigNav->isChecked() &&
                combinationNavigationNav->isChecked() &&
                !deviceConfigNav->icon().isNull() &&
                deviceConfigNav->icon().pixmap(deviceConfigNav->iconSize()).cacheKey() !=
                    selectedDeviceConfigIconKey,
            "EPSILON packet-rate jump refreshes the previous device-config sidebar icon");
    mainPageStackForEpsilonButton->setCurrentWidget(deviceConfigPage);
    VaporViewTest::processEventsFor(80);
    auto *skyTelemetryTransportCombo =
        deviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryTransportCombo"));
    auto *skyTelemetryPortCombo =
        deviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryPortCombo"));
    auto *skyTelemetryTcpHostEdit =
        deviceConfigPage->findChild<QLineEdit *>(QStringLiteral("deviceSkyTelemetryTcpHostEdit"));
    auto *skyTelemetryTcpPortSpin =
        deviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceSkyTelemetryTcpPortSpin"));
    QWidget *skyTelemetryRow = skyTelemetryTransportCombo ? skyTelemetryTransportCombo->parentWidget() : nullptr;
    require(skyTelemetryRow && skyTelemetryBaudCombo && skyTelemetryPortCombo &&
                skyTelemetryTcpHostEdit && skyTelemetryTcpPortSpin && !skyTelemetryRow->isVisible(),
            "local mode hides sky-ground link editing controls from the unified device table");
    require(skyTelemetryRow->parentWidget() == linkStatusCard->findChild<QWidget *>(QStringLiteral("sectionTitleBar")),
            "sky-ground link controls belong to the summary title bar");
    QLabel *servicesLabel = findSubsectionLabel(remoteCard, QStringLiteral("services"));
    QLabel *syncLabel = findSubsectionLabel(remoteCard, QStringLiteral("sync"));
    QLabel *advancedLabel = findSubsectionLabel(remoteCard, QStringLiteral("advanced"));
    require(remoteCard && remoteStatus && remoteReadButton && remoteApplyButton && remoteSaveButton &&
                rawJsonEdit && servicesLabel && syncLabel && advancedLabel,
            "remote sky service, sync, and diagnostics controls exist on the unified page");
    require(rd105SlaveSpin == nullptr,
            "remote RD105 address setting is removed from Device Config; use the RD105 temperature page instead");
    QLabel *remoteTitleIcon = nullptr;
    for (QLabel *iconLabel : remoteCard->findChildren<QLabel *>(QStringLiteral("sectionTitleIcon")))
    {
        if (iconLabel->property("_vv_section_title_icon_name").toString() == QStringLiteral("server-cog"))
        {
            remoteTitleIcon = iconLabel;
            break;
        }
    }
    require(remoteTitleIcon && !remoteTitleIcon->pixmap().isNull(),
            "remote sky service/config card renders its server configuration icon");
    require(!remoteCard->isVisible(),
            "local mode hides the remote-only Sky services/config card");
    require(!rawJsonEdit->isVisible(),
            "remote SkyConfig JSON stays hidden with its parent card in local mode");
    require(temperatureEnabledCheck && temperatureEnabledCheck->isVisible() &&
                temperatureEnabledCheck->isEnabled() &&
                temperatureEnabledCheck->isChecked(),
            "local mode exposes the same enabled toggle used by remote serial rows");
    require(temperaturePortCombo != nullptr,
            "local mode exposes the 原位 TEC103 serial port combo");
    selectComboText(temperaturePortCombo, QStringLiteral("COM7"),
                    "local 原位 TEC103 serial combo can select a retained port before disabling");
    VaporViewTest::processEventsFor(80);
    require(temperatureActionButton->isEnabled(),
            "local 原位 TEC103 action is enabled before the enabled toggle is cleared");
    const QString originalTemperaturePort = temperaturePortCombo->currentText();
    const QRect cardBeforeToggle = serialCard->geometry();
    temperatureEnabledCheck->setChecked(false);
    VaporViewTest::processEventsFor(80);
    require(serialCard->geometry() == cardBeforeToggle, "changing the enabled selection preserves card bounds");
    require(!temperatureActionButton->isEnabled() &&
                temperaturePortCombo->currentText() == originalTemperaturePort,
            "local enabled toggle disables 原位 TEC103 connection without clearing the serial selection");
    temperatureEnabledCheck->setChecked(true);
    VaporViewTest::processEventsFor(80);
    require(temperatureActionButton->isEnabled(),
            "local enabled toggle restores the 原位 TEC103 connection action");

    selectComboText(epsilonPortCombo, QStringLiteral("COM7"),
                    "local EPSILON port can be set before switching targets");
    VaporViewTest::processEventsFor(120);
    require(epsilonPortCombo->currentText() == QStringLiteral("COM7"),
            "local EPSILON port is visible before remote switch");

    const auto localSourcesBeforeRemote = window.testLocalDeviceConfigSnapshot();
    dataSourceModeSwitch->click();
    require(dataSourceModeSegmentedSwitch->switchAnimationRunning(),
            "title-bar source switch starts visual feedback before layout stabilization");
    require(serialCard->height() >= serialCard->sizeHint().height() - 1,
            "local-to-remote switch applies the expanded device card geometry before repaint");
    require(ai8DeviceLabel && ai8DeviceLabel->isVisible() &&
                ai8DeviceLabel->mapTo(serialCard, QPoint(0, 0)).y() + ai8DeviceLabel->height() <= serialCard->height(),
            "local-to-remote switch keeps the AI-8288 row inside the device card before repaint");
    require(!remoteCard->isVisible() ||
                remoteCard->geometry().top() >= serialCard->geometry().bottom() + 1,
            "local-to-remote switch positions the remote card below all device rows before repaint");
    VaporViewTest::processEventsFor(16);
    require(ai8DeviceLabel && ai8DeviceLabel->isVisible() &&
                ai8DeviceLabel->mapTo(serialCard, QPoint(0, 0)).y() + ai8DeviceLabel->height() <= serialCard->height(),
            "local-to-remote switch keeps the AI-8288 row inside the device card during the first repaint frame");
    require(!remoteCard->isVisible() ||
                remoteCard->geometry().top() >= serialCard->geometry().bottom() + 1,
            "first repaint frame keeps the remote card below the device rows");
    VaporViewTest::processEventsFor(160);
    activateLayouts(&window);
    require(scrollArea->horizontalScrollBar() &&
                scrollArea->horizontalScrollBar()->maximum() == 0 &&
                !scrollArea->horizontalScrollBar()->isVisible(),
            "remote device configuration page has no horizontal overflow");
    require(cardHasAnyLabel(serialCard,
                            QStringList() << QStringLiteral("设备配置")
                                          << QStringLiteral("Device Configuration")),
            "remote mode retitles the shared device configuration card for the Remote target");
    require(skyTelemetryRow->isVisible(),
            "remote mode shows sky-ground link editing controls in the target section");
    selectComboData(skyTelemetryTransportCombo, QStringLiteral("serial"),
                    "Sky Link transport can switch to Serial");
    VaporViewTest::processEventsFor(60);
    require(skyTelemetryBaudCombo->isVisible(),
            "Sky Link baud remains visible in Serial mode");
    skyTelemetryBaudCombo->setCurrentText(QStringLiteral("1000000"));
    VaporViewTest::processEventsFor(60);
    selectComboText(skyTelemetryPortCombo, QStringLiteral("COM42"),
                    "device Sky Link serial port accepts a retained port");
    VaporViewTest::processEventsFor(60);
    QJsonObject skyLinkConfig = window.testRemoteSkyLinkConfigSnapshot();
    require(skyLinkConfig.value(QStringLiteral("transport")).toString() == QStringLiteral("serial") &&
                skyLinkConfig.value(QStringLiteral("serial_port")).toString() == QStringLiteral("COM42") &&
                skyLinkConfig.value(QStringLiteral("serial_baud")).toInt() == 1000000 &&
                skyTelemetryBaudCombo->count() == expectedSkyTelemetryBauds.size(),
            "device Sky Link custom serial baud updates the non-UI link model without changing presets");
    selectComboData(skyTelemetryTransportCombo, QStringLiteral("tcp"),
                    "Sky Link transport can switch back to TCP");
    VaporViewTest::processEventsFor(60);
    require(!skyTelemetryBaudCombo->isVisible(),
            "Sky Link baud remains hidden in TCP mode");
    auto *hostCombo = deviceConfigPage->findChild<QComboBox *>("deviceSkyTelemetryTcpHostCombo");
    require(hostCombo && hostCombo->count() == 2 && hostCombo->itemText(0) == "127.0.0.1" &&
                hostCombo->itemText(1) == "192.168.137.2",
            "the two fixed Sky IPs are available before the first connection");
    scrollArea->ensureWidgetVisible(hostCombo);
    VaporViewTest::processEventsFor(80);
    QStyleOptionComboBox comboOption;
    comboOption.initFrom(hostCombo);
    comboOption.editable = true;
    const QRect arrowRect = hostCombo->style()->subControlRect(
        QStyle::CC_ComboBox, &comboOption, QStyle::SC_ComboBoxArrow, hostCombo);
    const QPoint arrow = arrowRect.center();

    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent click(type, arrow, hostCombo->mapToGlobal(arrow), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(hostCombo, &click);
    }
    auto *ipMenu = qobject_cast<VaporView::SingleLevelPopupMenu *>(QApplication::activePopupWidget());
    require(ipMenu && ipMenu->isVisible() && ipMenu->rows().size() == 2,
            "clicking the Sky IP arrow opens its list before the first connection");
    ipMenu->rows().last()->click();
    require(hostCombo->currentText() == "192.168.137.2" && !ipMenu->isVisible(),
            "choosing the second fixed Sky IP updates the editable field");
    skyTelemetryTcpHostEdit->setText(QStringLiteral("10.10.0.8"));
    skyTelemetryTcpPortSpin->setValue(39201);
    VaporViewTest::processEventsFor(60);
    skyLinkConfig = window.testRemoteSkyLinkConfigSnapshot();
    require(skyLinkConfig.value(QStringLiteral("transport")).toString() == QStringLiteral("tcp") &&
                skyLinkConfig.value(QStringLiteral("tcp_host")).toString() == QStringLiteral("10.10.0.8") &&
                skyLinkConfig.value(QStringLiteral("tcp_port")).toInt() == 39201,
            "device Sky Link TCP controls update the non-UI link model");
    selectComboData(skyTelemetryTransportCombo, QStringLiteral("serial"),
                    "Sky Link transport restores Serial after TCP validation");
    VaporViewTest::processEventsFor(60);
    require(skyTelemetryBaudCombo->isVisible() &&
                skyTelemetryBaudCombo->currentText() == QStringLiteral("1000000"),
            "Sky Link preserves the custom serial baud across a TCP transport switch");
    selectComboData(skyTelemetryTransportCombo, QStringLiteral("tcp"),
                    "Sky Link transport returns to TCP before remote connection");
    VaporViewTest::processEventsFor(60);
    require(remoteCard->isVisible(), "remote sky service/config card appears in remote mode");
    window.resize(2400, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    const QRect remoteDeviceBounds = rectInPage(serialCard, scrollArea->widget());
    const QRect remoteMotionBounds = rectInPage(motionCard, scrollArea->widget());
    const QRect remoteSettingsBounds = rectInPage(remoteCard, scrollArea->widget());
    require(remoteMotionBounds.left() > remoteDeviceBounds.right() &&
                std::abs(remoteMotionBounds.top() - remoteDeviceBounds.top()) <= 2 &&
                std::abs(remoteMotionBounds.height() - remoteDeviceBounds.height()) <= 2,
            "remote mode keeps motion and device cards aligned side by side");
    require(serialCard->maximumHeight() == QWIDGETSIZE_MAX && serialCard->minimumHeight() == 0,
            "source switch releases the device card height lock");
    VaporViewTest::processEventsFor(100);
    require(rectInPage(serialCard, scrollArea->widget()) == remoteDeviceBounds &&
            rectInPage(motionCard, scrollArea->widget()) == remoteMotionBounds, "remote card layout converges");
    require(remoteSettingsBounds.top() > std::max(remoteDeviceBounds.bottom(), remoteMotionBounds.bottom()),
            "remote settings card remains below both device and motion cards");
    window.resize(1280, 760);
    VaporViewTest::processEventsFor(180);
    activateLayouts(&window);
    QWidget *serialTitleBar =
        serialCard->findChild<QWidget *>(QStringLiteral("sectionTitleBar"), Qt::FindDirectChildrenOnly);
    QWidget *remoteTitleBar =
        remoteCard->findChild<QWidget *>(QStringLiteral("sectionTitleBar"), Qt::FindDirectChildrenOnly);
    require(serialTitleBar && remoteTitleBar,
            "device and remote sky config cards expose direct title bars");
    if (serialTitleBar->height() != remoteTitleBar->height())
    {
        std::cerr << "Title bar geometry: serial height="
                  << serialTitleBar->height()
                  << " remote height=" << remoteTitleBar->height()
                  << " serial top=" << serialTitleBar->geometry().top()
                  << " remote top=" << remoteTitleBar->geometry().top()
                  << " serial card top=" << serialCard->geometry().top()
                  << " remote card top=" << remoteCard->geometry().top()
                  << '\n';
    }
    require(remoteTitleBar->height() == serialTitleBar->height(),
            "remote sky config title bar matches the shared device-card height");
    if (std::abs(remoteTitleBar->geometry().top() - serialTitleBar->geometry().top()) > 1)
    {
        std::cerr << "Title bar top mismatch: serial top="
                  << serialTitleBar->geometry().top()
                  << " remote top=" << remoteTitleBar->geometry().top()
                  << '\n';
    }
    require(std::abs(remoteTitleBar->geometry().top() - serialTitleBar->geometry().top()) <= 1,
            "remote sky config title bar starts flush like the shared device card");
    require(servicesLabel->isVisible() && syncLabel->isVisible() && advancedLabel->isVisible(),
            "remote mode separates Sky services, config sync, and JSON config file");
    QString advancedTitle = advancedLabel->text();
    advancedTitle.remove(QLatin1Char('\n'));
    require(advancedTitle == QStringLiteral("JSON配置文件"),
            "remote JSON config file subcard uses the requested title");
    auto *servicesSubcard = remoteCard->findChild<QFrame *>(QStringLiteral("deviceRemoteSkyServicesSubcard"));
    auto *syncSubcard = remoteCard->findChild<QFrame *>(QStringLiteral("deviceRemoteSkySyncSubcard"));
    auto *advancedSubcard = remoteCard->findChild<QFrame *>(QStringLiteral("deviceRemoteSkyAdvancedSubcard"));
    require(servicesSubcard && syncSubcard && advancedSubcard &&
                servicesSubcard->property("epsilonSubcard").toBool() &&
                syncSubcard->property("epsilonSubcard").toBool() &&
                advancedSubcard->property("epsilonSubcard").toBool(),
            "remote Sky services, sync, and diagnostics use three EPSILON-style subcards");
    const auto requireVerticalSubcardTitle = [](QLabel *label, const char *message) {
        require(label && label->objectName() == QStringLiteral("epsilonSectionLabel") &&
                    label->text().contains(QLatin1Char('\n')) &&
                    label->sizePolicy().horizontalPolicy() == QSizePolicy::Fixed &&
                    label->alignment() == Qt::AlignCenter,
                message);
    };
    requireVerticalSubcardTitle(servicesLabel,
                                "Sky services subcard keeps the EPSILON vertical title treatment");
    requireVerticalSubcardTitle(syncLabel,
                                "config sync subcard keeps the EPSILON vertical title treatment");
    requireVerticalSubcardTitle(advancedLabel,
                                "JSON config file subcard keeps the EPSILON vertical title treatment");
    auto *advancedPanelLayout = qobject_cast<QHBoxLayout *>(advancedSubcard->layout());
    auto *jsonContent = rawJsonEdit->parentWidget();
    const QRect advancedContentsRect = advancedSubcard->contentsRect();
    const QRect jsonContentRect = jsonContent ? jsonContent->geometry() : QRect();
    auto *advancedGrid = advancedSubcard->findChild<QGridLayout *>();
    require(advancedPanelLayout &&
                advancedPanelLayout->contentsMargins() == QMargins(0, 0, 0, 0) &&
                advancedGrid &&
                advancedGrid->contentsMargins() == QMargins(0, 0, 0, 0) &&
                jsonContent &&
                jsonContentRect.top() == advancedContentsRect.top() &&
                jsonContentRect.right() == advancedContentsRect.right() &&
                jsonContentRect.bottom() == advancedContentsRect.bottom(),
            "JSON display area fills the advanced subcard without an outer margin");
    const QRect servicesSubcardRect = rectInPage(servicesSubcard, remoteCard);
    const QRect syncSubcardRect = rectInPage(syncSubcard, remoteCard);
    const QRect advancedSubcardRect = rectInPage(advancedSubcard, remoteCard);
    require(std::abs(servicesSubcardRect.top() - advancedSubcardRect.top()) <= 1 &&
                std::abs(syncSubcardRect.bottom() - advancedSubcardRect.bottom()) <= 1 &&
                servicesSubcardRect.left() == syncSubcardRect.left() &&
                servicesSubcardRect.right() < advancedSubcardRect.left() &&
                servicesSubcardRect.bottom() < syncSubcardRect.top() &&
                !servicesSubcardRect.intersects(syncSubcardRect) &&
                !servicesSubcardRect.intersects(advancedSubcardRect) &&
                !syncSubcardRect.intersects(advancedSubcardRect),
            "remote Sky JSON config file spans the full height of the stacked services and sync subcards");
    require(findExactLabel(remoteCard, QStringLiteral("Wave TCP:")) == nullptr,
            "Sky services subcard no longer duplicates the TCP waveform enabled field");
    auto *servicesGrid = servicesSubcard->findChild<QGridLayout *>();
    require(servicesGrid && servicesGrid->columnCount() == 4 && servicesGrid->rowCount() == 5,
            "Sky services subcard uses two side-by-side label/value columns");
    require(syncLabel->mapTo(syncSubcard, QPoint(0, 0)).x() + syncLabel->width() <
                remoteStatus->mapTo(syncSubcard, QPoint(0, 0)).x(),
            "config sync subcard places its vertical title to the left of its status content");
    const bool originalDarkTheme = VaporView::isDarkThemeEnabled();
    for (bool dark : {true, false})
    {
        if (VaporView::isDarkThemeEnabled() != dark)
        {
            require(QMetaObject::invokeMethod(&window, "onToggleTheme", Qt::DirectConnection),
                    "device configuration can switch themes");
            VaporViewTest::processEventsFor(180);
        }
        for (QFrame *subcard : {servicesSubcard, syncSubcard})
        {
            const QImage rendered = subcard->grab().toImage();
            require(rendered.pixelColor(rendered.width() / 2,
                                        qRound(2 * rendered.devicePixelRatio())) ==
                        VaporView::appThemeColor(VaporView::AppThemeColor::Surface, dark),
                    "Sky services and config sync render the active theme surface");
        }
    }
    if (VaporView::isDarkThemeEnabled() != originalDarkTheme)
    {
        require(QMetaObject::invokeMethod(&window, "onToggleTheme", Qt::DirectConnection),
                "device configuration restores its original theme");
        VaporViewTest::processEventsFor(180);
    }
    require(deviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceRemoteSkyRawModeButton")) == nullptr &&
                rawJsonEdit->isVisible() &&
                rawJsonEdit->toPlainText().contains(QStringLiteral("\"packet_rates\"")),
            "SkyConfig JSON is displayed directly without a mode toggle");
    require(remoteStatus->property("status").toString() == QStringLiteral("disabled"),
            "disconnected remote mode explains the config state with a disabled status chip");
    require(!pressureSourceCombo && !humiditySourceCombo,
            "remote mode keeps PTB/BMP390 and HC2A/SHT45 source selectors visible");
    require(ai8EnabledCheck && ai8EnabledCheck->isVisible() &&
                ai8PortCombo && ai8PortCombo->isVisible() &&
                ai8BaudCombo && ai8BaudCombo->isVisible() &&
                ai8RateCombo && ai8RateCombo->isVisible(),
            "remote mode exposes AI-8 SkyConfig serial fields");
    require(tcpWaveDeviceLabel->isVisible() && tcpWaveActionButton->isVisible(),
            "remote mode keeps the TCP waveform row visible in the device table");
    require(!tcpWaveActionButton->isEnabled(),
            "disconnected remote mode disables the TCP waveform device action until telemetry is connected");
    require(!remoteApplyButton->isEnabled() && !remoteSaveButton->isEnabled(),
            "disconnected remote mode disables apply and save operations");
    require(!epsilonPortCombo->isEnabled() &&
                ai8PortCombo && !ai8PortCombo->isEnabled() &&
                sensorTransportPathCombo->isEnabled() &&
                !deviceTcpWaveEnabledCheck->isEnabled() &&
                !deviceTcpWaveHostEdit->isEnabled() &&
                !deviceTcpWavePortSpin->isEnabled(),
            "offline remote mode enables path preview and disables device configuration fields");
    auto *tcpWaveConnectButton = window.findChild<QPushButton *>(QStringLiteral("compactTcpStartButton"));
    require(tcpWaveHostEdit != nullptr && tcpWavePortEdit != nullptr &&
                tcpWaveConnectButton != nullptr,
            "home TCP wave source controls are reachable in remote mode");
    require(tcpWaveHostEdit->isEnabled() && tcpWavePortEdit->isEnabled(),
            "remote TCP wave disconnected mode leaves host and port editable");

    VaporView::SkyConfig remoteConfig = VaporView::SkyConfig::defaults();
    remoteConfig.sensor_transport_path = VaporView::SensorTransportPath::FpgaRelay;
    remoteConfig.epsilon = {true, QStringLiteral("/dev/ttyEPSILON"), 921600};
    remoteConfig.ptb = {true, QStringLiteral("/dev/ttyPTB210"), 9600, 20.0};
    remoteConfig.ptb.source = QStringLiteral("ptb210");
    remoteConfig.hc2a = {true, QStringLiteral("/dev/ttyHC2A"), 19200, 20.0};
    remoteConfig.hc2a.source = QStringLiteral("hc2a");
    remoteConfig.lidar = {true, QStringLiteral("/dev/ttyLIDAR"), 460800, 100.0};
    remoteConfig.temperature_controller = {true, QStringLiteral("/dev/ttyRD105"), 38400, 5.0, 9};
    remoteConfig.ai8_temperature_controller = {true, QStringLiteral("/dev/ttyAI8"), 19200, 5.0, 5};
    remoteConfig.wave_tcp = {true, QStringLiteral("10.0.0.2"), 8899, 12, 0, 0};
    remoteConfig.telemetry = {11.0, 12.0, 2.0, 1.0, 3.0};

    auto *remoteController = qobject_cast<VaporView::Ground::Devices::RemoteSkyController *>(
        window.property("remoteSkyController").value<QObject *>());
    require(remoteController != nullptr,
            "normal-mode device config test can access the Remote Sky controller");
    QTcpServer fakeSkyServer;
    require(fakeSkyServer.listen(QHostAddress::LocalHost),
            "fake SkyConfig TCP server starts after the remote page is already open");
    skyTelemetryTcpHostEdit->setText(QStringLiteral("127.0.0.1"));
    skyTelemetryTcpPortSpin->setValue(static_cast<int>(fakeSkyServer.serverPort()));
    VaporViewTest::processEventsFor(60);
    skyLinkConfig = window.testRemoteSkyLinkConfigSnapshot();
    require(skyLinkConfig.value(QStringLiteral("tcp_host")).toString() == QStringLiteral("127.0.0.1") &&
                skyLinkConfig.value(QStringLiteral("tcp_port")).toInt() ==
                    static_cast<int>(fakeSkyServer.serverPort()),
            "Sky Link model supplies the fake TCP endpoint before remote connection");
    VaporView::setSettingsWritesSuspended(false);
    require(QMetaObject::invokeMethod(&window, "onTelemetryLinkClicked", Qt::DirectConnection) &&
                remoteController->telemetryService()->isConnecting() && !remoteController->isOpen(),
            "Remote connection returns while its TCP handshake is pending");
    require(hostCombo && hostCombo->isEditable() && hostCombo->lineEdit() == skyTelemetryTcpHostEdit &&
                hostCombo->findText("127.0.0.1") >= 0 && hostCombo->findText("10.10.0.8") < 0,
            "editable host dropdown remembers the attempted connection and excludes draft input");
    require(QMetaObject::invokeMethod(&window, "onCancelConnectClicked", Qt::DirectConnection),
            "Remote connection cancel action is reachable");
    VaporViewTest::processEventsFor(60);
    require(!remoteController->isOpen() && !remoteController->telemetryService()->isConnecting(),
            "Remote cancel aborts TCP before a late open event and permits another attempt");
    while (fakeSkyServer.hasPendingConnections()) delete fakeSkyServer.nextPendingConnection();
    VaporView::setSettingsWritesSuspended(true);

    QTcpSocket *fakeSkySocket = nullptr;
    VaporView::TelemetryCodec inboundCodec;
    VaporView::TelemetryCodec outboundCodec;
    int getSkyConfigRequests = 0;
    int setSkyConfigRequests = 0;
    int saveSkyConfigRequests = 0;
    bool skyConfigFrameSent = false;
    bool skyConfigApplyResultSent = false;
    QObject::connect(&fakeSkyServer, &QTcpServer::newConnection, [&]() {
        fakeSkySocket = fakeSkyServer.nextPendingConnection();
        require(fakeSkySocket != nullptr, "fake SkyConfig server accepts the Ground link");
        QObject::connect(fakeSkySocket, &QTcpSocket::readyRead, [&]() {
            const QVector<VaporView::TelemetryFrame> frames =
                inboundCodec.feedBytes(fakeSkySocket->readAll());
            for (const VaporView::TelemetryFrame& frame : frames)
            {
                if (frame.type != VaporView::MsgType::Command)
                {
                    continue;
                }
                VaporView::CommandMessage command;
                if (!VaporView::TelemetryCodec::parseCommand(frame.payload, command) ||
                    (command.command_id != VaporView::CommandId::GetSkyConfig &&
                     command.command_id != VaporView::CommandId::SetSkyConfig &&
                     command.command_id != VaporView::CommandId::SaveSkyConfig))
                {
                    continue;
                }
                VaporView::CommandAck ack;
                ack.command_id = command.command_id;
                ack.command_seq = command.command_seq;
                ack.error_code = VaporView::CommandErrorCode::Ok;
                if (command.command_id == VaporView::CommandId::GetSkyConfig)
                {
                    ++getSkyConfigRequests;
                }
                else
                {
                    if (command.command_id == VaporView::CommandId::SetSkyConfig)
                    {
                        ++setSkyConfigRequests;
                        VaporView::SkyConfig parsedConfig;
                        QString parseError;
                        const QJsonDocument document = QJsonDocument::fromJson(command.payload);
                        if (document.isObject() &&
                            VaporView::SkyConfig::fromJson(document.object(), parsedConfig, &parseError))
                        {
                            remoteConfig = parsedConfig;
                        }
                    }
                    else
                    {
                        ++saveSkyConfigRequests;
                    }
                }
                fakeSkySocket->write(outboundCodec.encodeFrame(
                    VaporView::MsgType::CommandAck,
                    VaporView::TelemetryCodec::serializeCommandAck(ack),
                    static_cast<quint16>(100 + getSkyConfigRequests * 2),
                    1));
                if (command.command_id == VaporView::CommandId::GetSkyConfig)
                {
                    fakeSkySocket->write(outboundCodec.encodeFrame(
                        VaporView::MsgType::SkyConfig,
                        QJsonDocument(remoteConfig.toJson()).toJson(QJsonDocument::Compact),
                        static_cast<quint16>(101 + getSkyConfigRequests * 2),
                        2));
                    skyConfigFrameSent = true;
                }
                else if (command.command_id == VaporView::CommandId::SetSkyConfig)
                {
                    fakeSkySocket->write(outboundCodec.encodeFrame(
                        VaporView::MsgType::SkyConfigApplyResult,
                        QJsonDocument(QJsonObject{{QStringLiteral("success"), true}})
                            .toJson(QJsonDocument::Compact),
                        static_cast<quint16>(180 + setSkyConfigRequests),
                        3));
                    skyConfigApplyResultSent = true;
                }
            }
        });
    });
    VaporView::setSettingsWritesSuspended(false);
    const bool remoteConnectInvoked = QMetaObject::invokeMethod(
        &window, "onTelemetryLinkClicked", Qt::DirectConnection);
    const bool remoteOpened = remoteConnectInvoked && VaporViewTest::processEventsUntil(3000, [&] {
        return remoteController->isOpen();
    });
    if (!remoteOpened)
    {
        VaporView::setSettingsWritesSuspended(true);
    }
    require(remoteOpened,
            "Remote connection opens the fake Sky TCP link from the Sky Link model endpoint");
    const bool remoteConfigAutoLoaded = VaporViewTest::processEventsUntil(3000, [&]() {
                return skyConfigFrameSent &&
                    getSkyConfigRequests == 1 &&
                    remoteStatus->property("status").toString() == QStringLiteral("success") &&
                    !epsilonPortCombo->isEnabled() &&
                    !epsilonBaudCombo->isEnabled() &&
                    !ai8PortCombo->isEnabled() &&
                    !ai8BaudCombo->isEnabled() &&
                    !ai8RateCombo->isEnabled() &&
                    sensorTransportPathCombo->isEnabled() &&
                    !deviceTcpWaveHostEdit->isEnabled() &&
                    !deviceTcpWavePortSpin->isVisible() &&
                    epsilonPortCombo->currentText() == QStringLiteral("/dev/ttyEPSILON") &&
                    ai8PortCombo->currentText() == QStringLiteral("/dev/ttyAI8") &&
                    deviceTcpWaveHostEdit->text() == QStringLiteral("10.0.0.2") &&
                    deviceTcpWavePortSpin->value() == 8899;
            });
    VaporView::setSettingsWritesSuspended(true);
    if (!remoteConfigAutoLoaded)
    {
        std::cerr << "remote lifecycle state: opened=" << remoteController->isOpen()
                  << " getRequests=" << getSkyConfigRequests
                  << " frameSent=" << skyConfigFrameSent
                  << " status=" << remoteStatus->property("status").toString().toStdString()
                  << " text=" << remoteStatus->text().toStdString()
                  << " epsilonEnabled=" << epsilonPortCombo->isEnabled()
                  << " epsilonText=" << epsilonPortCombo->currentText().toStdString()
                  << " ai8Enabled=" << ai8PortCombo->isEnabled()
                  << " ai8Text=" << ai8PortCombo->currentText().toStdString()
                  << "\n";
    }
    require(remoteConfigAutoLoaded,
            "page-open-before-Sky lifecycle auto-reads relay SkyConfig and locks remote serial fields");
    {
        auto *label = findExactLabel(deviceConfigPage, QStringLiteral("双路 DLIA 周期特征总 Hz:"));
        require(label && label->toolTip().contains(QStringLiteral("归一化二次谐波峰值")),
                "feature rate label and tooltip follow the loaded transport before Apply");
    }
    require(sensorTransportPathCombo->isEnabled(),
            "remote telemetry keeps the FPGA relay path selector enabled after SkyConfig loads");
    require(!epsilonPortCombo->isEnabled() && !epsilonBaudCombo->isEnabled() &&
                !pressurePortCombo->isEnabled() && !pressureBaudCombo->isEnabled() &&
                !humidityPortCombo->isEnabled() && !humidityBaudCombo->isEnabled() &&
                !lidarBaudCombo->isEnabled() && !temperaturePortCombo->isEnabled() &&
                !ai8PortCombo->isEnabled() && !ai8BaudCombo->isEnabled() &&
                !ai8RateCombo->isEnabled(),
            "remote FPGA exposes source selection and protects Direct baud/rate presets");
    require(ai8EnabledCheck->isEnabled() && temperatureEnabledCheck->isEnabled() &&
                ai8EnabledCheck->toolTip().contains(QStringLiteral("批量连接")) &&
                temperatureEnabledCheck->toolTip().contains(QStringLiteral("批量连接")),
            "remote FPGA enable checkboxes select bulk-connection membership without starting hardware");
    VaporViewTest::processEventsFor(100);
    activateLayouts(&window);
    checkRateLanguages({QStringLiteral("基础遥测"), QStringLiteral("原始波形预览（H1/H2）"),
                        QStringLiteral("遥测状态"), QStringLiteral("归一化二次谐波预览"),
                        QStringLiteral("波形特征值"), QStringLiteral("采集周期频率")},
                       {QStringLiteral("Basic telemetry"), QStringLiteral("H1/H2 preview"),
                        QStringLiteral("Telemetry status"), QStringLiteral("Normalized H2 preview"),
                        QStringLiteral("Waveform features"), QStringLiteral("Acquisition cycles")});
    // The remaining serial/TCP endpoint regressions exercise Direct mode.
    remoteConfig.sensor_transport_path = VaporView::SensorTransportPath::DirectDevices;
    window.testInjectRemoteSkyConfig(remoteConfig.toJson());
    VaporViewTest::processEventsFor(160);
    {
        auto *label = findExactLabel(deviceConfigPage, QStringLiteral("TCP 波形特征 Hz:"));
        require(label && label->toolTip().contains(QStringLiteral("TCP 波形源")),
                "feature rate label and tooltip follow the loaded transport before Apply");
    }
    require(restore->isHidden() && restoreHint->isHidden(), "direct mode keeps the original device header");
    require(getSkyConfigRequests == 1,
            "Remote link-open lifecycle sends one automatic GetSkyConfig request");
    activateLayouts(&window);
    const bool remoteConfigFits = VaporViewTest::processEventsUntil(3000, [scrollArea] {
        return scrollArea->horizontalScrollBar() &&
            scrollArea->horizontalScrollBar()->maximum() == 0 &&
            !scrollArea->horizontalScrollBar()->isVisible();
    });
    checkRateLanguages({QStringLiteral("基础"), QStringLiteral("原始波形"),
                        QStringLiteral("状态"), QStringLiteral("谐波波形"),
                        QStringLiteral("特征值"), QStringLiteral("波形采集")},
                       {QStringLiteral("Basic"), QStringLiteral("Wave raw"),
                        QStringLiteral("Status"), QStringLiteral("Wave harm."),
                        QStringLiteral("Feature"), QStringLiteral("Wave capture")});
    require(remoteConfigFits, "loaded remote SkyConfig still fits horizontally");
    require(remoteStatus->property("status").toString() == QStringLiteral("success"),
            "loaded remote SkyConfig is marked successful while the sky link is connected");
    require(epsilonPortCombo->currentText() == QStringLiteral("/dev/ttyEPSILON") &&
                epsilonBaudCombo->currentText() == QStringLiteral("921600"),
            "remote SkyConfig updates the same EPSILON port and documented baud controls");
    for (QComboBox *baudCombo : {epsilonBaudCombo,
                                 pressureBaudCombo,
                                 lidarBaudCombo,
                                 serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperatureBaudCombo")),
                                 ai8BaudCombo})
    {
        require(baudCombo && !baudCombo->isEditable() &&
                    baudCombo->property("_vv_serial_baud_rate_combo").toBool(),
                "remote fixed-protocol baud controls stay non-editable");
    }
    for (QComboBox *baudCombo : {humidityBaudCombo,
                                 skyTelemetryBaudCombo})
    {
        require(baudCombo && baudCombo->isEditable() &&
                    baudCombo->property("_vv_serial_baud_rate_combo").toBool(),
                "remote host-link baud controls retain custom positive integer input");
    }
    require(epsilonPortCombo->findText(QStringLiteral("COM7")) < 0,
            "remote sky device port options do not reuse the ground PC serial list");
    require(epsilonPortCombo->findText(QStringLiteral("手动添加")) >= 0 ||
                epsilonPortCombo->findText(QStringLiteral("Add Port")) >= 0,
            "remote sky port combo keeps manual entry available");
    require(deviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceRemoteSkyRd105SlaveSpin")) == nullptr,
            "remote-only RD105 slave address is not duplicated on the unified page");
    require(!pressureSourceCombo && !humiditySourceCombo,"environmental identities remain fixed");
    require(ai8EnabledCheck->isChecked() &&
                ai8PortCombo->currentText() == QStringLiteral("/dev/ttyAI8") &&
                ai8BaudCombo->currentText() == QStringLiteral("19200") &&
                ai8RateCombo->currentText() == QStringLiteral("5"),
            "remote SkyConfig restores AI-8 enabled, port, baud, and polling rate");
    QJsonObject invalidAi8RemoteConfig = remoteConfig.toJson();
    QJsonObject invalidAi8RemoteSection = invalidAi8RemoteConfig.value(
        QStringLiteral("ai8_temperature_controller")).toObject();
    invalidAi8RemoteSection.insert(QStringLiteral("baud"), 256000);
    invalidAi8RemoteConfig.insert(QStringLiteral("ai8_temperature_controller"), invalidAi8RemoteSection);
    window.testInjectRemoteSkyConfig(invalidAi8RemoteConfig);
    VaporViewTest::processEventsFor(80);
    require(window.testRemoteSkyConfigStatusText().contains(
                QStringLiteral("ai8_temperature_controller")) &&
                ai8BaudCombo->currentText() == QStringLiteral("19200"),
            "remote AI-8288 config read rejects unsupported baud without accepting it into the UI");
    QJsonObject invalidLidarRemoteConfig = remoteConfig.toJson();
    QJsonObject invalidLidarRemoteSection = invalidLidarRemoteConfig.value(
        QStringLiteral("lidar")).toObject();
    invalidLidarRemoteSection.insert(QStringLiteral("baud"), 500000);
    invalidLidarRemoteConfig.insert(QStringLiteral("lidar"), invalidLidarRemoteSection);
    window.testInjectRemoteSkyConfig(invalidLidarRemoteConfig);
    VaporViewTest::processEventsFor(80);
    require(window.testRemoteSkyConfigStatusText().contains(QStringLiteral("lidar")) &&
                lidarBaudCombo->currentText() == QStringLiteral("460800"),
            "remote SDFM300 config read rejects 500000 without accepting it into the UI");
    window.testInjectRemoteSkyConfig(remoteConfig.toJson());
    VaporViewTest::processEventsFor(80);
    require(rawJsonEdit->isVisible() &&
                rawJsonEdit->toPlainText().contains(QStringLiteral("\"packet_rates\"")),
            "a subsequent valid remote config keeps the SkyConfig JSON visible directly");
    auto *jsonFormatBadge = rawJsonEdit->findChild<QLabel *>(
        QStringLiteral("deviceRemoteSkyJsonFormatBadge"));
    require(jsonFormatBadge &&
                rawJsonEdit->property("jsonFormatState").toString() == QStringLiteral("valid") &&
                jsonFormatBadge->property("jsonFormatState").toString() == QStringLiteral("valid"),
            "SkyConfig JSON shows an automatic valid-format status");
    auto *jsonLineNumberArea = rawJsonEdit->findChild<QWidget *>(
        QStringLiteral("deviceRemoteSkyJsonLineNumberArea"));
    require(jsonLineNumberArea && jsonLineNumberArea->isVisible() &&
                jsonLineNumberArea->width() >= rawJsonEdit->fontMetrics().horizontalAdvance(QLatin1Char('9')) + 8,
            "SkyConfig JSON displays a dedicated line-number gutter");
    const QRect jsonBadgeRect = jsonFormatBadge->geometry();
    const QScrollBar *jsonScrollBar = rawJsonEdit->verticalScrollBar();
    const QRect jsonScrollRect(jsonScrollBar->mapTo(rawJsonEdit, QPoint(0, 0)),
                               jsonScrollBar->size());
    require(!rawJsonEdit->verticalScrollBar()->isVisible() ||
                jsonBadgeRect.right() < jsonScrollRect.left() - 1,
            "SkyConfig JSON format badge stays clear of the vertical scroll rail");
    const QString renderedRemoteJson = rawJsonEdit->toPlainText();
    const auto formatAtJsonPosition = [rawJsonEdit](int position) {
        if (position < 0)
        {
            return QTextCharFormat();
        }
        const QTextBlock block = rawJsonEdit->document()->findBlock(position);
        if (!block.isValid() || !block.layout())
        {
            return QTextCharFormat();
        }
        const int offset = position - block.position();
        for (const QTextLayout::FormatRange& range : block.layout()->formats())
        {
            if (offset >= range.start && offset < range.start + range.length)
            {
                return range.format;
            }
        }
        return QTextCharFormat();
    };
    const int epsilonKeyPosition = renderedRemoteJson.indexOf(QStringLiteral("\"epsilon\""));
    const int epsilonValuePosition = renderedRemoteJson.indexOf(QStringLiteral("/dev/ttyEPSILON"));
    const int rootBracketPosition = renderedRemoteJson.indexOf(QLatin1Char('{'));
    const int nestedBracketPosition = renderedRemoteJson.indexOf(
        QLatin1Char('{'), rootBracketPosition + 1);
    const QColor keyColor = formatAtJsonPosition(epsilonKeyPosition).foreground().color();
    const QColor valueColor = formatAtJsonPosition(epsilonValuePosition).foreground().color();
    const QColor rootBracketColor = formatAtJsonPosition(rootBracketPosition).foreground().color();
    const QColor nestedBracketColor = formatAtJsonPosition(nestedBracketPosition).foreground().color();
    require(epsilonKeyPosition >= 0 && epsilonValuePosition >= 0 &&
                keyColor.isValid() && valueColor.isValid() && keyColor != valueColor,
            "SkyConfig JSON highlights keys and string values with different colors");
    require(rootBracketPosition >= 0 && nestedBracketPosition >= 0 &&
                rootBracketColor.isValid() && nestedBracketColor.isValid() &&
                rootBracketColor != nestedBracketColor,
            "SkyConfig JSON uses different rainbow colors for nested brackets");
    auto *telemetryBasicSpin = deviceConfigPage->findChild<QDoubleSpinBox *>(
        QStringLiteral("deviceRemoteSkyTelemetryBasicSpin"));
    auto *adcRatio = deviceConfigPage->findChild<QSpinBox *>("deviceRemoteSkyAdcPreviewRatio");
    auto *dliaRate = deviceConfigPage->findChild<QDoubleSpinBox *>("deviceRemoteSkyDliaPreviewRate");
    require(adcRatio && dliaRate && adcRatio->value() == 0 && dliaRate->value() == 0,
            "FPGA waveforms inherit common Sky settings by default");
    adcRatio->setValue(5);
    dliaRate->setValue(8);
    const auto previewRates = QJsonDocument::fromJson(rawJsonEdit->toPlainText().toUtf8()).object()["telemetry"].toObject();
    require(previewRates["adc_preview"].toObject()["downsample_ratio"].toInt() == 5 &&
                previewRates["dlia_preview"].toObject()["rate_hz"].toDouble() == 8,
            "edits to FPGA waveform controls enter the same profile sent to SkyCore");
    QScrollBar *jsonVerticalScroll = rawJsonEdit->verticalScrollBar();
    require(telemetryBasicSpin && jsonVerticalScroll && jsonVerticalScroll->maximum() > 0,
            "SkyConfig JSON has a scrollable viewport and editable telemetry rate");
    const int jsonScrollBefore = jsonVerticalScroll->maximum() / 2;
    jsonVerticalScroll->setValue(jsonScrollBefore);
    const double telemetryRateBefore = telemetryBasicSpin->value();
    telemetryBasicSpin->setValue(telemetryRateBefore + 0.1);
    VaporViewTest::processEventsFor(80);
    require(jsonVerticalScroll->value() == jsonScrollBefore,
            "editing a remote telemetry number preserves the SkyConfig JSON scroll position");
    const QString validRemoteJson = rawJsonEdit->toPlainText();
    rawJsonEdit->setPlainText(validRemoteJson.trimmed().chopped(1));
    VaporViewTest::processEventsFor(80);
    require(rawJsonEdit->property("jsonFormatState").toString() == QStringLiteral("invalid") &&
                jsonFormatBadge->property("jsonFormatState").toString() == QStringLiteral("invalid"),
            "SkyConfig JSON reports malformed edits immediately");
    rawJsonEdit->setPlainText(validRemoteJson);
    VaporViewTest::processEventsFor(80);
    window.testInjectRemoteSkyConfig(remoteConfig.toJson());
    VaporViewTest::processEventsFor(80);
    require(rawJsonEdit->property("jsonFormatState").toString() == QStringLiteral("valid"),
            "restoring a valid SkyConfig JSON clears the format error");
    QJsonArray remoteDetections;
    remoteDetections.append(QJsonObject{
        {QStringLiteral("device_key"), QStringLiteral("epsilon")},
        {QStringLiteral("port"), QStringLiteral("/dev/ttyEPSILON_DETECTED")},
        {QStringLiteral("baud"), QStringLiteral("460800")},
    });
    remoteDetections.append(QJsonObject{
        {QStringLiteral("device_key"), QStringLiteral("ai8")},
        {QStringLiteral("port"), QStringLiteral("/dev/ttyAI8_INVALID")},
        {QStringLiteral("baud"), QStringLiteral("256000")},
    });
    remoteDetections.append(QJsonObject{
        {QStringLiteral("device_key"), QStringLiteral("lidar")},
        {QStringLiteral("port"), QStringLiteral("/dev/ttyLIDAR_INVALID")},
        {QStringLiteral("baud"), QStringLiteral("500000")},
    });
    window.testInjectRemoteSerialPortDetectionResult(QJsonObject{
        {QStringLiteral("success"), true},
        {QStringLiteral("canceled"), false},
        {QStringLiteral("detections"), remoteDetections},
    });
    VaporViewTest::processEventsFor(80);
    QString remoteDetectionError;
    const QJsonObject remoteDetectionJson =
        window.testRemoteSkyConfigFromDeviceConfigUi(&remoteDetectionError);
    require(remoteDetectionError.isEmpty() &&
                epsilonPortCombo->currentText() == QStringLiteral("/dev/ttyEPSILON_DETECTED") &&
                epsilonBaudCombo->currentText() == QStringLiteral("460800") &&
                ai8PortCombo->currentText() == QStringLiteral("/dev/ttyAI8") &&
                ai8BaudCombo->currentText() == QStringLiteral("19200") &&
                lidarBaudCombo->currentText() == QStringLiteral("460800") &&
                remoteDetectionJson.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("baud")).toInt() ==
                    460800 &&
                remoteDetectionJson.value(QStringLiteral("ai8_temperature_controller")).toObject().value(
                    QStringLiteral("baud")).toInt() == 19200 &&
                remoteDetectionJson.value(QStringLiteral("lidar")).toObject().value(
                    QStringLiteral("baud")).toInt() == 460800,
            "remote serial detection accepts valid fixed baud and rejects invalid AI-8288 and SDFM300 bauds");
    QJsonArray validLidarDetection;
    validLidarDetection.append(QJsonObject{
        {QStringLiteral("device_key"), QStringLiteral("lidar")},
        {QStringLiteral("port"), QStringLiteral("/dev/ttyLIDAR_CUSTOM")},
        {QStringLiteral("baud"), QStringLiteral("256000")},
    });
    window.testInjectRemoteSerialPortDetectionResult(QJsonObject{
        {QStringLiteral("success"), true},
        {QStringLiteral("canceled"), false},
        {QStringLiteral("detections"), validLidarDetection},
    });
    VaporViewTest::processEventsFor(80);
    QString validLidarDetectionError;
    const QJsonObject validLidarDetectionJson =
        window.testRemoteSkyConfigFromDeviceConfigUi(&validLidarDetectionError);
    require(validLidarDetectionError.isEmpty() &&
                lidarBaudCombo->currentText() == QStringLiteral("256000") &&
                validLidarDetectionJson.value(QStringLiteral("lidar")).toObject().value(
                    QStringLiteral("baud")).toInt() == 256000,
            "remote serial detection preserves a legal documented SDFM300 baud");
    for (QWidget *control : numericColumnControls)
    {
        require(control &&
                    control->fontMetrics().height() == localNumericFontHeight &&
                    control->fontMetrics().horizontalAdvance(QStringLiteral("8888")) ==
                        localNumericTextWidth,
                "remote baud/port column controls keep the local font size and alignment");
        if (auto *combo = qobject_cast<QComboBox *>(control); combo && combo->isEditable())
        {
            QLineEdit *editor = lineEditForNumericControl(control);
            require(editor &&
                        editor->fontMetrics().height() == localNumericFontHeight &&
                        editor->fontMetrics().horizontalAdvance(QStringLiteral("8888")) ==
                            localNumericTextWidth &&
                        isHorizontallyCentered(editor->alignment()),
                    "remote custom baud editor keeps the local font size and alignment");
        }
        if (auto *spin = qobject_cast<QSpinBox *>(control))
        {
            require(isHorizontallyCentered(spin->alignment()),
                    "remote TCP port control keeps the shared alignment");
        }
    }
    require(tcpWaveHostEdit->text() == QStringLiteral("10.0.0.2") &&
                tcpWavePortEdit->text() == QStringLiteral("8899"),
            "remote SkyConfig mirrors Wave TCP endpoint into the home TCP wave card");
    require(deviceTcpWaveEnabledCheck->isChecked() && deviceTcpWaveEnabledCheck->isEnabled(),
            "remote SkyConfig mirrors Wave TCP enabled state into the device row checkbox");
    deviceTcpWaveEnabledCheck->setChecked(false);
    VaporViewTest::processEventsFor(40);
    QString disabledWaveError;
    const QJsonObject disabledWaveUiJson =
        window.testRemoteSkyConfigFromDeviceConfigUi(&disabledWaveError);
    require(disabledWaveError.isEmpty() &&
                !disabledWaveUiJson.value(QStringLiteral("wave_tcp")).toObject()
                     .value(QStringLiteral("enabled")).toBool(true),
            "TCP waveform enabled checkbox controls the serialized SkyConfig flag");
    deviceTcpWaveEnabledCheck->setChecked(true);
    VaporViewTest::processEventsFor(40);

    deviceTcpWaveHostEdit->setText(QStringLiteral("10.0.0.3"));
    deviceTcpWaveHostEdit->setFocus();
    require(QMetaObject::invokeMethod(deviceTcpWaveHostEdit,
                                      "editingFinished",
                                      Qt::DirectConnection),
            "remote device TCP host editor accepts the endpoint commit signal");
    deviceTcpWavePortSpin->setValue(9900);
    VaporViewTest::processEventsFor(80);
    require(deviceTcpWaveHostEdit->text() == QStringLiteral("10.0.0.3") &&
                deviceTcpWavePortSpin->value() == 9900 &&
                remoteApplyButton->isEnabled(),
            "remote device-row endpoint edits keep the shared SkyConfig endpoint in sync");

    tcpWaveHostEdit->setText(QStringLiteral("10.0.0.9"));
    tcpWavePortEdit->setText(QStringLiteral("9901"));
    tcpWaveConnectButton->click();
    require(VaporViewTest::processEventsUntil(1500, [&]() {
                return skyConfigApplyResultSent &&
                    remoteStatus->property("status").toString() == QStringLiteral("success");
            }),
            "remote TCP wave endpoint edit clears SetSkyConfig pending state");
    QString endpointError;
    const QJsonObject endpointJson = window.testRemoteSkyConfigFromDeviceConfigUi(&endpointError);
    const QJsonObject endpointWaveJson = endpointJson.value(QStringLiteral("wave_tcp")).toObject();
    require(endpointError.isEmpty() &&
                endpointWaveJson.value(QStringLiteral("enabled")).toBool(false) &&
                endpointWaveJson.value(QStringLiteral("host")).toString() == QStringLiteral("10.0.0.9") &&
                endpointWaveJson.value(QStringLiteral("port")).toInt() == 9901,
            "remote TCP wave connect applies the home card endpoint to SkyConfig");

    const int manualIndex = std::max(epsilonPortCombo->findText(QStringLiteral("手动添加")),
                                     epsilonPortCombo->findText(QStringLiteral("Add Port")));
    require(manualIndex >= 0, "manual remote sky port option exists");
    epsilonPortCombo->setCurrentIndex(manualIndex);
    VaporViewTest::processEventsFor(40);
    require(epsilonPortCombo->isEditable() && epsilonPortCombo->lineEdit(),
            "remote sky manual port entry enables inline editing");
    epsilonPortCombo->lineEdit()->setText(QStringLiteral("/dev/ttyEPSILON_ALT"));
    QKeyEvent acceptManualPort(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(epsilonPortCombo->lineEdit(), &acceptManualPort);
    VaporViewTest::processEventsFor(80);
    epsilonBaudCombo->setCurrentText(QStringLiteral("230400"));
    auto *temperatureBaudCombo =
        serialCard->findChild<QComboBox *>(QStringLiteral("deviceTemperatureBaudCombo"));
    require(lidarBaudCombo && temperatureBaudCombo,
            "remote configuration exposes every remaining host serial baud control");


    pressureBaudCombo->setCurrentText(QStringLiteral("19200"));
    humidityBaudCombo->setCurrentText(QStringLiteral("25600"));
    lidarBaudCombo->setCurrentText(QStringLiteral("230400"));
    temperatureBaudCombo->setCurrentText(QStringLiteral("460800"));
    selectComboText(ai8PortCombo, QStringLiteral("/dev/ttyAI8_ALT"),
                    "remote AI-8 port can be edited independently");
    ai8BaudCombo->setCurrentText(QStringLiteral("57600"));
    ai8RateCombo->setCurrentText(QStringLiteral("12"));
    VaporViewTest::processEventsFor(120);
    require(remoteStatus->property("status").toString() == QStringLiteral("dirty"),
            "editing remote SkyConfig fields uses the dirty status vocabulary");

    QString remoteError;
    const QJsonObject uiJson = window.testRemoteSkyConfigFromDeviceConfigUi(&remoteError);
    require(remoteError.isEmpty(), "remote SkyConfig can be serialized from unified UI");
    require(uiJson.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("port")).toString() ==
                QStringLiteral("/dev/ttyEPSILON_ALT"),
            "remote edited port is serialized into SetSkyConfig JSON");
    require(uiJson.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("baud")).toInt() == 230400,
            "remote EPSILON documented baud is serialized into SetSkyConfig JSON");
    require(uiJson.value(QStringLiteral("ptb")).toObject().value(QStringLiteral("baud")).toInt() == 19200 &&
                uiJson.value(QStringLiteral("hc2a")).toObject().value(QStringLiteral("baud")).toInt() == 25600 &&
                uiJson.value(QStringLiteral("lidar")).toObject().value(QStringLiteral("baud")).toInt() == 230400 &&
                uiJson.value(QStringLiteral("temperature_controller")).toObject().value(QStringLiteral("baud")).toInt() == 460800,
            "remote source-specific and host-link baud controls serialize according to capability");
    require(!uiJson.value(QStringLiteral("epsilon")).toObject().contains(QStringLiteral("frequency_hz")),
            "remote EPSILON SkyConfig omits the legacy single frequency while packet rates are edited in Combination Navigation");
    require(uiJson.value(QStringLiteral("temperature_controller")).toObject().value(QStringLiteral("slave_address")).toInt() == 9,
            "Device Config preserves the loaded RD105 slave address instead of editing it");
    require(uiJson.value(QStringLiteral("ptb")).toObject().value(QStringLiteral("source")).toString() ==
                QStringLiteral("ptb210"),
            "remote edited pressure source is serialized into SkyConfig JSON");
    require(uiJson.value(QStringLiteral("hc2a")).toObject().value(QStringLiteral("source")).toString() ==
                QStringLiteral("hc2a"),
            "remote edited humidity source is serialized into SkyConfig JSON");
    const QJsonObject ai8Json =
        uiJson.value(QStringLiteral("ai8_temperature_controller")).toObject();
    require(ai8Json.value(QStringLiteral("enabled")).toBool(false) &&
                ai8Json.value(QStringLiteral("port")).toString() == QStringLiteral("/dev/ttyAI8_ALT") &&
                ai8Json.value(QStringLiteral("baud")).toInt() == 57600 &&
                std::abs(ai8Json.value(QStringLiteral("frequency_hz")).toDouble() - 12.0) < 0.01,
            "remote edited AI-8 fields are serialized into SkyConfig JSON");
    require(uiJson.contains(QStringLiteral("wave_tcp")) && uiJson.contains(QStringLiteral("telemetry")),
            "remote-only Wave TCP and telemetry sections are preserved");
    require(!uiJson.contains(QStringLiteral("ai8")) &&
                !uiJson.contains(QStringLiteral("pressure_source")) &&
                !uiJson.contains(QStringLiteral("humidity_source")),
            "remote SkyConfig uses canonical nested source fields and AI-8 section");

    const int customBaudApplyRequestCount = setSkyConfigRequests;
    remoteApplyButton->click();
    require(VaporViewTest::processEventsUntil(1500, [&]() {
                return setSkyConfigRequests == customBaudApplyRequestCount + 1 &&
                    remoteConfig.epsilon.baud_rate == 230400 &&
                    remoteConfig.ptb.baud_rate == 19200 &&
                    remoteConfig.hc2a.baud_rate == 25600 &&
                    remoteConfig.lidar.baud_rate == 230400 &&
                    remoteConfig.temperature_controller.baud_rate == 460800 &&
                    remoteConfig.ai8_temperature_controller.baud_rate == 57600 &&
                    remoteStatus->property("status").toString() == QStringLiteral("success");
            }),
            "remote apply persists every custom host serial baud through the SkyConfig endpoint");

    VaporView::setSettingsWritesSuspended(false);
    const int customBaudReadRequestCount = getSkyConfigRequests;
    remoteReadButton->click();
    const bool customBaudReadbackRestored = VaporViewTest::processEventsUntil(1500, [&]() {
                return getSkyConfigRequests == customBaudReadRequestCount + 1 &&
                    epsilonBaudCombo->currentText() == QStringLiteral("230400") &&
                    pressureBaudCombo->currentText() == QStringLiteral("19200") &&
                    humidityBaudCombo->currentText() == QStringLiteral("25600") &&
                    lidarBaudCombo->currentText() == QStringLiteral("230400") &&
                    temperatureBaudCombo->currentText() == QStringLiteral("460800") &&
                    ai8BaudCombo->currentText() == QStringLiteral("57600") &&
                    remoteStatus->property("status").toString() == QStringLiteral("success");
            });
    require(customBaudReadbackRestored,
            "remote SkyConfig readback restores every custom host baud in the unified UI");

    const int customBaudSaveRequestCount = saveSkyConfigRequests;
    remoteSaveButton->click();
    require(VaporViewTest::processEventsUntil(1500, [&]() {
                return saveSkyConfigRequests == customBaudSaveRequestCount + 1 &&
                    remoteStatus->property("status").toString() == QStringLiteral("success");
            }),
            "remote SkyConfig save acknowledges the applied custom host baud values");
    VaporView::setSettingsWritesSuspended(true);

    require(rawJsonEdit->isVisible() &&
                rawJsonEdit->toPlainText().contains(QStringLiteral("/dev/ttyEPSILON_ALT")) &&
                rawJsonEdit->toPlainText().contains(QStringLiteral("\"wave_tcp\"")),
            "remote SkyConfig JSON stays visible alongside the unified Device Config fields");
    window.testInjectRemoteSkyApplyResult(QJsonObject{
        {QStringLiteral("success"), false},
        {QStringLiteral("error"), QStringLiteral("mock reject")}
    });
    VaporViewTest::processEventsFor(80);
    require(window.testRemoteSkyConfigStatusText().contains(QStringLiteral("mock reject")),
            "remote apply failure is displayed inline");
    require(remoteStatus->property("status").toString() == QStringLiteral("error"),
            "remote apply failure uses the error status vocabulary");
    require(remoteApplyButton->isEnabled() &&
                epsilonPortCombo->isEnabled() &&
                ai8PortCombo->isEnabled(),
            "remote apply failure restores editing controls for dirty retry");
    QString afterFailureError;
    const QJsonObject afterFailureJson = window.testRemoteSkyConfigFromDeviceConfigUi(&afterFailureError);
    require(afterFailureError.isEmpty() &&
                afterFailureJson.value(QStringLiteral("epsilon")).toObject().value(QStringLiteral("port")).toString() ==
                    QStringLiteral("/dev/ttyEPSILON_ALT"),
            "remote apply failure preserves the user's edited remote values");
    remoteController->close();
    require(VaporViewTest::processEventsUntil(1500, [&]() {
                return !remoteController->isOpen() &&
                    remoteStatus->property("status").toString() == QStringLiteral("disabled") &&
                    !epsilonPortCombo->isEnabled() &&
                    !ai8PortCombo->isEnabled();
            }),
            "remote link close keeps loaded values visible but makes remote fields non-writable");

    dataSourceModeSwitch->click();
    require(serialCard->height() >= serialCard->sizeHint().height() - 1,
            "remote-to-local switch keeps the compact device card geometry stable before repaint");
    VaporViewTest::processEventsFor(160);
    require(epsilonPortCombo->currentText() == QStringLiteral("COM7"),
            "switching back to Local restores the local EPSILON serial port");
    require(!pressureSourceCombo && !humiditySourceCombo,
            "local source selectors reappear after returning from remote mode");
    require(!pressureSourceCombo && !humiditySourceCombo,"returning local keeps fixed instruments");

    VaporView::setSettingsWritesSuspended(false);

    humidityBaudCombo->setCurrentText(QStringLiteral("25600"));
    VaporViewTest::processEventsFor(80);
    localConfig = window.testLocalDeviceConfigSnapshot();
    require(humidityBaudCombo->currentText() == QStringLiteral("25600") &&
                localConfig.value(QStringLiteral("hc2a")).toObject().value(QStringLiteral("baud")).toString() ==
                    QStringLiteral("25600"),
            "HC2A in-range custom baud remains in the model before settings round-trip");
    QSettings customBaudSettings = VaporView::applicationConfigSettings();
    customBaudSettings.beginGroup(QStringLiteral("MainWindow"));
    require(customBaudSettings.value(QStringLiteral("serial/hc2a_baud")).toString() ==
                QStringLiteral("25600"),
            "HC2A custom baud is persisted before the next window is created");
    customBaudSettings.endGroup();
    customBaudSettings.sync();
    window.close();

    QSettings migratedSkyLinkSettings = VaporView::applicationConfigSettings();
    migratedSkyLinkSettings.beginGroup(QStringLiteral("MainWindow"));
    migratedSkyLinkSettings.setValue(QStringLiteral("source/mode"), QStringLiteral("remote"));
    migratedSkyLinkSettings.setValue(QStringLiteral("telemetry/transport"), QStringLiteral("serial"));
    migratedSkyLinkSettings.setValue(QStringLiteral("telemetry/sky_port"), QStringLiteral("COM11"));
    migratedSkyLinkSettings.setValue(QStringLiteral("telemetry/sky_baud"), QStringLiteral("1000000"));
    migratedSkyLinkSettings.setValue(QStringLiteral("serial/ai8_temperature_baud"),
                                     QStringLiteral("256000"));
    migratedSkyLinkSettings.setValue(QStringLiteral("telemetry/tcp_host"), QStringLiteral("172.20.0.8"));
    migratedSkyLinkSettings.setValue(QStringLiteral("telemetry/tcp_port"), 39555);
    migratedSkyLinkSettings.endGroup();
    migratedSkyLinkSettings.sync();

    MainWindow restoredWindow;
    restoredWindow.resize(1280, 760);
    restoredWindow.show();
    require(VaporViewTest::waitForWindowExposed(&restoredWindow),
            "restored Sky Link settings window becomes exposed");
    QPushButton *restoredDeviceConfigNav = findDeviceConfigNav(restoredWindow);
    require(restoredDeviceConfigNav != nullptr,
            "restored Sky Link settings window exposes the device configuration nav button");
    restoredDeviceConfigNav->click();
    VaporViewTest::processEventsFor(120);
    QJsonObject restoredSkyLink = restoredWindow.testRemoteSkyLinkConfigSnapshot();
    QWidget *restoredDeviceConfigPage =
        restoredWindow.findChild<QWidget *>(QStringLiteral("deviceConfigPage"));
    QComboBox *restoredTransport = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryTransportCombo"))
        : nullptr;
    QComboBox *restoredPort = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryPortCombo"))
        : nullptr;
    QComboBox *restoredBaud = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSkyTelemetryBaudCombo"))
        : nullptr;
    QLineEdit *restoredHost = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QLineEdit *>(QStringLiteral("deviceSkyTelemetryTcpHostEdit"))
        : nullptr;
    auto *restoredHostCombo = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>("deviceSkyTelemetryTcpHostCombo") : nullptr;
    require(restoredHostCombo && restoredHostCombo->findText("127.0.0.1") >= 0,
            "a new window restores the previously used Sky TCP host");
    QSpinBox *restoredTcpPort = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QSpinBox *>(QStringLiteral("deviceSkyTelemetryTcpPortSpin"))
        : nullptr;
    QComboBox *restoredEpsilonBaud = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceEpsilonBaudCombo"))
        : nullptr;
    QComboBox *restoredHumidityBaud = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceHumidityBaudCombo"))
        : nullptr;
    QComboBox *restoredAi8Baud = restoredDeviceConfigPage
        ? restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceAi8TemperatureBaudCombo"))
        : nullptr;
    QPushButton *restoredSourceModeSwitch =
        restoredWindow.findChild<QPushButton *>(QStringLiteral("sourceModeOverviewSwitch"));
    require(restoredSkyLink.value(QStringLiteral("transport")).toString() == QStringLiteral("tcp") &&
                restoredSkyLink.value(QStringLiteral("serial_port")).toString() == QStringLiteral("COM11") &&
                restoredSkyLink.value(QStringLiteral("serial_baud")).toInt() == 1000000 &&
                restoredSkyLink.value(QStringLiteral("tcp_host")).toString() == QStringLiteral("172.20.0.8") &&
                restoredSkyLink.value(QStringLiteral("tcp_port")).toInt() == 39555 &&
                restoredTransport && restoredTransport->isHidden() && restoredTransport->currentData().toString() == QStringLiteral("tcp") &&
                restoredPort && restoredPort->currentText() == QStringLiteral("COM11") &&
                restoredBaud && restoredBaud->currentText() == QStringLiteral("1000000") &&
                restoredHost && restoredHost->text() == QStringLiteral("172.20.0.8") &&
                restoredTcpPort && restoredTcpPort->value() == 39555,
            "custom Sky Link settings load into the model and refresh the device configuration UI");
    require(restoredSourceModeSwitch && restoredEpsilonBaud && restoredHumidityBaud && restoredAi8Baud &&
                restoredDeviceConfigPage->findChild<QPushButton *>(
                    QStringLiteral("deviceConfigSourceModeOverviewSwitch")) == nullptr,
            "restored device page uses the shared title-bar source switch and local EPSILON baud controls");
    restoredSourceModeSwitch->click();
    VaporViewTest::processEventsFor(120);
    require(restoredHumidityBaud->currentText() == QStringLiteral("25600"),
            "HC2A custom baud survives a settings save and a new window instance");
    require(!restoredAi8Baud->isEditable() &&
                restoredAi8Baud->currentText() == QStringLiteral("19200"),
            "legacy invalid AI-8288 setting falls back to the protocol default without a blank combo");
    QSettings restoredSettings = VaporView::applicationConfigSettings();
    restoredSettings.beginGroup(QStringLiteral("MainWindow"));
    require(restoredSettings.value(QStringLiteral("serial/ai8_temperature_baud")).toString() ==
                QStringLiteral("19200"),
            "legacy invalid AI-8288 setting is replaced by the supported default");
    restoredSettings.endGroup();
    auto *restoredPath = restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceSensorTransportPathCombo"));
    selectComboData(restoredPath, QStringLiteral("fpga_relay"), "switch to relay for default reset");
    auto *reset = restoredDeviceConfigPage->findChild<QPushButton *>(QStringLiteral("deviceConfigRestoreDefaultsButton"));
    auto *relayEnabled = restoredDeviceConfigPage->findChild<QCheckBox *>(QStringLiteral("deviceRemoteAi8TemperatureEnabledCheck"));
    require(reset && relayEnabled && reset->isEnabled(), "disconnected relay configuration can be reset");
    relayEnabled->setChecked(false);
    auto *baudEditor = restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceHumidityBaudComboFpgaEditor"));
    auto *pollEditor = restoredDeviceConfigPage->findChild<QComboBox *>(QStringLiteral("deviceAi8TemperatureRateComboFpgaEditor"));
    require(baudEditor && pollEditor, "relay configuration exposes baud and poll editors");
    baudEditor->setCurrentText(QStringLiteral("38400"));
    pollEditor->setCurrentText(QStringLiteral("5"));
    reset->click();
    require(relayEnabled->isChecked() && baudEditor->currentText() == QStringLiteral("19200") &&
                pollEditor->currentText() == QStringLiteral("1"), "restore resets relay selection, HC2A baud and AI8 polling");
    selectComboData(restoredPath, QStringLiteral("direct_devices"), "switch back to direct after reset");
    require(restoredHumidityBaud->currentText() == QStringLiteral("25600"), "FPGA reset preserves the direct HC2A preset");
    restoredWindow.close();
    MainWindow reopenedWindow;
    auto *reopenedBaud = reopenedWindow.findChild<QComboBox *>(QStringLiteral("deviceHumidityBaudCombo"));
    require(reopenedBaud && reopenedBaud->currentText() == QStringLiteral("25600"), "direct HC2A preset survives reopening after FPGA reset");

    std::cout << "device configuration layout test passed\n";
    return 0;
}
