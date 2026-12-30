#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/SingleLevelPopupMenu.h"
#include "shared/theme/TopLevelCardStyle.h"
#include "RtkConfigDialog.h"
#include "BaudRateComboSupport.h"
#include "ground/widgets/CustomTitleBar.h"
#include "ground/widgets/VisualTextLabel.h"
#include "ground/widgets/LabelTextSelection.h"
#include "ground/widgets/SerialPortComboSupport.h"
#include "ground/widgets/WindowSizing.h"
#include "shared/config/SettingsWriteBarrier.h"
#include "LogService.h"
#include <QApplication>
#include <QCoreApplication>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFormLayout>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QSettings>
#include <QVariant>
#include <QDir>
#include <QDirIterator>
#include <QDateTime>
#include <QUuid>
#include <QDialog>
#include <QCloseEvent>
#include <QEvent>
#include <QColor>
#include <QDoubleValidator>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QIcon>
#include <QIntValidator>
#include <QLabel>
#include <QLocale>
#include <QElapsedTimer>
#include <QPainter>
#include <QPixmap>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSvgRenderer>
#include <QTemporaryFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextOption>
#include <QTimer>
#include <QTimeZone>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QWidgetAction>
#include <algorithm>
#include <cmath>
#include <utility>

#include "serial_probe_utils.h"

using VaporView::AppThemeColor;
using VaporView::appThemeColor;
using VaporView::appThemeColorName;
using VaporView::configureComboBoxPopup;
using VaporView::configureTopLevelCard;
using VaporView::isDarkThemeEnabled;
using VaporView::isDarkThemePalette;
using VaporView::updateTopLevelCardShadows;

namespace
{
constexpr int kGgaSendCycleMs = 1000;
constexpr int kGgaPollIntervalMs = kGgaSendCycleMs / 2;
constexpr int kGgaReconnectIntervalMs = 1500;
constexpr int kGgaStaleTimeoutMs = 1500;
constexpr int kGgaWaitingLogIntervalMs = 2000;
constexpr int kGgaMaxVisibleLines = 200;
constexpr int kGgaMaxBufferBytes = 64 * 1024;
constexpr int kRtkMaxVisibleLines = 5000;
constexpr int kRtkStatusMessageHeight = 64;
constexpr int kRtkHttpTimeoutMs = 5000;
constexpr int kRtkDefaultDialogWidth = 1024;
constexpr int kRtkDefaultDialogHeight = 640;
constexpr int kRtkMinimumDialogWidth = 640;
constexpr int kRtkMinimumDialogHeight = 420;
constexpr int kRtkInputHeight = 32;
constexpr int kRtkMountpointComboWidth = 150;
constexpr int kEmbeddedTopLevelCardGap = 12;
constexpr int kEmbeddedTopLevelCardChromeInset = 12;
constexpr int kEmbeddedTopLevelCardOuterVerticalInset = 4;
constexpr int kEmbeddedMainContentLeftCardInset = 18;
constexpr qreal kEmbeddedTopLevelCardShadowSafeInsetRaw =
    VaporView::kTopLevelCardShadowBlurRadius * 0.6;
constexpr int kEmbeddedMainContentRightCardInset =
    static_cast<int>(kEmbeddedTopLevelCardShadowSafeInsetRaw) +
    (kEmbeddedTopLevelCardShadowSafeInsetRaw >
             static_cast<int>(kEmbeddedTopLevelCardShadowSafeInsetRaw)
         ? 1
         : 0) +
    1;
constexpr int kEmbeddedMainContentVerticalScrollBarWidth = 8;
constexpr int kEmbeddedMainContentRightInsetWithHiddenScrollBar =
    kEmbeddedMainContentRightCardInset + kEmbeddedMainContentVerticalScrollBarWidth;
constexpr const char *kEpsilonMainGgaSourceKey = "__epsilon_main__";
constexpr const char *kMountpointDetectFirstKey = "__mountpoint_detect_first__";
constexpr const char *kMountpointSelectKey = "__mountpoint_select__";
constexpr const char *kDefaultRtkCasterServer = "203.107.45.154";
constexpr const char *kDefaultRtkCasterPortWgs84 = "8002";
constexpr const char *kAlternateRtkCasterPortCgcs2000 = "8003";
constexpr const char *kLegacyDefaultRtkCasterPort = "2101";
constexpr const char *kSectionTitleIconNameProperty = "_vv_section_title_icon_name";
constexpr int kSectionTitleIconBoxSize = 26;
constexpr int kSectionTitleIconSize = 22;
const QRegularExpression kGgaSentencePattern("^\\$..GGA,");

QFont numericFontFrom(const QFont& base)
{
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (base.pointSizeF() > 0.0)
    {
        font.setPointSizeF(base.pointSizeF());
    }
    font.setWeight(static_cast<QFont::Weight>(base.weight()));
    font.setBold(base.bold());
    return font;
}

QString textForLanguage(bool english, const QString& englishText, const QString& chineseText)
{
    return english ? englishText : chineseText;
}

QString mountpointDetectFirstLabel(bool english)
{
    return textForLanguage(english, QStringLiteral("Detect first"), QStringLiteral("请先检测"));
}

QString mountpointSelectLabel(bool english)
{
    return textForLanguage(english, QStringLiteral("Select one"), QStringLiteral("请选择挂载点"));
}

bool isLoopbackServerText(const QString& server)
{
    const QString normalized = server.trimmed();
    return normalized.compare(QStringLiteral("127.0.0.1"), Qt::CaseInsensitive) == 0 ||
        normalized.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0 ||
        normalized == QStringLiteral("::1") ||
        normalized == QStringLiteral("[::1]");
}

bool isUiTestCasterServerText(const QString& server)
{
    const QString normalized = server.trimmed();
    return normalized.compare(QStringLiteral("unsaved.normal.caster"), Qt::CaseInsensitive) == 0 ||
        normalized.compare(QStringLiteral("caster.ui-test.local"), Qt::CaseInsensitive) == 0;
}

QString configFilePathInWritableDirectory(const QDir& directory)
{
    const QString path = directory.filePath(QStringLiteral("rtk_config.ini"));
    const QFileInfo configFile(path);
    if (configFile.exists())
    {
        QFile file(path);
        return configFile.isFile() && file.open(QIODevice::ReadWrite) ? path : QString();
    }

    QTemporaryFile writeProbe(directory.filePath(QStringLiteral(".vaporview-rtk-write-XXXXXX")));
    writeProbe.setAutoRemove(true);
    return writeProbe.open() ? path : QString();
}

QString rtkProjectRootPath(const QDir& applicationDirectory)
{
    QDir directory(applicationDirectory);
    for (int depth = 0; depth < 6; ++depth)
    {
        if (QFileInfo::exists(directory.filePath(QStringLiteral("CMakeLists.txt"))) &&
            QFileInfo::exists(directory.filePath(QStringLiteral("src/ground/rtk/RtkConfigDialog.cpp"))))
        {
            return directory.absolutePath();
        }
        if (!directory.cdUp())
        {
            break;
        }
    }
    return {};
}

bool isRtkTestProcess()
{
    return QFileInfo(QCoreApplication::applicationFilePath()).completeBaseName()
        .endsWith(QStringLiteral("_test"), Qt::CaseInsensitive);
}

bool useScopedRtkConfig()
{
    return QSettings::defaultFormat() == QSettings::IniFormat || isRtkTestProcess();
}

QString rtkConfigFilePath()
{
    QSettings scopedProfile(
        QSettings::IniFormat,
        QSettings::UserScope,
        QStringLiteral("VaporView"),
        QStringLiteral("RtkConfig"));
    if (useScopedRtkConfig())
    {
        return scopedProfile.fileName();
    }

    const QDir applicationDirectory(QCoreApplication::applicationDirPath());
    const QString projectRoot = rtkProjectRootPath(applicationDirectory);
    if (!projectRoot.isEmpty())
    {
        const QString projectConfigPath = configFilePathInWritableDirectory(QDir(projectRoot));
        if (!projectConfigPath.isEmpty())
        {
            return projectConfigPath;
        }
    }

    const QString portableConfigPath = configFilePathInWritableDirectory(applicationDirectory);
    if (!portableConfigPath.isEmpty())
    {
        return portableConfigPath;
    }
    return scopedProfile.fileName();
}

QVariantMap rtkFactoryDefaults(const QString& configFilePath)
{
    const QString fileName = QStringLiteral("rtk_factory_default.local.ini");
    QStringList directories;
    if (useScopedRtkConfig())
    {
        const QString configPath = qEnvironmentVariable("VAPORVIEW_CONFIG_FILE").trimmed();
        if (isRtkTestProcess())
        {
            const QDir profileDirectory = QFileInfo(configFilePath).absoluteDir();
            if (!configPath.isEmpty() && profileDirectory ==
                QDir(QFileInfo(configPath).absoluteDir().filePath(QStringLiteral("VaporView"))))
            {
                directories.append(profileDirectory.absolutePath());
            }
        }
        else
        {
            directories.append(QFileInfo(configFilePath).absolutePath());
        }
    }
    else
    {
        const QDir applicationDirectory(QCoreApplication::applicationDirPath());
        directories.append(applicationDirectory.absolutePath());
        directories.append(rtkProjectRootPath(applicationDirectory));
        const QString appData = qEnvironmentVariable("APPDATA");
        if (!appData.isEmpty())
        {
            directories.append(QDir(appData).filePath(QStringLiteral("VaporView")));
        }
    }

    for (const QString& directory : directories)
    {
        if (directory.isEmpty())
        {
            continue;
        }
        const QFileInfo file(QDir(directory).filePath(fileName));
        if (!file.isFile() || !file.isReadable())
        {
            continue;
        }
        QSettings settings(file.absoluteFilePath(), QSettings::IniFormat);
        QVariantMap defaults;
        for (const QString& key : {QStringLiteral("server"), QStringLiteral("port"),
                                   QStringLiteral("username"), QStringLiteral("password"),
                                   QStringLiteral("mountpoint")})
        {
            if (settings.contains(key))
            {
                defaults.insert(key, settings.value(key));
            }
        }
        if (settings.status() == QSettings::NoError)
        {
            return defaults;
        }
    }
    return {};
}

bool isMountpointPlaceholderText(const QString& text)
{
    const QString trimmed = text.trimmed();
    return trimmed.isEmpty() ||
        trimmed == QStringLiteral("请先检测") ||
        trimmed == QStringLiteral("Detect first") ||
        trimmed == QStringLiteral("请选择挂载点") ||
        trimmed == QStringLiteral("Select one");
}

bool isAutoMountpointText(const QString& text)
{
    return text.trimmed().compare(QStringLiteral("AUTO"), Qt::CaseInsensitive) == 0;
}

QString savedMountpointCandidate(const QString& mountpoint)
{
    const QString trimmed = mountpoint.trimmed();
    return isMountpointPlaceholderText(trimmed) ? QString() : trimmed;
}

bool hasConfirmedSavedMountpoint(const QString& mountpoint, bool confirmed)
{
    return confirmed && !isMountpointPlaceholderText(mountpoint);
}

bool shouldClearSavedLoopbackCaster(const QString& server,
                                    const QString& savedMountpoint,
                                    bool savedMountpointConfirmed)
{
    return isLoopbackServerText(server) &&
        !hasConfirmedSavedMountpoint(savedMountpoint, savedMountpointConfirmed);
}

QString defaultRtkCasterServer()
{
    return QString::fromLatin1(kDefaultRtkCasterServer);
}

QString defaultRtkCasterPort()
{
    return QString::fromLatin1(kDefaultRtkCasterPortWgs84);
}

QString alternateRtkCasterPort()
{
    return QString::fromLatin1(kAlternateRtkCasterPortCgcs2000);
}

QString legacyDefaultRtkCasterPort()
{
    return QString::fromLatin1(kLegacyDefaultRtkCasterPort);
}

QString selectedMountpointText(const QComboBox *combo)
{
    if (!combo)
    {
        return QString();
    }
    const QString text = combo->currentText().trimmed();
    if (isMountpointPlaceholderText(text))
    {
        return QString();
    }

    const QString key = combo->currentData().toString();
    if ((key == QString::fromLatin1(kMountpointDetectFirstKey) ||
         key == QString::fromLatin1(kMountpointSelectKey)) &&
        combo->currentIndex() >= 0 &&
        text == combo->itemText(combo->currentIndex()).trimmed())
    {
        return QString();
    }
    return text;
}

void setMountpointPrompt(QComboBox *combo, bool english, bool mountpointsLoaded)
{
    if (!combo)
    {
        return;
    }

    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(mountpointsLoaded ? mountpointSelectLabel(english) : mountpointDetectFirstLabel(english),
                   QString::fromLatin1(mountpointsLoaded ? kMountpointSelectKey : kMountpointDetectFirstKey));
    combo->setCurrentIndex(0);
    if (QLineEdit *edit = combo->lineEdit())
    {
        edit->setCursorPosition(0);
    }
}

void refreshMountpointPromptText(QComboBox *combo, bool english)
{
    if (!combo)
    {
        return;
    }

    for (int index = 0; index < combo->count(); ++index)
    {
        const QString key = combo->itemData(index).toString();
        if (key == QString::fromLatin1(kMountpointDetectFirstKey))
        {
            combo->setItemText(index, mountpointDetectFirstLabel(english));
        }
        else if (key == QString::fromLatin1(kMountpointSelectKey))
        {
            combo->setItemText(index, mountpointSelectLabel(english));
        }
    }
}

QString findResourceFile(const QString& relativePath)
{
    const QString appDir = QApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath(relativePath),
        QDir(appDir).filePath(QStringLiteral("../") + relativePath),
        QDir(appDir).filePath(QStringLiteral("../../") + relativePath)
    };

    for (const QString& path : candidates)
    {
        if (QFileInfo::exists(path))
        {
            return path;
        }
    }
    return QString();
}

QPixmap renderLucidePixmap(const QByteArray& svgData, const QColor& color)
{
    QByteArray tinted = svgData;
    tinted.replace("currentColor", color.name(QColor::HexRgb).toUtf8());

    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);

    QSvgRenderer renderer(tinted);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    renderer.render(&painter, QRectF(2, 2, 28, 28));
    return pixmap;
}

QIcon createLucideIcon(const QString& iconName, const QColor& color)
{
    QFile file(findResourceFile(QStringLiteral("resources/lucide/%1.svg").arg(iconName)));
    if (!file.open(QIODevice::ReadOnly))
    {
        return QIcon();
    }

    QIcon icon;
    icon.addPixmap(renderLucidePixmap(file.readAll(), color), QIcon::Normal);
    return icon;
}

QColor sectionTitleIconColor(bool dark)
{
    return dark ? appThemeColor(AppThemeColor::TextTitle, true) : QColor(0, 0, 0);
}

void updateSectionTitleIcon(QLabel *iconLabel, bool dark)
{
    if (!iconLabel)
    {
        return;
    }

    const QString iconName = iconLabel->property(kSectionTitleIconNameProperty).toString();
    if (iconName.isEmpty())
    {
        iconLabel->clear();
        return;
    }

    iconLabel->setPixmap(createLucideIcon(iconName, sectionTitleIconColor(dark)).pixmap(
        QSize(kSectionTitleIconSize, kSectionTitleIconSize)));
}

QLabel *createSectionTitleCluster(QWidget *parent,
                                  const QString& iconName,
                                  int titleHeight,
                                  QWidget **clusterOut)
{
    auto *cluster = new QWidget(parent);
    cluster->setObjectName(QStringLiteral("sectionTitleCluster"));
    cluster->setFixedHeight(titleHeight);
    cluster->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto *layout = new QHBoxLayout(cluster);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto *iconLabel = new QLabel(cluster);
    iconLabel->setObjectName(QStringLiteral("sectionTitleIcon"));
    iconLabel->setProperty(kSectionTitleIconNameProperty, iconName);
    iconLabel->setAlignment(Qt::AlignCenter);
    iconLabel->setFixedSize(kSectionTitleIconBoxSize, titleHeight);
    iconLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    iconLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    updateSectionTitleIcon(iconLabel, isDarkThemeEnabled());
    layout->addWidget(iconLabel, 0, Qt::AlignVCenter);

    auto *titleLabel = new VaporView::VisualTextLabel(cluster);
    titleLabel->setObjectName(QStringLiteral("sectionTitleLabel"));
    VaporView::configureSelectableCardTitle(titleLabel);
    titleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    titleLabel->setMargin(0);
    titleLabel->setContentsMargins(0, 0, 0, 0);
    titleLabel->setFixedHeight(titleHeight);
    titleLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    layout->addWidget(titleLabel, 0, Qt::AlignVCenter);

    if (clusterOut)
    {
        *clusterOut = cluster;
    }
    return titleLabel;
}

QStringList buildProbeBaudList(const QComboBox *baudrateCombo)
{
    QStringList baudTexts;
    if (baudrateCombo)
    {
        const QString currentText = VaporView::normalizedSerialBaudRateText(
            baudrateCombo->currentText());
        if (!currentText.isEmpty())
        {
            baudTexts.append(currentText);
        }

        for (int i = 0; i < baudrateCombo->count(); ++i)
        {
            const QString text = VaporView::normalizedSerialBaudRateText(
                baudrateCombo->itemText(i));
            if (!text.isEmpty())
            {
                baudTexts.append(text);
            }
        }
    }

    baudTexts.removeDuplicates();
    return baudTexts;
}

struct HttpResponse
{
    int statusCode = 0;
    QString body;
    QString error;
    bool timedOut = false;
};

struct MountpointFetchResult
{
    HttpResponse response;
    QStringList mountpoints;
};

struct NoSignalTestResult
{
    bool cancelled = false;
    bool gotResponse = false;
    bool linkReady = false;
    QString startError;
    QString runtimeError;
    QString finalMessage;
    qint64 inputBytes = 0;
    qint64 outputBytes = 0;
    qint64 receivedRtcmBytes = 0;
    bool generatedGga = false;
};

QString describeNoSignalTestFailure(const NoSignalTestResult& result, bool english)
{
    if (!result.runtimeError.isEmpty())
    {
        return result.runtimeError;
    }

    if (!result.linkReady)
    {
        return english
            ? QStringLiteral("The local loopback serial link did not become ready within timeout.")
            : QStringLiteral("超时时间内本地 loopback 模拟串口链路未进入可用状态。");
    }

    const QString rtklibMessage = result.finalMessage.trimmed();
    const bool inputDisconnected = rtklibMessage.contains(QStringLiteral("(0) disconnected"), Qt::CaseInsensitive);
    if (inputDisconnected)
    {
        return english
            ? QStringLiteral("The local 127.0.0.1 loopback link is only the mock serial used by this test and is already connected. "
                             "The NTRIP input stream is disconnected, so no RTCM data can be returned. "
                             "Check the caster address, port, mountpoint, account/password, and network access.\n"
                             "RTKLIB status: %1")
                  .arg(rtklibMessage)
            : QStringLiteral("127.0.0.1 是本次测试使用的本地 loopback 模拟串口，已经连上；真正断开的是 NTRIP 输入流，"
                             "因此不会有 RTCM 数据返回。请检查差分服务器地址、端口、挂载点、账号密码和网络连接。\n"
                             "RTKLIB 状态: %1")
                  .arg(rtklibMessage);
    }

    if (result.inputBytes <= 0)
    {
        if (result.generatedGga)
        {
            return english
                ? QStringLiteral("The built-in simulated rover position was sent to the NTRIP caster as GGA, but no bytes were received. "
                                 "Check whether the caster requires a different mountpoint, valid credentials, or a different rover position.\n"
                                 "RTKLIB status: %1")
                      .arg(rtklibMessage.isEmpty() ? QStringLiteral("--") : rtklibMessage)
                : QStringLiteral("已把内置模拟流动站位置组装成 GGA 发给 NTRIP 差分服务器，但没有收到任何字节。"
                                 "请检查挂载点、账号密码，或该服务是否要求不同的流动站位置。\n"
                                 "RTKLIB 状态: %1")
                      .arg(rtklibMessage.isEmpty() ? QStringLiteral("--") : rtklibMessage);
        }

        return english
            ? QStringLiteral("The test GGA was injected through the local loopback, but no bytes were received from the NTRIP caster. "
                             "Check whether the caster requires a different mountpoint, valid credentials, or a real rover position.\n"
                             "RTKLIB status: %1")
                  .arg(rtklibMessage.isEmpty() ? QStringLiteral("--") : rtklibMessage)
            : QStringLiteral("测试 GGA 已通过本地 loopback 注入，但没有从 NTRIP 差分服务器收到任何字节。"
                             "请检查挂载点、账号密码，或该服务是否要求真实流动站位置。\n"
                             "RTKLIB 状态: %1")
                  .arg(rtklibMessage.isEmpty() ? QStringLiteral("--") : rtklibMessage);
    }

    return rtklibMessage.isEmpty()
        ? (english
              ? QStringLiteral("No RTCM data returned within timeout.")
              : QStringLiteral("超时时间内未收到 RTCM 返回数据。"))
        : rtklibMessage;
}

QComboBox *createTimingComboBox(QWidget *parent, const QString &defaultValue)
{
    auto *combo = new VaporView::SingleLevelPopupComboBox(parent);
    combo->setEditable(true);
    combo->addItems({"1000", "2000", "5000", "10000", "30000", "60000"});
    combo->setCurrentText(defaultValue);
    configureComboBoxPopup(combo, isDarkThemeEnabled());
    if (combo->lineEdit())
    {
        combo->lineEdit()->setValidator(new QIntValidator(1000, 60000, combo));
    }
    return combo;
}

int comboIntValue(const QComboBox *combo, int defaultValue)
{
    if (!combo)
    {
        return defaultValue;
    }

    bool ok = false;
    const int value = combo->currentText().toInt(&ok);
    return ok ? value : defaultValue;
}

QString selectedSerialPortText(const QComboBox *combo)
{
    if (!combo)
    {
        return QString();
    }
    const QString text = combo->currentText().trimmed();
    return text == QStringLiteral("未选择") || text.startsWith(QStringLiteral("--"))
        ? QString()
        : text;
}

bool isUsableEpsilonNmeaPosition(const VaporView::EpsilonData &data, bool fpga)
{
    // FPGA position packets can precede the independent 0x5A quality packet.
    const bool missingQuality = fpga && data.gnss_fix_code >= 3 && data.gnss_fix_code <= 9 &&
        data.gnss_satellites == 0 && data.hdop == 0.0 && data.satellite_packet_rate_hz == 0.0 &&
        data.last_packet_id != 0x5a;
    return data.valid &&
        std::isfinite(data.latitude_deg) &&
        std::isfinite(data.longitude_deg) &&
        std::isfinite(data.height_m) &&
        std::isfinite(data.hdop) &&
        std::abs(data.latitude_deg) <= 90.0 &&
        std::abs(data.longitude_deg) <= 180.0 &&
        std::abs(data.height_m) <= 20000.0 &&
        (fpga ? data.gnss_fix_code >= 2 && data.gnss_fix_code <= 9 : data.gnss_fix_code > 0) &&
        (missingQuality || (data.gnss_satellites >= 4 && data.hdop > 0.0 && data.hdop <= 50.0)) &&
        (std::abs(data.latitude_deg) > 1e-9 || std::abs(data.longitude_deg) > 1e-9);
}

QString wrapNmeaSentence(const QString &body)
{
    unsigned char checksum = 0;
    const QByteArray bytes = body.toLatin1();
    for (char ch : bytes)
    {
        checksum ^= static_cast<unsigned char>(ch);
    }

    return QStringLiteral("$%1*%2")
        .arg(body)
        .arg(static_cast<int>(checksum), 2, 16, QLatin1Char('0'))
        .toUpper();
}

QString formatNmeaCoordinate(double degrees, int degreeWidth)
{
    const double absoluteDegrees = std::abs(degrees);
    const int wholeDegrees = static_cast<int>(std::floor(absoluteDegrees));
    const double minutes = (absoluteDegrees - wholeDegrees) * 60.0;
    QString minutesText = QString::number(minutes, 'f', 6);
    if (minutes < 10.0)
    {
        minutesText.prepend(QLatin1Char('0'));
    }

    return QStringLiteral("%1%2")
        .arg(wholeDegrees, degreeWidth, 10, QLatin1Char('0'))
        .arg(minutesText);
}

QString ggaTimeFieldFromEpsilon(const VaporView::EpsilonData &data)
{
    QDateTime utc = QDateTime::currentDateTimeUtc();
    if (data.utc_unix_s > 0)
    {
        utc = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(data.utc_unix_s), QTimeZone::UTC)
            .addMSecs(static_cast<qint64>(data.utc_microseconds / 1000));
    }

    const QTime time = utc.time();
    return QStringLiteral("%1%2%3.%4")
        .arg(time.hour(), 2, 10, QLatin1Char('0'))
        .arg(time.minute(), 2, 10, QLatin1Char('0'))
        .arg(time.second(), 2, 10, QLatin1Char('0'))
        .arg(time.msec() / 10, 2, 10, QLatin1Char('0'));
}

QString buildEpsilonGgaSentence(const VaporView::EpsilonData &data)
{
    const QString latitude = formatNmeaCoordinate(data.latitude_deg, 2);
    const QString longitude = formatNmeaCoordinate(data.longitude_deg, 3);
    const QString northSouth = data.latitude_deg < 0.0 ? QStringLiteral("S") : QStringLiteral("N");
    const QString eastWest = data.longitude_deg < 0.0 ? QStringLiteral("W") : QStringLiteral("E");
    const int satellites = std::clamp(data.gnss_satellites, 0, 99);
    const QString hdop = data.hdop > 0.0 ? QString::number(data.hdop, 'f', 1) : QString();
    const double altitude = std::isfinite(data.height_m) ? data.height_m : 0.0;
    const double diffAge = std::isfinite(data.diff_age_s) && data.diff_age_s > 0.0 ? data.diff_age_s : 0.0;

    const QString body = QStringLiteral("GPGGA,%1,%2,%3,%4,%5,1,%6,%7,%8,M,0.0,M,%9,")
        .arg(ggaTimeFieldFromEpsilon(data),
             latitude,
             northSouth,
             longitude,
             eastWest)
        .arg(satellites ? QStringLiteral("%1").arg(satellites, 2, 10, QLatin1Char('0')) : QString())
        .arg(hdop,
             QString::number(altitude, 'f', 3),
             diffAge > 0.0 ? QString::number(diffAge, 'f', 1) : QString());

    return wrapNmeaSentence(body);
}

QString buildMockGgaSentence()
{
    const QTime utc = QDateTime::currentDateTimeUtc().time();
    const QString timeField = QStringLiteral("%1%2%3.%4")
        .arg(utc.hour(), 2, 10, QLatin1Char('0'))
        .arg(utc.minute(), 2, 10, QLatin1Char('0'))
        .arg(utc.second(), 2, 10, QLatin1Char('0'))
        .arg(utc.msec() / 10, 2, 10, QLatin1Char('0'));

    const QString body = QStringLiteral(
        "GPGGA,%1,3000.0000,N,12000.0000,E,1,12,1.0,0.0,M,0.0,M,,")
        .arg(timeField);

    return wrapNmeaSentence(body);
}

QString formatRtcmDiagnostic(const RtkStreamStats &stats, bool english)
{
    if (stats.inputBytes <= 0 && stats.rtcmDiagnosticBytes == 0)
    {
        return english
            ? QStringLiteral("RTCM diagnostic: no caster bytes received yet")
            : QStringLiteral("RTCM诊断: 尚未收到服务器字节");
    }

    if (stats.rtcmDiagnosticBytes == 0)
    {
        return english
            ? QStringLiteral("RTCM diagnostic: waiting for raw input bytes")
            : QStringLiteral("RTCM诊断: 正在等待原始输入字节");
    }

    QStringList parts;
    parts << (english
        ? QStringLiteral("RTCM diagnostic: inspected %1 B").arg(stats.rtcmDiagnosticBytes)
        : QStringLiteral("RTCM诊断: 已检查 %1 B").arg(stats.rtcmDiagnosticBytes));

    if (stats.rtcm3FrameCount > 0)
    {
        parts << (english
            ? QStringLiteral("RTCM3/D3 frames %1, CRC ok %2, bad %3")
                  .arg(stats.rtcm3FrameCount)
                  .arg(stats.rtcm3CrcOkCount)
                  .arg(stats.rtcm3CrcFailCount)
            : QStringLiteral("RTCM3/D3帧 %1，CRC正确 %2，错误 %3")
                  .arg(stats.rtcm3FrameCount)
                  .arg(stats.rtcm3CrcOkCount)
                  .arg(stats.rtcm3CrcFailCount));
    }
    else
    {
        parts << (english
            ? QStringLiteral("no complete RTCM3/D3 frame yet")
            : QStringLiteral("尚无完整RTCM3/D3帧"));
    }

    if (stats.nonRtcmByteCount > 0)
    {
        parts << (english
            ? QStringLiteral("non-RTCM bytes %1").arg(stats.nonRtcmByteCount)
            : QStringLiteral("非RTCM字节 %1").arg(stats.nonRtcmByteCount));
    }

    if (stats.rtcm3PendingBytes > 0)
    {
        parts << (english
            ? QStringLiteral("pending %1 B").arg(stats.rtcm3PendingBytes)
            : QStringLiteral("待拼帧 %1 B").arg(stats.rtcm3PendingBytes));
    }

    if (!stats.rtcmMessageTypes.isEmpty())
    {
        parts << (english
            ? QStringLiteral("MT %1").arg(stats.rtcmMessageTypes)
            : QStringLiteral("消息类型 %1").arg(stats.rtcmMessageTypes));
    }

    if (!stats.firstInputHex.isEmpty())
    {
        parts << (english
            ? QStringLiteral("first bytes %1").arg(stats.firstInputHex)
            : QStringLiteral("首字节 %1").arg(stats.firstInputHex));
    }

    if (stats.rtcm3FrameCount == 0 &&
        !stats.firstInputAscii.isEmpty() &&
        stats.firstInputAscii.contains(QRegularExpression(QStringLiteral("[A-Za-z]"))))
    {
        parts << (english
            ? QStringLiteral("ASCII preview \"%1\"").arg(stats.firstInputAscii.left(48))
            : QStringLiteral("文本预览 \"%1\"").arg(stats.firstInputAscii.left(48)));
    }

    return parts.join(QStringLiteral("; "));
}

QString formatRtkStatusLine(const RtkStreamStats &stats, const QString &fallbackMessage, bool english)
{
    const QString message = stats.message.isEmpty() ? fallbackMessage : stats.message;
    QStringList lines;
    lines << QStringLiteral("%1 [%2]")
                 .arg(QDateTime::currentDateTime().toString("yyyy/MM/dd hh:mm:ss"),
                      stats.streamStateMask.isEmpty() ? QStringLiteral("-----") : stats.streamStateMask);
    lines << (english
        ? QStringLiteral("  Input: %1 B    Rate: %2 bps")
              .arg(stats.inputBytes)
              .arg(stats.inputBps)
        : QStringLiteral("  输入: %1 B    速率: %2 bps")
              .arg(stats.inputBytes)
              .arg(stats.inputBps));
    if (!stats.serialPort.isEmpty())
    {
        lines << (english ? QStringLiteral("  %1 written: %2 B, %3 bps, pending: %4 B")
                          : QStringLiteral("  %1 已写入: %2 B，%3 bps，待发送: %4 B"))
                     .arg(stats.serialPort).arg(stats.outputBytes).arg(stats.outputBps).arg(stats.serialPendingBytes);
    }
    lines << (english
        ? QStringLiteral("  Status: %1").arg(message)
        : QStringLiteral("  状态: %1").arg(message));

    const QString diagnostic = formatRtcmDiagnostic(stats, english);
    if (!diagnostic.isEmpty())
    {
        lines << (english ? QStringLiteral("  RTCM diagnostic:") : QStringLiteral("  RTCM诊断:"));
        const QString diagnosticPrefix = english ? QStringLiteral("RTCM diagnostic: ") : QStringLiteral("RTCM诊断: ");
        QString normalizedDiagnostic = diagnostic;
        if (normalizedDiagnostic.startsWith(diagnosticPrefix))
        {
            normalizedDiagnostic.remove(0, diagnosticPrefix.size());
        }
        const QStringList parts = normalizedDiagnostic.split(QStringLiteral("; "), Qt::SkipEmptyParts);
        for (const QString& part : parts)
        {
            lines << QStringLiteral("    - %1").arg(part.trimmed());
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList splitLogFragments(const QString& text)
{
    const QStringList semicolonParts = text.split(QRegularExpression(QStringLiteral("[;；]")), Qt::SkipEmptyParts);
    if (semicolonParts.size() > 1)
    {
        QStringList result;
        for (const QString& part : semicolonParts)
        {
            const QString trimmed = part.trimmed();
            if (!trimmed.isEmpty())
            {
                result << trimmed;
            }
        }
        return result;
    }

    const QStringList commaParts = text.split(QRegularExpression(QStringLiteral("[,，]")), Qt::SkipEmptyParts);
    if (commaParts.size() >= 3)
    {
        QStringList result;
        for (const QString& part : commaParts)
        {
            const QString trimmed = part.trimmed();
            if (!trimmed.isEmpty())
            {
                result << trimmed;
            }
        }
        return result;
    }

    return {text.trimmed()};
}

QString formatLogMessageBlock(const QString& message)
{
    const QString normalized = message.trimmed();
    if (normalized.isEmpty())
    {
        return {};
    }

    QStringList formattedLines;
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    for (const QString& rawLine : lines)
    {
        const QString line = rawLine.trimmed();
        if (line.isEmpty())
        {
            continue;
        }

        const int colonIndex = line.indexOf(QRegularExpression(QStringLiteral("[:：]")));
        if (colonIndex > 0 && colonIndex < 24)
        {
            const QString title = line.left(colonIndex + 1).trimmed();
            const QString details = line.mid(colonIndex + 1).trimmed();
            formattedLines << title;
            const QStringList fragments = splitLogFragments(details);
            for (const QString& fragment : fragments)
            {
                if (!fragment.isEmpty())
                {
                    formattedLines << QStringLiteral("  - %1").arg(fragment);
                }
            }
            continue;
        }

        formattedLines << line;
    }

    return formattedLines.join(QLatin1Char('\n'));
}

QUrl buildRtkUrl(const QString &server, const QString &port, const QString &path = QString())
{
    QUrl url;
    url.setScheme(QStringLiteral("http"));
    url.setHost(server.trimmed());
    bool portOk = false;
    const int parsedPort = port.trimmed().toInt(&portOk);
    if (portOk)
    {
        url.setPort(parsedPort);
    }
    url.setPath(path.isEmpty() ? QStringLiteral("/") : QStringLiteral("/") + path);
    return url;
}

HttpResponse performRtkHttpGet(
    QObject *context,
    const QUrl &url,
    const QString &username,
    const QString &password,
    const QString &acceptHeader = QStringLiteral("*/*"))
{
    Q_UNUSED(context);

    HttpResponse result;
    QTcpSocket socket;

    const QString host = url.host().trimmed();
    const int port = url.port(80);
    QString path = url.path();
    if (path.isEmpty())
    {
        path = QStringLiteral("/");
    }
    if (!url.query().isEmpty())
    {
        path += QStringLiteral("?") + url.query();
    }

    socket.connectToHost(host, static_cast<quint16>(port));
    if (!socket.waitForConnected(kRtkHttpTimeoutMs))
    {
        result.error = socket.errorString();
        result.timedOut = (socket.error() == QAbstractSocket::SocketTimeoutError);
        return result;
    }

    QByteArray requestData;
    requestData += "GET " + path.toUtf8() + " HTTP/1.0\r\n";
    requestData += "Host: " + host.toUtf8() + ":" + QByteArray::number(port) + "\r\n";
    requestData += "User-Agent: NTRIP VaporView/1.0\r\n";
    requestData += "Ntrip-Version: Ntrip/2.0\r\n";
    requestData += "Connection: close\r\n";
    requestData += "Accept: " + acceptHeader.toUtf8() + "\r\n";

    if (!username.trimmed().isEmpty())
    {
        const QByteArray credentials = QStringLiteral("%1:%2").arg(username.trimmed(), password).toUtf8().toBase64();
        requestData += "Authorization: Basic " + credentials + "\r\n";
    }

    requestData += "\r\n";

    if (socket.write(requestData) != requestData.size() || !socket.waitForBytesWritten(kRtkHttpTimeoutMs))
    {
        result.error = socket.errorString();
        result.timedOut = (socket.error() == QAbstractSocket::SocketTimeoutError);
        return result;
    }

    QByteArray rawResponse;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < kRtkHttpTimeoutMs)
    {
        if (socket.waitForReadyRead(200))
        {
            rawResponse += socket.readAll();
            while (socket.bytesAvailable() > 0)
            {
                rawResponse += socket.readAll();
            }
        }

        if (socket.state() == QAbstractSocket::UnconnectedState)
        {
            break;
        }
    }

    rawResponse += socket.readAll();
    socket.disconnectFromHost();

    if (rawResponse.isEmpty())
    {
        result.error = QStringLiteral("No response from server");
        return result;
    }

    auto parseStatusCode = [](const QByteArray &statusLine) {
        const QRegularExpression statusPattern(QStringLiteral("(^|\\s)(\\d{3})(\\s|$)"));
        const QRegularExpressionMatch match = statusPattern.match(QString::fromLatin1(statusLine));
        return match.hasMatch() ? match.captured(2).toInt() : 0;
    };

    const int headerEnd = rawResponse.indexOf("\r\n\r\n");
    QByteArray headerBytes = rawResponse;
    QByteArray bodyBytes;
    if (headerEnd >= 0)
    {
        headerBytes = rawResponse.left(headerEnd);
        bodyBytes = rawResponse.mid(headerEnd + 4);
    }

    const QList<QByteArray> headerLines = headerBytes.split('\n');
    const QByteArray statusLine = headerLines.isEmpty() ? QByteArray() : headerLines.first().trimmed();
    result.statusCode = parseStatusCode(statusLine);

    if (headerEnd >= 0)
    {
        result.body = QString::fromLatin1(bodyBytes);
    }
    else if (statusLine.startsWith("STR;") || statusLine.startsWith("CAS;") || statusLine.startsWith("NET;"))
    {
        result.statusCode = 200;
        result.body = QString::fromLatin1(rawResponse);
    }
    else
    {
        result.body = QString::fromLatin1(rawResponse);
    }

    return result;
}

QStringList parseMountpoints(const QString &responseBody)
{
    QStringList mountpoints;
    const QStringList lines = responseBody.split(QRegularExpression("[\r\n]+"), Qt::SkipEmptyParts);
    for (const QString &line : lines)
    {
        if (!line.startsWith(QStringLiteral("STR;")))
        {
            continue;
        }

        const QStringList parts = line.split(';');
        if (parts.size() > 1 && !parts.at(1).trimmed().isEmpty())
        {
            mountpoints.append(parts.at(1).trimmed());
        }
    }

    mountpoints.removeDuplicates();
    mountpoints.sort();
    return mountpoints;
}

bool startupMountpointFetchAllowedInProcess()
{
    return !isRtkTestProcess() ||
        qEnvironmentVariableIsSet("VAPORVIEW_ENABLE_STARTUP_RTK_MOUNTPOINT_FETCH_IN_TESTS");
}

bool startupMountpointFetchHasConfiguredSource(const QString& configFilePath)
{
    QSettings settings(configFilePath, QSettings::IniFormat);
    return settings.contains(QStringLiteral("server")) &&
        settings.contains(QStringLiteral("port"));
}
}

RtkConfigDialog::RtkConfigDialog(QWidget *parent, bool embedded)
    : QDialog(parent)
    , main_layout_(nullptr)
    , config_layout_(nullptr)
    , output_layout_(nullptr)
    , button_layout_(nullptr)
    , log_layout_(nullptr)
    , log_button_layout_(nullptr)
    , gga_layout_(nullptr)
    , gga_controls_layout_(nullptr)
    , gga_header_layout_(nullptr)
    , stream_status_layout_(nullptr)
    , gga_text_container_layout_(nullptr)
    , log_text_container_layout_(nullptr)
    , gga_button_spacer_(nullptr)
    , config_group_(nullptr)
    , output_group_(nullptr)
    , gga_group_(nullptr)
    , log_group_(nullptr)
    , action_group_(nullptr)
    , config_title_label_(nullptr)
    , output_title_label_(nullptr)
    , gga_title_label_(nullptr)
    , log_title_label_(nullptr)
    , action_title_label_(nullptr)
    , action_status_widget_(nullptr)
    , gga_text_container_(nullptr)
    , gga_controls_container_(nullptr)
    , log_text_container_(nullptr)
    , server_label_(nullptr)
    , port_label_(nullptr)
    , username_label_(nullptr)
    , password_label_(nullptr)
    , mountpoint_label_(nullptr)
    , output_port_label_(nullptr)
    , baudrate_label_(nullptr)
    , main_antenna_lever_label_(nullptr)
    , timeout_label_(nullptr)
    , reconnect_label_(nullptr)
    , gga_port_info_label_(nullptr)
    , gga_frequency_label_(nullptr)
    , stream_input_label_(nullptr)
    , stream_input_value_(nullptr)
    , rtcm_output_status_label_(nullptr)
    , rtcm_output_status_value_(nullptr)
    , server_edit_(nullptr)
    , port_edit_(nullptr)
    , username_edit_(nullptr)
    , password_edit_(nullptr)
    , mountpoint_combo_(nullptr)
    , main_antenna_lever_x_edit_(nullptr)
    , main_antenna_lever_y_edit_(nullptr)
    , main_antenna_lever_z_edit_(nullptr)
    , output_port_combo_(nullptr)
    , baudrate_combo_(nullptr)
    , timeout_combo_(nullptr)
    , reconnect_combo_(nullptr)
    , gga_port_combo_(nullptr)
    , gga_text_edit_(nullptr)
    , log_text_edit_(nullptr)
    , start_btn_(nullptr)
    , stop_btn_(nullptr)
    , test_btn_(nullptr)
    , gga_toggle_btn_(nullptr)
    , gga_clear_log_btn_(nullptr)
    , service_log_clear_btn_(nullptr)
    , refresh_ports_btn_(nullptr)
    , auto_detect_ports_btn_(nullptr)
    , fetch_mountpoints_btn_(nullptr)
    , main_antenna_lever_help_btn_(nullptr)
    , main_antenna_lever_help_popup_(nullptr)
    , main_antenna_lever_help_popup_label_(nullptr)
    , apply_main_antenna_lever_btn_(nullptr)
    , clear_log_btn_(nullptr)
    , status_icon_label_(nullptr)
    , status_label_(nullptr)
    , service_status_icon_name_(QStringLiteral("circle-x"))
    , service_status_color_(AppThemeColor::TextSecondary)
    , embedded_(embedded)
    , compact_layout_(false)
    , rtk_service_(std::make_unique<RtkStreamService>())
    , is_running_(false)
    , is_english_(false)
    , font_scale_percent_(100)
    , saved_mountpoint_()
    , epsilon_main_baudrate_(921600)
    , base_dialog_size_(kRtkDefaultDialogWidth, kRtkDefaultDialogHeight)
    , base_minimum_dialog_size_(kRtkMinimumDialogWidth, kRtkMinimumDialogHeight)
    , rtk_status_timer_(nullptr)
    , gga_poll_timer_(nullptr)
    , gga_status_healthy_(false)
    , gga_last_open_attempt_()
    , gga_last_sentence_time_()
    , gga_last_status_log_time_()
    , gga_waiting_since_()
    , gga_last_epsilon_sample_time_()
    , gga_last_epsilon_device_timestamp_us_(0)
    , gga_waiting_reminder_count_(0)
    , gga_has_sentence_time_(false)
    , gga_monitor_enabled_(false)
    , metrics_refresh_pending_(false)
{
    if (embedded_)
    {
        setWindowFlags(Qt::Widget);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    else
    {
        setWindowFlag(Qt::Window, true);
    }
    setObjectName(QStringLiteral("rtkConfigDialog"));
    setSizeGripEnabled(false);

    compact_layout_ = shouldUseCompactEmbeddedLayout();
    setupUi();
    if (!embedded_)
    {
        VaporView::installCustomTitleBar(this);
    }
    config_file_path_ = rtkConfigFilePath();
    loadSettings();
    setFontScale(100);
    setEnglish(false);
    if (!embedded_)
    {
        VaporView::centerWindowOnScreen(this, parent);
    }

    rtk_status_timer_ = new QTimer(this);
    rtk_status_timer_->setInterval(1000);
    connect(rtk_status_timer_, &QTimer::timeout, this, &RtkConfigDialog::onRtkStatusTimer);

    gga_poll_timer_ = new QTimer(this);
    connect(gga_poll_timer_, &QTimer::timeout, this, &RtkConfigDialog::onGgaPollTimer);
    connect(baudrate_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) {
        stopGgaMonitor();
    });
    connect(gga_port_combo_, &QComboBox::currentTextChanged, this, [this](const QString&) {
        stopGgaMonitor();
    });
    scheduleStartupMountpointFetch();
}

RtkConfigDialog::~RtkConfigDialog()
{
    shutdown_requested_.store(true);
    if (rtk_status_timer_ && rtk_status_timer_->isActive())
    {
        rtk_status_timer_->stop();
    }
    if (rtk_service_)
    {
        if (is_running_ || rtk_service_->isRunning())
        {
            emit rtkRunningChanged(false);
        }
        is_running_ = false;
        rtk_service_->stop();
    }
    stopRtcmCorrectionSinkServer();
    stopGgaMonitor();
    joinBackgroundTasks();
    saveSettings();
}

void RtkConfigDialog::closeEvent(QCloseEvent *event)
{
    saveSettings();
    if (embedded_)
    {
        event->ignore();
        return;
    }
    event->ignore();
    hide();
    if (is_running_ || gga_monitor_enabled_)
    {
        appendLog(textFor("RTK config window hidden; running tasks continue in background.",
                          "RTK 配置窗口已隐藏；运行中的任务会继续在后台执行。"));
    }
}

void RtkConfigDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (!event)
    {
        return;
    }

    if (event->type() != QEvent::ApplicationPaletteChange &&
        event->type() != QEvent::PaletteChange &&
        event->type() != QEvent::StyleChange &&
        event->type() != QEvent::FontChange)
    {
        return;
    }

    if (metrics_refresh_pending_)
    {
        return;
    }

    metrics_refresh_pending_ = true;
    QTimer::singleShot(0, this, [this]() {
        metrics_refresh_pending_ = false;
        applyScaledUiMetrics();
        updateGeometry();
        if (QLayout *dialogLayout = layout())
        {
            dialogLayout->invalidate();
            dialogLayout->activate();
        }
    });
}

void RtkConfigDialog::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    if (!embedded_)
    {
        return;
    }

    const bool compactLayout = shouldUseCompactEmbeddedLayout();
    if (compactLayout == compact_layout_)
    {
        return;
    }

    compact_layout_ = compactLayout;
    applyScaledUiMetrics();
    updateGeometry();
}

void RtkConfigDialog::joinBackgroundTasks()
{
    if (fetch_mountpoints_thread_.joinable())
    {
        fetch_mountpoints_thread_.join();
    }
    if (port_detection_thread_.joinable())
    {
        port_detection_thread_.join();
    }
    if (test_thread_.joinable())
    {
        test_thread_.join();
    }
}

void RtkConfigDialog::scheduleStartupMountpointFetch()
{
    QTimer::singleShot(0, this, [this]() {
        if (!startupMountpointFetchAllowedInProcess() ||
            !startupMountpointFetchHasConfiguredSource(config_file_path_) ||
            shutdown_requested_.load() || ui_test_mode_ || isBackgroundTaskRunning() ||
            !server_edit_ || !port_edit_ ||
            server_edit_->text().trimmed().isEmpty() ||
            port_edit_->text().trimmed().isEmpty())
        {
            return;
        }

        onFetchMountpointsClicked();
    });
}

bool RtkConfigDialog::isBackgroundTaskRunning() const
{
    return fetch_mountpoints_in_progress_.load() ||
        port_detection_in_progress_.load() ||
        test_in_progress_.load() ||
        lever_arm_apply_in_progress_;
}

QVBoxLayout *RtkConfigDialog::createCardLayout(QGroupBox *group,
                                               QLabel *&titleLabel,
                                               const QString& iconName,
                                               QWidget **titleBarOut)
{
    group->setTitle(QString());
    group->setObjectName(QStringLiteral("sensorGroupBox"));
    configureTopLevelCard(group);
    group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto *cardLayout = new QVBoxLayout(group);
    cardLayout->setContentsMargins(1, 0, 1, 1);
    cardLayout->setSpacing(0);

    auto *titleBar = new QWidget(group);
    titleBar->setObjectName(QStringLiteral("sectionTitleBar"));
    titleBar->setFixedHeight(40);
    auto *titleLayout = new QHBoxLayout(titleBar);
    titleLayout->setContentsMargins(8, 2, 8, 2);
    titleLayout->setSpacing(6);

    QWidget *titleCluster = nullptr;
    titleLabel = createSectionTitleCluster(titleBar, iconName, 36, &titleCluster);
    titleLayout->addWidget(titleCluster, 0, Qt::AlignVCenter | Qt::AlignLeft);
    titleLayout->addStretch(1);
    if (titleBarOut)
    {
        *titleBarOut = titleBar;
    }

    cardLayout->addWidget(titleBar);
    return cardLayout;
}

void RtkConfigDialog::setServiceStatus(const QString& text, const QString& iconName, AppThemeColor color)
{
    service_status_icon_name_ = iconName;
    service_status_color_ = color;
    if (status_label_)
    {
        status_label_->setText(text);
        status_label_->setToolTip(text);
    }
    refreshServiceStatusAppearance();
}

void RtkConfigDialog::refreshServiceStatusAppearance()
{
    const bool dark = isDarkThemeEnabled();
    const QColor statusColor = appThemeColor(service_status_color_, dark);
    if (status_icon_label_)
    {
        const int iconBoxSize = scalePixels(18);
        const int iconSize = std::max(14, scalePixels(16));
        status_icon_label_->setFixedSize(iconBoxSize, iconBoxSize);
        status_icon_label_->setPixmap(createLucideIcon(service_status_icon_name_, statusColor).pixmap(
            QSize(iconSize, iconSize)));
    }
    if (status_label_)
    {
        status_label_->setFixedHeight(scalePixels(24));
        status_label_->setStyleSheet(QStringLiteral(
            "QLabel#rtkStatusLabel { color: %1; font-weight: bold; background: transparent; border: none; padding: 0px; }")
            .arg(statusColor.name(QColor::HexRgb)));
    }
}

void RtkConfigDialog::updateStreamStatusFields(const RtkStreamStats *stats)
{
    const QString unavailable = QStringLiteral("--");
    const QString inputText = stats && stats->running
        ? textFor("%1 B / %2 bps", "%1 B / %2 bps").arg(stats->inputBytes).arg(stats->inputBps)
        : unavailable;
    const QString outputText = stats && stats->running
        ? textFor("%1 B / %2 bps", "%1 B / %2 bps").arg(stats->outputBytes).arg(stats->outputBps)
        : unavailable;

    if (stream_input_value_)
    {
        stream_input_value_->setText(inputText);
        stream_input_value_->setToolTip(inputText);
    }
    if (rtcm_output_status_value_)
    {
        rtcm_output_status_value_->setText(outputText);
        rtcm_output_status_value_->setToolTip(outputText);
    }
}

void RtkConfigDialog::updateAccessibleNames()
{
    const auto setName = [](QWidget *widget, const QString& name) {
        if (widget)
        {
            widget->setAccessibleName(name);
        }
    };

    setName(findChild<QWidget *>(QStringLiteral("rtkNtripConfigPanel")),
            textFor("NTRIP server configuration", "NTRIP 服务器配置"));
    setName(findChild<QWidget *>(QStringLiteral("rtkStreamStatusPanel")),
            textFor("GGA monitor", "GGA 监视"));
    setName(findChild<QWidget *>(QStringLiteral("rtkEpsilonDataPathPanel")),
            textFor("RTCM output configuration", "RTCM 输出配置"));
    setName(findChild<QWidget *>(QStringLiteral("rtkStatusMessageArea")),
            textFor("RTK service log", "RTK 服务日志"));
    setName(findChild<QWidget *>(QStringLiteral("rtkServiceOperationsPanel")),
            textFor("RTK service operations", "RTK 服务操作"));

    setName(server_edit_, textFor("NTRIP server address", "NTRIP 服务地址"));
    setName(port_edit_, textFor("NTRIP server port", "NTRIP 服务端口"));
    setName(mountpoint_combo_, textFor("NTRIP mountpoint", "NTRIP 挂载点"));
    setName(username_edit_, textFor("NTRIP username", "NTRIP 用户名"));
    setName(password_edit_, textFor("NTRIP password", "NTRIP 密码"));
    setName(timeout_combo_, textFor("NTRIP timeout", "NTRIP 超时"));
    setName(reconnect_combo_, textFor("NTRIP reconnect interval", "NTRIP 重连间隔"));
    setName(fetch_mountpoints_btn_, fetch_mountpoints_btn_->text());
    setName(test_btn_, test_btn_->text());
    setName(start_btn_, start_btn_->text());
    setName(stop_btn_, stop_btn_->text());
    setName(clear_log_btn_, clear_log_btn_->text());

    setName(output_port_combo_, textFor("Output port", "输出串口"));
    setName(baudrate_combo_, textFor("RTCM output baudrate", "RTCM 输出波特率"));
    setName(main_antenna_lever_x_edit_, textFor("Main antenna lever arm X", "主天线杆臂 X"));
    setName(main_antenna_lever_y_edit_, textFor("Main antenna lever arm Y", "主天线杆臂 Y"));
    setName(main_antenna_lever_z_edit_, textFor("Main antenna lever arm Z", "主天线杆臂 Z"));
    setName(main_antenna_lever_help_btn_, main_antenna_lever_help_btn_->toolTip());
    setName(apply_main_antenna_lever_btn_, apply_main_antenna_lever_btn_->text());
    setName(refresh_ports_btn_, refresh_ports_btn_->text());
    setName(auto_detect_ports_btn_, auto_detect_ports_btn_->text());

    setName(gga_port_combo_, textFor("GGA source", "GGA 来源"));
    setName(gga_toggle_btn_, gga_toggle_btn_->text());
    setName(stream_input_value_, textFor("NTRIP input statistics", "NTRIP 输入统计"));
    setName(rtcm_output_status_value_, textFor("RTCM output statistics", "RTCM 输出统计"));
    setName(status_label_, textFor("RTK service status", "RTK 服务状态"));
}

void RtkConfigDialog::configureTabOrder()
{
    const QList<QWidget *> order = {
        server_edit_,
        port_edit_,
        mountpoint_combo_,
        username_edit_,
        password_edit_,
        fetch_mountpoints_btn_,
        gga_port_combo_,
        gga_toggle_btn_,
        gga_clear_log_btn_,
        output_port_combo_,
        baudrate_combo_,
        timeout_combo_,
        reconnect_combo_,
        main_antenna_lever_help_btn_,
        main_antenna_lever_x_edit_,
        main_antenna_lever_y_edit_,
        main_antenna_lever_z_edit_,
        apply_main_antenna_lever_btn_,
        refresh_ports_btn_,
        auto_detect_ports_btn_,
        service_log_clear_btn_,
        start_btn_,
        stop_btn_,
        test_btn_,
        clear_log_btn_,
    };
    for (int index = 1; index < order.size(); ++index)
    {
        QWidget::setTabOrder(order.at(index - 1), order.at(index));
    }
}

void RtkConfigDialog::setupUi()
{
    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    auto *scrollArea = new QScrollArea(this);
    scrollArea->setObjectName(QStringLiteral("rtkConfigScrollArea"));
    scrollArea->viewport()->setObjectName(QStringLiteral("rtkConfigViewport"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    outerLayout->addWidget(scrollArea);

    auto *contentWidget = new QWidget(scrollArea);
    contentWidget->setObjectName(QStringLiteral("rtkConfigContent"));
    scrollArea->setWidget(contentWidget);

    main_layout_ = new QVBoxLayout(contentWidget);
    main_layout_->setSpacing(kEmbeddedTopLevelCardGap);
    main_layout_->setContentsMargins(embedded_ ? kEmbeddedMainContentLeftCardInset
                                               : kEmbeddedTopLevelCardChromeInset,
                                     embedded_ ? kEmbeddedTopLevelCardOuterVerticalInset
                                               : kEmbeddedTopLevelCardChromeInset,
                                     embedded_ ? kEmbeddedMainContentRightInsetWithHiddenScrollBar
                                               : kEmbeddedTopLevelCardChromeInset,
                                     embedded_ ? kEmbeddedTopLevelCardOuterVerticalInset
                                               : kEmbeddedTopLevelCardChromeInset);
    main_layout_->setAlignment(Qt::AlignTop);

    auto configureFieldLabel = [](QLabel *label) {
        label->setObjectName(QStringLiteral("fieldLabel"));
        label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    };
    auto createFieldLabel = [this, configureFieldLabel](const QString& text = QString()) {
        auto *label = new QLabel(text, this);
        configureFieldLabel(label);
        return label;
    };

    config_group_ = new QGroupBox(this);
    auto *configCardLayout = createCardLayout(
        config_group_, config_title_label_, QStringLiteral("satellite"));
    config_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *configPanel = new QWidget(config_group_);
    configPanel->setObjectName(QStringLiteral("rtkNtripConfigPanel"));
    auto *configPanelLayout = new QVBoxLayout(configPanel);
    configPanelLayout->setContentsMargins(0, 0, 0, 0);
    configPanelLayout->setSpacing(0);
    configCardLayout->addWidget(configPanel);

    config_layout_ = new QGridLayout();
    config_layout_->setSpacing(3);
    config_layout_->setContentsMargins(10, 10, 10, 4);
    config_layout_->setColumnStretch(1, 3);
    config_layout_->setColumnStretch(3, 2);
    config_layout_->setColumnStretch(5, 4);
    configPanelLayout->addLayout(config_layout_);

    int row = 0;
    server_label_ = createFieldLabel();
    config_layout_->addWidget(server_label_, row, 0);
    server_edit_ = new QLineEdit(this);
    server_edit_->setObjectName(QStringLiteral("rtkServerEdit"));
    config_layout_->addWidget(server_edit_, row, 1);

    port_label_ = createFieldLabel();
    config_layout_->addWidget(port_label_, row, 2);
    port_edit_ = new QLineEdit(this);
    port_edit_->setObjectName(QStringLiteral("rtkPortEdit"));
    port_edit_->setText(defaultRtkCasterPort());
    config_layout_->addWidget(port_edit_, row, 3);

    mountpoint_label_ = createFieldLabel();
    config_layout_->addWidget(mountpoint_label_, row, 4);
    auto *mountpointCombo = new VaporView::SingleLevelPopupComboBox(this);
    mountpointCombo->setShowSelectionCheck(false);
    mountpoint_combo_ = mountpointCombo;
    mountpoint_combo_->setObjectName(QStringLiteral("rtkMountpointCombo"));
    mountpoint_combo_->setEditable(true);
    mountpoint_combo_->setInsertPolicy(QComboBox::NoInsert);
    setMountpointPrompt(mountpoint_combo_, is_english_, false);
    config_layout_->addWidget(mountpoint_combo_, row, 5);

    username_label_ = createFieldLabel();
    config_layout_->addWidget(username_label_, 1, 0);
    username_edit_ = new QLineEdit(this);
    username_edit_->setObjectName(QStringLiteral("rtkUsernameEdit"));
    config_layout_->addWidget(username_edit_, 1, 1);

    password_label_ = createFieldLabel();
    config_layout_->addWidget(password_label_, 1, 2);
    password_edit_ = new QLineEdit(this);
    password_edit_->setObjectName(QStringLiteral("rtkPasswordEdit"));
    config_layout_->addWidget(password_edit_, 1, 3);
    for (QLineEdit *endpointEdit : {server_edit_, port_edit_})
    {
        connect(endpointEdit, &QLineEdit::textChanged,
                this, &RtkConfigDialog::clearFactoryCredentialsForChangedEndpoint);
    }
    connect(username_edit_, &QLineEdit::textEdited, this, [this] { factory_username_filled_ = false; });
    connect(password_edit_, &QLineEdit::textEdited, this, [this] { factory_password_filled_ = false; });

    start_btn_ = new QPushButton(this);
    start_btn_->setObjectName(QStringLiteral("rtkStartButton"));
    connect(start_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onStartClicked);

    stop_btn_ = new QPushButton(this);
    stop_btn_->setObjectName(QStringLiteral("rtkStopButton"));
    stop_btn_->setEnabled(false);
    connect(stop_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onStopClicked);

    test_btn_ = new QPushButton(this);
    test_btn_->setObjectName(QStringLiteral("rtkTestConnectionButton"));
    connect(test_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onTestClicked);

    clear_log_btn_ = new QPushButton(this);
    clear_log_btn_->setObjectName(QStringLiteral("rtkClearLogButton"));
    connect(clear_log_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onClearLogClicked);

    fetch_mountpoints_btn_ = new QPushButton(this);
    fetch_mountpoints_btn_->setObjectName(QStringLiteral("rtkFetchMountpointsButton"));
    connect(fetch_mountpoints_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onFetchMountpointsClicked);
    config_layout_->addWidget(fetch_mountpoints_btn_, 1, 4, 1, 2, Qt::AlignLeft);

    server_label_->setBuddy(server_edit_);
    port_label_->setBuddy(port_edit_);
    mountpoint_label_->setBuddy(mountpoint_combo_);
    username_label_->setBuddy(username_edit_);
    password_label_->setBuddy(password_edit_);
    output_group_ = new QGroupBox(this);
    auto *outputCardLayout = createCardLayout(
        output_group_, output_title_label_, QStringLiteral("usb"));
    output_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *outputPanel = new QWidget(output_group_);
    outputPanel->setObjectName(QStringLiteral("rtkEpsilonDataPathPanel"));
    output_layout_ = new QVBoxLayout(outputPanel);
    output_layout_->setSpacing(6);
    output_layout_->setContentsMargins(10, 10, 10, 10);
    outputCardLayout->addWidget(outputPanel);

    auto createOutputRow = [outputPanel]() {
        auto *rowWidget = new QWidget(outputPanel);
        rowWidget->setObjectName(QStringLiteral("rtkOutputRow"));
        rowWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *rowLayout = new QHBoxLayout(rowWidget);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(6);
        return std::pair<QWidget *, QHBoxLayout *>(rowWidget, rowLayout);
    };
    auto addOutputWidget = [](QWidget *rowWidget,
                              QHBoxLayout *rowLayout,
                              QWidget *widget,
                              int stretch = 0) {
        widget->setParent(rowWidget);
        rowLayout->addWidget(widget, stretch);
    };

    auto outputStatusRow = createOutputRow();
    rtcm_output_status_label_ = createFieldLabel();
    rtcm_output_status_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    addOutputWidget(outputStatusRow.first, outputStatusRow.second, rtcm_output_status_label_);
    rtcm_output_status_value_ = new VaporView::VisualTextLabel(this);
    rtcm_output_status_value_->setObjectName(QStringLiteral("rtkRtcmOutputStatusValue"));
    rtcm_output_status_value_->setFont(numericFontFrom(rtcm_output_status_value_->font()));
    rtcm_output_status_value_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    addOutputWidget(outputStatusRow.first, outputStatusRow.second, rtcm_output_status_value_, 1);
    outputStatusRow.first->setObjectName(QStringLiteral("rtkOutputStatusRow"));
    outputStatusRow.first->setParent(outputPanel);
    outputStatusRow.first->hide();

    auto firstOutputRow = createOutputRow();
    output_port_label_ = createFieldLabel();
    addOutputWidget(firstOutputRow.first, firstOutputRow.second, output_port_label_);
    output_port_combo_ = new VaporView::SingleLevelPopupComboBox(this);
    output_port_combo_->setObjectName(QStringLiteral("rtkOutputPortCombo"));
    output_port_combo_->setEditable(true);
    connect(output_port_combo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (rtcm_correction_sink_label_ == "FPGA") updateButtonStates();
    });
    configureComboBoxPopup(output_port_combo_, isDarkThemeEnabled());
    VaporView::installSerialPortPopupDelegate(output_port_combo_);
    addOutputWidget(firstOutputRow.first, firstOutputRow.second, output_port_combo_);

    baudrate_label_ = createFieldLabel();
    addOutputWidget(firstOutputRow.first, firstOutputRow.second, baudrate_label_);
    baudrate_combo_ = new VaporView::SingleLevelPopupComboBox(this);
    baudrate_combo_->setObjectName(QStringLiteral("rtkBaudrateCombo"));
    VaporView::configureSerialBaudRateCombo(
        baudrate_combo_,
        VaporView::rtkOutputBaudCapabilities(),
        QStringLiteral("115200"));
    configureComboBoxPopup(baudrate_combo_, isDarkThemeEnabled());
    addOutputWidget(firstOutputRow.first, firstOutputRow.second, baudrate_combo_);
    firstOutputRow.second->addStretch(1);
    output_layout_->addWidget(firstOutputRow.first, 0, Qt::AlignLeft);

    timeout_label_ = createFieldLabel();
    timeout_combo_ = createTimingComboBox(this, "5000");
    timeout_combo_->setObjectName(QStringLiteral("rtkTimeoutCombo"));

    reconnect_label_ = createFieldLabel();
    reconnect_combo_ = createTimingComboBox(this, "1000");
    reconnect_combo_->setObjectName(QStringLiteral("rtkReconnectCombo"));

    auto timingOutputRow = createOutputRow();
    addOutputWidget(timingOutputRow.first, timingOutputRow.second, timeout_label_);
    addOutputWidget(timingOutputRow.first, timingOutputRow.second, timeout_combo_);
    addOutputWidget(timingOutputRow.first, timingOutputRow.second, reconnect_label_);
    addOutputWidget(timingOutputRow.first, timingOutputRow.second, reconnect_combo_);
    timingOutputRow.second->addStretch(1);
    output_layout_->addWidget(timingOutputRow.first, 0, Qt::AlignLeft);

    auto *lever_label_widget = new QWidget(this);
    lever_label_widget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *lever_label_layout = new QHBoxLayout(lever_label_widget);
    lever_label_layout->setContentsMargins(0, 0, 0, 0);
    lever_label_layout->setSpacing(3);
    main_antenna_lever_label_ = createFieldLabel();
    lever_label_layout->addWidget(main_antenna_lever_label_);
    main_antenna_lever_help_btn_ = new QToolButton(this);
    main_antenna_lever_help_btn_->setObjectName(QStringLiteral("rtkLeverHelpButton"));
    main_antenna_lever_help_btn_->setIcon(createLucideIcon(
        QStringLiteral("help-circle"),
        appThemeColor(AppThemeColor::Primary, isDarkThemeEnabled())));
    main_antenna_lever_help_btn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    main_antenna_lever_help_btn_->setAutoRaise(true);
    main_antenna_lever_help_btn_->setFocusPolicy(Qt::TabFocus);
    main_antenna_lever_help_btn_->setCursor(Qt::PointingHandCursor);
    connect(main_antenna_lever_help_btn_, &QToolButton::clicked, this, &RtkConfigDialog::onMainAntennaLeverHelpClicked);
    lever_label_layout->addWidget(main_antenna_lever_help_btn_);

    auto *lever_edit_widget = new QWidget(this);
    lever_edit_widget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *lever_edit_layout = new QHBoxLayout(lever_edit_widget);
    lever_edit_layout->setContentsMargins(0, 0, 0, 0);
    lever_edit_layout->setSpacing(3);
    auto createLeverEdit = [this]() {
        auto *edit = new QLineEdit(this);
        auto *validator = new QDoubleValidator(-10000.0, 10000.0, 4, edit);
        validator->setNotation(QDoubleValidator::StandardNotation);
        edit->setValidator(validator);
        edit->setAlignment(Qt::AlignRight);
        edit->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        return edit;
    };
    lever_edit_layout->addWidget(createFieldLabel(QStringLiteral("X")));
    main_antenna_lever_x_edit_ = createLeverEdit();
    main_antenna_lever_x_edit_->setObjectName(QStringLiteral("rtkLeverXEdit"));
    lever_edit_layout->addWidget(main_antenna_lever_x_edit_);
    lever_edit_layout->addWidget(createFieldLabel(QStringLiteral("Y")));
    main_antenna_lever_y_edit_ = createLeverEdit();
    main_antenna_lever_y_edit_->setObjectName(QStringLiteral("rtkLeverYEdit"));
    lever_edit_layout->addWidget(main_antenna_lever_y_edit_);
    lever_edit_layout->addWidget(createFieldLabel(QStringLiteral("Z")));
    main_antenna_lever_z_edit_ = createLeverEdit();
    main_antenna_lever_z_edit_->setObjectName(QStringLiteral("rtkLeverZEdit"));
    lever_edit_layout->addWidget(main_antenna_lever_z_edit_);

    apply_main_antenna_lever_btn_ = new QPushButton(this);
    apply_main_antenna_lever_btn_->setObjectName(QStringLiteral("rtkApplyLeverArmButton"));
    connect(apply_main_antenna_lever_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onApplyMainAntennaLeverArmClicked);

    refresh_ports_btn_ = new QPushButton(this);
    refresh_ports_btn_->setObjectName(QStringLiteral("rtkRefreshPortsButton"));
    connect(refresh_ports_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onRefreshPortsClicked);

    auto_detect_ports_btn_ = new QPushButton(this);
    auto_detect_ports_btn_->setObjectName(QStringLiteral("rtkAutoDetectPortsButton"));
    connect(auto_detect_ports_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onAutoDetectPortsClicked);

    auto leverOutputRow = createOutputRow();
    addOutputWidget(leverOutputRow.first, leverOutputRow.second, lever_label_widget);
    addOutputWidget(leverOutputRow.first, leverOutputRow.second, lever_edit_widget);
    leverOutputRow.second->addStretch(1);
    output_layout_->addWidget(leverOutputRow.first, 0, Qt::AlignLeft);

    auto buttonOutputRow = createOutputRow();
    addOutputWidget(buttonOutputRow.first, buttonOutputRow.second, apply_main_antenna_lever_btn_);
    addOutputWidget(buttonOutputRow.first, buttonOutputRow.second, refresh_ports_btn_);
    addOutputWidget(buttonOutputRow.first, buttonOutputRow.second, auto_detect_ports_btn_);
    output_layout_->addWidget(buttonOutputRow.first, 0, Qt::AlignLeft);

    output_port_label_->setBuddy(output_port_combo_);
    baudrate_label_->setBuddy(baudrate_combo_);
    timeout_label_->setBuddy(timeout_combo_);
    reconnect_label_->setBuddy(reconnect_combo_);
    main_antenna_lever_label_->setBuddy(main_antenna_lever_x_edit_);

    gga_group_ = new QGroupBox(this);
    QWidget *ggaTitleBar = nullptr;
    auto *ggaCardLayout = createCardLayout(
        gga_group_, gga_title_label_, QStringLiteral("activity"), &ggaTitleBar);
    auto *ggaPanel = new QWidget(gga_group_);
    ggaPanel->setObjectName(QStringLiteral("rtkStreamStatusPanel"));
    auto *ggaPanelLayout = new QVBoxLayout(ggaPanel);
    ggaPanelLayout->setContentsMargins(0, 0, 0, 0);
    ggaPanelLayout->setSpacing(0);
    ggaPanelLayout->setAlignment(Qt::AlignTop);
    ggaCardLayout->addWidget(ggaPanel);

    auto *streamStatusWidget = new QWidget(ggaPanel);
    streamStatusWidget->setObjectName(QStringLiteral("rtkStreamStatusMetrics"));
    streamStatusWidget->setVisible(false);
    stream_status_layout_ = new QGridLayout(streamStatusWidget);
    stream_status_layout_->setContentsMargins(8, 6, 8, 2);
    stream_status_layout_->setHorizontalSpacing(8);
    stream_status_layout_->setVerticalSpacing(0);
    stream_input_label_ = createFieldLabel();
    stream_input_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    stream_status_layout_->addWidget(stream_input_label_, 0, 0);
    stream_input_value_ = new VaporView::VisualTextLabel(this);
    stream_input_value_->setObjectName(QStringLiteral("rtkStreamInputStatusValue"));
    stream_input_value_->setFont(numericFontFrom(stream_input_value_->font()));
    stream_input_value_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    stream_status_layout_->addWidget(stream_input_value_, 0, 1);
    stream_status_layout_->setColumnStretch(1, 1);
    gga_layout_ = new QHBoxLayout();
    gga_layout_->setSpacing(6);
    gga_layout_->setContentsMargins(6, 4, 10, 8);
    gga_layout_->setAlignment(Qt::AlignTop);
    gga_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ggaPanelLayout->addLayout(gga_layout_);

    gga_controls_container_ = new QWidget(gga_group_);
    gga_controls_container_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    gga_controls_layout_ = new QVBoxLayout(gga_controls_container_);
    gga_controls_layout_->setContentsMargins(0, 0, 0, 0);
    gga_controls_layout_->setSpacing(0);

    gga_header_layout_ = new QGridLayout();
    gga_header_layout_->setContentsMargins(0, 0, 0, 0);
    gga_header_layout_->setHorizontalSpacing(8);
    gga_header_layout_->setVerticalSpacing(4);
    gga_header_layout_->setRowMinimumHeight(0, 34);
    gga_header_layout_->setColumnStretch(0, 0);
    gga_header_layout_->setColumnStretch(1, 1);

    gga_port_info_label_ = createFieldLabel();
    gga_port_info_label_->setObjectName(QStringLiteral("rtkGgaSourceLabel"));
    gga_port_info_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    gga_port_combo_ = new VaporView::SingleLevelPopupComboBox(this);
    gga_port_combo_->setObjectName(QStringLiteral("rtkGgaPortCombo"));
    gga_port_combo_->setEditable(true);
    configureComboBoxPopup(gga_port_combo_, isDarkThemeEnabled());
    VaporView::installSerialPortPopupDelegate(gga_port_combo_);
    gga_port_info_label_->setBuddy(gga_port_combo_);

    gga_clear_log_btn_ = new QToolButton(ggaTitleBar ? ggaTitleBar : gga_group_);
    gga_clear_log_btn_->setObjectName(QStringLiteral("rtkGgaClearLogButton"));
    gga_clear_log_btn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    gga_clear_log_btn_->setAutoRaise(false);
    gga_clear_log_btn_->setCursor(Qt::PointingHandCursor);
    connect(gga_clear_log_btn_, &QToolButton::clicked, this, [this]() {
        if (gga_text_edit_)
        {
            gga_text_edit_->clear();
        }
    });

    if (ggaTitleBar)
    {
        if (auto *titleLayout = qobject_cast<QHBoxLayout *>(ggaTitleBar->layout()))
        {
            titleLayout->addWidget(gga_port_info_label_, 0, Qt::AlignVCenter | Qt::AlignRight);
            titleLayout->addWidget(gga_port_combo_, 0, Qt::AlignVCenter);
            titleLayout->addWidget(gga_clear_log_btn_, 0, Qt::AlignVCenter | Qt::AlignRight);
        }
    }

    gga_toggle_btn_ = new QPushButton(this);
    gga_toggle_btn_->setObjectName(QStringLiteral("rtkGgaToggleButton"));
    gga_toggle_btn_->setFocusPolicy(Qt::TabFocus);
    connect(gga_toggle_btn_, &QPushButton::clicked, this, &RtkConfigDialog::onGgaToggleClicked);
    gga_header_layout_->addWidget(gga_toggle_btn_, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);

    gga_frequency_label_ = new VaporView::VisualTextLabel(this);
    gga_frequency_label_->setObjectName(QStringLiteral("fieldLabel"));
    gga_frequency_label_->setFont(numericFontFrom(gga_frequency_label_->font()));
    const QFontMetrics ggaFrequencyMetrics(gga_frequency_label_->font());
    gga_frequency_label_->setFixedWidth(
        ggaFrequencyMetrics.horizontalAdvance(QStringLiteral("999.99 Hz")) + scalePixels(8));
    gga_frequency_label_->setAlignment(Qt::AlignCenter);
    gga_header_layout_->addWidget(gga_frequency_label_, 0, 1, Qt::AlignCenter);
    gga_controls_layout_->addLayout(gga_header_layout_);
    gga_layout_->addWidget(gga_controls_container_, 0, Qt::AlignTop | Qt::AlignLeft);

    gga_text_container_ = new QWidget(gga_group_);
    gga_text_container_->setObjectName(QStringLiteral("rtkGgaOutputContainer"));
    gga_text_container_layout_ = new QVBoxLayout(gga_text_container_);
    gga_text_container_layout_->setContentsMargins(0, 0, 0, 0);
    gga_text_container_layout_->setSpacing(0);

    gga_text_edit_ = new QTextEdit(gga_text_container_);
    gga_text_edit_->setObjectName(QStringLiteral("rtkGgaTextEdit"));
    gga_text_edit_->setReadOnly(true);
    gga_text_edit_->document()->setMaximumBlockCount(kGgaMaxVisibleLines);
    gga_text_container_layout_->addWidget(gga_text_edit_);
    gga_layout_->addWidget(gga_text_container_, 1);

    auto *runtimeRowWidget = new QWidget(this);
    runtimeRowWidget->setObjectName(QStringLiteral("rtkRuntimeStatusRow"));
    runtimeRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *runtimeRowLayout = new QGridLayout(runtimeRowWidget);
    runtimeRowLayout->setContentsMargins(0, 0, 0, 0);
    runtimeRowLayout->setSpacing(kEmbeddedTopLevelCardGap);
    runtimeRowLayout->setAlignment(Qt::AlignTop);
    runtimeRowLayout->setColumnStretch(0, 62);
    runtimeRowLayout->setColumnStretch(1, 38);
    runtimeRowLayout->addWidget(config_group_, 0, 0, Qt::AlignTop);
    runtimeRowLayout->addWidget(gga_group_, 0, 1, Qt::AlignTop);
    main_layout_->addWidget(runtimeRowWidget);

    log_group_ = new QGroupBox(this);
    QWidget *logTitleBar = nullptr;
    auto *logCardLayout = createCardLayout(log_group_,
                                           log_title_label_,
                                           QStringLiteral("scroll-text"),
                                           &logTitleBar);
    log_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    service_log_clear_btn_ = new QToolButton(logTitleBar ? logTitleBar : this);
    service_log_clear_btn_->setObjectName(QStringLiteral("rtkServiceLogClearButton"));
    service_log_clear_btn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    service_log_clear_btn_->setAutoRaise(false);
    service_log_clear_btn_->setCursor(Qt::PointingHandCursor);
    connect(service_log_clear_btn_,
            &QToolButton::clicked,
            this,
            &RtkConfigDialog::onClearLogClicked);
    if (logTitleBar)
    {
        if (auto *titleLayout = qobject_cast<QHBoxLayout *>(logTitleBar->layout()))
        {
            titleLayout->addWidget(service_log_clear_btn_, 0, Qt::AlignVCenter | Qt::AlignRight);
        }
    }

    auto *logPanel = new QWidget(log_group_);
    logPanel->setObjectName(QStringLiteral("rtkStatusMessageArea"));
    log_layout_ = new QVBoxLayout(logPanel);
    log_layout_->setSpacing(4);
    log_layout_->setContentsMargins(10, 10, 10, 4);
    logCardLayout->addWidget(logPanel);

    log_text_container_ = new QWidget(log_group_);
    log_text_container_layout_ = new QVBoxLayout(log_text_container_);
    log_text_container_layout_->setContentsMargins(0, 0, 0, 2);
    log_text_container_layout_->setSpacing(0);

    log_text_edit_ = new QTextEdit(log_text_container_);
    log_text_edit_->setObjectName(QStringLiteral("rtkServiceLogTextEdit"));
    log_text_edit_->setReadOnly(true);
    log_text_edit_->setLineWrapMode(QTextEdit::WidgetWidth);
    log_text_edit_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    log_text_edit_->document()->setMaximumBlockCount(kRtkMaxVisibleLines);
    log_text_container_layout_->addWidget(log_text_edit_);
    log_layout_->addWidget(log_text_container_);

    auto *runtimeLogRowWidget = new QWidget(this);
    runtimeLogRowWidget->setObjectName(QStringLiteral("rtkRuntimeLogRow"));
    runtimeLogRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *runtimeLogRowLayout = new QGridLayout(runtimeLogRowWidget);
    runtimeLogRowLayout->setContentsMargins(0, 0, 0, 0);
    runtimeLogRowLayout->setSpacing(kEmbeddedTopLevelCardGap);
    runtimeLogRowLayout->setAlignment(Qt::AlignTop);
    runtimeLogRowLayout->setColumnStretch(0, 40);
    runtimeLogRowLayout->setColumnStretch(1, 60);
    runtimeLogRowLayout->addWidget(output_group_, 0, 0, Qt::AlignTop);
    runtimeLogRowLayout->addWidget(log_group_, 0, 1, Qt::AlignTop);
    main_layout_->addWidget(runtimeLogRowWidget);

    action_group_ = new QGroupBox(this);
    QWidget *actionTitleBar = nullptr;
    auto *actionCardLayout = createCardLayout(action_group_,
                                              action_title_label_,
                                              QStringLiteral("play"),
                                              &actionTitleBar);
    action_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    action_status_widget_ = new QWidget(actionTitleBar);
    action_status_widget_->setObjectName(QStringLiteral("rtkActionStatusGroup"));
    action_status_widget_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    action_status_widget_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *actionStatusLayout = new QHBoxLayout(action_status_widget_);
    actionStatusLayout->setContentsMargins(0, 0, 0, 0);
    actionStatusLayout->setSpacing(4);
    status_icon_label_ = new QLabel(action_status_widget_);
    status_icon_label_->setObjectName(QStringLiteral("rtkStatusIcon"));
    status_icon_label_->setAlignment(Qt::AlignCenter);
    actionStatusLayout->addWidget(status_icon_label_, 0, Qt::AlignVCenter);
    status_label_ = new QLabel(action_status_widget_);
    status_label_->setObjectName(QStringLiteral("rtkStatusLabel"));
    status_label_->setWordWrap(false);
    status_label_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    actionStatusLayout->addWidget(status_label_, 0, Qt::AlignVCenter);
    if (auto *titleLayout = actionTitleBar
            ? qobject_cast<QHBoxLayout *>(actionTitleBar->layout())
            : nullptr)
    {
        titleLayout->insertWidget(std::max(1, titleLayout->count() - 1),
                                  action_status_widget_,
                                  0,
                                  Qt::AlignVCenter | Qt::AlignLeft);
    }

    auto *actionPanel = new QWidget(action_group_);
    actionPanel->setObjectName(QStringLiteral("rtkServiceOperationsPanel"));
    auto *actionPanelLayout = new QVBoxLayout(actionPanel);
    actionPanelLayout->setContentsMargins(0, 0, 0, 0);
    actionPanelLayout->setSpacing(0);
    button_layout_ = new QHBoxLayout();
    button_layout_->setSpacing(6);
    button_layout_->setContentsMargins(8, 8, 8, 8);
    button_layout_->addWidget(start_btn_);
    button_layout_->addWidget(stop_btn_);
    button_layout_->addWidget(test_btn_);
    button_layout_->addWidget(clear_log_btn_);
    button_layout_->addStretch(1);
    actionPanelLayout->addLayout(button_layout_);
    actionCardLayout->addWidget(actionPanel);
    main_layout_->addWidget(action_group_);

    updateStreamStatusFields();
    configureTabOrder();
}

QString RtkConfigDialog::textFor(const QString& english, const QString& chinese) const
{
    return is_english_ ? english : chinese;
}

void RtkConfigDialog::setEnglish(bool english)
{
    is_english_ = english;
    refreshPortCombos();

    setWindowTitle(textFor("Differential Positioning", "差分定位"));
    if (config_title_label_) config_title_label_->setText(textFor("NTRIP Server Configuration", "NTRIP 服务器配置"));
    if (output_title_label_) output_title_label_->setText(textFor("RTCM Output Configuration", "RTCM 输出配置"));
    if (gga_title_label_) gga_title_label_->setText(textFor("GGA Monitor", "GGA 监视"));
    if (log_title_label_) log_title_label_->setText(textFor("RTK Service Log", "RTK 服务日志"));
    if (action_title_label_) action_title_label_->setText(textFor("Service Operations", "服务操作"));

    server_label_->setText(textFor("Server Address:", "服务器地址:"));
    port_label_->setText(textFor("Port:", "端口:"));
    username_label_->setText(textFor("Username:", "用户名:"));
    password_label_->setText(textFor("Password:", "密码:"));
    mountpoint_label_->setText(textFor("Mountpoint:", "挂载点:"));
    output_port_label_->setText(textFor("Output Port:", "输出串口:"));
    baudrate_label_->setText(textFor("Baudrate:", "波特率:"));
    main_antenna_lever_label_->setText(textFor("Main Antenna Lever Arm (m):", "主天线杆臂 (m):"));
    timeout_label_->setText(textFor("Timeout (ms):", "超时 (ms):"));
    reconnect_label_->setText(textFor("Reconnect (ms):", "重连间隔 (ms):"));
    stream_input_label_->setText(textFor("NTRIP Input:", "NTRIP 输入:"));
    rtcm_output_status_label_->setText(textFor("RTCM Output:", "RTCM 输出:"));

    server_edit_->setPlaceholderText(defaultRtkCasterServer());
    port_edit_->setPlaceholderText(textFor(QStringLiteral("%1 = WGS84, %2 = CGCS2000")
                                               .arg(defaultRtkCasterPort(), alternateRtkCasterPort()),
                                           QStringLiteral("%1 = WGS84，%2 = CGCS2000")
                                               .arg(defaultRtkCasterPort(), alternateRtkCasterPort())));
    port_edit_->setToolTip(textFor(QStringLiteral("Default: %1 (WGS84). Use %2 only if the downstream workflow requires CGCS2000.")
                                       .arg(defaultRtkCasterPort(), alternateRtkCasterPort()),
                                   QStringLiteral("默认使用 %1（WGS84）。只有下游流程明确要求 CGCS2000 时才改用 %2。")
                                       .arg(defaultRtkCasterPort(), alternateRtkCasterPort())));
    if (mountpoint_combo_->lineEdit())
    {
        mountpoint_combo_->lineEdit()->setPlaceholderText(textFor("Detect first or type a mountpoint",
                                                                  "请先检测，或手动输入挂载点"));
    }
    refreshMountpointPromptText(mountpoint_combo_, is_english_);
    main_antenna_lever_x_edit_->setPlaceholderText(textFor("forward", "前向"));
    main_antenna_lever_y_edit_->setPlaceholderText(textFor("right", "右向"));
    main_antenna_lever_z_edit_->setPlaceholderText(textFor("down", "下向"));
    main_antenna_lever_help_btn_->setToolTip(mainAntennaLeverArmHelpText());

    refresh_ports_btn_->setText(textFor("Refresh", "刷新"));
    auto_detect_ports_btn_->setText(textFor("Auto Detect", "自动识别"));
    fetch_mountpoints_btn_->setText(textFor("Detect Mountpoints", "检测挂载点"));
    apply_main_antenna_lever_btn_->setText(textFor("Apply Lever Arm", "下发杆臂"));
    start_btn_->setText(textFor("Start", "启动"));
    stop_btn_->setText(textFor("Stop", "停止"));
    test_btn_->setText(textFor("Test Connection", "测试连接"));
    clear_log_btn_->setText(textFor("Clear Log", "清空日志"));
    if (gga_clear_log_btn_)
    {
        const QString clearGgaLogText = textFor("Clear GGA log", "清空 GGA 日志");
        gga_clear_log_btn_->setToolTip(clearGgaLogText);
        gga_clear_log_btn_->setAccessibleName(clearGgaLogText);
    }
    if (service_log_clear_btn_)
    {
        const QString clearServiceLogText =
            textFor("Clear RTK service log", "清空 RTK 服务日志");
        service_log_clear_btn_->setToolTip(clearServiceLogText);
        service_log_clear_btn_->setAccessibleName(clearServiceLogText);
    }

    updateGgaMonitorText();
    updateGgaMonitorButton();
    updateAccessibleNames();
    applyScaledUiMetrics();
    updateButtonStates();
}

void RtkConfigDialog::setCombinationNavigationTopInset(int pixels)
{
    combination_navigation_top_inset_ = std::max(0, pixels);
    applyScaledUiMetrics();
    updateGeometry();
}

int RtkConfigDialog::scalePixels(int pixels) const
{
    return static_cast<int>(std::lround(pixels * font_scale_percent_ / 100.0));
}

bool RtkConfigDialog::shouldUseCompactEmbeddedLayout() const
{
    if (!embedded_)
    {
        return false;
    }

    int layoutWidth = width();
    if (QWidget *parent = parentWidget())
    {
        layoutWidth = std::max(layoutWidth, parent->width());
    }
    if (layoutWidth <= 0)
    {
        return true;
    }
    return layoutWidth < scalePixels(900);
}

void RtkConfigDialog::applyScaledUiMetrics()
{
    const bool compactLayout = compact_layout_;
    const bool compactConfigSpacing = compactLayout || (embedded_ && width() < scalePixels(1024));
    auto applyButtonWidth = [this](QPushButton *button, int baseWidth) {
        if (!button)
        {
            return;
        }

        const QFontMetrics metrics(button->font());
        const int textWidth = metrics.horizontalAdvance(button->text());
        const int targetWidth = std::max(scalePixels(baseWidth), textWidth + scalePixels(28));
        const int targetHeight = scalePixels(kRtkInputHeight);
        button->setFixedWidth(targetWidth);
        button->setFixedHeight(targetHeight);
        button->setStyleSheet(QString(
            "QPushButton { padding: 0px %1px; min-height: %2px; max-height: %2px; }")
            .arg(scalePixels(10))
            .arg(targetHeight));
    };
    auto applyComboWidth = [this](QComboBox *combo, int baseWidth) {
        if (!combo)
        {
            return;
        }

        const int targetWidth = scalePixels(baseWidth);
        combo->setFixedWidth(targetWidth);
        combo->setFixedHeight(scalePixels(kRtkInputHeight));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    };
    auto applyFieldLabelWidth = [this](QLabel *label, int width) {
        if (!label)
        {
            return;
        }

        label->setFixedWidth(width);
        label->setMinimumHeight(scalePixels(30));
        label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    };
    auto applyFieldLabelContentWidth = [this](QLabel *label) {
        if (!label)
        {
            return;
        }

        const QFontMetrics metrics(label->font());
        label->setFixedWidth(metrics.horizontalAdvance(label->text()) + scalePixels(10));
        label->setMinimumHeight(scalePixels(kRtkInputHeight));
        label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    };

    if (main_layout_)
    {
        const int embeddedTopInset = scalePixels(kEmbeddedTopLevelCardOuterVerticalInset) +
            (embedded_ ? combination_navigation_top_inset_ : 0);
        const int contentTopInset = embedded_
            ? embeddedTopInset
            : scalePixels(kEmbeddedTopLevelCardChromeInset);
        const int embeddedLeftInset = compactLayout ? 4 : kEmbeddedMainContentLeftCardInset;
        const auto *scrollArea =
            embedded_ ? findChild<QScrollArea *>(QStringLiteral("rtkConfigScrollArea")) : nullptr;
        const bool reservedScrollBarRail =
            scrollArea && scrollArea->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOn;
        const int embeddedRightInset = compactLayout
            ? 0
            : (reservedScrollBarRail
                  ? kEmbeddedMainContentRightCardInset
                  : kEmbeddedMainContentRightInsetWithHiddenScrollBar);
        main_layout_->setSpacing(scalePixels(kEmbeddedTopLevelCardGap));
        main_layout_->setContentsMargins(scalePixels(embedded_
                                             ? embeddedLeftInset
                                             : kEmbeddedTopLevelCardChromeInset),
                                         contentTopInset,
                                         scalePixels(embedded_
                                             ? embeddedRightInset
                                             : kEmbeddedTopLevelCardChromeInset),
                                         scalePixels(embedded_
                                             ? kEmbeddedTopLevelCardOuterVerticalInset
                                             : kEmbeddedTopLevelCardChromeInset));
        main_layout_->setAlignment(Qt::AlignTop);
    }

    if (config_layout_)
    {
        config_layout_->setHorizontalSpacing(scalePixels(compactLayout ? 0 : (compactConfigSpacing ? 1 : 3)));
        config_layout_->setVerticalSpacing(scalePixels(4));
        const int configMargin = compactLayout ? 2 : (compactConfigSpacing ? 0 : 8);
        config_layout_->setContentsMargins(scalePixels(configMargin), scalePixels(4),
                                           scalePixels(configMargin), scalePixels(8));
        for (int row = 0; row < 2; ++row)
        {
            config_layout_->setRowMinimumHeight(row, scalePixels(34));
        }
    }

    if (output_layout_)
    {
        output_layout_->setSpacing(scalePixels(6));
        output_layout_->setContentsMargins(scalePixels(8), scalePixels(8), scalePixels(8), scalePixels(8));
        output_layout_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        for (QWidget *row : findChildren<QWidget *>(QStringLiteral("rtkOutputRow")))
        {
            row->setFixedHeight(scalePixels(kRtkInputHeight));
        }
    }

    if (button_layout_)
    {
        button_layout_->setSpacing(scalePixels(6));
        button_layout_->setContentsMargins(scalePixels(8), scalePixels(8), scalePixels(8), scalePixels(8));
    }

    if (gga_layout_)
    {
        const int controlsGap = scalePixels(compactLayout ? 2 : 5);
        gga_layout_->setSpacing(controlsGap);
        const int ggaSideMargin = compactLayout ? 0 : 8;
        gga_layout_->setContentsMargins(controlsGap, scalePixels(4), scalePixels(ggaSideMargin),
                                         scalePixels(compactLayout ? 2 : 8));
    }

    for (QWidget *titleBar : findChildren<QWidget *>(QStringLiteral("sectionTitleBar")))
    {
        if (auto *titleLayout = qobject_cast<QHBoxLayout *>(titleBar->layout()))
        {
            const int titleMargin = compactLayout ? 2 : 8;
            titleLayout->setContentsMargins(scalePixels(titleMargin), scalePixels(2),
                                             scalePixels(titleMargin), scalePixels(2));
            titleLayout->setSpacing(scalePixels(compactLayout ? 2 : 6));
        }
    }

    if (gga_controls_layout_)
    {
        gga_controls_layout_->setSpacing(0);
        gga_controls_layout_->setContentsMargins(0, 0, 0, 0);
    }

    if (gga_text_container_layout_)
    {
        gga_text_container_layout_->setContentsMargins(0, 0, 0, 0);
    }

    if (gga_button_spacer_)
    {
        gga_button_spacer_->changeSize(0, 0, QSizePolicy::Minimum, QSizePolicy::Fixed);
    }

    if (gga_header_layout_)
    {
        gga_header_layout_->setContentsMargins(0, 0, 0, 0);
        gga_header_layout_->setHorizontalSpacing(scalePixels(6));
        gga_header_layout_->setVerticalSpacing(scalePixels(4));
        gga_header_layout_->setRowMinimumHeight(0, scalePixels(34));
        gga_header_layout_->setRowMinimumHeight(1, 0);
    }

    if (stream_status_layout_)
    {
        stream_status_layout_->setContentsMargins(
            scalePixels(8), scalePixels(6), scalePixels(8), scalePixels(2));
        stream_status_layout_->setHorizontalSpacing(scalePixels(8));
        stream_status_layout_->setRowMinimumHeight(0, scalePixels(28));
    }

    for (const QString& rowName : {QStringLiteral("rtkRuntimeStatusRow"),
                                   QStringLiteral("rtkRuntimeLogRow")})
    {
        if (QWidget *runtimeRow = findChild<QWidget *>(rowName))
        {
            if (QLayout *runtimeLayout = runtimeRow->layout())
            {
                runtimeLayout->setSpacing(scalePixels(kEmbeddedTopLevelCardGap));
            }
        }
    }

    if (log_layout_)
    {
        log_layout_->setSpacing(scalePixels(4));
        log_layout_->setContentsMargins(scalePixels(8), scalePixels(8), scalePixels(8), scalePixels(4));
    }

    if (log_text_container_layout_)
    {
        log_text_container_layout_->setContentsMargins(0, 0, 0, scalePixels(2));
        log_text_container_layout_->setSpacing(0);
    }

    const bool darkTheme = qApp ? isDarkThemePalette(qApp->palette()) : isDarkThemeEnabled();
    const QList<QLabel*> sectionIconLabels = findChildren<QLabel *>(QStringLiteral("sectionTitleIcon"));
    for (QLabel *iconLabel : sectionIconLabels)
    {
        updateSectionTitleIcon(iconLabel, darkTheme);
    }

    const auto widestLabelWidth = [this, compactConfigSpacing](std::initializer_list<QLabel *> labels) {
        int width = 0;
        for (QLabel *label : labels)
        {
            if (label)
            {
                width = std::max(width, QFontMetrics(label->font()).horizontalAdvance(label->text()));
            }
        }
        return width + scalePixels(compactConfigSpacing ? 2 : 10);
    };
    const int leftConfigLabelWidth = widestLabelWidth(
        {server_label_, mountpoint_label_, username_label_});
    const int rightConfigLabelWidth = widestLabelWidth(
        {port_label_, password_label_});
    for (QLabel *label : {server_label_, mountpoint_label_, username_label_})
    {
        applyFieldLabelWidth(label, leftConfigLabelWidth);
    }
    for (QLabel *label : {port_label_, password_label_})
    {
        applyFieldLabelWidth(label, rightConfigLabelWidth);
    }
    const int accountEditMinimumWidth = compactLayout ? 76 : 100;
    for (QLineEdit *edit : {server_edit_, username_edit_, password_edit_})
    {
        edit->setMinimumWidth(scalePixels(accountEditMinimumWidth));
        edit->setMaximumWidth(scalePixels(220));
        edit->setFixedHeight(scalePixels(kRtkInputHeight));
        edit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    server_edit_->setMinimumWidth(scalePixels(compactLayout ? 90 : 110));
    server_edit_->setMaximumWidth(scalePixels(260));
    password_edit_->setMinimumWidth(scalePixels(compactLayout ? 80 : 110));
    port_edit_->setFixedWidth(scalePixels(compactLayout ? 50 : 72));
    port_edit_->setFixedHeight(scalePixels(kRtkInputHeight));
    applyButtonWidth(fetch_mountpoints_btn_, 112);
    if (fetch_mountpoints_btn_)
    {
        const int iconSize = scalePixels(20);
        fetch_mountpoints_btn_->setIconSize(QSize(iconSize, iconSize));
        fetch_mountpoints_btn_->setIcon(createLucideIcon(
            QStringLiteral("radar"),
            appThemeColor(AppThemeColor::White, darkTheme)));
    }
    updateMountpointComboWidth();

    applyFieldLabelContentWidth(output_port_label_);
    applyFieldLabelContentWidth(baudrate_label_);
    applyFieldLabelContentWidth(timeout_label_);
    applyFieldLabelContentWidth(reconnect_label_);
    applyFieldLabelContentWidth(main_antenna_lever_label_);
    applyFieldLabelContentWidth(stream_input_label_);
    applyFieldLabelContentWidth(rtcm_output_status_label_);
    if (stream_input_label_)
    {
        stream_input_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (rtcm_output_status_label_)
    {
        rtcm_output_status_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
    output_port_combo_->setFixedHeight(scalePixels(kRtkInputHeight));
    output_port_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    updateOutputWidth();
    applyComboWidth(baudrate_combo_, 112);
    if (main_antenna_lever_help_btn_)
    {
        const int helpSize = scalePixels(kRtkInputHeight);
        main_antenna_lever_help_btn_->setFixedSize(helpSize, helpSize);
        const int iconSize = scalePixels(24);
        main_antenna_lever_help_btn_->setIconSize(QSize(iconSize, iconSize));
        main_antenna_lever_help_btn_->setIcon(createLucideIcon(
            QStringLiteral("help-circle"),
            appThemeColor(AppThemeColor::Primary, darkTheme)));
        main_antenna_lever_help_btn_->setStyleSheet(
            QString("QToolButton { background-color: transparent; border: none; border-radius: 6px; padding: 0px; }"
                    "QToolButton:hover, QToolButton:pressed { background-color: %1; }")
                .arg(appThemeColorName(AppThemeColor::TitleBarHover, darkTheme)));
    }
    for (QLineEdit *edit : {main_antenna_lever_x_edit_, main_antenna_lever_y_edit_, main_antenna_lever_z_edit_})
    {
        if (edit)
        {
            edit->setFixedWidth(scalePixels(64));
            edit->setFixedHeight(scalePixels(kRtkInputHeight));
        }
    }
    applyComboWidth(timeout_combo_, 96);
    applyComboWidth(reconnect_combo_, 104);
    if (gga_frequency_label_)
    {
        const QFontMetrics metrics(gga_frequency_label_->font());
        const int frequencyWidth =
            metrics.horizontalAdvance(QStringLiteral("999.99 Hz")) + scalePixels(8);
        gga_frequency_label_->setFixedWidth(frequencyWidth);
        gga_frequency_label_->setAlignment(Qt::AlignCenter);
    }
    applyFieldLabelContentWidth(gga_port_info_label_);
    if (gga_port_info_label_)
    {
        gga_port_info_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (gga_port_combo_)
    {
        const QFontMetrics metrics(gga_port_combo_->font());
        const int sourceMinimumWidth = compactLayout ? 80 : 120;
        const int sourceExtraWidth = compactLayout ? 20 : 40;
        const int desiredWidth = metrics.horizontalAdvance(mainGgaSourceLabel()) + scalePixels(sourceExtraWidth);
        const int targetWidth = std::min(scalePixels(compactLayout ? 140 : 200),
                                         std::max(scalePixels(sourceMinimumWidth), desiredWidth));
        gga_port_combo_->setFixedWidth(targetWidth);
        gga_port_combo_->setFixedHeight(scalePixels(kRtkInputHeight));
        gga_port_combo_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        gga_port_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        if (QLineEdit *edit = gga_port_combo_->lineEdit())
        {
            edit->setCursorPosition(0);
            edit->setSelection(0, 0);
        }
    }
    const auto applyLogClearButtonStyle = [this, darkTheme](QToolButton *button) {
        if (!button)
        {
            return;
        }

        const int buttonSize = scalePixels(34);
        const int iconSize = scalePixels(24);
        button->setFixedSize(buttonSize, buttonSize);
        button->setIconSize(QSize(iconSize, iconSize));
        button->setIcon(createLucideIcon(
            QStringLiteral("trash-2"),
            appThemeColor(AppThemeColor::ToolbarBlue, darkTheme)));
        button->setStyleSheet(
            QString("QToolButton { background-color: transparent; border: none; "
                    "border-radius: 6px; padding: 0px; }"
                    "QToolButton:hover, QToolButton:focus, QToolButton:pressed { "
                    "background-color: %1; }")
                .arg(appThemeColorName(AppThemeColor::TitleBarHover, darkTheme)));
    };
    applyLogClearButtonStyle(gga_clear_log_btn_);
    applyLogClearButtonStyle(service_log_clear_btn_);
    applyButtonWidth(gga_toggle_btn_, 56);

    const QMargins ggaMargins = gga_layout_ ? gga_layout_->contentsMargins() : QMargins();
    const int headerHeight = gga_header_layout_
        ? gga_header_layout_->sizeHint().height()
        : std::max({gga_port_info_label_->sizeHint().height(),
                    gga_port_combo_->sizeHint().height(),
                    gga_frequency_label_->sizeHint().height()});
    const int controlsHeight = headerHeight;
    const int ggaTextHeight = std::max(scalePixels(72), controlsHeight);
    if (gga_controls_container_)
    {
        gga_controls_container_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        gga_controls_container_->setFixedSize(gga_header_layout_ ? gga_header_layout_->sizeHint().width() : scalePixels(220),
                                              ggaTextHeight);
    }
    if (gga_controls_layout_)
    {
        gga_controls_layout_->setContentsMargins(0, scalePixels(4), 0, 0);
    }
    gga_text_edit_->setFixedHeight(ggaTextHeight);
    gga_text_edit_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (gga_text_container_)
    {
        gga_text_container_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        gga_text_container_->setMinimumWidth(scalePixels(compactLayout ? 80 : 120));
        gga_text_container_->setFixedHeight(ggaTextHeight);
    }
    const int ggaTextVerticalPadding = scalePixels(2);
    const int ggaTextHorizontalPadding = scalePixels(4);
    const QString logSurfaceColor = appThemeColorName(AppThemeColor::SurfaceRaised, darkTheme);
    gga_text_edit_->setStyleSheet(QStringLiteral(
        "QTextEdit#rtkGgaTextEdit {"
        " background-color: %3;"
        " padding: %1px %2px %1px %2px;"
        "}")
                                      .arg(ggaTextVerticalPadding)
                                      .arg(ggaTextHorizontalPadding)
                                      .arg(logSurfaceColor));
    gga_text_edit_->document()->setDocumentMargin(scalePixels(2));
    const int bodyHeight = std::max(controlsHeight, ggaTextHeight);
    const int cardTitleBarHeight = 40;
    const int ggaNaturalHeight = cardTitleBarHeight
        + ggaMargins.top()
        + bodyHeight
        + ggaMargins.bottom();

    applyButtonWidth(refresh_ports_btn_, 72);
    applyButtonWidth(auto_detect_ports_btn_, 88);
    applyButtonWidth(apply_main_antenna_lever_btn_, 112);
    applyButtonWidth(start_btn_, 80);
    applyButtonWidth(stop_btn_, 80);
    applyButtonWidth(test_btn_, 120);
    applyButtonWidth(clear_log_btn_, 96);

    if (log_text_edit_)
    {
        log_text_edit_->setStyleSheet(QStringLiteral(
            "QTextEdit#rtkServiceLogTextEdit { background-color: %1; }")
                                          .arg(logSurfaceColor));
    }

    for (QGroupBox *group : {config_group_, gga_group_, output_group_, log_group_})
    {
        if (group)
        {
            group->setMinimumHeight(0);
            group->setMaximumHeight(QWIDGETSIZE_MAX);
            if (QLayout *groupLayout = group->layout())
            {
                groupLayout->invalidate();
                groupLayout->activate();
            }
        }
    }
    const QMargins outputMargins = output_layout_ ? output_layout_->contentsMargins() : QMargins();
    const int outputRowCount = output_layout_ ? output_layout_->count() : 0;
    const int outputNaturalHeight = cardTitleBarHeight
        + outputMargins.top()
        + outputMargins.bottom()
        + outputRowCount * scalePixels(kRtkInputHeight)
        + std::max(0, outputRowCount - 1) * (output_layout_ ? output_layout_->spacing() : 0)
        + 1;
    const QMargins configMargins = config_layout_ ? config_layout_->contentsMargins() : QMargins();
    const int configRowCount = 2;
    const int configNaturalHeight = cardTitleBarHeight
        + configMargins.top()
        + configMargins.bottom()
        + configRowCount * scalePixels(34)
        + std::max(0, configRowCount - 1) * (config_layout_ ? config_layout_->verticalSpacing() : 0)
        + scalePixels(4);
    const int topCardHeight = std::max(configNaturalHeight, ggaNaturalHeight);
    if (config_group_)
    {
        config_group_->setFixedHeight(topCardHeight);
    }
    if (gga_group_)
    {
        gga_group_->setFixedHeight(topCardHeight);
    }
    if (output_group_)
    {
        output_group_->setFixedHeight(outputNaturalHeight);
    }
    const int logTextBottomGap = scalePixels(2);
    const QMargins logMargins = log_layout_ ? log_layout_->contentsMargins() : QMargins();
    const int logDocumentMargin = scalePixels(8);
    const int logTextHeight = std::max(
        scalePixels(kRtkStatusMessageHeight),
        outputNaturalHeight - cardTitleBarHeight - logMargins.top() - logTextBottomGap - logMargins.bottom());
    log_text_edit_->setMinimumWidth(scalePixels(200));
    log_text_edit_->setFixedHeight(logTextHeight);
    log_text_edit_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    log_text_edit_->document()->setDocumentMargin(logDocumentMargin);
    if (log_group_ && log_layout_)
    {
        log_group_->setFixedHeight(outputNaturalHeight);
        log_group_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    if (log_text_container_)
    {
        log_text_container_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        log_text_container_->setFixedHeight(logTextHeight + logTextBottomGap);
    }
    gga_text_edit_->setMinimumWidth(scalePixels(compactLayout ? 80 : 120));

    if (main_layout_)
    {
        main_layout_->invalidate();
    }
    refreshServiceStatusAppearance();

    const QSize minimumDialogSize(scalePixels(base_minimum_dialog_size_.width()), scalePixels(base_minimum_dialog_size_.height()));
    const QSize targetMinimumSize = minimumDialogSize;
    setMinimumSize(targetMinimumSize);
    if (!embedded_ && !isMaximized() && !isFullScreen())
    {
        const QSize preferredDialogSize(
            scalePixels(base_dialog_size_.width()),
            scalePixels(base_dialog_size_.height()));
        const QSize targetSize = preferredDialogSize.expandedTo(targetMinimumSize);
        if (targetSize != size())
        {
            resize(targetSize);
        }
    }
}

void RtkConfigDialog::updateMountpointComboWidth()
{
    if (!mountpoint_combo_)
    {
        return;
    }

    const int targetHeight = scalePixels(kRtkInputHeight);
    const int targetWidth = scalePixels(compact_layout_ ? 80 : kRtkMountpointComboWidth);

    mountpoint_combo_->setMinimumWidth(targetWidth);
    mountpoint_combo_->setMaximumWidth(QWIDGETSIZE_MAX);
    mountpoint_combo_->setFixedHeight(targetHeight);
    mountpoint_combo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mountpoint_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
}

void RtkConfigDialog::setFontScale(int percent)
{
    if (percent < 70 || percent > 150)
    {
        percent = 100;
    }

    QSize targetSize = size();
    if (!embedded_ && !isMaximized() && !isFullScreen())
    {
        const QSize scaledMinimumSize(
            std::max(1, static_cast<int>(std::lround(base_minimum_dialog_size_.width() * percent / 100.0))),
            std::max(1, static_cast<int>(std::lround(base_minimum_dialog_size_.height() * percent / 100.0))));
        targetSize = QSize(
            std::max(1, static_cast<int>(std::lround(base_dialog_size_.width() * percent / 100.0))),
            std::max(1, static_cast<int>(std::lround(base_dialog_size_.height() * percent / 100.0)))
        ).expandedTo(scaledMinimumSize);
    }

    if (font_scale_percent_ == percent)
    {
        applyScaledUiMetrics();
        updateTopLevelCardShadows(this, font_scale_percent_ / 100.0);
        if (!embedded_ && !isMaximized() && !isFullScreen())
        {
            targetSize = targetSize.expandedTo(minimumSize());
            if (targetSize != size())
            {
                resize(targetSize);
            }
        }
        return;
    }

    font_scale_percent_ = percent;
    applyScaledUiMetrics();
    updateTopLevelCardShadows(this, font_scale_percent_ / 100.0);
    if (!embedded_ && !isMaximized() && !isFullScreen())
    {
        targetSize = targetSize.expandedTo(minimumSize());
        if (targetSize != size())
        {
            resize(targetSize);
        }
    }
}

void RtkConfigDialog::loadSettings()
{
    QSettings settings(config_file_path_, QSettings::IniFormat);
    const auto migrateMissingSettings = [&settings](QSettings& source) {
        if (VaporView::settingsWritesSuspended() ||
            settings.fileName().compare(source.fileName(), Qt::CaseInsensitive) == 0)
        {
            return;
        }
        const QStringList sourceKeys = source.allKeys();
        for (const QString& key : sourceKeys)
        {
            if (!settings.contains(key))
            {
                VaporView::setPersistentSetting(settings, key, source.value(key));
            }
        }
        settings.sync();
        if (settings.status() != QSettings::NoError)
        {
            return;
        }
        for (const QString& key : sourceKeys)
        {
            if (settings.contains(key))
            {
                VaporView::removePersistentSetting(source, key);
            }
        }
        source.sync();
    };

    QSettings scopedProfile(
        QSettings::IniFormat,
        QSettings::UserScope,
        QStringLiteral("VaporView"),
        QStringLiteral("RtkConfig"));
    migrateMissingSettings(scopedProfile);
    QSettings legacySettings(QStringLiteral("VaporView"), QStringLiteral("RtkConfig"));
    migrateMissingSettings(legacySettings);

    QVariantMap defaults = rtkFactoryDefaults(config_file_path_);
    const QString serverKey = QStringLiteral("server");
    const QString portKey = QStringLiteral("port");
    const QString usernameKey = QStringLiteral("username");
    const QString passwordKey = QStringLiteral("password");
    const QString mountpointKey = QStringLiteral("mountpoint");
    const QString mountpointConfirmedKey = QStringLiteral("mountpoint_confirmed");
    const QString factoryServer = defaults.value(serverKey).toString().trimmed();
    const QString factoryPort = defaults.value(portKey).toString().trimmed();
    const QString factoryUsername = defaults.value(usernameKey).toString();
    const QString factoryPassword = defaults.value(passwordKey).toString();
    const QString configuredServer = settings.value(serverKey).toString().trimmed();
    const QString configuredPort = settings.value(portKey).toString().trimmed();
    const QString configuredUsername = settings.value(usernameKey).toString();
    const bool matchesFactoryServer = !factoryServer.isEmpty() &&
        (configuredServer.isEmpty() || configuredServer.compare(factoryServer, Qt::CaseInsensitive) == 0) &&
        !isUiTestCasterServerText(factoryServer) && !isLoopbackServerText(factoryServer);
    const QString effectiveFactoryPort = factoryPort.isEmpty() ? defaultRtkCasterPort() : factoryPort;
    const bool factoryPortWouldBeMigrated = factoryServer == defaultRtkCasterServer() &&
        effectiveFactoryPort == legacyDefaultRtkCasterPort();
    const bool matchesFactoryPort = !factoryPortWouldBeMigrated &&
        (configuredPort.isEmpty() || configuredPort == effectiveFactoryPort);
    if (!matchesFactoryServer)
    {
        defaults.remove(portKey);
    }
    if (!matchesFactoryServer || !matchesFactoryPort ||
        (!configuredUsername.trimmed().isEmpty() && configuredUsername != defaults.value(usernameKey).toString()))
    {
        defaults.remove(usernameKey);
        defaults.remove(passwordKey);
        defaults.remove(mountpointKey);
    }
    const bool confirmFactoryMountpoint = !settings.contains(mountpointKey) &&
        !isMountpointPlaceholderText(defaults.value(mountpointKey).toString());
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it)
    {
        if (!settings.contains(it.key()) ||
            (it.key() == serverKey && configuredServer.isEmpty()) ||
            (it.key() == portKey && configuredPort.isEmpty()))
        {
            VaporView::setPersistentSetting(settings, it.key(), it.value());
        }
    }
    if (confirmFactoryMountpoint)
    {
        VaporView::setPersistentSetting(settings, mountpointConfirmedKey, true);
    }
    if (!defaults.isEmpty() && !VaporView::settingsWritesSuspended())
    {
        settings.sync();
    }
    const auto valueWithFactoryDefault = [&settings, &defaults](const QString& key) {
        return settings.value(key, defaults.value(key));
    };
    QString savedServer = configuredServer.isEmpty() ? factoryServer : configuredServer;
    QString savedPort = configuredPort.isEmpty() ? defaults.value(portKey).toString().trimmed() : configuredPort;
    const QString savedMountpoint = valueWithFactoryDefault(mountpointKey).toString().trimmed();
    saved_mountpoint_ = savedMountpointCandidate(savedMountpoint);
    const bool savedMountpointConfirmed = confirmFactoryMountpoint ||
        settings.value(mountpointConfirmedKey, false).toBool();
    if (isUiTestCasterServerText(savedServer) ||
        shouldClearSavedLoopbackCaster(savedServer, savedMountpoint, savedMountpointConfirmed))
    {
        VaporView::removePersistentSetting(settings, QStringLiteral("server"));
        VaporView::removePersistentSetting(settings, QStringLiteral("port"));
        savedServer = defaultRtkCasterServer();
        savedPort = defaultRtkCasterPort();
        VaporView::setPersistentSetting(settings, QStringLiteral("server"), savedServer);
        VaporView::setPersistentSetting(settings, QStringLiteral("port"), savedPort);
    }
    if (savedServer.isEmpty())
    {
        savedServer = defaultRtkCasterServer();
    }
    if (savedPort.isEmpty() ||
        (savedServer.compare(defaultRtkCasterServer(), Qt::CaseInsensitive) == 0 &&
         savedPort.compare(legacyDefaultRtkCasterPort(), Qt::CaseInsensitive) == 0))
    {
        savedPort = defaultRtkCasterPort();
    }

    factory_username_filled_ = false;
    factory_password_filled_ = false;
    server_edit_->setText(savedServer);
    port_edit_->setText(savedPort);
    username_edit_->setText(valueWithFactoryDefault(usernameKey).toString());
    password_edit_->setText(valueWithFactoryDefault(passwordKey).toString());
    factory_credential_server_ = factoryServer;
    factory_credential_port_ = effectiveFactoryPort;
    // Profiles written by earlier versions may already contain the factory credentials.
    factory_username_filled_ = !factoryUsername.isEmpty() && username_edit_->text() == factoryUsername;
    factory_password_filled_ = !factoryPassword.isEmpty() && password_edit_->text() == factoryPassword;
    clearFactoryCredentialsForChangedEndpoint();
    if (isMountpointPlaceholderText(savedMountpoint))
    {
        setMountpointPrompt(mountpoint_combo_, is_english_, false);
    }
    else
    {
        mountpoint_combo_->setCurrentText(savedMountpoint);
    }
    main_antenna_lever_x_edit_->setText(settings.value("main_antenna_lever_x_m", "").toString());
    main_antenna_lever_y_edit_->setText(settings.value("main_antenna_lever_y_m", "").toString());
    main_antenna_lever_z_edit_->setText(settings.value("main_antenna_lever_z_m", "").toString());
    setPreferredOutputPortAndBaud(settings.value("output_port").toString(), QString());
    applySavedGgaSource(settings.value("gga_source", settings.value("gga_port", QString::fromLatin1(kEpsilonMainGgaSourceKey))).toString());
    VaporView::setSerialBaudRateComboText(
        baudrate_combo_, settings.value("baudrate", "115200").toString());
    timeout_combo_->setCurrentText(settings.value("timeout", "5000").toString());
    reconnect_combo_->setCurrentText(settings.value("reconnect", "1000").toString());
    updateGgaMonitorText();
}

void RtkConfigDialog::clearFactoryCredentialsForChangedEndpoint()
{
    if ((!factory_username_filled_ && !factory_password_filled_) ||
        (server_edit_->text().trimmed().compare(factory_credential_server_, Qt::CaseInsensitive) == 0 &&
         port_edit_->text().trimmed() == factory_credential_port_))
    {
        return;
    }
    if (factory_username_filled_)
    {
        factory_username_filled_ = false;
        username_edit_->clear();
    }
    if (factory_password_filled_)
    {
        factory_password_filled_ = false;
        password_edit_->clear();
    }
}

void RtkConfigDialog::saveSettings()
{
    if (ui_test_mode_ || isUiTestCasterServerText(server_edit_->text()))
    {
        return;
    }

    clearFactoryCredentialsForChangedEndpoint();
    QSettings settings(config_file_path_, QSettings::IniFormat);

    VaporView::setPersistentSetting(settings, QStringLiteral("server"), server_edit_->text());
    VaporView::setPersistentSetting(settings, QStringLiteral("port"), port_edit_->text());
    VaporView::setPersistentSetting(settings, QStringLiteral("username"), username_edit_->text());
    VaporView::setPersistentSetting(settings, QStringLiteral("password"), password_edit_->text());
    const QString savedMountpoint = selectedMountpointText(mountpoint_combo_);
    saved_mountpoint_ = savedMountpoint;
    VaporView::setPersistentSetting(settings, QStringLiteral("mountpoint"), savedMountpoint);
    VaporView::setPersistentSetting(settings, QStringLiteral("mountpoint_confirmed"), !savedMountpoint.isEmpty());
    VaporView::setPersistentSetting(settings, QStringLiteral("main_antenna_lever_x_m"), main_antenna_lever_x_edit_->text());
    VaporView::setPersistentSetting(settings, QStringLiteral("main_antenna_lever_y_m"), main_antenna_lever_y_edit_->text());
    VaporView::setPersistentSetting(settings, QStringLiteral("main_antenna_lever_z_m"), main_antenna_lever_z_edit_->text());
    if (!remote_fpga_) {
        const QString savedOutputPort = usesCorrectionSink() ? QString() : selectedOutputPort();
        VaporView::rememberSerialPort(savedOutputPort);
        VaporView::setPersistentSetting(settings, QStringLiteral("output_port"), savedOutputPort);
    }
    VaporView::setPersistentSetting(settings, QStringLiteral("gga_source"), savedGgaSourceValue());
    const QString savedGgaPort = isMainGgaSourceSelected() ? QString() : ggaPortName();
    VaporView::rememberSerialPort(savedGgaPort);
    VaporView::setPersistentSetting(settings, QStringLiteral("gga_port"), savedGgaPort);
    if (const QString baud = VaporView::normalizedSerialBaudRateText(
            baudrate_combo_->currentText());
        !baud.isEmpty())
    {
        VaporView::setPersistentSetting(settings, QStringLiteral("baudrate"), baud);
    }
    VaporView::setPersistentSetting(settings, QStringLiteral("timeout"), timeout_combo_->currentText());
    VaporView::setPersistentSetting(settings, QStringLiteral("reconnect"), reconnect_combo_->currentText());
}

std::array<double,3> RtkConfigDialog::mainAntennaLeverArm() const
{
    return {main_antenna_lever_x_edit_->text().toDouble(),
            main_antenna_lever_y_edit_->text().toDouble(),main_antenna_lever_z_edit_->text().toDouble()};
}

void RtkConfigDialog::saveMountpointSetting(const QString& mountpoint)
{
    if (ui_test_mode_ || isUiTestCasterServerText(server_edit_->text()))
    {
        return;
    }

    QSettings settings(config_file_path_, QSettings::IniFormat);
    VaporView::setPersistentSetting(settings, QStringLiteral("mountpoint"), mountpoint);
    VaporView::setPersistentSetting(settings, QStringLiteral("mountpoint_confirmed"), !mountpoint.isEmpty());
}

void RtkConfigDialog::setPreferredOutputPortAndBaud(const QString& portName, const QString& baudText)
{
    if (remote_fpga_) return;
    refreshPortCombos();
    if (output_port_combo_)
    {
        const QString preferredPort = portName.trimmed();
        int preferredIndex = -1;
        for (int index = 0; index < output_port_combo_->count(); ++index)
        {
            if (VaporView::serialPortNamesMatch(output_port_combo_->itemText(index), preferredPort))
            {
                preferredIndex = index;
                break;
            }
        }
        if (preferredIndex < 0 && VaporView::isRememberedSerialPort(preferredPort))
        {
            preferredIndex = output_port_combo_->count();
            output_port_combo_->addItem(preferredPort, preferredPort);
            output_port_combo_->setItemData(
                preferredIndex,
                true,
                VaporView::kSerialPortHistoryItemRole);
        }
        output_port_combo_->setCurrentIndex(preferredIndex >= 0 ? preferredIndex : 0);
    }
    if (!baudText.trimmed().isEmpty() && baudrate_combo_)
    {
        VaporView::setSerialBaudRateComboText(baudrate_combo_, baudText);
    }
}

void RtkConfigDialog::setEpsilonMainPortAndBaud(const QString& portName, const QString& baudText)
{
    epsilon_main_port_ = portName.trimmed();
    const auto baudRate = VaporView::parseSerialBaudRate(baudText);
    epsilon_main_baudrate_ = baudRate && VaporView::isBaudRateSupported(
        VaporView::epsilonConnectionBaudCapabilities(), *baudRate)
        ? *baudRate
        : 921600;
}

void RtkConfigDialog::setEpsilonDataProvider(std::function<VaporView::EpsilonData()> provider)
{
    epsilon_data_provider_ = std::move(provider);
}

void RtkConfigDialog::setEpsilonMainAntennaLeverArmApplier(EpsilonLeverArmApplier applier)
{
    epsilon_main_antenna_lever_arm_applier_ = std::move(applier);
}

QString RtkConfigDialog::selectedOutputPort() const
{
    return selectedSerialPortText(output_port_combo_);
}

bool RtkConfigDialog::usesFpgaPosition() const
{
    return remote_fpga_ || rtcm_correction_sink_label_ == "FPGA";
}

void RtkConfigDialog::setSkyOutputPorts(QStringList ports, const QString& preferred, int baud,
                                        std::function<void()> refresh, SkyPortApply apply)
{
    refresh_sky_ports_ = std::move(refresh);
    apply_sky_port_ = std::move(apply);
    sky_ports_ = std::move(ports);
    if (is_running_ || waiting_for_sky_ || rtcm_starting_) return;
    if (sky_preferred_ != preferred || sky_baud_ != baud) {
        sky_preferred_ = preferred;
        sky_baud_ = baud;
        output_port_combo_->setEditText(preferred);
        VaporView::setSerialBaudRateComboText(baudrate_combo_, QString::number(baud));
    }
    refreshPortCombos();
    updateButtonStates();
}

void RtkConfigDialog::setRtcmCorrectionSink(RtcmCorrectionSink sink, const QString& label, bool remoteFpga)
{
    if (remoteFpga == remote_fpga_ && bool(sink) == bool(rtcm_correction_sink_) &&
        label.trimmed() == rtcm_correction_sink_label_) return;
    if (is_running_ || rtcm_starting_ || waiting_for_sky_)
    {
        onStopClicked();
    }
    if (gga_monitor_enabled_) stopGgaMonitor();
    // Never inherit a PC or Sky endpoint when entering FPGA mode.
    if (remote_fpga_ || remoteFpga || label.trimmed() == "FPGA")
    {
        const QSignalBlocker blocker(output_port_combo_);
        output_port_combo_->clear();
    }
    remote_fpga_ = remoteFpga;
    sky_ports_.clear();
    sky_preferred_.clear();
    sky_baud_ = 0;
    rtcm_correction_sink_ = std::move(sink);
    rtcm_correction_sink_label_ = label.trimmed();
    refreshPortCombos();
    updateButtonStates();
}

void RtkConfigDialog::setRecordingSessionProvider(std::function<QString()> provider)
{
    recording_session_provider_ = std::move(provider);
}

QString RtkConfigDialog::rtcmCorrelationId() const
{
    return rtcm_correlation_id_;
}
int RtkConfigDialog::fpgaRtcmTarget() const
{
    const QVariant target = output_port_combo_->currentData();
    return rtcm_correction_sink_label_ == "FPGA" && target.typeId() == QMetaType::Int ? target.toInt() : -1;
}

bool RtkConfigDialog::usesCorrectionSink() const
{
    return rtcm_correction_sink_ && (rtcm_correction_sink_label_ != "FPGA" || fpgaRtcmTarget() >= 0);
}

bool RtkConfigDialog::outputSupported() const
{
    return transport_supported_ || (rtcm_correction_sink_label_ == "FPGA" && !usesCorrectionSink());
}

void RtkConfigDialog::updateOutputWidth()
{
    int width = scalePixels(132);
    if (rtcm_correction_sink_label_ == "FPGA")
    {
        for (int i = 0; i < 2; ++i)
            width = qMax(width, output_port_combo_->fontMetrics().horizontalAdvance(output_port_combo_->itemText(i))
                                + scalePixels(56));
    }
    output_port_combo_->setFixedWidth(width);
}

int RtkConfigDialog::fpgaRtcmBaud() const {return currentOutputBaudrate();}

bool RtkConfigDialog::startRtcmCorrectionSinkServer(RtkStreamConfig *config, QString *errorMessage)
{
    stopRtcmCorrectionSinkServer();
    if (!rtcm_correction_sink_)
    {
        return true;
    }
    rtcm_correction_sink_server_ = std::make_unique<QTcpServer>();
    if (!rtcm_correction_sink_server_->listen(QHostAddress::LocalHost))
    {
        if (errorMessage)
        {
            *errorMessage = rtcm_correction_sink_server_->errorString();
        }
        rtcm_correction_sink_server_.reset();
        return false;
    }

    connect(rtcm_correction_sink_server_.get(), &QTcpServer::newConnection, this, [this]() {
        while (rtcm_correction_sink_server_ && rtcm_correction_sink_server_->hasPendingConnections())
        {
            QTcpSocket *socket = rtcm_correction_sink_server_->nextPendingConnection();
            if (!socket)
            {
                continue;
            }
            socket->setParent(this);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                const QByteArray payload = socket->readAll();
                if (payload.isEmpty() || !rtcm_correction_sink_)
                {
                    return;
                }
                if (!rtcm_correction_sink_(payload))
                {
                    appendLog(textFor("RTCM correction sink rejected a payload; check the Remote Sky link.",
                                      "RTCM 差分转发被接收端拒绝，请检查天空端链路。"));
                }
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });

    if (config)
    {
        config->outputMode = RtkStreamConfig::OutputMode::TcpClient;
        config->outputPathOverride = QStringLiteral("127.0.0.1:%1")
            .arg(rtcm_correction_sink_server_->serverPort());
        config->outputPort = rtcm_correction_sink_label_.isEmpty()
            ? QStringLiteral("Remote Sky")
            : rtcm_correction_sink_label_;
        config->relayBack = 0;
    }
    return true;
}

void RtkConfigDialog::stopRtcmCorrectionSinkServer()
{
    if (rtcm_correction_sink_server_)
    {
        rtcm_correction_sink_server_->close();
        rtcm_correction_sink_server_.reset();
    }
}
bool RtkConfigDialog::buildRtkStreamConfig(RtkStreamConfig *config,
                                           QString *description,
                                           QString *validationError,
                                           bool requireOutputPort)
{
    clearFactoryCredentialsForChangedEndpoint();
    const QString server = server_edit_->text().trimmed();
    const QString port = port_edit_->text().trimmed();
    const QString username = username_edit_->text().trimmed();
    const QString password = password_edit_->text();
    const QString mountpoint = selectedMountpointText(mountpoint_combo_);
    const QString outputPort = selectedSerialPortText(output_port_combo_);
    const auto baudrateValue = VaporView::serialBaudRateComboValue(baudrate_combo_);
    const int timeout = comboIntValue(timeout_combo_, 5000);
    const int reconnect = comboIntValue(reconnect_combo_, 1000);
    const VaporView::EpsilonData epsilonData = epsilon_data_provider_
        ? epsilon_data_provider_()
        : VaporView::EpsilonData();
    const bool hasEpsilonPosition = isUsableEpsilonNmeaPosition(epsilonData, usesFpgaPosition());

    if (mountpoint.isEmpty())
    {
        if (validationError)
        {
            *validationError = textFor("Please detect and select a mountpoint, or type a valid mountpoint manually.",
                                       "请先检测并选择挂载点，或手动输入有效挂载点。");
        }
        return false;
    }

    if (server.isEmpty() || (requireOutputPort && outputPort.isEmpty()))
    {
        if (validationError)
        {
            if (server.isEmpty() && requireOutputPort && outputPort.isEmpty())
            {
                *validationError = textFor("Please fill in server and output port.",
                                           "请填写服务器和输出串口。");
            }
            else if (server.isEmpty())
            {
                *validationError = textFor("Please fill in server address.",
                                           "请填写服务器地址。");
            }
            else
            {
                *validationError = textFor("Please select an output port before starting RTK forwarding.",
                                           "启动 RTK 转发前请先选择输出串口。");
            }
        }
        return false;
    }

    if (!baudrateValue)
    {
        if (validationError)
        {
            *validationError = textFor("Please enter a positive integer output baudrate.",
                                       "请输入正整数输出波特率。");
        }
        return false;
    }
    const int baudrate = *baudrateValue;

    if (requireOutputPort && serialPortNamesReferToSamePort(outputPort, epsilon_main_port_))
    {
        if (validationError)
        {
            *validationError = textFor(
                "The RTCM forwarding port must differ from the EPSILON main port. The main port reads real GNSS/FDILink data for NTRIP GGA, while a separate PC serial port must write RTCM to the configured EPSILON RTCM input port.",
                "RTCM 转发串口不能与 EPSILON 主串口相同。主串口用于读取真实 GNSS/FDILink 数据并生成 NTRIP GGA，另一条本机串口必须连接已配置的 EPSILON RTCM 输入口。");
        }
        return false;
    }

    if (config)
    {
        config->server = server;
        config->port = port.isEmpty() ? defaultRtkCasterPort() : port;
        config->username = username;
        config->password = password;
        config->mountpoint = mountpoint;
        config->outputPort = outputPort;
        config->baudrate = baudrate;
        config->timeoutMs = timeout;
        config->reconnectMs = reconnect;
        config->relayBack = usesFpgaPosition() ? 0 : 1;
        config->sendNmeaGga = hasEpsilonPosition;
        config->nmeaGgaCycleMs = kGgaSendCycleMs;
        config->nmeaLatitudeDeg = epsilonData.latitude_deg;
        config->nmeaLongitudeDeg = epsilonData.longitude_deg;
        config->nmeaHeightM = epsilonData.height_m;
    }

    QString ntripUrl;
    if (!username.isEmpty())
    {
        ntripUrl = QString("ntrip://%1:%2@%3:%4/%5")
            .arg(username)
            .arg(password)
            .arg(server)
            .arg(port.isEmpty() ? defaultRtkCasterPort() : port)
            .arg(mountpoint);
    }
    else
    {
        ntripUrl = QString("ntrip://%1:%2/%3")
            .arg(server)
            .arg(port.isEmpty() ? defaultRtkCasterPort() : port)
            .arg(mountpoint);
    }

    if (description)
    {
        if (requireOutputPort)
        {
            const QString serialUrl = QString("serial://%1:%2:8:n:1:off")
                .arg(outputPort)
                .arg(baudrate);
            const QString ggaSource = usesFpgaPosition()
                ? textFor("GGA source: EPSILON via FPGA", "GGA 来源: FPGA 中继的 EPSILON 定位")
                : hasEpsilonPosition
                ? textFor("GGA source: EPSILON main-port position [%1, %2, %3 m] at 1 Hz",
                          "GGA 来源: EPSILON 主串口定位 [%1, %2, %3 m]，1Hz")
                      .arg(QString::number(epsilonData.latitude_deg, 'f', 8),
                           QString::number(epsilonData.longitude_deg, 'f', 8),
                           QString::number(epsilonData.height_m, 'f', 3))
                : textFor("GGA source: output-port relay fallback; connect EPSILON main port first to generate GGA without reading from the RTCM port.",
                          "GGA 来源: 输出口回读兼容模式；请先连接 EPSILON 主串口，才能不依赖 RTCM 串口生成 GGA。");
            *description = textFor("Embedded RTK stream: %1 -> %2\n%3",
                                   "内嵌 RTK 流服务: %1 -> %2\n%3")
                .arg(ntripUrl, serialUrl)
                .arg(ggaSource);
        }
        else
        {
            *description = textFor(
                "NTRIP connection test: %1 -> local RTCM receiver\nGGA source: built-in simulated rover position at 1 Hz; no output serial port is required.",
                "NTRIP 连接测试: %1 -> 本地 RTCM 接收器\nGGA 来源: 内置模拟流动站位置，1Hz；不需要输出串口。")
                .arg(ntripUrl);
        }
    }

    return true;
}

void RtkConfigDialog::setTransportSupported(bool supported, const QString& reason)
{
    if (remote_fpga_ && transport_supported_ && !supported) {
        sky_ports_.clear();
        output_port_combo_->clear();
    }
    transport_supported_ = supported; transport_unavailable_reason_ = reason;
    if (!outputSupported()) {
        if (is_running_ || rtcm_starting_ || waiting_for_sky_) onStopClicked();
        stopGgaMonitor();
    }
    refreshPortCombos();
    updateButtonStates();
}

void RtkConfigDialog::updateButtonStates()
{
    const bool busy = isBackgroundTaskRunning();
    const bool usingCorrectionSink = static_cast<bool>(rtcm_correction_sink_);
    const bool fpga = rtcm_correction_sink_label_ == "FPGA";
    const bool canSelectOutput = !is_running_ && !waiting_for_sky_ && !busy && (remote_fpga_ || fpga || !usingCorrectionSink);
    baudrate_combo_->setEnabled(!remote_fpga_ || canSelectOutput);
    output_port_combo_->setEnabled(canSelectOutput && (remote_fpga_ || fpga || transport_supported_));
    start_btn_->setEnabled(outputSupported() && !is_running_ && !waiting_for_sky_ && !busy);
    start_btn_->setToolTip(outputSupported() ? QString() : transport_unavailable_reason_);
    stop_btn_->setEnabled(waiting_for_sky_ || (is_running_ && !busy));
    test_btn_->setEnabled(transport_supported_ && !is_running_ && !busy);
    apply_main_antenna_lever_btn_->setEnabled(transport_supported_ && !is_running_ && !busy);
    test_btn_->setToolTip(transport_unavailable_reason_);
    apply_main_antenna_lever_btn_->setToolTip(transport_unavailable_reason_);
    fetch_mountpoints_btn_->setEnabled(!busy);
    refresh_ports_btn_->setEnabled(canSelectOutput);
    auto_detect_ports_btn_->setEnabled(transport_supported_ && !busy && !usingCorrectionSink);
    // FPGA generates GGA from EPSILON telemetry without opening a PC serial port.
    gga_toggle_btn_->setEnabled(transport_supported_ && !busy &&
                                (!usingCorrectionSink || usesFpgaPosition()));
    if (!is_running_)
    {
        updateStreamStatusFields();
    }

    if (waiting_for_sky_)
    {
        setServiceStatus(textFor("Status: Waiting for Sky RTCM configuration", "状态：等待天空端确认 RTCM 配置"),
                         QStringLiteral("timer"), AppThemeColor::Warning);
    }
    else if (busy)
    {
        const QString busyText = fetch_mountpoints_in_progress_.load()
            ? textFor("Status: Fetching mountpoints", "状态: 正在获取挂载点")
            : port_detection_in_progress_.load()
                ? textFor("Status: Detecting serial ports", "状态: 正在识别串口")
            : lever_arm_apply_in_progress_
                ? textFor("Status: Applying EPSILON lever arm", "状态: 正在下发 EPSILON 杆臂")
            : textFor("Status: Running no-signal RTK test", "状态: 正在执行无信号 RTK 测试");
        setServiceStatus(busyText, QStringLiteral("timer"), AppThemeColor::Warning);
    }
    else if (is_running_)
    {
        setServiceStatus(textFor("Status: Running", "状态: 运行中"),
                         QStringLiteral("link"),
                         AppThemeColor::ToolbarGreen);
    }
    else
    {
        setServiceStatus(textFor("Status: Stopped", "状态: 已停止"),
                         QStringLiteral("circle-x"),
                         AppThemeColor::TextSecondary);
    }
}

void RtkConfigDialog::pollRtkServiceStatus()
{
    if (!rtk_service_)
    {
        return;
    }

    handleRtkServiceStatus(rtk_service_->stats());
}

void RtkConfigDialog::handleRtkServiceStatus(const RtkStreamStats& stats)
{
    const QString statusId = rtcm_correlation_id_;
    updateStreamStatusFields(&stats);
    const QString summaryLine = formatRtkStatusLine(
        stats,
        textFor("Streaming RTCM data", "正在转发 RTCM 数据"),
        is_english_);

    appendRawLogLine(summaryLine, statusId);
    if (rtcm_correlation_id_ != statusId) return;

    if (!stats.running && is_running_)
    {
        VaporView::LogContext stoppedContext{rtcm_correlation_id_, {}};
        if (recording_session_provider_) stoppedContext.sessionId = recording_session_provider_();
        is_running_ = false;
        if (rtk_status_timer_ && rtk_status_timer_->isActive())
        {
            rtk_status_timer_->stop();
        }
        emit rtkRunningChanged(false);
        if (rtcm_correlation_id_ == stoppedContext.correlationId) updateButtonStates();
        logRtcmLifecycle(QStringLiteral("rtcm_stream_unexpected_stop"), true, stats.message,
                         VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &stoppedContext);
        if (rtcm_correlation_id_ == stoppedContext.correlationId) rtcm_correlation_id_.clear();
        if (!stats.serialError.isEmpty())
        {
            const QString failure = textFor("%1 serial output stopped: %2", "%1 串口发送已停止：%2")
                                        .arg(stats.serialPort, stats.serialError);
            setServiceStatus(failure, QStringLiteral("circle"), AppThemeColor::Warning);
            appendLog(failure);
        }
        else appendLog(textFor("RTK service stopped unexpectedly", "RTK 服务已意外停止"));
        return;
    }

    if (is_running_)
    {
        if (!stats.serialPort.isEmpty())
        {
            setServiceStatus(textFor("%1: %2 bps in / %3 bps written", "%1：输入 %2 / 写入 %3 bps")
                                 .arg(stats.serialPort).arg(stats.inputBps).arg(stats.outputBps),
                             QStringLiteral("link"), AppThemeColor::ToolbarGreen);
            status_label_->setToolTip(textFor("Written: %1 B, pending: %2 B", "累计写入 %1 B，待发送 %2 B")
                                          .arg(stats.outputBytes).arg(stats.serialPendingBytes));
            return;
        }
        setServiceStatus(
            textFor("Status: Running (%1 bps in / %2 bps out)", "状态: 运行中 (%1 bps 输入 / %2 bps 输出)")
                .arg(stats.inputBps)
                .arg(stats.outputBps),
            QStringLiteral("link"),
            AppThemeColor::ToolbarGreen);
    }
}

void RtkConfigDialog::onRtkStatusTimer()
{
    if (rtk_service_ && rtk_service_->isRunning())
    {
        const VaporView::EpsilonData data = epsilon_data_provider_ ? epsilon_data_provider_() : VaporView::EpsilonData();
        const auto age = std::chrono::steady_clock::now() - data.timestamp;
        const bool fresh = age >= std::chrono::steady_clock::duration::zero() && age <= std::chrono::seconds(3);
        rtk_service_->updateNmeaPosition(isUsableEpsilonNmeaPosition(data, usesFpgaPosition()) && fresh,
                                        data.latitude_deg, data.longitude_deg, data.height_m);
    }
    pollRtkServiceStatus();
}

QString RtkConfigDialog::mainGgaSourceLabel() const
{
    return textFor("Epsilon generated", "Epsilon生成");
}

bool RtkConfigDialog::isMainGgaSourceSelected() const
{
    if (!gga_port_combo_)
    {
        return true;
    }

    const QVariant currentData = gga_port_combo_->currentData();
    if (currentData.toString() == QString::fromLatin1(kEpsilonMainGgaSourceKey))
    {
        return true;
    }

    const QString text = gga_port_combo_->currentText().trimmed();
    return text == QString::fromLatin1(kEpsilonMainGgaSourceKey) ||
        text == mainGgaSourceLabel() ||
        (text.contains(QStringLiteral("EPSILON"), Qt::CaseInsensitive) &&
         (text.contains(QStringLiteral("main"), Qt::CaseInsensitive) ||
          text.contains(QStringLiteral("主串口"), Qt::CaseInsensitive)));
}

QString RtkConfigDialog::savedGgaSourceValue() const
{
    return isMainGgaSourceSelected()
        ? QString::fromLatin1(kEpsilonMainGgaSourceKey)
        : ggaPortName();
}

void RtkConfigDialog::applySavedGgaSource(const QString& source)
{
    if (!gga_port_combo_)
    {
        return;
    }

    const QString trimmed = source.trimmed();
    if (rtcm_correction_sink_ || trimmed.isEmpty() ||
        trimmed == QString::fromLatin1(kEpsilonMainGgaSourceKey) ||
        trimmed == mainGgaSourceLabel() ||
        (trimmed.contains(QStringLiteral("EPSILON"), Qt::CaseInsensitive) &&
         (trimmed.contains(QStringLiteral("main"), Qt::CaseInsensitive) ||
          trimmed.contains(QStringLiteral("主串口"), Qt::CaseInsensitive))))
    {
        const int mainIndex = gga_port_combo_->findData(QString::fromLatin1(kEpsilonMainGgaSourceKey));
        gga_port_combo_->setCurrentIndex(mainIndex >= 0 ? mainIndex : 0);
        if (QLineEdit *edit = gga_port_combo_->lineEdit())
        {
            edit->setCursorPosition(0);
            edit->setSelection(0, 0);
        }
        return;
    }

    int portIndex = -1;
    for (int index = 0; index < gga_port_combo_->count(); ++index)
    {
        if (VaporView::serialPortNamesMatch(gga_port_combo_->itemText(index), trimmed))
        {
            portIndex = index;
            break;
        }
    }
    if (portIndex < 0 && VaporView::isRememberedSerialPort(trimmed))
    {
        portIndex = gga_port_combo_->count();
        gga_port_combo_->addItem(trimmed, trimmed);
        gga_port_combo_->setItemData(
            portIndex,
            true,
            VaporView::kSerialPortHistoryItemRole);
    }
    if (portIndex < 0)
    {
        portIndex = gga_port_combo_->findData(QString::fromLatin1(kEpsilonMainGgaSourceKey));
    }
    gga_port_combo_->setCurrentIndex(portIndex >= 0 ? portIndex : 0);
    if (QLineEdit *edit = gga_port_combo_->lineEdit())
    {
        edit->setCursorPosition(0);
        edit->setSelection(0, 0);
    }
}

QString RtkConfigDialog::ggaPortName() const
{
    if (!gga_port_combo_)
    {
        return QString();
    }

    return selectedSerialPortText(gga_port_combo_);
}

int RtkConfigDialog::currentGgaBaudrate() const
{
    return VaporView::serialBaudRateComboValue(baudrate_combo_).value_or(115200);
}

int RtkConfigDialog::currentOutputBaudrate() const
{
    return VaporView::serialBaudRateComboValue(baudrate_combo_).value_or(115200);
}

void RtkConfigDialog::updateGgaFrequency(double hz)
{
    if (!gga_frequency_label_)
    {
        return;
    }

    const QString rateText = QString::number(std::max(0.0, hz), 'f', 2);
    gga_frequency_label_->setText(QStringLiteral("%1 Hz").arg(rateText));
}

void RtkConfigDialog::appendGgaStatusLog(const QString& message, bool healthy, bool force)
{
    const QString statusMessage = message.trimmed();
    const bool changed = statusMessage != gga_status_message_ || healthy != gga_status_healthy_;
    gga_status_message_ = statusMessage;
    gga_status_healthy_ = healthy;
    if (healthy)
    {
        gga_waiting_reason_.clear();
        gga_waiting_since_ = std::chrono::steady_clock::time_point();
        gga_waiting_reminder_count_ = 0;
    }
    if ((!changed && !force) || statusMessage.isEmpty() || !gga_text_edit_)
    {
        return;
    }
    gga_last_status_log_time_ = std::chrono::steady_clock::now();

    QScrollBar *scrollBar = gga_text_edit_->verticalScrollBar();
    const bool stickToBottom = !scrollBar || scrollBar->value() >= (scrollBar->maximum() - 2);
    const int previousValue = scrollBar ? scrollBar->value() : 0;
    const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz"));
    const QColor statusColor = appThemeColor(
        healthy ? AppThemeColor::RtkHealthy : AppThemeColor::RtkWarning,
        isDarkThemePalette(gga_text_edit_->palette()));
    gga_text_edit_->append(QStringLiteral("<span style=\"color:%1; font-weight:600;\">[%2] %3</span>")
                               .arg(statusColor.name(QColor::HexRgb),
                                    timestamp.toHtmlEscaped(),
                                    statusMessage.toHtmlEscaped()));
    trimGgaDisplay();
    QTimer::singleShot(0, this, [this, stickToBottom, previousValue]() {
        if (!gga_text_edit_)
        {
            return;
        }

        QScrollBar *updatedScrollBar = gga_text_edit_->verticalScrollBar();
        if (!updatedScrollBar)
        {
            return;
        }

        updatedScrollBar->setValue(stickToBottom
            ? updatedScrollBar->maximum()
            : std::min(previousValue, updatedScrollBar->maximum()));
    });
}

void RtkConfigDialog::appendGgaWaitingLog(const QString& message)
{
    const QString statusMessage = message.trimmed();
    if (statusMessage.isEmpty())
    {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (statusMessage != gga_waiting_reason_)
    {
        gga_waiting_reason_ = statusMessage;
        gga_waiting_since_ = now;
        gga_waiting_reminder_count_ = 0;
        appendGgaStatusLog(statusMessage, false, true);
        return;
    }

    if (gga_last_status_log_time_.time_since_epoch().count() > 0)
    {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - gga_last_status_log_time_).count();
        if (elapsedMs < kGgaWaitingLogIntervalMs)
        {
            return;
        }
    }

    ++gga_waiting_reminder_count_;
    const auto waitingSeconds = std::max<long long>(
        kGgaWaitingLogIntervalMs / 1000,
        std::chrono::duration_cast<std::chrono::seconds>(now - gga_waiting_since_).count());
    QString waitingDetail = statusMessage;
    const QString statusPrefix = textFor(QStringLiteral("Status: "), QStringLiteral("状态: "));
    if (waitingDetail.startsWith(statusPrefix))
    {
        waitingDetail.remove(0, statusPrefix.size());
    }
    appendGgaStatusLog(
        textFor("Status: Reminder %1: no valid GGA for %2 s; %3",
                "状态: 第 %1 次提醒：已连续 %2 秒未收到有效 GGA；%3")
            .arg(gga_waiting_reminder_count_)
            .arg(waitingSeconds)
            .arg(waitingDetail),
        false,
        true);
}

void RtkConfigDialog::updateGgaMonitorButton()
{
    if (!gga_toggle_btn_)
    {
        return;
    }

    gga_toggle_btn_->setText(gga_monitor_enabled_
        ? textFor("Stop", "停止")
        : textFor("Read", "读取"));
    gga_toggle_btn_->setAccessibleName(gga_toggle_btn_->text());
}

void RtkConfigDialog::updateGgaMonitorText()
{
    if (!gga_port_info_label_)
    {
        return;
    }

    gga_port_info_label_->setText(textFor("GGA Source:", "GGA来源:"));

    if (gga_frequency_label_->text().isEmpty())
    {
        updateGgaFrequency(0.0);
    }
}

void RtkConfigDialog::startGgaMonitor()
{
    if (!transport_supported_) return;
    if (!gga_poll_timer_)
    {
        return;
    }

    gga_monitor_enabled_ = true;
    gga_buffer_.clear();
    gga_buffer_overflow_logged_ = false;
    gga_recent_intervals_sec_.clear();
    gga_has_sentence_time_ = false;
    gga_last_status_log_time_ = std::chrono::steady_clock::time_point();
    gga_waiting_reason_.clear();
    gga_waiting_since_ = std::chrono::steady_clock::time_point();
    gga_waiting_reminder_count_ = 0;
    gga_last_epsilon_sample_time_ = std::chrono::steady_clock::time_point();
    gga_last_epsilon_device_timestamp_us_ = 0;
    updateGgaFrequency(0.0);
    gga_status_message_.clear();
    updateGgaMonitorText();
    updateGgaMonitorButton();
    gga_last_open_attempt_ = std::chrono::steady_clock::time_point();
    if (!gga_poll_timer_->isActive())
    {
        gga_poll_timer_->start(ui_test_mode_ ? kGgaSendCycleMs : kGgaPollIntervalMs);
    }
    onGgaPollTimer();
}

void RtkConfigDialog::stopGgaMonitor()
{
    const bool wasEnabled = gga_monitor_enabled_;
    if (gga_poll_timer_ && gga_poll_timer_->isActive())
    {
        gga_poll_timer_->stop();
    }

    if (gga_serial_.isOpen())
    {
        gga_serial_.close();
    }

    gga_buffer_.clear();
    gga_buffer_overflow_logged_ = false;
    gga_recent_intervals_sec_.clear();
    gga_has_sentence_time_ = false;
    gga_last_status_log_time_ = std::chrono::steady_clock::time_point();
    gga_waiting_reason_.clear();
    gga_waiting_since_ = std::chrono::steady_clock::time_point();
    gga_waiting_reminder_count_ = 0;
    gga_last_epsilon_sample_time_ = std::chrono::steady_clock::time_point();
    gga_last_epsilon_device_timestamp_us_ = 0;
    gga_monitor_enabled_ = false;
    gga_status_message_.clear();
    updateGgaFrequency(0.0);
    updateGgaMonitorText();
    updateGgaMonitorButton();
    if (wasEnabled)
    {
        appendGgaStatusLog(
            textFor("Status: GGA reading stopped", "状态: 已停止读取 GGA"),
            false);
    }
}

bool RtkConfigDialog::tryOpenGgaPort()
{
    if (!gga_monitor_enabled_)
    {
        return false;
    }

    if (isMainGgaSourceSelected())
    {
        if (gga_serial_.isOpen())
        {
            gga_serial_.close();
        }
        return true;
    }

    if (gga_serial_.isOpen())
    {
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    if (gga_last_open_attempt_.time_since_epoch().count() > 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - gga_last_open_attempt_).count() < kGgaReconnectIntervalMs)
    {
        return false;
    }

    gga_last_open_attempt_ = now;
    const std::string port = ggaPortName().toStdString();
    if (port.empty())
    {
        appendGgaWaitingLog(textFor("Status: Please select a GGA source", "状态: 请选择 GGA 来源"));
        return false;
    }

    if (!gga_serial_.open(port, currentGgaBaudrate()))
    {
        appendGgaWaitingLog(
            textFor("Status: %1 unavailable, retrying...", "状态: %1 不可用，正在重试...").arg(ggaPortName()));
        return false;
    }

    gga_serial_.setNonBlocking(true);
    gga_buffer_.clear();
    gga_recent_intervals_sec_.clear();
    gga_has_sentence_time_ = false;
    updateGgaFrequency(0.0);
    appendGgaStatusLog(textFor("Status: Listening on %1", "状态: 正在监听 %1").arg(ggaPortName()), true);
    updateGgaMonitorText();
    return true;
}

void RtkConfigDialog::pollMainGgaSource()
{
    if (!gga_monitor_enabled_)
    {
        return;
    }

    if (!epsilon_data_provider_)
    {
        appendGgaWaitingLog(
            textFor("Status: EPSILON main-port source is not connected", "状态: EPSILON 主串口来源未接入"));
        return;
    }

    const VaporView::EpsilonData epsilonData = epsilon_data_provider_();
    const bool fpga = usesFpgaPosition();
    if (!isUsableEpsilonNmeaPosition(epsilonData, fpga))
    {
        appendGgaWaitingLog(fpga
            ? textFor("Status: Waiting for a fresh, valid EPSILON position via FPGA", "状态: 正在等待 FPGA 中继的有效 EPSILON 定位")
            : textFor("Status: Waiting for valid EPSILON main-port position", "状态: 正在等待有效的 EPSILON 主串口定位"));
        return;
    }

    const bool sameSample =
        epsilonData.timestamp == gga_last_epsilon_sample_time_ &&
        epsilonData.device_timestamp_us == gga_last_epsilon_device_timestamp_us_;
    if (sameSample && gga_has_sentence_time_)
    {
        return;
    }

    const QString sentence = buildEpsilonGgaSentence(epsilonData);
    if (sentence.isEmpty())
    {
        appendGgaWaitingLog(
            textFor("Status: Failed to build GGA from EPSILON position", "状态: EPSILON 定位无法组装 GGA"));
        return;
    }

    gga_last_epsilon_sample_time_ = epsilonData.timestamp;
    gga_last_epsilon_device_timestamp_us_ = epsilonData.device_timestamp_us;
    handleGgaSentence(sentence);
}

void RtkConfigDialog::onGgaToggleClicked()
{
    if (!transport_supported_) return;
    if (ui_test_mode_)
    {
        if (!gga_monitor_enabled_)
        {
            startGgaMonitor();
            appendLog(textFor("[界面测试] Simulated GGA monitor started", "[界面测试] 模拟 GGA 监控已启动"));
        }
        else
        {
            stopGgaMonitor();
            appendLog(textFor("[界面测试] Simulated GGA monitor stopped", "[界面测试] 模拟 GGA 监控已停止"));
        }
        return;
    }
    if (gga_monitor_enabled_)
    {
        stopGgaMonitor();
        return;
    }

    startGgaMonitor();
}

bool RtkConfigDialog::sendReceiverCommands(const QStringList& commands, QString *errorMessage)
{
    const QString outputPort = remote_fpga_ ? QString() : selectedOutputPort();
    if (outputPort.isEmpty())
    {
        if (errorMessage)
        {
            *errorMessage = textFor("Please select an RTK output port first.", "请先选择 RTK 输出串口。");
        }
        return false;
    }

    VaporView::SerialPort serial;
    if (!serial.open(outputPort.toStdString(), currentOutputBaudrate()))
    {
        if (errorMessage)
        {
            *errorMessage = textFor("Failed to open %1: %2", "打开 %1 失败: %2")
                .arg(outputPort, QString::fromStdString(serial.lastError()));
        }
        return false;
    }

    auto appendResponseLines = [this](const QByteArray &buffer) {
        const QList<QByteArray> lines = buffer.split('\n');
        bool logged = false;
        for (const QByteArray &rawLine : lines)
        {
            const QString line = QString::fromLatin1(rawLine).trimmed();
            if (line.isEmpty())
            {
                continue;
            }
            appendLog(QStringLiteral("[RTK 接收] %1").arg(line));
            logged = true;
        }
        if (!logged)
        {
            appendLog(textFor("[RTK 接收] No response (command may have been accepted)",
                              "[RTK 接收] 无返回（命令可能已被接受）"));
        }
    };

    for (const QString &command : commands)
    {
        const QString trimmedCommand = command.trimmed();
        if (trimmedCommand.isEmpty())
        {
            continue;
        }

        const QByteArray payload = (trimmedCommand + QStringLiteral("\r\n")).toLatin1();
        appendLog(QStringLiteral("[RTK 发送] %1").arg(trimmedCommand));
        const ssize_t written = serial.write(payload.constData(), static_cast<size_t>(payload.size()));
        if (written != payload.size())
        {
            if (errorMessage)
            {
                *errorMessage = textFor("Failed to send command: %1", "命令发送失败: %1").arg(trimmedCommand);
            }
            serial.close();
            return false;
        }

        serial.flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        QByteArray responseBuffer;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (std::chrono::steady_clock::now() < deadline)
        {
            char buffer[512];
            const ssize_t readBytes = serial.read(buffer, sizeof(buffer));
            if (readBytes > 0)
            {
                responseBuffer.append(buffer, static_cast<int>(readBytes));
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                continue;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        appendResponseLines(responseBuffer);
    }

    serial.close();
    return true;
}

QString RtkConfigDialog::mainAntennaLeverArmHelpText() const
{
    return textFor(
        QStringLiteral("Main antenna lever arm is the GNSS main antenna phase-center position in the EPSILON/IMU frame, used to compensate the offset between the antenna and IMU during GNSS/INS fusion.\n\n"
                       "Measure from the EPSILON module center to the GNSS main antenna phase center. Enter X/Y/Z in meters in the module frame: X forward, Y right, Z down. If the antenna is above the module, Z is negative.\n\n"
                       "Command sent to EPSILON main port: #fconfig -> #fantearm x y z -> #fsave -> #fdeconfig."),
        QStringLiteral("主天线杆臂是 GNSS 主天线相位中心在 EPSILON/IMU 模组坐标系下的位置，用来补偿天线与惯导不重合带来的 GNSS/INS 杆臂误差。\n\n"
                       "测量时从 EPSILON 模组中心量到 GNSS 主天线相位中心，分别填写 X/Y/Z，单位米；坐标系为模组坐标系：X 向前、Y 向右、Z 向下。天线在模组上方时，Z 为负值。\n\n"
                       "下发到 EPSILON 主串口的命令：#fconfig -> #fantearm x y z -> #fsave -> #fdeconfig。"));
}

void RtkConfigDialog::onMainAntennaLeverHelpClicked()
{
    if (main_antenna_lever_help_popup_ && main_antenna_lever_help_popup_->isVisible())
    {
        main_antenna_lever_help_popup_->hide();
        return;
    }

    if (!main_antenna_lever_help_popup_)
    {
        auto *popup = new VaporView::SingleLevelPopupMenu(this);
        popup->setObjectName(QStringLiteral("rtkLeverHelpPopup"));

        auto *content = new QWidget(popup);
        auto *contentLayout = new QVBoxLayout(content);
        contentLayout->setContentsMargins(scalePixels(8), scalePixels(8), scalePixels(8), scalePixels(8));
        contentLayout->setSpacing(0);
        main_antenna_lever_help_popup_label_ = new QLabel(content);
        main_antenna_lever_help_popup_label_->setObjectName(QStringLiteral("rtkLeverHelpPopupText"));
        main_antenna_lever_help_popup_label_->setWordWrap(true);
        main_antenna_lever_help_popup_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        contentLayout->addWidget(main_antenna_lever_help_popup_label_);
        auto *contentAction = new QWidgetAction(popup);
        contentAction->setDefaultWidget(content);
        popup->addAction(contentAction);
        main_antenna_lever_help_popup_ = popup;
    }

    main_antenna_lever_help_popup_->setCornerRadius(scalePixels(10));
    main_antenna_lever_help_popup_->setPanelPadding(scalePixels(12));
    main_antenna_lever_help_popup_->setShadowMargin(scalePixels(40));
    main_antenna_lever_help_popup_->setBottomShadowMargin(scalePixels(50));
    main_antenna_lever_help_popup_->setPanelContentWidth(scalePixels(456));
    main_antenna_lever_help_popup_label_->setStyleSheet(QStringLiteral(
        "QLabel#rtkLeverHelpPopupText {"
        " color: %1;"
        " background: transparent;"
        " border: none;"
        " padding: 0px;"
        "}")
        .arg(appThemeColorName(AppThemeColor::Text, isDarkThemeEnabled())));

    main_antenna_lever_help_popup_label_->setText(mainAntennaLeverArmHelpText());
    main_antenna_lever_help_popup_label_->setMinimumWidth(scalePixels(320));
    main_antenna_lever_help_popup_label_->setMaximumWidth(scalePixels(440));

    if (main_antenna_lever_help_btn_)
    {
        main_antenna_lever_help_popup_->popupFrom(
            main_antenna_lever_help_btn_, VaporView::SingleLevelPopupAnchor::Left, QPoint(0, scalePixels(4)));
    }
    else
    {
        main_antenna_lever_help_popup_->popup(mapToGlobal(rect().center()));
    }
}

bool RtkConfigDialog::parseMainAntennaLeverArm(double *x, double *y, double *z, QString *errorMessage) const
{
    auto parseValue = [this, errorMessage](const QLineEdit *edit, const QString& axis, double *value) {
        const QString original = edit ? edit->text().trimmed() : QString();
        if (original.isEmpty())
        {
            if (errorMessage)
            {
                *errorMessage = textFor("Enter %1 lever-arm value in meters. Use 0 if the offset is unknown.",
                                        "请输入 %1 方向杆臂值，单位米；未知可填 0。").arg(axis);
            }
            return false;
        }

        QString normalized = original;
        normalized.replace(QLatin1Char(','), QLatin1Char('.'));
        bool ok = false;
        double parsed = QLocale::c().toDouble(normalized, &ok);
        if (!ok)
        {
            parsed = normalized.toDouble(&ok);
        }

        if (!ok || !std::isfinite(parsed))
        {
            if (errorMessage)
            {
                *errorMessage = textFor("Invalid %1 lever-arm value: %2",
                                        "%1 方向杆臂值无效: %2").arg(axis, original);
            }
            return false;
        }

        *value = parsed;
        return true;
    };

    return parseValue(main_antenna_lever_x_edit_, QStringLiteral("X"), x) &&
        parseValue(main_antenna_lever_y_edit_, QStringLiteral("Y"), y) &&
        parseValue(main_antenna_lever_z_edit_, QStringLiteral("Z"), z);
}

void RtkConfigDialog::onApplyMainAntennaLeverArmClicked()
{
    if (!transport_supported_) return;
    if (is_running_)
    {
        QMessageBox::warning(
            this,
            textFor("RTK Running", "RTK 运行中"),
            textFor("Stop the RTK service before changing the EPSILON main antenna lever arm.",
                    "请先停止 RTK 服务，再修改 EPSILON 主天线杆臂。"));
        return;
    }

    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    QString errorMessage;
    if (!parseMainAntennaLeverArm(&x, &y, &z, &errorMessage))
    {
        QMessageBox::warning(
            this,
            textFor("Invalid Lever Arm", "杆臂无效"),
            errorMessage);
        return;
    }

    if (ui_test_mode_)
    {
        appendLog(textFor("[界面测试] Main antenna lever arm accepted in memory: X=%1, Y=%2, Z=%3 m",
                          "[界面测试] 主天线杆臂已在内存中应用：X=%1，Y=%2，Z=%3 m")
                      .arg(x, 0, 'f', 4).arg(y, 0, 'f', 4).arg(z, 0, 'f', 4));
        return;
    }

    if (!epsilon_main_antenna_lever_arm_applier_)
    {
        QMessageBox::warning(
            this,
            textFor("EPSILON Unavailable", "EPSILON 不可用"),
            textFor("EPSILON main-port command channel is not available. Open this dialog from the main window after selecting the EPSILON main port.",
                    "EPSILON 主串口命令通道不可用。请在主页面选择 EPSILON 主串口后再打开此配置。"));
        return;
    }

    const QString values = QStringLiteral("X=%1 m, Y=%2 m, Z=%3 m")
        .arg(QString::number(x, 'f', 4),
             QString::number(y, 'f', 4),
             QString::number(z, 'f', 4));
    const QString target = epsilon_main_port_.isEmpty()
        ? textFor("selected EPSILON main port", "已选择的 EPSILON 主串口")
        : QStringLiteral("%1 @ %2").arg(epsilon_main_port_).arg(epsilon_main_baudrate_);
    appendLog(textFor("Applying EPSILON main antenna lever arm via %1: %2",
                      "正在通过 %1 下发 EPSILON 主天线杆臂: %2").arg(target, values));

    lever_arm_apply_in_progress_ = true;
    updateButtonStates();

    QPointer<RtkConfigDialog> self(this);
    epsilon_main_antenna_lever_arm_applier_(
        x,
        y,
        z,
        [self, x, y, z, values](bool succeeded, const QString& resultError) {
            if (!self)
            {
                return;
            }
            QMetaObject::invokeMethod(self.data(), [self, x, y, z, values, succeeded, resultError]() {
                if (!self)
                {
                    return;
                }

                self->lever_arm_apply_in_progress_ = false;
                self->updateButtonStates();
                if (!succeeded)
                {
                    QMessageBox::warning(
                        self.data(),
                        self->textFor("Command Failed", "命令发送失败"),
                        resultError.isEmpty()
                            ? self->textFor("Failed to apply EPSILON main antenna lever arm.",
                                            "EPSILON 主天线杆臂下发失败。")
                            : resultError);
                    return;
                }

                self->saveSettings();
                self->appendLog(self->textFor("EPSILON main antenna lever arm updated: %1",
                                              "EPSILON 主天线杆臂已更新: %1").arg(values));
                QMessageBox::information(
                    self.data(),
                    self->textFor("Lever Arm Updated", "杆臂已更新"),
                    self->textFor("EPSILON has been sent: #fantearm %1 %2 %3",
                                  "已向 EPSILON 下发: #fantearm %1 %2 %3")
                        .arg(QString::number(x, 'f', 4),
                             QString::number(y, 'f', 4),
                             QString::number(z, 'f', 4)));
            }, Qt::QueuedConnection);
        });
}

void RtkConfigDialog::processGgaBuffer()
{
    while (true)
    {
        int newlineIndex = gga_buffer_.indexOf('\n');
        if (newlineIndex < 0)
        {
            break;
        }

        QString line = gga_buffer_.left(newlineIndex);
        gga_buffer_.remove(0, newlineIndex + 1);
        line = line.trimmed();
        if (line.isEmpty())
        {
            continue;
        }

        if (kGgaSentencePattern.match(line).hasMatch())
        {
            handleGgaSentence(line);
        }
    }
}

void RtkConfigDialog::handleGgaSentence(const QString& sentence)
{
    const auto now = std::chrono::steady_clock::now();
    if (gga_has_sentence_time_)
    {
        const double intervalSeconds =
            std::chrono::duration_cast<std::chrono::duration<double>>(now - gga_last_sentence_time_).count();
        if (intervalSeconds > 0.0)
        {
            gga_recent_intervals_sec_.push_back(intervalSeconds);
            while (gga_recent_intervals_sec_.size() > 20)
            {
                gga_recent_intervals_sec_.pop_front();
            }

            double total = 0.0;
            for (double value : gga_recent_intervals_sec_)
            {
                total += value;
            }

            if (!gga_recent_intervals_sec_.empty() && total > 0.0)
            {
                updateGgaFrequency(static_cast<double>(gga_recent_intervals_sec_.size()) / total);
            }
        }
    }
    else
    {
        updateGgaFrequency(0.0);
    }

    gga_has_sentence_time_ = true;
    gga_last_sentence_time_ = now;
    appendGgaStatusLog(!ui_test_mode_ && isMainGgaSourceSelected()
        ? textFor("Status: Generating GGA from EPSILON position", "状态: 正在使用 EPSILON 定位生成 GGA")
        : textFor("Status: Receiving GGA data", "状态: 正在接收 GGA 数据"), true);

    if (gga_text_edit_)
    {
        QScrollBar *scrollBar = gga_text_edit_->verticalScrollBar();
        const bool stickToBottom = !scrollBar || scrollBar->value() >= (scrollBar->maximum() - 2);
        const int previousValue = scrollBar ? scrollBar->value() : 0;
        const QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss.zzz");
        gga_text_edit_->append(QString("[%1] %2").arg(timestamp, sentence));
        trimGgaDisplay();
        QTimer::singleShot(0, this, [this, stickToBottom, previousValue]() {
            if (!gga_text_edit_)
            {
                return;
            }

            QScrollBar *updatedScrollBar = gga_text_edit_->verticalScrollBar();
            if (!updatedScrollBar)
            {
                return;
            }

            if (stickToBottom)
            {
                updatedScrollBar->setValue(updatedScrollBar->maximum());
            }
            else
            {
                updatedScrollBar->setValue(std::min(previousValue, updatedScrollBar->maximum()));
            }
        });
    }
}

void RtkConfigDialog::trimGgaDisplay()
{
    if (!gga_text_edit_)
    {
        return;
    }

    QTextDocument *document = gga_text_edit_->document();
    if (!document)
    {
        return;
    }

    while (document->blockCount() > kGgaMaxVisibleLines)
    {
        QTextBlock firstBlock = document->begin();
        if (!firstBlock.isValid())
        {
            break;
        }

        QTextCursor cursor(firstBlock);
        cursor.select(QTextCursor::BlockUnderCursor);
        cursor.removeSelectedText();
        cursor.deleteChar();
    }
}

void RtkConfigDialog::onGgaPollTimer()
{
    if (!gga_monitor_enabled_)
    {
        return;
    }

    if (ui_test_mode_)
    {
        handleGgaSentence(buildMockGgaSentence());
        return;
    }

    if (isMainGgaSourceSelected())
    {
        if (gga_serial_.isOpen())
        {
            gga_serial_.close();
        }
        pollMainGgaSource();
        if (gga_has_sentence_time_)
        {
            const auto now = std::chrono::steady_clock::now();
            const auto staleMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - gga_last_sentence_time_).count();
            if (staleMs > kGgaStaleTimeoutMs)
            {
                gga_recent_intervals_sec_.clear();
                updateGgaFrequency(0.0);
                appendGgaWaitingLog(gga_waiting_reason_.isEmpty()
                    ? textFor("Status: Waiting for next EPSILON position", "状态: 正在等待下一帧 EPSILON 定位")
                    : gga_waiting_reason_);
            }
        }
        return;
    }

    if (!tryOpenGgaPort())
    {
        if (!gga_waiting_reason_.isEmpty())
        {
            appendGgaWaitingLog(gga_waiting_reason_);
        }
        return;
    }

    char buffer[512];
    while (true)
    {
        const ssize_t bytesRead = gga_serial_.read(buffer, sizeof(buffer));
        if (bytesRead > 0)
        {
            gga_buffer_.append(QString::fromLatin1(buffer, static_cast<int>(bytesRead)));
            if (gga_buffer_.size() > kGgaMaxBufferBytes)
            {
                const qsizetype marker = std::max<qsizetype>(gga_buffer_.lastIndexOf('$'), gga_buffer_.lastIndexOf('!'));
                const qsizetype keepFrom = marker >= 0 && gga_buffer_.size() - marker <= kGgaMaxBufferBytes
                    ? marker
                    : std::max<qsizetype>(0, gga_buffer_.size() - kGgaMaxBufferBytes);
                gga_buffer_.remove(0, keepFrom);
                if (!gga_buffer_overflow_logged_)
                {
                    gga_buffer_overflow_logged_ = true;
                    VaporView::LogService::withCurrentInstance([](VaporView::LogService& logService) {
                        logService.publish(VaporView::LogLevel::Warning,
                                           QStringLiteral("RTK"),
                                           QStringLiteral("gga"),
                                           QStringLiteral("GGA 输入缓冲区超过上限，已丢弃未结束的前缀。"),
                                           {{QStringLiteral("event"), QStringLiteral("gga_input_buffer_overflow")},
                                            {QStringLiteral("reason_code"), QStringLiteral("GGA_INPUT_BUFFER_LIMIT")},
                                            {QStringLiteral("buffer_limit_bytes"), kGgaMaxBufferBytes}});
                    });
                }
            }
            processGgaBuffer();
            continue;
        }

        if (bytesRead < 0)
        {
            gga_serial_.close();
            updateGgaFrequency(0.0);
            appendGgaWaitingLog(
                textFor("Status: %1 read failed, reconnecting...", "状态: %1 读取失败，正在重连...").arg(ggaPortName()));
        }
        break;
    }

    if (!gga_serial_.isOpen())
    {
        return;
    }

    if (gga_has_sentence_time_)
    {
        const auto now = std::chrono::steady_clock::now();
        const auto staleMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - gga_last_sentence_time_).count();
        if (staleMs > kGgaStaleTimeoutMs)
        {
            gga_recent_intervals_sec_.clear();
            updateGgaFrequency(0.0);
            appendGgaWaitingLog(textFor("Status: Waiting for next GGA sentence", "状态: 正在等待下一条 GGA 语句"));
        }
    }
    else
    {
        appendGgaWaitingLog(textFor("Status: Waiting for next GGA sentence", "状态: 正在等待下一条 GGA 语句"));
    }
}

void RtkConfigDialog::refreshPortCombos()
{
    const bool usingCorrectionSink = static_cast<bool>(rtcm_correction_sink_);
    const bool fpga = usingCorrectionSink && rtcm_correction_sink_label_ == "FPGA";
    const QStringList ports = usingCorrectionSink && !fpga ? QStringList{} : getAvailablePorts();
    const int previousFpgaTarget = fpgaRtcmTarget();
    const QString currentOutput = output_port_combo_->currentData().typeId() == QMetaType::Int
        ? QString() : selectedSerialPortText(output_port_combo_);
    const QString currentGga = isMainGgaSourceSelected() ? QString() : ggaPortName();

    if (output_port_combo_)
    {
        const QSignalBlocker blocker(output_port_combo_);
        output_port_combo_->clear();
        output_port_combo_->lineEdit()->setReadOnly(usingCorrectionSink && !remote_fpga_);
        if (remote_fpga_)
        {
            output_port_combo_->addItem(textFor("-- Select --", "未选择"));
            for (const auto& port : sky_ports_) output_port_combo_->addItem(port, port);
            if (!currentOutput.isEmpty() && !sky_ports_.contains(currentOutput))
                output_port_combo_->addItem(currentOutput, currentOutput);
            output_port_combo_->setCurrentIndex(currentOutput.isEmpty() ? 0 : output_port_combo_->findText(currentOutput));
            output_port_combo_->setToolTip(textFor(
                "Remote FPGA: Ground downloads RTCM over NTRIP and sends it via telemetry to Sky. Sky writes it to EPSILON through this industrial PC serial port.",
                "远程 FPGA 模式：地面端联网拉取 NTRIP RTCM，经天地链路发给天空端，由天空端工控机通过所选串口写入 EPSILON。"));
            output_port_combo_->setAccessibleDescription(output_port_combo_->toolTip());
        }
        else if (usingCorrectionSink && !fpga)
        {
            const QString sinkLabel = rtcm_correction_sink_label_.isEmpty()
                ? QStringLiteral("Remote Sky")
                : rtcm_correction_sink_label_;
            const QString displayLabel = sinkLabel == QStringLiteral("Remote Sky")
                ? textFor("Remote Sky", "远程天空端") : sinkLabel;
            output_port_combo_->addItem(displayLabel, sinkLabel);
            output_port_combo_->setCurrentIndex(0);
            output_port_combo_->setEnabled(false);
            output_port_combo_->setToolTip(textFor(
                "Remote mode sends RTCM through the Sky link. Switch the source mode to Local to choose a PC serial port.",
                "当前为远程模式，RTCM 通过天地链路发送到天空端；切换到“本地”后才能选择本机串口。"));
            output_port_combo_->setAccessibleDescription(output_port_combo_->toolTip());
        }
        else
        {
            if (fpga)
            {
                output_port_combo_->addItem(QStringLiteral("FPGA MAIN (FDILink)"), 0);
                output_port_combo_->addItem(QStringLiteral("FPGA RS422 (RTCM)"), 1);
                output_port_combo_->setToolTip(textFor(
                    "FPGA MAIN uses FDILink. External RS422 and PC ports send raw RTCM to a free EPSILON RTCM input at the selected baud.",
                    "FPGA MAIN 使用 FDILink 封装。外接 RS422 和本机串口均发送原始 RTCM，请接到 EPSILON 空闲 RTCM 输入口并匹配波特率。"));
            }
            else
            {
                output_port_combo_->addItem(textFor("-- Select --", "未选择"));
                output_port_combo_->setToolTip(transport_unavailable_reason_);
            }
            output_port_combo_->setAccessibleDescription(output_port_combo_->toolTip());
            const int firstPort = output_port_combo_->count();
            for (const QString& port : ports)
            {
                output_port_combo_->addItem(port, port);
            }

            int selectedIndex = -1;
            for (int index = firstPort; index < output_port_combo_->count(); ++index)
            {
                if (VaporView::serialPortNamesMatch(output_port_combo_->itemText(index), currentOutput))
                {
                    selectedIndex = index;
                    break;
                }
            }
            if (selectedIndex < 0 && (VaporView::isRememberedSerialPort(currentOutput) ||
                                      (fpga && is_running_ && !currentOutput.isEmpty())))
            {
                selectedIndex = output_port_combo_->count();
                output_port_combo_->addItem(currentOutput, currentOutput);
                output_port_combo_->setItemData(
                    selectedIndex,
                    true,
                    VaporView::kSerialPortHistoryItemRole);
            }
            output_port_combo_->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : qMax(0, previousFpgaTarget));
        }
        updateOutputWidth();
    }

    if (gga_port_combo_)
    {
        const QSignalBlocker blocker(gga_port_combo_);
        gga_port_combo_->clear();
        gga_port_combo_->addItem(mainGgaSourceLabel(), QString::fromLatin1(kEpsilonMainGgaSourceKey));
        if (!usingCorrectionSink)
        {
            for (const QString& port : ports)
                gga_port_combo_->addItem(port, port);
            applySavedGgaSource(currentGga);
        }
        gga_port_combo_->setEnabled(!usingCorrectionSink);
    }
}

QStringList RtkConfigDialog::getAvailablePorts() const
{
    if (ui_test_mode_ || VaporView::settingsWritesSuspended())
    {
        return {QStringLiteral("UI-TEST-RTK"), QStringLiteral("UI-TEST-EPSILON")};
    }
    QStringList ports;
    const auto infos = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo& info : infos)
    {
#ifdef _WIN32
        ports.append(info.portName());
#else
        const QString path = info.systemLocation();
        ports.append(path.isEmpty() ? info.portName() : path);
#endif
    }

    ports.removeDuplicates();
    ports.sort();
    return ports;
}

void RtkConfigDialog::onRefreshPortsClicked()
{
    if (remote_fpga_) {
        const auto refresh = refresh_sky_ports_;
        if (refresh) refresh();
        return;
    }
    refreshPortCombos();
    updateButtonStates();
    appendLog(textFor("Ports refreshed: %1 found", "串口已刷新: 发现 %1 个").arg(getAvailablePorts().size()));
}

void RtkConfigDialog::onAutoDetectPortsClicked()
{
    if (remote_fpga_ || !transport_supported_) return;
    if (ui_test_mode_)
    {
        refreshPortCombos();
        applyDetectedOutputAndGgaPort(QStringLiteral("UI-TEST-RTK"), QStringLiteral("115200"));
        appendLog(textFor("[界面测试] Fixed RTK output port detected", "[界面测试] 已识别固定 RTK 测试串口"));
        return;
    }
    if (is_running_ || isBackgroundTaskRunning())
    {
        return;
    }

    if (port_detection_thread_.joinable())
    {
        port_detection_thread_.join();
    }

    refreshPortCombos();
    const QStringList portNames = getAvailablePorts();
    if (portNames.isEmpty())
    {
        appendLog(textFor("Auto detect stopped: no serial ports found.", "自动识别结束：当前没有发现可用串口。"));
        return;
    }

    const QStringList baudTexts = buildProbeBaudList(baudrate_combo_);
    port_detection_in_progress_.store(true);
    updateButtonStates();
    appendLog(textFor("Starting RTK output port auto detect...", "开始自动识别 RTK 输出串口..."));

    QPointer<RtkConfigDialog> self(this);
    const bool english = is_english_;
    port_detection_thread_ = std::thread([self, portNames, baudTexts, english]() {
        if (!self)
        {
            return;
        }

        auto queueLog = [self](const QString& message) {
            if (!self)
            {
                return;
            }
            QMetaObject::invokeMethod(self.data(), [self, message]() {
                if (self)
                {
                    self->appendLog(message);
                }
            }, Qt::QueuedConnection);
        };

        QString detectedPort;
        QString detectedBaud;
        for (const QString& portName : portNames)
        {
            if (!self || self->shutdown_requested_.load())
            {
                break;
            }

            queueLog(textForLanguage(english, "[Auto Detect] Probing GGA on %1...", "[自动识别] 正在探测 GGA: %1 ...").arg(portName));
            const auto probeResult = VaporView::probeSerialPortForHeader(
                portName,
                baudTexts,
                VaporView::SerialHeaderProbeKind::Gga);
            if (!probeResult.matched)
            {
                continue;
            }

            detectedPort = portName;
            detectedBaud = probeResult.baudText;
            queueLog(textForLanguage(english,
                                     "[Auto Detect] Identified GGA output on %1 @ %2",
                                     "[自动识别] 已识别 GGA 输出串口: %1 @ %2")
                         .arg(detectedPort, detectedBaud));
            break;
        }

        if (!self)
        {
            return;
        }

        QMetaObject::invokeMethod(self.data(), [self, detectedPort, detectedBaud]() {
            if (!self)
            {
                return;
            }

            self->port_detection_in_progress_.store(false);
            if (!detectedPort.isEmpty())
            {
                self->applyDetectedOutputAndGgaPort(detectedPort, detectedBaud);
            }
            else
            {
                self->appendLog(self->textFor("Auto detect finished: no GGA output port found.",
                                              "自动识别完成：未找到 GGA 输出串口。"));
            }
            self->updateButtonStates();
        }, Qt::QueuedConnection);
    });
}

void RtkConfigDialog::applyDetectedOutputAndGgaPort(const QString& portName, const QString& baudText)
{
    if (portName.isEmpty())
    {
        return;
    }

    VaporView::rememberSerialPort(portName);
    setPreferredOutputPortAndBaud(portName, baudText);
    if (gga_port_combo_)
    {
        applySavedGgaSource(QString::fromLatin1(kEpsilonMainGgaSourceKey));
    }

    const QString appliedBaud = !baudText.isEmpty() && baudrate_combo_
        ? baudText
        : (baudrate_combo_ ? baudrate_combo_->currentText() : QString());
    appendLog(textFor("Auto detect applied: output port set to %1 @ %2; GGA source remains EPSILON main port.",
                      "自动识别已应用：输出串口已设置为 %1 @ %2；GGA 来源保持 EPSILON 主串口。")
                  .arg(portName, appliedBaud));
}

void RtkConfigDialog::onFetchMountpointsClicked()
{
    if (isBackgroundTaskRunning())
    {
        return;
    }

    clearFactoryCredentialsForChangedEndpoint();
    const QString server = server_edit_->text().trimmed();
    const QString port = port_edit_->text().trimmed();
    const QString username = username_edit_->text().trimmed();
    const QString password = password_edit_->text();

    if (server.isEmpty() || port.isEmpty())
    {
        QMessageBox::warning(this, textFor("Error", "错误"), textFor("Please enter server address and port first.", "请先填写服务器地址和端口。"));
        return;
    }

    const bool uiTestMode = ui_test_mode_;
    appendLog((uiTestMode ? QStringLiteral("[界面测试] ") : QString()) +
        (uiTestMode
            ? textFor("Fetching the real mountpoint list from %1:%2...", "正在从 %1:%2 获取真实挂载点列表...")
            : textFor("Fetching mountpoint list from %1:%2...", "正在从 %1:%2 获取挂载点列表..."))
            .arg(server, port));
    if (fetch_mountpoints_thread_.joinable())
    {
        fetch_mountpoints_thread_.join();
    }

    fetch_mountpoints_in_progress_.store(true);
    updateButtonStates();

    QPointer<RtkConfigDialog> self(this);
    fetch_mountpoints_thread_ = std::thread([self, server, port, username, password, uiTestMode]() {
        MountpointFetchResult result;
        result.response = performRtkHttpGet(
            nullptr,
            buildRtkUrl(server, port),
            username,
            password,
            QStringLiteral("text/plain, */*"));

        if (!result.response.timedOut &&
            (result.response.error.isEmpty() || !result.response.body.trimmed().isEmpty()))
        {
            result.mountpoints = parseMountpoints(result.response.body);
        }

        if (!self)
        {
            return;
        }

        QObject *receiver = self.data();
        QMetaObject::invokeMethod(receiver, [self, result = std::move(result), uiTestMode]() mutable {
            if (!self)
            {
                return;
            }

            const auto appendModeLog = [self, uiTestMode](const QString& message) {
                self->appendLog((uiTestMode ? QStringLiteral("[界面测试] ") : QString()) + message);
            };

            self->fetch_mountpoints_in_progress_.store(false);
            self->updateButtonStates();

            const HttpResponse &response = result.response;
            if (response.timedOut || (!response.error.isEmpty() && response.body.trimmed().isEmpty()))
            {
                const QString errorText = response.timedOut
                    ? self->textFor("Request timed out", "请求超时")
                    : response.error;
                appendModeLog(self->textFor("Failed to fetch mountpoint list: %1", "获取挂载点列表失败: %1").arg(errorText));
                self->setServiceStatus(
                    uiTestMode
                        ? self->textFor("Status: Failed to fetch mountpoints (UI test)", "状态: 获取挂载点失败（界面测试）")
                        : self->textFor("Status: Failed to fetch mountpoints", "状态: 获取挂载点失败"),
                    QStringLiteral("triangle-alert"),
                    AppThemeColor::Warning);
                return;
            }

            if (result.mountpoints.isEmpty())
            {
                appendModeLog(self->textFor("No mountpoints found in sourcetable response.", "返回的源表中未找到挂载点。"));
                self->setServiceStatus(
                    uiTestMode
                        ? self->textFor("Status: No mountpoints found (UI test)", "状态: 未找到挂载点（界面测试）")
                        : self->textFor("Status: No mountpoints found", "状态: 未找到挂载点"),
                    QStringLiteral("triangle-alert"),
                    AppThemeColor::Warning);
                return;
            }

            const QString currentMountpoint = selectedMountpointText(self->mountpoint_combo_);
            const QString configuredMountpoint = savedMountpointCandidate(self->saved_mountpoint_);
            const QString desiredMountpoint = !currentMountpoint.isEmpty()
                ? currentMountpoint
                : configuredMountpoint;
            const bool retainMountpoint = result.mountpoints.contains(desiredMountpoint) ||
                isAutoMountpointText(desiredMountpoint);
            const QSignalBlocker blocker(self->mountpoint_combo_);
            self->mountpoint_combo_->clear();
            self->mountpoint_combo_->addItem(mountpointSelectLabel(self->is_english_),
                                             QString::fromLatin1(kMountpointSelectKey));
            self->mountpoint_combo_->addItems(result.mountpoints);
            if (retainMountpoint)
            {
                self->mountpoint_combo_->setCurrentText(desiredMountpoint);
            }
            else
            {
                self->mountpoint_combo_->setCurrentIndex(0);
                if (QLineEdit *edit = self->mountpoint_combo_->lineEdit())
                {
                    edit->setText(mountpointSelectLabel(self->is_english_));
                    edit->setCursorPosition(0);
                }
            }
            self->saved_mountpoint_ = selectedMountpointText(self->mountpoint_combo_);
            self->saveMountpointSetting(self->saved_mountpoint_);
            self->updateMountpointComboWidth();
            appendModeLog((uiTestMode
                ? self->textFor("Fetched %1 mountpoints from the real sourcetable.", "已从真实源表获取 %1 个挂载点。")
                : self->textFor("Fetched %1 mountpoints.", "已获取 %1 个挂载点。"))
                .arg(result.mountpoints.size()));
            appendModeLog(retainMountpoint
                ? self->textFor("Mountpoint dropdown updated; current: %1",
                                "挂载点下拉框已更新，当前: %1").arg(desiredMountpoint)
                : self->textFor("Mountpoint dropdown updated; please select one.",
                                "挂载点下拉框已更新，请选择一个挂载点。"));
            self->setServiceStatus(uiTestMode
                                   ? self->textFor("Status: Mountpoints loaded (UI test)", "状态: 挂载点已载入（界面测试）")
                                   : self->textFor("Status: Mountpoints loaded", "状态: 挂载点已载入"),
                                   QStringLiteral("check"),
                                   AppThemeColor::Success);
        }, Qt::QueuedConnection);
    });
}

void RtkConfigDialog::onStartClicked()
{
    if (!outputSupported() || is_running_ || rtcm_starting_ || waiting_for_sky_) return;
    if (!remote_fpga_) {
        startStream();
        return;
    }
    const auto baud = VaporView::serialBaudRateComboValue(baudrate_combo_);
    const QString port = selectedOutputPort();
    if (!baud || *baud <= 0 || port.isEmpty() || !apply_sky_port_) {
        appendLog(textFor("Select a Sky serial port and enter a positive baud rate.",
                          "请选择天空端工控机串口并输入正整数波特率。"));
        return;
    }
    QString validationError;
    if (!ui_test_mode_ && !buildRtkStreamConfig(nullptr, nullptr, &validationError, false)) {
        appendLog(validationError);
        return;
    }
    waiting_for_sky_ = true;
    const auto generation = ++sky_start_generation_;
    updateButtonStates();
    appendLog(textFor("Waiting for Sky to confirm the RTCM port...", "正在等待天空端确认 RTCM 串口配置…"));
    auto finish = [guard = QPointer<RtkConfigDialog>(this), generation](QString error) {
        if (!guard || !guard->waiting_for_sky_ || guard->sky_start_generation_ != generation) return;
        guard->waiting_for_sky_ = false;
        guard->updateButtonStates();
        if (!error.isEmpty()) {
            guard->appendLog(guard->textFor("Sky RTCM configuration failed: %1", "天空端 RTCM 配置失败：%1").arg(error));
            return;
        }
        guard->startStream();
    };
    QTimer::singleShot(32000, this, [this, finish] {
        finish(textFor("Sky confirmation timed out.", "等待天空端确认超时。"));
    });
    const auto apply = apply_sky_port_;
    apply(port, *baud, std::move(finish));
}

void RtkConfigDialog::startStream()
{
    QScopedValueRollback<bool> starting(rtcm_starting_, true);
    rtcm_start_cancelled_ = false;
    rtcm_cancel_session_id_.clear();
    rtcm_correlation_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString startingId = rtcm_correlation_id_;
    const auto cancelStart = [&]() {
        if (!rtcm_start_cancelled_) return false;
        if (rtk_service_ && rtk_service_->isRunning()) rtk_service_->stop();
        stopRtcmCorrectionSinkServer();
        const VaporView::LogContext cancelledContext{startingId, rtcm_cancel_session_id_};
        if (rtcm_correlation_id_ == startingId) rtcm_correlation_id_.clear();
        logRtcmLifecycle(QStringLiteral("rtcm_stream_start_cancelled"), false, {},
                         VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &cancelledContext);
        return true;
    };
    logRtcmLifecycle(QStringLiteral("rtcm_stream_start_requested"));
    if (cancelStart()) return;
    if (rtcm_correlation_id_ != startingId || is_running_) return;
    if (ui_test_mode_)
    {
        is_running_ = true;
        emit rtkRunningChanged(true);
        if (!is_running_ || rtcm_correlation_id_ != startingId) return;
        updateButtonStates();
        setServiceStatus(textFor("Status: Running (UI test)", "状态：运行中（界面测试）"),
                         QStringLiteral("check"), VaporView::AppThemeColor::Success);
        logRtcmLifecycle(QStringLiteral("rtcm_stream_started"));
        if (!is_running_ || rtcm_correlation_id_ != startingId) return;
        appendLog(textFor("[界面测试] Simulated RTK service started; no serial or network I/O",
                          "[界面测试] 模拟 RTK 服务已启动；无串口或网络访问"));
        return;
    }
    RtkStreamConfig config;
    QString description;
    QString validationError;
    const bool usingCorrectionSink = usesCorrectionSink();
    const bool valid = buildRtkStreamConfig(&config, &description, &validationError, !usingCorrectionSink);
    if (cancelStart()) return;
    if (!valid)
    {
        logRtcmLifecycle(QStringLiteral("rtcm_stream_start_failed"), true, validationError);
        if (cancelStart()) return;
        rtcm_correlation_id_.clear();
        QMessageBox::warning(this, textFor("Error", "错误"), validationError);
        return;
    }

    if (usingCorrectionSink)
    {
        QString sinkError;
        const bool sinkStarted = startRtcmCorrectionSinkServer(&config, &sinkError);
        if (cancelStart()) return;
        if (!sinkStarted)
        {
            logRtcmLifecycle(QStringLiteral("rtcm_stream_start_failed"), true, sinkError);
            if (cancelStart()) return;
            rtcm_correlation_id_.clear();
            QMessageBox::warning(this, textFor("Error", "错误"), sinkError);
            return;
        }
        description = remote_fpga_
            ? textFor("NTRIP -> telemetry -> Sky serial port %1 -> EPSILON", "NTRIP → 天地链路 → 天空端串口 %1 → EPSILON").arg(selectedOutputPort())
            : textFor("Embedded RTK stream: NTRIP -> Remote Sky RTCM sink (%1)",
                              "内嵌 RTK 流服务: NTRIP -> 天空端 RTCM 接收端（%1）")
            .arg(config.outputPort);
    }

    appendLog(textFor("Starting RTK service...", "正在启动 RTK 服务..."));
    if (cancelStart()) return;
    appendLog(description);
    if (cancelStart()) return;
    if (usesFpgaPosition())
    {
        appendLog(config.sendNmeaGga
            ? textFor("Generating NTRIP GGA from the FPGA EPSILON position.",
                      "正在使用 FPGA 中继的 EPSILON 定位生成 NTRIP GGA。")
            : textFor("Waiting for a fresh EPSILON fix via FPGA. GGA will start automatically when the position is valid.",
                      "正在等待 FPGA 中继的有效 EPSILON 定位，定位恢复后将自动发送 GGA。"));
    }
    else if (config.sendNmeaGga)
    {
        appendLog(textFor("NTRIP GGA will be generated from the EPSILON main-port position; RTCM is written only to the configured output port.",
                          "将使用 EPSILON 主串口定位生成 NTRIP GGA；RTCM 只写入配置的输出串口。"));
    }
    else
    {
        appendLog(textFor("No valid EPSILON main-port position is available, so RTK service keeps output-port GGA relay fallback.",
                          "当前没有可用的 EPSILON 主串口定位，RTK 服务保留输出口回读 GGA 的兼容模式。"));
    }
    if (cancelStart()) return;

    QString errorMessage;
    const bool serviceStarted = rtk_service_ && rtk_service_->start(config, &errorMessage);
    if (cancelStart()) return;
    if (serviceStarted)
    {
        is_running_ = true;
        emit rtkRunningChanged(true);
        if (!is_running_ || rtcm_correlation_id_ != startingId) return;
        updateButtonStates();
        if (rtk_status_timer_ && !rtk_status_timer_->isActive())
        {
            rtk_status_timer_->start();
        }
        pollRtkServiceStatus();
        if (!is_running_ || rtcm_correlation_id_ != startingId) return;
        logRtcmLifecycle(QStringLiteral("rtcm_stream_started"));
        if (!is_running_ || rtcm_correlation_id_ != startingId) return;
        appendLog(textFor("RTK service started successfully", "RTK 服务启动成功"));
    }
    else
    {
        stopRtcmCorrectionSinkServer();
        logRtcmLifecycle(QStringLiteral("rtcm_stream_start_failed"), true, errorMessage);
        if (cancelStart()) return;
        rtcm_correlation_id_.clear();
        appendLog(textFor("Failed to start RTK service: %1", "RTK 服务启动失败: %1")
            .arg(errorMessage.isEmpty() ? textFor("Unknown error", "未知错误") : errorMessage));
    }
}

void RtkConfigDialog::onStopClicked()
{
    if (waiting_for_sky_) {
        waiting_for_sky_ = false;
        updateButtonStates();
        appendLog(textFor("RTK startup cancelled.", "已取消启动 RTK。"));
        return;
    }
    if (rtcm_starting_ && !is_running_)
    {
        if (!rtcm_start_cancelled_)
        {
            rtcm_start_cancelled_ = true;
            if (recording_session_provider_) rtcm_cancel_session_id_ = recording_session_provider_();
        }
        return;
    }
    if (rtcm_stopping_) return;
    QScopedValueRollback<bool> stopping(rtcm_stopping_, true);
    if (ui_test_mode_)
    {
        if (is_running_)
        {
            VaporView::LogContext stoppedContext{rtcm_correlation_id_, {}};
            if (recording_session_provider_) stoppedContext.sessionId = recording_session_provider_();
            is_running_ = false;
            emit rtkRunningChanged(false);
            if (rtcm_correlation_id_ != stoppedContext.correlationId) {
                logRtcmLifecycle(QStringLiteral("rtcm_stream_stopped"), false, {},
                                 VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &stoppedContext);
                return;
            }
            updateButtonStates();
            setServiceStatus(textFor("Status: Stopped (UI test)", "状态：已停止（界面测试）"),
                             QStringLiteral("circle"), VaporView::AppThemeColor::TextMuted);
            logRtcmLifecycle(QStringLiteral("rtcm_stream_stopped"), false, {},
                             VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &stoppedContext);
            if (rtcm_correlation_id_ == stoppedContext.correlationId) rtcm_correlation_id_.clear();
            appendLog(textFor("[界面测试] Simulated RTK service stopped", "[界面测试] 模拟 RTK 服务已停止"));
        }
        return;
    }
    if (rtk_service_ && rtk_service_->isRunning())
    {
        VaporView::LogContext stoppedContext{rtcm_correlation_id_, {}};
        if (recording_session_provider_) stoppedContext.sessionId = recording_session_provider_();
        appendLog(textFor("Stopping RTK service...", "正在停止 RTK 服务..."));
        rtk_service_->stop();
        stopRtcmCorrectionSinkServer();
        if (rtk_status_timer_ && rtk_status_timer_->isActive())
        {
            rtk_status_timer_->stop();
        }
        is_running_ = false;
        emit rtkRunningChanged(false);
        if (rtcm_correlation_id_ != stoppedContext.correlationId) {
            logRtcmLifecycle(QStringLiteral("rtcm_stream_stopped"), false, {},
                             VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &stoppedContext);
            return;
        }
        updateButtonStates();
        logRtcmLifecycle(QStringLiteral("rtcm_stream_stopped"), false, {},
                         VAPORVIEW_LOG_FILE, VAPORVIEW_LOG_FUNCTION, VAPORVIEW_LOG_LINE, &stoppedContext);
        if (rtcm_correlation_id_ == stoppedContext.correlationId) rtcm_correlation_id_.clear();
        appendLog(textFor("RTK service stopped", "RTK 服务已停止"));
    }
}

void RtkConfigDialog::onTestClicked()
{
    if (!transport_supported_) return;
    if (isBackgroundTaskRunning())
    {
        return;
    }

    if (is_running_)
    {
        QMessageBox::information(this, textFor("Busy", "请先停止"),
            textFor("Stop the running RTK service before starting a no-signal test.", "请先停止当前 RTK 服务，再启动无信号测试。"));
        return;
    }

    RtkStreamConfig config;
    QString description;
    QString validationError;
    if (!buildRtkStreamConfig(&config, &description, &validationError, false))
    {
        QMessageBox::warning(this, textFor("Error", "错误"), validationError);
        return;
    }

    const bool uiTestMode = ui_test_mode_;
    if (uiTestMode && isUiTestCasterServerText(config.server))
    {
        const QString message = textFor(
            "Replace the UI-test placeholder with a real NTRIP server before testing the connection.",
            "请先将界面测试占位地址替换为真实 NTRIP 服务器，再测试连接。");
        appendLog(textFor("[界面测试] Real NTRIP validation was not started: %1",
                          "[界面测试] 未启动真实 NTRIP 验证：%1").arg(message));
        QMessageBox::warning(this, textFor("Invalid Server", "服务器无效"), message);
        return;
    }

    appendLog(uiTestMode
        ? textFor("[界面测试] Starting real NTRIP validation with the current sandbox configuration; RTCM output stays on a temporary local receiver.",
                  "[界面测试] 正在使用当前沙箱配置发起真实 NTRIP 验证；RTCM 输出仍使用本机临时接收器。")
        : textFor("Starting no-signal RTK test...", "正在启动无信号 RTK 测试..."));
    appendLog(uiTestMode ? QStringLiteral("[界面测试] %1").arg(description) : description);

    if (test_thread_.joinable())
    {
        test_thread_.join();
    }

    test_in_progress_.store(true);
    updateButtonStates();

    QPointer<RtkConfigDialog> self(this);
    const bool english = is_english_;
    test_thread_ = std::thread([self, config, english, uiTestMode]() mutable {
        auto queueLog = [self, uiTestMode](QString message) {
            if (!self)
            {
                return;
            }
            if (uiTestMode)
            {
                message.prepend(QStringLiteral("[界面测试] "));
            }
            QObject *receiver = self.data();
            QMetaObject::invokeMethod(receiver, [self, message]() {
                if (!self)
                {
                    return;
                }
                self->appendLog(message);
            }, Qt::QueuedConnection);
        };

        auto queueRawLog = [self, uiTestMode](QString message) {
            if (!self)
            {
                return;
            }
            if (uiTestMode)
            {
                message.prepend(QStringLiteral("[界面测试] "));
            }
            QObject *receiver = self.data();
            QMetaObject::invokeMethod(receiver, [self, message]() {
                if (!self)
                {
                    return;
                }
                self->appendRawLogLine(message);
            }, Qt::QueuedConnection);
        };

        NoSignalTestResult result;
        QTcpServer mockSerialServer;
        if (!mockSerialServer.listen(QHostAddress::LocalHost))
        {
            result.startError = mockSerialServer.errorString();
        }
        else
        {
            config.sendNmeaGga = true;
            config.relayBack = 0;
            config.nmeaGgaCycleMs = kGgaSendCycleMs;
            config.nmeaLatitudeDeg = 30.0;
            config.nmeaLongitudeDeg = 120.0;
            config.nmeaHeightM = 0.0;
            const bool useGeneratedGga = config.sendNmeaGga;
            config.outputMode = RtkStreamConfig::OutputMode::TcpClient;
            config.outputPathOverride = QStringLiteral("127.0.0.1:%1").arg(mockSerialServer.serverPort());
            queueLog(textForLanguage(english,
                                     "Using local RTCM receiver on 127.0.0.1:%1; no output serial port is required.",
                                     "正在使用 127.0.0.1:%1 的本地 RTCM 接收器；不需要输出串口。")
                .arg(mockSerialServer.serverPort()));
            if (useGeneratedGga)
            {
                queueLog(textForLanguage(english,
                                         "The test will send a built-in simulated GGA position (30.00000000, 120.00000000, 0.000 m) directly to NTRIP; loopback only receives RTCM.",
                                         "本次测试将把内置模拟 GGA 位置（30.00000000, 120.00000000, 0.000 m）直接发给 NTRIP；loopback 只接收 RTCM。"));
            }

            std::unique_ptr<RtkStreamService> testService = std::make_unique<RtkStreamService>();
            QString errorMessage;
            if (!testService->start(config, &errorMessage))
            {
                result.startError = errorMessage.isEmpty()
                    ? textForLanguage(english, "Unknown error", "未知错误")
                    : errorMessage;
            }
            else
            {
                QElapsedTimer timer;
                timer.start();
                RtkStreamStats finalStats;
                qint64 lastInjectMs = -1000;
                qint64 lastStatusLogMs = -1000;
                int rtcmResponseBursts = 0;
                bool loggedMockGgaTemplate = false;
                std::unique_ptr<QTcpSocket> mockSerialPeer;
                result.generatedGga = useGeneratedGga;

                while (!self->shutdown_requested_.load() && timer.elapsed() < 15000)
                {
                    finalStats = testService->stats();

                    if (!mockSerialPeer &&
                        (mockSerialServer.hasPendingConnections() || mockSerialServer.waitForNewConnection(100)))
                    {
                        mockSerialPeer.reset(mockSerialServer.nextPendingConnection());
                        if (mockSerialPeer)
                        {
                            queueLog(textForLanguage(english, "Mock serial loopback connected.", "模拟串口 loopback 已连接。"));
                        }
                    }

                    if (timer.elapsed() - lastStatusLogMs >= 1000)
                    {
                        queueRawLog(formatRtkStatusLine(
                            finalStats,
                            uiTestMode
                                ? textForLanguage(english, "Running real NTRIP validation", "正在执行真实 NTRIP 验证")
                                : textForLanguage(english, "Running no-signal RTK test", "正在执行无信号 RTK 测试"),
                            english));
                        lastStatusLogMs = timer.elapsed();
                    }

                    const QString messageLower = finalStats.message.toLower();
                    const bool stillConnecting =
                        messageLower.contains(QStringLiteral("connecting")) ||
                        messageLower.contains(QStringLiteral("disconnected"));
                    if (!result.linkReady && mockSerialPeer &&
                        mockSerialPeer->state() == QAbstractSocket::ConnectedState && !stillConnecting)
                    {
                        result.linkReady = true;
                        if (!useGeneratedGga)
                        {
                            const QString mockGga = buildMockGgaSentence();
                            queueLog(textForLanguage(english,
                                                     "Injecting GGA at 1 Hz: %1",
                                                     "已按 1Hz 频率注入 GGA 数据: %1")
                                .arg(mockGga));
                            loggedMockGgaTemplate = true;
                        }
                    }

                    if (mockSerialPeer)
                    {
                        if (mockSerialPeer->waitForReadyRead(20) || mockSerialPeer->bytesAvailable() > 0)
                        {
                            QByteArray rtcmData = mockSerialPeer->readAll();
                            while (mockSerialPeer->bytesAvailable() > 0)
                            {
                                rtcmData += mockSerialPeer->readAll();
                            }
                            if (!rtcmData.isEmpty())
                            {
                                result.receivedRtcmBytes += rtcmData.size();
                                ++rtcmResponseBursts;
                            }
                        }
                    }

                    if (!useGeneratedGga && result.linkReady && mockSerialPeer && timer.elapsed() - lastInjectMs >= 1000)
                    {
                        const QString mockGga = buildMockGgaSentence();
                        if (!loggedMockGgaTemplate)
                        {
                            queueLog(textForLanguage(english,
                                                     "Injecting GGA at 1 Hz: %1",
                                                     "已按 1Hz 频率注入 GGA 数据: %1")
                                .arg(mockGga));
                            loggedMockGgaTemplate = true;
                        }
                        QByteArray payload = mockGga.toLatin1();
                        payload += "\r\n";
                        const qint64 written = mockSerialPeer->write(payload);
                        if (written != payload.size() || !mockSerialPeer->waitForBytesWritten(500))
                        {
                            result.runtimeError = mockSerialPeer->errorString().isEmpty()
                                ? textForLanguage(english, "Unknown error", "未知错误")
                                : mockSerialPeer->errorString();
                            break;
                        }
                        lastInjectMs = timer.elapsed();
                    }

                    if (rtcmResponseBursts >= 8)
                    {
                        result.gotResponse = true;
                        break;
                    }

                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }

                finalStats = testService->stats();
                result.inputBytes = finalStats.inputBytes;
                result.outputBytes = finalStats.outputBytes;
                result.finalMessage = finalStats.message;
                result.cancelled = self->shutdown_requested_.load();
                testService->stop();
                if (mockSerialPeer)
                {
                    mockSerialPeer->disconnectFromHost();
                }
            }
        }

        if (!self)
        {
            return;
        }

        QObject *receiver = self.data();
        QMetaObject::invokeMethod(receiver, [self, result = std::move(result), uiTestMode]() mutable {
            if (!self)
            {
                return;
            }

            self->test_in_progress_.store(false);
            self->updateButtonStates();

            if (result.cancelled)
            {
                return;
            }

            if (!result.startError.isEmpty())
            {
                self->appendLog((uiTestMode ? QStringLiteral("[界面测试] ") : QString()) +
                    (uiTestMode
                        ? self->textFor("Real NTRIP validation failed to start: %1", "真实 NTRIP 验证启动失败: %1")
                        : self->textFor("No-signal RTK test failed to start: %1", "无信号 RTK 测试启动失败: %1"))
                        .arg(result.startError));
                if (!uiTestMode)
                {
                    QMessageBox::warning(
                        self,
                        self->textFor("Failed", "失败"),
                        self->textFor("Failed to start no-signal RTK test: %1", "无信号 RTK 测试启动失败: %1").arg(result.startError));
                }
                return;
            }

            if (result.gotResponse)
            {
                self->appendLog((uiTestMode ? QStringLiteral("[界面测试] ") : QString()) +
                    (uiTestMode
                        ? self->textFor("Real NTRIP validation succeeded: input %1 B, output %2 B, local receiver %3 B",
                                        "真实 NTRIP 验证成功: 输入 %1 B, 输出 %2 B, 本机临时接收 %3 B")
                        : self->textFor("Mock GGA RTK test succeeded: input %1 B, output %2 B, loopback %3 B",
                                        "模拟 GGA 测试成功: 输入 %1 B, 输出 %2 B, loopback %3 B"))
                        .arg(result.inputBytes)
                        .arg(result.outputBytes)
                        .arg(result.receivedRtcmBytes));
                if (!uiTestMode)
                {
                    QMessageBox::information(
                        self,
                        self->textFor("Success", "成功"),
                        self->textFor("Mock GGA test succeeded. RTCM data was received multiple times.", "模拟 GGA 测试成功，已多次收到 RTCM 返回数据。"));
                }
                return;
            }

            const QString detail = describeNoSignalTestFailure(result, self->is_english_);
            self->appendLog((uiTestMode ? QStringLiteral("[界面测试] ") : QString()) +
                (uiTestMode
                    ? self->textFor("Real NTRIP validation finished without RTCM response: %1", "真实 NTRIP 验证结束，未收到 RTCM 返回: %1")
                    : self->textFor("No-signal RTK test finished without RTCM response: %1", "无信号 RTK 测试结束，未收到 RTCM 返回: %1"))
                    .arg(detail));
            if (!uiTestMode)
            {
                QMessageBox::warning(
                    self,
                    self->textFor("No Response", "无返回"),
                    self->textFor("Mock GGA test did not receive RTCM data.\n%1", "模拟 GGA 测试未收到 RTCM 返回数据。\n%1")
                        .arg(detail));
            }
        }, Qt::QueuedConnection);
    });
}

void RtkConfigDialog::onClearLogClicked()
{
    log_text_edit_->clear();
}

void RtkConfigDialog::logRtcmLifecycle(const QString& event, bool failed, const QString& reason,
                                          const char *file, const char *function, int line, const VaporView::LogContext *captured)
{
    if ((captured ? captured->correlationId : rtcm_correlation_id_).isEmpty()) return;
    QVariantMap fields{{QStringLiteral("event"), event}, {QStringLiteral("simulated"), ui_test_mode_}};
    if (!reason.isEmpty()) fields.insert(QStringLiteral("reason"), reason);
    VaporView::LogContext context = captured ? *captured : VaporView::LogContext{rtcm_correlation_id_, {}};
    if (!captured && recording_session_provider_) context.sessionId = recording_session_provider_();
    VaporView::LogService::withCurrentInstance([&](VaporView::LogService& service) {
        service.publish(failed ? VaporView::LogLevel::Warning : VaporView::LogLevel::Info,
                        QStringLiteral("RTK"), QStringLiteral("rtcm.lifecycle"),
                        failed ? QStringLiteral("RTCM 转发操作失败或意外停止。")
                               : QStringLiteral("RTCM 转发操作状态已更新。"),
                        fields, context.correlationId, context.sessionId, file, function, line);
    });
}

void RtkConfigDialog::appendLog(const QString& message, const char *file, const char *function, int line)
{
    appendLog(message, VaporView::LogContext{}, file, function, line);
}

void RtkConfigDialog::appendLog(const QString& message, const VaporView::LogContext& context,
                                const char *file, const char *function, int line)
{
    VaporView::LogService::withCurrentInstance([&](VaporView::LogService& logService) {
        logService.publish(VaporView::LogLevel::Info,
                           QStringLiteral("RTK"),
                           QStringLiteral("service"),
                           QStringLiteral("RTK 服务状态已更新。"),
                           {{QStringLiteral("ui_visible"), true},
                             {QStringLiteral("ui_visibility"), QStringLiteral("details")},
                             {QStringLiteral("event"), QStringLiteral("rtk_service_log")},
                            {QStringLiteral("ui_message"), message}}, context.correlationId, context.sessionId, file, function, line);
    });
    if (!log_text_edit_) return;

    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");
    const QString formattedMessage = formatLogMessageBlock(message);
    if (formattedMessage.isEmpty())
    {
        return;
    }
    log_text_edit_->append(QString("[%1] %2").arg(timestamp, formattedMessage));

    QTextCursor cursor = log_text_edit_->textCursor();
    cursor.movePosition(QTextCursor::End);
    log_text_edit_->setTextCursor(cursor);
}

void RtkConfigDialog::appendRawLogLine(const QString& line)
{
    appendRawLogLine(line, {});
}

void RtkConfigDialog::appendRawLogLine(const QString& line, const QString& correlationId)
{
    if (line.isEmpty()) return;

    const QString sessionId = !correlationId.isEmpty() && recording_session_provider_
        ? recording_session_provider_() : QString();

    VaporView::LogService::withCurrentInstance([&](VaporView::LogService& logService) {
        logService.publish(VaporView::LogLevel::Debug,
                           QStringLiteral("RTK"),
                           QStringLiteral("service.raw"),
                           QStringLiteral("RTK 服务输出了原始诊断信息。"),
                           {{QStringLiteral("ui_visible"), true},
                             {QStringLiteral("ui_visibility"), QStringLiteral("hidden")},
                             {QStringLiteral("event"), QStringLiteral("rtk_service_raw_output")},
                            {QStringLiteral("external_raw_text"), line.trimmed()}}, correlationId, sessionId);
    });
    if (!log_text_edit_) return;

    log_text_edit_->append(line.trimmed());

    QTextCursor cursor = log_text_edit_->textCursor();
    cursor.movePosition(QTextCursor::End);
    log_text_edit_->setTextCursor(cursor);
}

bool RtkConfigDialog::isRunning() const
{
    return is_running_;
}

bool RtkConfigDialog::hasActiveExternalOperation() const
{
    return is_running_ || waiting_for_sky_ || gga_monitor_enabled_ || isBackgroundTaskRunning();
}

void RtkConfigDialog::setUiTestMode(bool enabled)
{
    if (ui_test_mode_ == enabled)
    {
        return;
    }
    if (!enabled && gga_monitor_enabled_)
    {
        stopGgaMonitor();
    }
    ui_test_mode_ = enabled;
    if (enabled)
    {
        const bool writesWereSuspended = VaporView::settingsWritesSuspended();
        if (!writesWereSuspended)
        {
            VaporView::setSettingsWritesSuspended(true);
        }
        loadSettings();
        if (!writesWereSuspended)
        {
            VaporView::setSettingsWritesSuspended(false);
        }
        refreshPortCombos();
        updateButtonStates();
        updateGgaMonitorButton();
        appendLog(textFor(
            "[界面测试] Real RTK configuration loaded as the sandbox baseline; changes made in UI Test Mode will not be written back",
            "[界面测试] 已载入真实 RTK 配置作为沙箱初始值；界面测试模式内的修改不会写回"));
    }
    else
    {
        is_running_ = false;
        loadSettings();
        refreshPortCombos();
        updateButtonStates();
        updateGgaMonitorButton();
    }
}
