#include "MapLanguage.h"
#include "shared/theme/PlotAxis.h"
#include "shared/theme/PlotSeriesRenderer.h"
#include "shared/WaterCalibrationUnits.h"
#include "map3d/Map3DWindow.h"
#include "shared/diagnostics/UiStallTracer.h"

#include "ground/widgets/CustomTitleBar.h"
#include "ground/widgets/DeviceEnabledCheckBox.h"

#include "Map3DDiagnosticsFormatter.h"

#include "ground/session/SessionTrajectoryRenderLoader.h"
#include "ground/calibration/RecordedConcentrations.h"
#include "ppk/SessionNavigationSource.h"
#include "ppk/PpkProcessor.h"
#include <QSignalBlocker>
#include <QStandardItemModel>
#include "shared/theme/AppTheme.h"
#include "shared/theme/SingleLevelPopupComboBox.h"
#include "shared/theme/SingleLevelPopupMenu.h"
#include "geo/TrajectoryQuality.h"
#include "Map3DRuntime.h"
#include "EoxSentinel2ImageLayer.h"
#include "OnlineMapResource.h"
#include "map3d/Map3DLoadTracker.h"
#include "map3d/OsgEarthViewWidget.h"
#include "map3d/MapResourceDialog.h"
#include "map3d/MapResourceManager.h"

#include <QAction>
#include <QApplication>
#include <QPointer>
#include <QDynamicPropertyChangeEvent>
#include <QAbstractButton>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHideEvent>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QPushButton>
#include <QTableWidget>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPromise>
#include <QScreen>
#include <QScrollArea>
#include <QToolTip>
#include <QPixmap>
#include <QSettings>
#include "shared/config/SettingsWriteBarrier.h"
#include <QSignalBlocker>
#include <QSlider>
#include <QShowEvent>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedLayout>
#include <QStatusBar>
#include <QTextLayout>
#include <QStringList>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QWidget>
#include <QWidgetAction>
#include <QWindow>
#include <QSvgRenderer>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace VaporView::Map3D {
namespace {

using Diagnostics::MapTraceBucket;
using Diagnostics::UiStallTracer;

void updateMapTraceBucket(const Map3DWindow& window)
{
    if (!UiStallTracer::isEnabled()) return;
    const auto bucket = !window.isVisible() || window.isMinimized() ? MapTraceBucket::MapClosed
        : window.isActiveWindow() ? MapTraceBucket::MapActive : MapTraceBucket::MapInactive;
    UiStallTracer::setMapBucket(bucket);
}

class MapSessionProgressDialog final : public QProgressDialog
{
public:
    explicit MapSessionProgressDialog(QWidget* parent) : QProgressDialog(parent)
    {
        setObjectName(QStringLiteral("map3DSessionProgress"));
        setRange(0, 100);
        setAutoClose(false);
        setAutoReset(false);
        setCancelButton(nullptr);
        setWindowModality(Qt::NonModal);
        setModal(false);
        setMinimumDuration(0);
        setMinimumWidth(360);
        setWindowTitle(mapText(QStringLiteral("加载 Session")));

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(22, 18, 22, 18);
        layout->setSpacing(14);
        auto* label = findChild<QLabel*>(QString(), Qt::FindDirectChildrenOnly);
        auto* bar = findChild<QProgressBar*>(QString(), Qt::FindDirectChildrenOnly);
        label->setObjectName(QStringLiteral("map3DSessionProgressLabel"));
        label->setWordWrap(true);
        bar->setObjectName(QStringLiteral("map3DSessionProgressBar"));
        bar->setMinimumHeight(14);
        bar->setTextVisible(true);
        layout->addWidget(label);
        layout->addWidget(bar);
        VaporView::installCustomTitleBar(this, false);
    }

    QSize sizeHint() const override { return QDialog::sizeHint(); }

protected:
    // The shared title-bar wrapper owns child geometry; QProgressDialog's
    // manual relayout otherwise moves the bar out of the content on theme changes.
    void resizeEvent(QResizeEvent* event) override { QDialog::resizeEvent(event); }
    void changeEvent(QEvent* event) override { QDialog::changeEvent(event); }
};

void applyMapSessionProgressStyle(QProgressDialog* dialog, bool dark)
{
    if (!dialog) return;
    const QColor panel = appThemeColor(dark ? AppThemeColor::Window : AppThemeColor::Surface, dark);
    QPalette palette = appThemePalette(dark);
    palette.setColor(QPalette::Window, panel);
    palette.setColor(QPalette::Base, panel);
    if (dialog->palette() != palette) dialog->setPalette(palette);
    dialog->setAutoFillBackground(true);
    if (auto* content = dialog->findChild<QWidget*>(QStringLiteral("customTitleBarContent")))
    {
        if (content->palette() != palette) content->setPalette(palette);
        content->setAutoFillBackground(true);
    }
    const QString style = applyAppThemeTokens(QStringLiteral(
        "QProgressDialog#map3DSessionProgress, QWidget#customTitleBarContent { background: %1; color: @vv-text; }"
        "QWidget#customTitleBarContent QLabel { background: transparent; color: @vv-text; font-size: 14px; }"
        "QWidget#customTitleBarContent QProgressBar { background: @vv-field-bg; border: 1px solid @vv-field-border; border-radius: 4px; min-height: 10px; text-align: center; color: @vv-text; }"
        "QWidget#customTitleBarContent QProgressBar::chunk { background: @vv-progress-chunk; border-radius: 3px; }"
        "QToolButton[customTitleBarButton=\"true\"] { background: transparent; border: none; padding: 0px; }"
        "QToolButton[customTitleBarButton=\"true\"]:hover, QToolButton[customTitleBarButton=\"true\"][titleBarHover=\"true\"] { background: @vv-title-hover; }"
        "QToolButton#windowCloseButton:hover, QToolButton#windowCloseButton[titleBarHover=\"true\"] { background: @vv-close-hover; }").arg(panel.name()), dark);
    if (dialog->styleSheet() != style) dialog->setStyleSheet(style);
}

void applyMapModeButtonStyle(QToolButton* button, bool dark)
{
    if (!button) return;
    const QString style = applyAppThemeTokens(QStringLiteral(
        "QToolButton#map3DModeButton { background: transparent; color: @vv-primary; border: 1px solid transparent; border-radius: 6px; padding: 0px 10px; font-size: 16px; }"
        "QToolButton#map3DModeButton:hover { background: @vv-title-hover; }"
        "QToolButton#map3DModeButton:pressed { background: @vv-primary-subtle-pressed; }"
        "QToolButton#map3DModeButton:disabled { background: transparent; color: @vv-text-disabled; }"), dark);
    if (button->styleSheet() != style) button->setStyleSheet(style);
}

class HeatPalettePreview final : public QWidget
{
public:
    explicit HeatPalettePreview(QWidget* parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("map3DHeatPalettePreview"));
        setAccessibleName(mapText(QStringLiteral("配色预览")));
        setFixedHeight(10);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void setHeatPalette(VaporView::Geo::HeatPalette palette)
    {
        palette_ = palette;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        QPainterPath clip;
        clip.addRoundedRect(rect(), 3, 3);
        painter.setClipPath(clip);
        for (int x = 0; x < width(); ++x)
        {
            const auto color = VaporView::Geo::heatPaletteColor(
                width() > 1 ? static_cast<double>(x) / (width() - 1) : 0.0, palette_);
            painter.setPen(QColor::fromRgbF(color.r, color.g, color.b, color.a));
            painter.drawLine(x, 0, x, height() - 1);
        }
    }

private:
    VaporView::Geo::HeatPalette palette_ = VaporView::Geo::HeatPalette::Candy;
};

QString liveText(const char* chinese, const char* english)
{
    return QString::fromUtf8(qApp->property("vaporViewEnglish").toBool() ? english : chinese);
}

class WaterProfilePlot final : public QWidget
{
public:
    explicit WaterProfilePlot(QWidget* parent) : QWidget(parent)
    {
        setObjectName(QStringLiteral("map3DWaterProfilePlot"));
        setMinimumHeight(180);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void display(const Map3DWaterProfileSnapshot& snapshot, int index)
    {
        points_.clear();
        const auto& channel = snapshot.channels[index];
        unbinned_ = channel.resolutionM == 0;
        if (unbinned_) {
            for (const auto& point : channel.rawPoints) {
                if (std::isfinite(point.heightM) && std::isfinite(point.concentration))
                    points_.append(QPointF(point.concentration, point.heightM));
            }
        } else {
            for (const auto& layer : channel.layers) {
                if (std::isfinite(layer.centerHeightM) && std::isfinite(layer.meanConcentration))
                    points_.append(QPointF(layer.meanConcentration, layer.centerHeightM));
            }
        }
        unit_ = index == 0 && !snapshot.inSituUnit.isEmpty() ? snapshot.inSituUnit : snapshot.unit;
        setAccessibleDescription(QStringLiteral("%1 · %2 m · n=%3 · %4")
            .arg(VaporView::WaterCalibrationUnits::opticalChannel(index, qApp->property("vaporViewEnglish").toBool())).arg(channel.resolutionM).arg(channel.totalSamples).arg(unit_));
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const bool dark = isDarkThemeEnabled();
        const QColor bg = appThemeColor(AppThemeColor::Surface, dark);
        const QColor border = appThemeColor(AppThemeColor::PlotBorder, dark);
        const QColor gridColor = appThemeColor(AppThemeColor::PlotGrid, dark);
        const QColor mutedText = appThemeColor(AppThemeColor::PlotMutedText, dark);
        const QColor labelText = appThemeColor(AppThemeColor::PlotText, dark);

        const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath framePath;
        framePath.addRoundedRect(frameRect, 8.0, 8.0);
        p.fillPath(framePath, bg);
        p.setPen(QPen(border, 1.0));
        p.drawPath(framePath);

        QFont tickFont = font();
        if (tickFont.pointSizeF() > 0.0)
            tickFont.setPointSizeF((std::max)(8.0, tickFont.pointSizeF() - 1.0));
        p.setFont(tickFont);

        if (points_.isEmpty()) {
            const QRectF emptyPlot = frameRect.adjusted(14, 14, -14, -14);
            p.setPen(QPen(gridColor, 1.0));
            for (int i = 1; i <= 3; ++i) {
                const qreal y = emptyPlot.top() + emptyPlot.height() * (i / 4.0);
                p.drawLine(QPointF(emptyPlot.left(), y), QPointF(emptyPlot.right(), y));
            }
            p.setFont(font());
            p.setPen(mutedText);
            p.drawText(frameRect.adjusted(12, 8, -12, -8), Qt::AlignCenter | Qt::TextWordWrap,
                       liveText("等待浓度与导航海拔", "Waiting for concentration and navigation altitude"));
            return;
        }
        double minX = points_.front().x(), maxX = minX, minY = points_.front().y(), maxY = minY;
        for (const auto& point : points_) {
            minX = (std::min)(minX, point.x());
            maxX = (std::max)(maxX, point.x());
            minY = (std::min)(minY, point.y());
            maxY = (std::max)(maxY, point.y());
        }
        if (maxY == minY) {
            const double pad = (std::max)(.5, std::abs(minY) * .01);
            const double limit = (std::numeric_limits<double>::max)();
            minY = (std::max)(-limit, minY - pad);
            maxY = (std::min)(limit, maxY + pad);
        }
        const QFontMetrics fm(tickFont);
        const int left = VaporView::PlotAxis::labelWidth(fm) + fm.horizontalAdvance(QStringLiteral(" m")) + 14;
        auto labels = VaporView::PlotAxis::ticks(minY, maxY, 2, fm, VaporView::PlotAxis::labelWidth(fm));
        const QRectF plot(left, 14, (std::max)(1.0, frameRect.width() - left - 14.0),
                          (std::max)(24.0, frameRect.height() - 44.0));

        // Horizontal and vertical guide grid lines.
        p.setPen(QPen(gridColor, 1.0));
        for (int i = 0; i <= 4; ++i) {
            const qreal y = plot.top() + plot.height() * (i / 4.0);
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        for (int i = 1; i <= 2; ++i) {
            const qreal x = plot.left() + plot.width() * (i / 3.0);
            p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }

        // Y-axis ticks (top / middle / bottom altitude).
        p.setPen(mutedText);
        setProperty("plotAreaLeft", plot.left());
        setProperty("yAxisTickLabels", labels);
        labels[0] += QStringLiteral(" m");
        for (int i = 0; i <= 2; ++i) {
            const qreal y = plot.top() + i * plot.height() / 2 - fm.height() / 2.;
            VaporView::PlotAxis::drawLabel(p, QRectF(4, y, left - 10, fm.height()), labels[i]);
        }

        // X-axis range caption.
        p.setPen(labelText);
        const QString domain = QStringLiteral("%1 – %2 %3").arg(VaporView::Geo::formatHeatValue(minX),
            VaporView::Geo::formatHeatValue(maxX), unit_).trimmed();
        p.drawText(QRectF(plot.left(), plot.bottom() + 6, plot.width(), 20), Qt::AlignCenter, domain);

        // Axes.
        p.setPen(QPen(border, 1.0));
        p.drawLine(plot.topLeft(), plot.bottomLeft());
        p.drawLine(plot.bottomLeft(), plot.bottomRight());

        const QColor color = appThemeColor(AppThemeColor::PlotSeriesWaveBlue, dark);
        QPolygonF profile;
        profile.reserve(points_.size());
        for (const auto& point : points_) {
            const double x = VaporView::PlotAxis::normalized(point.x(), minX, maxX);
            profile.append(QPointF(plot.left() + x * plot.width(),
                                   plot.bottom() - VaporView::PlotAxis::normalized(point.y(), minY, maxY) * plot.height()));
        }
        if (!unbinned_ && profile.size() >= 2) {
            QPainterPath fill;
            fill.moveTo(plot.left(), profile.first().y());
            for (const auto& pt : profile) fill.lineTo(pt);
            fill.lineTo(plot.left(), profile.last().y());
            fill.closeSubpath();
            QColor areaColor = color;
            areaColor.setAlpha(dark ? 42 : 28);
            p.fillPath(fill, areaColor);
            p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPolyline(profile);
        }
        p.setPen(QPen(bg, 1.0));
        p.setBrush(color);
        const qreal radius = unbinned_ ? 2.4 : 3.2;
        VaporView::PlotSeriesRenderer::drawScatter(p, profile.size(), plot, radius,
            [&](int i) { return profile.at(i); });
    }

private:
    bool unbinned_ = false;
    QPolygonF points_;
    QString unit_;
};

class MapOptionsMenu final : public QMenu
{
public:
    explicit MapOptionsMenu(QWidget* parent) : QMenu(parent)
    {
        setToolTipsVisible(false);
        setWindowFlag(Qt::FramelessWindowHint, true);
        setWindowFlag(Qt::NoDropShadowWindowHint, true);
        setAttribute(Qt::WA_TranslucentBackground);
    }
    void setCheckIcon(const QIcon& icon)
    {
        check_icon_ = icon;
        update();
    }
protected:
    void paintEvent(QPaintEvent* event) override
    {
        QMenu::paintEvent(event);
        QPainter painter(this);
        for (QAction* action : actions())
        {
            if (!action->isCheckable() || !action->isChecked() || !action->isVisible()) continue;
            const QRect item = actionGeometry(action);
            const QRect iconRect(item.left() + 10, item.center().y() - 8, 16, 16);
            check_icon_.paint(&painter, iconRect, Qt::AlignCenter,
                              action->isEnabled() ? QIcon::Normal : QIcon::Disabled);
        }
    }
    void showEvent(QShowEvent* event) override
    {
        QMenu::showEvent(event);
        auto* parentMenu = qobject_cast<QMenu*>(parentWidget());
        if (!parentMenu || !parentMenu->isVisible()) return;
        const QRect parentBounds = parentMenu->geometry();
        const QRect available = screen()->availableGeometry();
        const int right = parentBounds.right() + 1;
        const int left = parentBounds.left() - width();
        // Qt styles may overlap cascading menus; keep the parent's arrow visible.
        const int x = right + width() <= available.right() + 1 ? right : left;
        move(x, y());
    }

    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip || event->type() == QEvent::Leave
            || event->type() == QEvent::Hide)
        {
            QToolTip::hideText();
            if (event->type() == QEvent::ToolTip)
            {
                event->accept();
                return true;
            }
        }
        return QMenu::event(event);
    }
private:
    QIcon check_icon_;
};

constexpr qint64 kStatusUpdateIntervalMs = 200;
constexpr double kAutomaticSentinel2ImageryRangeM = 20000.0;
constexpr qint64 kSentinel2ProbeCooldownMs = 60000;
constexpr auto kDefaultStartupEarthRelative = "resources/maps/vaporview_default.earth";

QString heightSafetyNote()
{
    return mapText(QStringLiteral("高度基准仅用于显示；不用于离地高度或地形净空判断"));
}

QString heightReferenceLabel(VaporView::Geo::HeightReference reference)
{
    switch (reference)
    {
    case VaporView::Geo::HeightReference::Wgs84Ellipsoid:
        return mapText(QStringLiteral("WGS84 椭球高"));
    case VaporView::Geo::HeightReference::MeanSeaLevel:
        return QStringLiteral("MSL");
    case VaporView::Geo::HeightReference::Egm2008:
        return QStringLiteral("EGM2008");
    case VaporView::Geo::HeightReference::LocalNed:
        return mapText(QStringLiteral("本地 NED"));
    case VaporView::Geo::HeightReference::Unknown:
        return mapText(QStringLiteral("未知"));
    }
    return mapText(QStringLiteral("未知"));
}

QString fixQualityLabel(VaporView::Geo::FixQuality quality)
{
    switch (quality)
    {
    case VaporView::Geo::FixQuality::Fixed:
        return mapText(QStringLiteral("固定解"));
    case VaporView::Geo::FixQuality::Float:
        return mapText(QStringLiteral("浮点解"));
    case VaporView::Geo::FixQuality::Dgps:
        return QStringLiteral("DGPS");
    case VaporView::Geo::FixQuality::Single:
        return mapText(QStringLiteral("单点定位"));
    case VaporView::Geo::FixQuality::Invalid:
        return mapText(QStringLiteral("无效"));
    case VaporView::Geo::FixQuality::Unknown:
        return mapText(QStringLiteral("未知"));
    }
    return mapText(QStringLiteral("未知"));
}

QString attitudeSourceLabel(const VaporView::Geo::NavSample* sample)
{
    if (!sample)
    {
        return mapText(QStringLiteral("无"));
    }
    if (sample->hasQuaternion())
    {
        return mapText(QStringLiteral("四元数"));
    }
    if (std::isfinite(sample->rollDeg)
        || std::isfinite(sample->pitchDeg)
        || std::isfinite(sample->yawDeg))
    {
        return mapText(QStringLiteral("欧拉角"));
    }
    return mapText(QStringLiteral("无"));
}

bool isMap3DHeadlessTest()
{
    return qEnvironmentVariableIsSet("VAPORVIEW_MAP3D_HEADLESS_TEST");
}

QString availabilityLabel(bool available)
{
    return available ? mapText(QStringLiteral("可用")) : mapText(QStringLiteral("缺失"));
}

QString selectedDemLabel(const MapDataDiagnostics& diagnostics)
{
    if (!diagnostics.selectedDemLayerAvailable)
    {
        return mapText(QStringLiteral("无"));
    }
    if (diagnostics.selectedElevationSource.isEmpty())
    {
        return mapText(QStringLiteral("可用"));
    }
    return diagnostics.selectedElevationSource;
}

QString fileAvailabilityLabel(bool available, const QString& path)
{
    return QStringLiteral("%1 - %2")
        .arg(available ? mapText(QStringLiteral("可用")) : mapText(QStringLiteral("缺失")), path);
}

std::size_t layerIndex(Map3DLayer layer)
{
    return static_cast<std::size_t>(layer);
}

QString layerLabel(Map3DLayer layer)
{
    switch (layer)
    {
    case Map3DLayer::BaseMap:
        return mapText(QStringLiteral("基础地理底图"));
    case Map3DLayer::SatelliteImagery:
        return mapText(QStringLiteral("卫星遥感影像"));
    case Map3DLayer::DigitalElevation:
        return mapText(QStringLiteral("数字高程模型（DEM）"));
    case Map3DLayer::Hydrography:
        return mapText(QStringLiteral("水系"));
    case Map3DLayer::RoadNetwork:
        return mapText(QStringLiteral("道路网络"));
    case Map3DLayer::Buildings3D:
        return mapText(QStringLiteral("三维建筑模型"));
    case Map3DLayer::FlightElements:
        return mapText(QStringLiteral("飞行任务要素（轨迹与飞行器）"));
    case Map3DLayer::Count:
        break;
    }
    return {};
}

QString layerObjectName(Map3DLayer layer)
{
    switch (layer)
    {
    case Map3DLayer::BaseMap:
        return QStringLiteral("baseMap");
    case Map3DLayer::SatelliteImagery:
        return QStringLiteral("satelliteImagery");
    case Map3DLayer::DigitalElevation:
        return QStringLiteral("digitalElevation");
    case Map3DLayer::Hydrography:
        return QStringLiteral("hydrography");
    case Map3DLayer::RoadNetwork:
        return QStringLiteral("roadNetwork");
    case Map3DLayer::Buildings3D:
        return QStringLiteral("buildings3D");
    case Map3DLayer::FlightElements:
        return QStringLiteral("flightElements");
    case Map3DLayer::Count:
        break;
    }
    return {};
}

QString layerSettingKey(Map3DLayer layer)
{
    return QStringLiteral("layers/%1Visible").arg(layerObjectName(layer));
}

QString layerDescription(Map3DLayer layer)
{
    switch (layer)
    {
    case Map3DLayer::BaseMap:
        return mapText(QStringLiteral("全球基础地理参考与地表纹理"));
    case Map3DLayer::SatelliteImagery:
        return mapText(QStringLiteral("Sentinel-2、Landsat、航空影像或天地图卫星影像"));
    case Map3DLayer::DigitalElevation:
        return mapText(QStringLiteral("DEM 地形起伏与高程表面"));
    case Map3DLayer::Hydrography:
        return mapText(QStringLiteral("河流、湖泊及其他水体要素"));
    case Map3DLayer::RoadNetwork:
        return mapText(QStringLiteral("道路与交通网络要素"));
    case Map3DLayer::Buildings3D:
        return mapText(QStringLiteral("优先显示本地建筑，覆盖范围外放大到街区后按需加载 OpenFreeMap 建筑"));
    case Map3DLayer::FlightElements:
        return mapText(QStringLiteral("飞行轨迹、采样点与飞行器模型"));
    case Map3DLayer::Count:
        break;
    }
    return {};
}

int heatMetricComboIndex(VaporView::Geo::HeatMetric metric)
{
    return static_cast<int>(metric);
}

VaporView::Geo::HeatMetric heatMetricFromComboIndex(int index)
{
    return index >= 0 && index <= static_cast<int>(VaporView::Geo::HeatMetric::PathMeanWaterConcentration)
        ? static_cast<VaporView::Geo::HeatMetric>(index) : VaporView::Geo::HeatMetric::Peak;
}

int heatPaletteComboIndex(VaporView::Geo::HeatPalette palette)
{
    switch (palette)
    {
    case VaporView::Geo::HeatPalette::BlueRedFast:
        return 1;
    case VaporView::Geo::HeatPalette::SpectralReverse:
        return 2;
    case VaporView::Geo::HeatPalette::Candy:
    default:
        return 0;
    }
}

VaporView::Geo::HeatPalette heatPaletteFromComboIndex(int index)
{
    switch (index)
    {
    case 1:
        return VaporView::Geo::HeatPalette::BlueRedFast;
    case 2:
        return VaporView::Geo::HeatPalette::SpectralReverse;
    case 0:
    default:
        return VaporView::Geo::HeatPalette::Candy;
    }
}

VaporView::Geo::TrajectoryRenderSample renderSampleFromNavSample(
    const VaporView::Geo::NavSample& sample)
{
    VaporView::Geo::TrajectoryRenderSample renderSample;
    renderSample.navigation = sample;
    return renderSample;
}

QPixmap renderMap3DIconPixmap(const QByteArray& svgData, const QColor& color, qreal devicePixelRatio)
{
    QByteArray tinted = svgData;
    tinted.replace("currentColor", color.name(QColor::HexRgb).toUtf8());
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatio);
    const int physicalSize = static_cast<int>(std::ceil(32.0 * dpr));
    QPixmap pixmap(physicalSize, physicalSize);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);

    QSvgRenderer renderer(tinted);
    if (!renderer.isValid())
    {
        return {};
    }
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    renderer.render(&painter, QRectF(2.0, 2.0, 28.0, 28.0));
    return pixmap;
}

QIcon map3DIcon(const QString& iconName, const QColor& color)
{
    const QString iconPath = firstExistingMap3DFile(
        map3DRuntimeRootCandidates(),
        {QStringLiteral("resources/lucide/%1.svg").arg(iconName)});
    QFile iconFile(iconPath);
    if (!iconFile.open(QIODevice::ReadOnly))
    {
        return {};
    }

    const QByteArray svgData = iconFile.readAll();
    const QColor disabledColor = appThemeColor(AppThemeColor::ToolbarDisabled,
                                                isDarkThemeEnabled());
    QIcon icon;
    for (qreal dpr : {1.0, 1.25, 1.5, 2.0, 3.0})
    {
        icon.addPixmap(renderMap3DIconPixmap(svgData, color, dpr), QIcon::Normal);
        icon.addPixmap(renderMap3DIconPixmap(svgData, disabledColor, dpr), QIcon::Disabled);
    }
    return icon;
}

void applyMapModeButtonIcon(QToolButton* button, bool sessionTarget, bool dark)
{
    if (!button) return;
    button->setIcon(map3DIcon(sessionTarget ? QStringLiteral("route") : QStringLiteral("radar"),
                              appThemeColor(AppThemeColor::Primary, dark)));
}

using Detail::OnlineMapProvider;
using Detail::configuredOnlineMapResource;
using Detail::isOnlineMapResourceConfigured;

QString onlineMapProviderName(OnlineMapProvider provider)
{
    switch (provider)
    {
    case OnlineMapProvider::Tianditu: return mapText(QStringLiteral("天地图卫星"));
    case OnlineMapProvider::Esri: return QStringLiteral("Esri World Imagery");
    case OnlineMapProvider::Cesium: return QStringLiteral("Cesium World Terrain");
    }
    return {};
}

QString onlineMapImagerySource(OnlineMapProvider provider)
{
    return provider == OnlineMapProvider::Tianditu ? QStringLiteral("online:tianditu") : QStringLiteral("online:esri");
}

bool onlineMapResourceConfigured(OnlineMapProvider provider)
{
    return isOnlineMapResourceConfigured(provider, configuredOnlineMapResource(provider));
}

QSettings map3DSettings()
{
    return Detail::onlineMapSettings();
}

QString defaultSessionDataDirectory()
{
    return map3DProjectDataDirectory();
}

QString trajectorySampleDetailText(int sampleIndex, const VaporView::Geo::NavSample& sample)
{
    QStringList parts;
    parts << mapText(QStringLiteral("已选点 #%1")).arg(sampleIndex + 1);
    if (sample.hasLlh())
    {
        parts << mapText(QStringLiteral("纬度 %1")).arg(sample.latDeg, 0, 'f', 7)
              << mapText(QStringLiteral("经度 %1")).arg(sample.lonDeg, 0, 'f', 7)
              << mapText(QStringLiteral("高度 %1 m %2"))
                     .arg(sample.heightM, 0, 'f', 2)
                     .arg(heightReferenceLabel(sample.heightReference));
    }
    if (sample.hasEcef())
    {
        parts << QStringLiteral("ECEF %1, %2, %3 m")
                     .arg(sample.ecefXM, 0, 'f', 2)
                     .arg(sample.ecefYM, 0, 'f', 2)
                     .arg(sample.ecefZM, 0, 'f', 2);
    }
    parts << mapText(QStringLiteral("定位 %1")).arg(fixQualityLabel(sample.fixQuality));
    if (sample.satellites > 0)
    {
        parts << mapText(QStringLiteral("卫星数 %1")).arg(sample.satellites);
    }
    if (std::isfinite(sample.hdop))
    {
        parts << QStringLiteral("HDOP %1").arg(sample.hdop, 0, 'f', 2);
    }
    if (sample.recordTimestampUs > 0)
    {
        parts << mapText(QStringLiteral("记录时间 %1")).arg(sample.recordTimestampUs);
    }
    if (sample.deviceTimestampUs > 0)
    {
        parts << mapText(QStringLiteral("设备时间 %1")).arg(sample.deviceTimestampUs);
    }
    parts << mapText(QStringLiteral("姿态 %1")).arg(attitudeSourceLabel(&sample));
    return parts.join(QStringLiteral(" | "));
}

MapDataSelection selectionForCustomEarth(const MapDataSelection& discovered,
                                         const QString& earthFile,
                                         const QString& description,
                                         const QString& diagnosticMessage)
{
    MapDataSelection selection = discovered;
    selection.mode = MapDataMode::NaturalEarth;
    selection.earthFile = earthFile;
    selection.earthFilePath = earthFile;
    selection.description = description;

    MapDataDiagnostics& diagnostics = selection.diagnostics;
    diagnostics.earthFilePath = earthFile;
    diagnostics.selectedBaseMode = MapDataMode::NaturalEarth;
    diagnostics.selectedBaseModeLabel = MapDataManager::modeLabel(MapDataMode::NaturalEarth);
    diagnostics.selectedBaseModeKey = MapDataManager::modeKey(MapDataMode::NaturalEarth);
    diagnostics.selectedBaseEarthFilePath = earthFile;
    diagnostics.real3DLocalReady = false;
    diagnostics.real3DLocalEarthPath.clear();
    diagnostics.local3DTilesAvailable = false;
    diagnostics.local3DTilesTilesetValid = false;
    diagnostics.local3DTilesHasExternalUris = false;
    diagnostics.local3DTilesTilesetPath.clear();
    diagnostics.local3DTilesResourceCount = 0;
    diagnostics.local3DTilesResourceUris.clear();
    diagnostics.local3DTilesMissingResources.clear();
    diagnostics.local3DTilesExternalUris.clear();
    diagnostics.local3DTilesDiagnostics.clear();
    diagnostics.selectedDemLayerAvailable = false;
    diagnostics.selectedOsmLayersAvailable = false;
    diagnostics.selectedElevationSource.clear();
    diagnostics.selectedFullLocalEarthPath.clear();
    diagnostics.messages.push_back(diagnosticMessage);
    return selection;
}

MapDataSelection selectionForLightweightStartup(const MapDataSelection& discovered)
{
    // Keep the full scene's offline OSM fallback and its local imagery and buildings.
    if (discovered.mode == MapDataMode::FullLocalMap
        && discovered.diagnostics.selectedOsmLayersAvailable
        && QFileInfo(discovered.earthFile).isFile())
    {
        return discovered;
    }
    const QString defaultEarthFile = QDir::cleanPath(
        QDir(discovered.diagnostics.projectRoot)
            .absoluteFilePath(QString::fromLatin1(kDefaultStartupEarthRelative)));
    if (!QFileInfo(defaultEarthFile).isFile()
        || discovered.earthFile == defaultEarthFile
        || discovered.mode == MapDataMode::NaturalEarth
        || discovered.mode == MapDataMode::LocalGridOnly)
    {
        return discovered;
    }

    MapDataSelection selection = discovered;
    selection.mode = MapDataMode::NaturalEarth;
    selection.earthFile = defaultEarthFile;
    selection.earthFilePath = defaultEarthFile;
    selection.description = QStringLiteral(
        "Fast startup Natural Earth background; use Reload Best Local Map for DEM, OSM, and 3D buildings.");

    MapDataDiagnostics& diagnostics = selection.diagnostics;
    diagnostics.earthFilePath = defaultEarthFile;
    diagnostics.selectedBaseMode = MapDataMode::NaturalEarth;
    diagnostics.selectedBaseModeLabel = MapDataManager::modeLabel(MapDataMode::NaturalEarth);
    diagnostics.selectedBaseModeKey = MapDataManager::modeKey(MapDataMode::NaturalEarth);
    diagnostics.selectedBaseEarthFilePath = defaultEarthFile;
    diagnostics.selectedDemLayerAvailable = false;
    diagnostics.selectedOsmLayersAvailable = false;
    diagnostics.selectedElevationSource.clear();
    diagnostics.selectedFullLocalEarthPath.clear();
    diagnostics.messages.push_back(
        mapText(QStringLiteral("已使用轻量 Natural Earth 底图快速打开三维地图；选择“重载最佳本地地图”加载 DEM、OSM 和三维建筑资源。")));
    diagnostics.warnings.push_back(
        mapText(QStringLiteral("打开三维地图时不会自动加载大型本地地图资源。")));
    // Load available terrain without the heavier OSM/building layers.
    const bool copernicus = discovered.diagnostics.copernicusDemAvailable;
    const bool srtm = discovered.diagnostics.srtmDemAvailable;
    const QString terrainEarth = QDir(discovered.diagnostics.mapsRoot).filePath(
        copernicus ? QStringLiteral("vaporview_with_dem.earth") : QStringLiteral("vaporview_with_srtm.earth"));
    if ((copernicus || srtm) && QFileInfo(terrainEarth).isFile()) {
        selection.earthFile = selection.earthFilePath = terrainEarth;
        selection.mode = copernicus ? MapDataMode::NaturalEarthWithCopernicusDem : MapDataMode::NaturalEarthWithSrtm;
        selection.description = mapText(QStringLiteral("Natural Earth 底图及可用的本地 DEM 地形。"));
        diagnostics.earthFilePath = diagnostics.selectedBaseEarthFilePath = terrainEarth;
        diagnostics.selectedBaseMode = selection.mode;
        diagnostics.selectedBaseModeLabel = MapDataManager::modeLabel(selection.mode);
        diagnostics.selectedBaseModeKey = MapDataManager::modeKey(selection.mode);
        diagnostics.selectedDemLayerAvailable = true;
        diagnostics.selectedElevationSource = copernicus ? QStringLiteral("Copernicus DEM") : QStringLiteral("SRTM");
    }
    return selection;
}

void configureMenuRow(VaporView::SingleLevelPopupMenuRow* row, int minimumWidth = 250)
{
    if (!row)
    {
        return;
    }
    row->setTextAlignment(VaporView::SingleLevelPopupTextAlignment::Left);
    row->setHorizontalPadding(18, 14);
    row->setRowSpacing(6);
    row->setCheckSlotWidth(0);
    row->setRowHeight(34);
    row->setMinimumRowWidth(minimumWidth);
}

void configureLayerMenuRow(VaporView::SingleLevelPopupMenuRow* row)
{
    configureMenuRow(row, 300);
    if (row)
    {
        row->setCheckSlotWidth(18);
        row->setCloseOnClick(false);
    }
}

int sanitizeMaxVisibleSamples(int value)
{
    return std::clamp(value, 1000, 1000000);
}

int firstVisibleIndex(const std::vector<VaporView::Geo::NavSample>& samples, int maxVisibleSamples)
{
    return (std::max)(0, static_cast<int>(samples.size()) - sanitizeMaxVisibleSamples(maxVisibleSamples));
}

bool isVisibleJumpSample(const std::vector<VaporView::Geo::NavSample>& samples, int index)
{
    if (index <= 0)
    {
        return false;
    }
    return VaporView::Geo::isLikelyJump(samples[static_cast<std::size_t>(index - 1)],
                                        samples[static_cast<std::size_t>(index)]);
}

TrajectoryQualityStats qualityStatsForSamples(const std::vector<VaporView::Geo::NavSample>& samples,
                                              int maxVisibleSamples)
{
    TrajectoryQualityStats stats;
    for (int index = firstVisibleIndex(samples, maxVisibleSamples); index < static_cast<int>(samples.size()); ++index)
    {
        const VaporView::Geo::NavSample& sample = samples[static_cast<std::size_t>(index)];
        const bool usable = VaporView::Geo::isUsableForDisplay(sample);
        const bool jump = usable && isVisibleJumpSample(samples, index);
        if (!usable)
        {
            ++stats.invalidSamples;
            ++stats.markerSamples;
            continue;
        }
        if (jump)
        {
            ++stats.jumpSamples;
            ++stats.markerSamples;
            continue;
        }

        ++stats.lineSamples;
        switch (sample.fixQuality)
        {
        case VaporView::Geo::FixQuality::Fixed:
            ++stats.fixedSamples;
            break;
        case VaporView::Geo::FixQuality::Float:
            ++stats.floatSamples;
            break;
        case VaporView::Geo::FixQuality::Dgps:
            ++stats.dgpsSamples;
            break;
        case VaporView::Geo::FixQuality::Single:
            ++stats.singleSamples;
            break;
        case VaporView::Geo::FixQuality::Invalid:
            ++stats.invalidSamples;
            ++stats.markerSamples;
            --stats.lineSamples;
            break;
        case VaporView::Geo::FixQuality::Unknown:
            ++stats.unknownSamples;
            break;
        }
    }
    return stats;
}

QString replayStateLabel(const VaporView::Geo::TrajectoryReplay& replay)
{
    if (!replay.hasSamples())
    {
        return mapText(QStringLiteral("未加载"));
    }
    if (replay.isPlaying())
    {
        return mapText(QStringLiteral("播放中"));
    }
    if (replay.currentIndex() <= 0)
    {
        return mapText(QStringLiteral("已停止"));
    }
    return mapText(QStringLiteral("已暂停"));
}

class MapLoadingProgressBubble final : public QFrame {
public:
    explicit MapLoadingProgressBubble(QWidget* parent = nullptr)
        : QFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const bool dark = VaporView::isDarkThemeEnabled();
        const QColor bg = VaporView::appThemeColor(VaporView::AppThemeColor::SurfaceRaised, dark);
        const QColor border = VaporView::appThemeColor(VaporView::AppThemeColor::BorderStrong, dark);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75), 10.0, 10.0);
        painter.fillPath(path, bg);
        painter.setPen(QPen(border, 1.0));
        painter.drawPath(path);
    }
};

class MapStatusMessage final : public QLabel {
public:
    explicit MapStatusMessage(QWidget* parent) : QLabel(parent)
    {
        setObjectName(QStringLiteral("map3DStatusMessage"));
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setMinimumWidth(120);
    }

    void setMessage(const QString& message)
    {
        message_ = message;
        setAccessibleName(message);
        reflow();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        if (event->size().width() != event->oldSize().width()) reflow();
    }

    void changeEvent(QEvent* event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange) reflow();
    }

private:
    void reflow()
    {
        if (message_.isEmpty()) {
            clear();
            return;
        }
        QStringList lines;
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        for (const QString& paragraph : message_.split(QLatin1Char('\n'))) {
            QTextLayout layout(paragraph, font());
            layout.setTextOption(option);
            layout.beginLayout();
            for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
                line.setLineWidth(contentsRect().width());
                lines << paragraph.mid(line.textStart(), line.textLength());
            }
            layout.endLayout();
        }
        setText(lines.join(QLatin1Char('\n')));
    }

    QString message_;
};

class MapNoticeBubbleLabel final : public QLabel {
public:
    explicit MapNoticeBubbleLabel(QWidget* parent = nullptr)
        : QLabel(parent)
    {
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const bool dark = VaporView::isDarkThemeEnabled();
        QColor bg = VaporView::appThemeColor(VaporView::AppThemeColor::TooltipBackground, dark);
        bg.setAlpha(238);
        QColor border = VaporView::appThemeColor(VaporView::AppThemeColor::BorderStrong, dark);
        border.setAlpha(210);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75), 8.0, 8.0);
        painter.fillPath(path, bg);
        painter.setPen(QPen(border, 1.0));
        painter.drawPath(path);
        QLabel::paintEvent(event);
    }
};

} // namespace

class MapLiveDataPanel final : public QFrame
{
public:
    explicit MapLiveDataPanel(Map3DWindow* window) : QFrame(window)
    {
        setObjectName(QStringLiteral("map3DLiveDataSidePanel"));
        setAutoFillBackground(true);
        setMinimumWidth(292);
        setMaximumWidth(480);

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(6, 8, 8, 8);
        layout->setSpacing(0);

        auto* scroll = new QScrollArea(this);
        scroll->setObjectName(QStringLiteral("map3DLiveDataScroll"));
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidgetResizable(true);
        scroll->viewport()->setObjectName(QStringLiteral("map3DLiveDataScrollViewport"));
        layout->addWidget(scroll);

        auto* content = new QWidget(scroll);
        content->setObjectName(QStringLiteral("map3DLiveDataScrollContent"));
        content->setAutoFillBackground(true);
        auto* rows = new QVBoxLayout(content);
        rows->setContentsMargins(0, 0, 2, 0);
        rows->setSpacing(8);
        scroll->setWidget(content);

        session_ = new QLabel(content);
        session_->setObjectName(QStringLiteral("map3DSessionBanner"));
        session_->setWordWrap(true);
        session_->setTextFormat(Qt::PlainText);
        rows->addWidget(session_);

        // Card 1: Current live telemetry readings (2-col hero water KPIs + position + 2x2 ambient grid).
        auto* readingsCard = new QFrame(content);
        readingsCard->setObjectName(QStringLiteral("map3DLiveReadingsCard"));
        readingsCard->setProperty("mapSectionCard", true);
        auto* readingsCardLayout = new QVBoxLayout(readingsCard);
        readingsCardLayout->setContentsMargins(0, 0, 0, 0);
        readingsCardLayout->setSpacing(0);

        auto* readingsHeader = new QWidget(readingsCard);
        readingsHeader->setObjectName(QStringLiteral("map3DLiveReadingsHeader"));
        readingsHeader->setProperty("mapCardHeader", true);
        auto* readingsHeaderLayout = new QHBoxLayout(readingsHeader);
        readingsHeaderLayout->setContentsMargins(10, 7, 10, 7);
        readingsHeaderLayout->setSpacing(6);
        readings_icon_ = new QLabel(readingsHeader);
        readings_icon_->setObjectName(QStringLiteral("map3DLiveReadingsIcon"));
        readings_icon_->setFixedSize(16, 16);
        readingsHeaderLayout->addWidget(readings_icon_);
        heading_ = new QLabel(readingsHeader);
        heading_->setObjectName(QStringLiteral("map3DLiveDataHeading"));
        heading_->setTextFormat(Qt::RichText);
        readingsHeaderLayout->addWidget(heading_, 1);
        readingsCardLayout->addWidget(readingsHeader);

        auto* readingsBody = new QWidget(readingsCard);
        readingsBody->setObjectName(QStringLiteral("map3DLiveReadingsBody"));
        auto* readingsBodyLayout = new QVBoxLayout(readingsBody);
        readingsBodyLayout->setContentsMargins(8, 8, 8, 8);
        readingsBodyLayout->setSpacing(6);

        const auto makeMetricTile = [](QWidget* parent, const char* labelName, const char* tileKind, QLabel*& outLabel) {
            auto* tile = new QFrame(parent);
            tile->setProperty("mapMetricTile", QString::fromLatin1(tileKind));
            auto* tileLayout = new QVBoxLayout(tile);
            tileLayout->setContentsMargins(7, 6, 7, 6);
            tileLayout->setSpacing(0);
            outLabel = new QLabel(tile);
            outLabel->setObjectName(QString::fromLatin1(labelName));
            outLabel->setWordWrap(true);
            outLabel->setTextFormat(Qt::RichText);
            outLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            tileLayout->addWidget(outLabel);
            return tile;
        };

        auto* waterRow = new QHBoxLayout;
        waterRow->setContentsMargins(0, 0, 0, 0);
        waterRow->setSpacing(6);
        waterRow->addWidget(makeMetricTile(readingsBody, "map3DLiveColumnWater", "hero", column_), 1);
        waterRow->addWidget(makeMetricTile(readingsBody, "map3DLiveInSituWater", "hero", inSitu_), 1);
        readingsBodyLayout->addLayout(waterRow);

        readingsBodyLayout->addWidget(makeMetricTile(readingsBody, "map3DLivePosition", "wide", position_));

        auto* ambientGrid = new QGridLayout;
        ambientGrid->setContentsMargins(0, 0, 0, 0);
        ambientGrid->setHorizontalSpacing(6);
        ambientGrid->setVerticalSpacing(6);
        ambientGrid->addWidget(makeMetricTile(readingsBody, "map3DLiveTemperature", "cell", temperature_), 0, 0);
        ambientGrid->addWidget(makeMetricTile(readingsBody, "map3DLiveHumidity", "cell", humidity_), 0, 1);
        ambientGrid->addWidget(makeMetricTile(readingsBody, "map3DLivePressure", "cell", pressure_), 1, 0);
        ambientGrid->addWidget(makeMetricTile(readingsBody, "map3DLiveLidar", "cell", lidar_), 1, 1);
        ambientGrid->setColumnStretch(0, 1);
        ambientGrid->setColumnStretch(1, 1);
        readingsBodyLayout->addLayout(ambientGrid);

        readingsCardLayout->addWidget(readingsBody);
        rows->addWidget(readingsCard, 0);

        // Card 2: Accumulated water profile (expands to fill all remaining vertical space).
        auto* profileCard = new QFrame(content);
        profileCard->setObjectName(QStringLiteral("map3DProfileCard"));
        profileCard->setProperty("mapSectionCard", true);
        profileCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        auto* profileCardLayout = new QVBoxLayout(profileCard);
        profileCardLayout->setContentsMargins(0, 0, 0, 0);
        profileCardLayout->setSpacing(0);

        auto* profileHeader = new QWidget(profileCard);
        profileHeader->setObjectName(QStringLiteral("map3DProfileHeader"));
        profileHeader->setProperty("mapCardHeader", true);
        auto* profileHeaderLayout = new QHBoxLayout(profileHeader);
        profileHeaderLayout->setContentsMargins(10, 7, 10, 7);
        profileHeaderLayout->setSpacing(6);
        profile_icon_ = new QLabel(profileHeader);
        profile_icon_->setObjectName(QStringLiteral("map3DProfileIcon"));
        profile_icon_->setFixedSize(16, 16);
        profileHeaderLayout->addWidget(profile_icon_);
        profile_title_ = new QLabel(profileHeader);
        profile_title_->setObjectName(QStringLiteral("map3DProfileHeading"));
        profile_title_->setTextFormat(Qt::RichText);
        profileHeaderLayout->addWidget(profile_title_, 1);
        profileCardLayout->addWidget(profileHeader);

        auto* profileBox = new QWidget(profileCard);
        profileBox->setObjectName(QStringLiteral("map3DProfileBody"));
        auto* profileLayout = new QVBoxLayout(profileBox);
        profileLayout->setContentsMargins(8, 7, 8, 8);
        profileLayout->setSpacing(6);

        caption_ = new QLabel(profileBox);
        caption_->setObjectName(QStringLiteral("map3DProfileCaption"));
        caption_->setWordWrap(true);
        profileLayout->addWidget(caption_);

        auto* choices = new QHBoxLayout;
        choices->setContentsMargins(0, 0, 0, 0);
        choices->setSpacing(6);
        channel_ = new SingleLevelPopupComboBox(profileBox);
        channel_->setObjectName(QStringLiteral("map3DProfileChannel"));
        channel_->addItem(QString());
        choices->addWidget(channel_, 1);
        resolution_ = new SingleLevelPopupComboBox(profileBox);
        resolution_->setObjectName(QStringLiteral("map3DProfileResolution"));
        for (int meters : {1, 5, 10, 20, 50}) resolution_->addItem(QStringLiteral("%1 m").arg(meters), meters);
        resolution_->addItem(liveText("不分层", "Unbinned"), 0);
        resolution_->setCurrentIndex(resolution_->findData(5));
        choices->addWidget(resolution_);
        profileLayout->addLayout(choices);

        plot_ = new WaterProfilePlot(profileBox);
        profileLayout->addWidget(plot_, 1);
        profileCardLayout->addWidget(profileBox, 1);
        rows->addWidget(profileCard, 1);

        connect(resolution_, &QComboBox::currentIndexChanged, this, [this] { revision_.reset(); refreshProfile(); });
        connect(channel_, &QComboBox::currentIndexChanged, this, [this](int index) { plot_->display(profile_, index); });
        refreshTimer_.setInterval(400);
        connect(&refreshTimer_, &QTimer::timeout, this, &MapLiveDataPanel::refreshProfile);
        refreshTheme();
    }

    void refreshTheme()
    {
        const bool dark = isDarkThemeEnabled();
        const QColor primary = appThemeColor(AppThemeColor::Primary, dark);
        if (readings_icon_)
            readings_icon_->setPixmap(map3DIcon(QStringLiteral("activity"), primary).pixmap(16, 16));
        if (profile_icon_)
            profile_icon_->setPixmap(map3DIcon(QStringLiteral("chart-spline"), primary).pixmap(16, 16));
        if (plot_)
            plot_->update();
    }

    void setProviders(Map3DProfileRevisionProvider revision, Map3DWaterProfileProvider snapshot)
    {
        revisionProvider_ = std::move(revision);
        snapshotProvider_ = std::move(snapshot);
        revision_.reset();
        profile_ = {};
        plot_->display(profile_, channel_->currentIndex());
        refreshProfile();
    }

    void setReadings(const Map3DLiveTelemetrySnapshot& s, bool session)
    {
        const bool dark = isDarkThemeEnabled();
        const QString muted = appThemeColor(AppThemeColor::TextMuted, dark).name();
        const QString secondary = appThemeColor(AppThemeColor::TextSecondary, dark).name();
        const QString normal = appThemeColor(AppThemeColor::TextStrong, dark).name();
        const QString accent = appThemeColor(AppThemeColor::Primary, dark).name();
        const QString warning = appThemeColor(AppThemeColor::Warning, dark).name();
        const auto age = [](qint64 ms, bool stale) {
            QString text = ms < 0 ? QString() : QStringLiteral("%1 s").arg(ms / 1000.0, 0, 'f', 1);
            if (stale) text = (liveText("已过期", "Stale") + QLatin1Char(' ') + text).trimmed();
            return text;
        };
        const auto value = [](bool valid, double number, const QString& unit) {
            return valid && std::isfinite(number) ? (Geo::formatHeatValue(number) + QLatin1Char(' ') + unit).trimmed()
                                                   : QStringLiteral("—");
        };
        const auto lines = [](const QStringList& parts) {
            QStringList result;
            for (const auto& part : parts) if (!part.isEmpty()) result << part;
            return result.join(QStringLiteral(" · "));
        };
        session_->setText(liveText("当前处于 Session 回放模式（地图显示历史记录）", "Session playback · The map shows historical records"));
        session_->setVisible(session);
        heading_->setText(QStringLiteral("<b>%1</b>").arg(liveText("当前实时读数", "Current live readings")));

        const auto water = [&](QLabel* label, int wavelength, const QString& title, bool valid, double number,
                               qint64 ms, bool stale, const QString& status) {
            QString calibration;
            if (!s.calibrationSelected) calibration = liveText("未选择定标", "No calibration selected");
            else if (!s.calibrationValid) calibration = s.calibrationWarning.isEmpty()
                ? liveText("定标无效", "Invalid calibration") : s.calibrationWarning;
            const bool usable = valid && std::isfinite(number) && s.calibrationSelected && s.calibrationValid;
            const QString valColor = usable && !stale ? accent : muted;
            const QString meta = lines({calibration, status, age(ms, stale)});
            const QString metaColor = stale ? warning : muted;
            label->setText(QStringLiteral(
                "<div style='font-size:11px;color:%1;margin-bottom:2px;'>%2</div>"
                "<div style='font-family:Cascadia Mono,Consolas,monospace;font-size:13pt;font-weight:700;color:%3;'>%4</div>"
                "<div style='font-size:11px;color:%5;margin-top:2px;'>%6</div>")
                .arg(secondary, title.toHtmlEscaped(), valColor,
                     value(usable, number, wavelength == 1368 && !s.inSituUnit.isEmpty() ? s.inSituUnit : s.waterUnit).toHtmlEscaped(),
                     metaColor, meta.isEmpty() ? QStringLiteral("&nbsp;") : meta.toHtmlEscaped()));
        };
        water(column_, 816, liveText("水汽柱浓度（816 nm · 遥测）", "Water vapor column (816 nm · remote)"),
              s.hasColumnWater, s.columnWater, s.columnAgeMs, s.columnStale, s.columnStatus);
        water(inSitu_, 1368, liveText("原位水汽浓度（1368 nm）", "In-situ water vapor (1368 nm)"),
              s.hasInSituWater, s.inSituWater, s.inSituAgeMs, s.inSituStale, s.inSituStatus);

        const auto degrees = [&](double number) {
            return s.hasPosition && std::isfinite(number) ? QString::number(number, 'f', 6) + QStringLiteral("°") : QStringLiteral("—");
        };
        {
            const QString posMeta = lines({s.fixQualityText, age(s.navAgeMs, s.navStale)});
            const QString posVal = lines({degrees(s.latDeg), degrees(s.lonDeg), value(s.hasPosition, s.heightM, QStringLiteral("m"))});
            position_->setText(QStringLiteral(
                "<div style='font-size:11px;color:%1;'><b>%2</b>%3</div>"
                "<div style='font-family:Cascadia Mono,Consolas,monospace;font-size:12px;font-weight:600;color:%4;margin-top:2px;'>%5</div>")
                .arg(secondary, liveText("定位", "Position").toHtmlEscaped(),
                     posMeta.isEmpty() ? QString() : QStringLiteral(" · <span style='color:%1'>%2</span>").arg(s.navStale ? warning : muted, posMeta.toHtmlEscaped()),
                     s.hasPosition && !s.navStale ? normal : muted, posVal.toHtmlEscaped()));
        }

        const auto reading = [&](QLabel* label, const QString& title, const QString& text, const QString& meta,
                                 bool valid, bool stale) {
            label->setText(QStringLiteral(
                "<div style='font-size:11px;color:%1;'>%2</div>"
                "<div style='font-family:Cascadia Mono,Consolas,monospace;font-size:13px;font-weight:700;color:%3;margin-top:2px;'>%4</div>"
                "%5")
                .arg(secondary, title.toHtmlEscaped(), valid && !stale ? normal : muted, text.toHtmlEscaped(),
                     meta.isEmpty() ? QString()
                                    : QStringLiteral("<div style='font-size:11px;color:%1;margin-top:1px;'>%2</div>")
                                          .arg(stale ? warning : muted, meta.toHtmlEscaped())));
        };
        reading(temperature_, liveText("环境温度", "Ambient temperature"), value(s.hasTemperature, s.temperatureC, QStringLiteral("°C")),
                lines({s.temperatureSource, age(s.temperatureAgeMs, s.temperatureStale)}), s.hasTemperature, s.temperatureStale);
        reading(humidity_, liveText("环境湿度", "Humidity"), value(s.hasHumidity, s.humidityRh, QStringLiteral("%RH")),
                lines({s.humiditySource, age(s.humidityAgeMs, s.humidityStale)}), s.hasHumidity, s.humidityStale);
        reading(pressure_, liveText("气压", "Pressure"), value(s.hasPressure, s.pressureHpa, QStringLiteral("hPa")),
                lines({s.pressureSource, age(s.pressureAgeMs, s.pressureStale)}), s.hasPressure, s.pressureStale);
        const QString lidarLabel = Geo::heatMetricName(Geo::HeatMetric::LidarDistance, qApp->property("vaporViewEnglish").toBool());
        reading(lidar_, lidarLabel, value(s.hasLidar, s.lidarDistanceM, QStringLiteral("m")),
                age(s.lidarAgeMs, s.lidarStale), s.hasLidar, s.lidarStale);
        profile_title_->setText(QStringLiteral("<b>%1</b>").arg(liveText("累计水汽廓线", "Accumulated water profile")));
        caption_->setText(liveText("1368 nm · 导航海拔高度", "1368 nm · Navigation altitude"));
        resolution_->setItemText(resolution_->findData(0), liveText("不分层", "Unbinned"));
        resolution_->setAccessibleName(liveText("高度分辨率", "Height resolution"));
        resolution_->setToolTip(resolution_->accessibleName());
        channel_->setItemText(0,VaporView::WaterCalibrationUnits::opticalChannel(0,qApp->property("vaporViewEnglish").toBool()));
        channel_->setAccessibleName(liveText("水汽通道", "Water vapor channel"));
    }

protected:
    void showEvent(QShowEvent* event) override
    {
        QFrame::showEvent(event);
        refreshProfile();
        refreshTimer_.start();
    }

    void hideEvent(QHideEvent* event) override
    {
        refreshTimer_.stop();
        QFrame::hideEvent(event);
    }

private:
    void refreshProfile()
    {
        if (!isVisible() || !revisionProvider_ || !snapshotProvider_) return;
        const auto revision = revisionProvider_();
        if (revision_ == revision) return;
        const int meters = resolution_->currentData().toInt();
        profile_ = snapshotProvider_(meters, meters);
        revision_ = revision;
        plot_->display(profile_, channel_->currentIndex());
    }

    QLabel *session_, *readings_icon_, *heading_, *column_, *inSitu_, *position_, *temperature_, *humidity_, *pressure_, *lidar_, *profile_icon_, *profile_title_, *caption_;
    QComboBox *channel_, *resolution_;
    WaterProfilePlot* plot_;
    QTimer refreshTimer_;
    std::optional<quint64> revision_;
    Map3DProfileRevisionProvider revisionProvider_;
    Map3DWaterProfileProvider snapshotProvider_;
    Map3DWaterProfileSnapshot profile_;
};

Map3DWindow::Map3DWindow(QWidget* parent)
    : QMainWindow(parent)
    , status_label_(new QLabel(this))
    , replay_timer_(new QTimer(this))
    , sentinel2_auto_load_timer_(new QTimer(this))
    , latest_track_source_(mapText(QStringLiteral("无")))
{
    qApp->installEventFilter(this);
    // Start each new window with the essential layers, regardless of old settings.
    layer_visibility_.fill(false);
    layer_visibility_[layerIndex(Map3DLayer::BaseMap)] = true;
    layer_visibility_[layerIndex(Map3DLayer::SatelliteImagery)] = true;
    layer_visibility_[layerIndex(Map3DLayer::DigitalElevation)] = true;
    layer_visibility_[layerIndex(Map3DLayer::FlightElements)] = true;
    setObjectName(QStringLiteral("map3DWindow"));
    setProperty(kCascadingMenuGraceProperty, true);
    setWindowTitle(mapText(QStringLiteral("VaporView 三维地图")));
    setAttribute(Qt::WA_QuitOnClose, false);
    resize(1200, 780);
    if (isMap3DHeadlessTest())
    {
        headless_view_ = new QWidget(this);
        headless_view_->setMinimumSize(640, 420);
        headless_view_->setObjectName(QStringLiteral("map3DView"));
        setCentralWidget(headless_view_);
    }
    else
    {
        auto* renderHost = new QWidget(this);
        render_stack_ = new QStackedLayout(renderHost);
        render_stack_->setContentsMargins(0, 0, 0, 0);

        render_placeholder_label_ = new QLabel(renderHost);
        render_placeholder_label_->setObjectName(QStringLiteral("map3DRenderPlaceholder"));
        render_placeholder_label_->setMinimumSize(640, 420);
        render_placeholder_label_->setAlignment(Qt::AlignCenter);
        render_placeholder_label_->setAutoFillBackground(true);
        render_placeholder_label_->setWordWrap(true);
        render_placeholder_label_->setText(
            mapText(QStringLiteral("正在检查并启动 3D 渲染…")));
        render_placeholder_label_->setCursor(Qt::ArrowCursor);

        render_stack_->addWidget(render_placeholder_label_);
        render_stack_->setCurrentWidget(render_placeholder_label_);
        setCentralWidget(renderHost);
    }
    map_notice_label_ = new MapNoticeBubbleLabel(centralWidget());
    map_notice_label_->setObjectName(QStringLiteral("map3DNoticeBubble"));
    map_notice_label_->setAttribute(Qt::WA_TransparentForMouseEvents);
    map_notice_label_->setAutoFillBackground(false);
    map_notice_label_->setWordWrap(true);
    map_notice_label_->setAlignment(Qt::AlignCenter);
    map_notice_label_->hide();
    map_notice_timer_ = new QTimer(this);
    map_notice_timer_->setSingleShot(true);
    map_notice_timer_->setInterval(4500);
    connect(map_notice_timer_, &QTimer::timeout, map_notice_label_, &QLabel::hide);

    map_loading_bubble_ = new MapLoadingProgressBubble(centralWidget());
    map_loading_bubble_->setObjectName(QStringLiteral("map3DLoadingProgressBubble"));
    map_loading_bubble_->setAttribute(Qt::WA_TransparentForMouseEvents);
    map_loading_bubble_->setAutoFillBackground(false);
    auto* loadingLayout = new QVBoxLayout(map_loading_bubble_);
    loadingLayout->setContentsMargins(12, 8, 12, 8);
    loadingLayout->setSpacing(6);
    map_loading_label_ = new QLabel(map_loading_bubble_);
    map_loading_label_->setObjectName(QStringLiteral("map3DLoadingProgressLabel"));
    map_loading_label_->setWordWrap(false);
    loadingLayout->addWidget(map_loading_label_);
    map_loading_bar_ = new QProgressBar(map_loading_bubble_);
    map_loading_bar_->setObjectName(QStringLiteral("map3DLoadingProgressBar"));
    map_loading_bar_->setTextVisible(false);
    map_loading_bar_->setFixedHeight(6);
    map_loading_bar_->setMinimumWidth(160);
    map_loading_bar_->setRange(0, 100);
    loadingLayout->addWidget(map_loading_bar_);
    map_loading_bubble_->hide();
    map_loading_timer_ = new QTimer(this);
    map_loading_timer_->setInterval(80);
    connect(map_loading_timer_, &QTimer::timeout, this, [this]() { updateLoadingProgressBubble(false); });

    if (centralWidget()) centralWidget()->installEventFilter(this);
    status_label_->setObjectName(QStringLiteral("map3DStatusLabel"));
    status_label_->setTextFormat(Qt::PlainText);

    QToolBar* toolbar = addToolBar(QStringLiteral("3D Map"));
    toolbar->setObjectName(QStringLiteral("map3DToolbar"));
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toolbar->setIconSize(QSize(15, 15));
    QAction* mapFilesAction = toolbar->addAction(mapText(QStringLiteral("地图文件")));
    mapFilesAction->setObjectName(QStringLiteral("map3DMapFilesAction"));
    mapFilesAction->setToolTip(mapText(QStringLiteral("查看本地地图文件及就绪、缺失状态")));
    connect(mapFilesAction, &QAction::triggered, this, &Map3DWindow::showMapFiles);

    createLayerMenu(toolbar);

    open_session_action_ = toolbar->addAction(mapText(QStringLiteral("打开 Session")));
    connect(open_session_action_, &QAction::triggered, this, &Map3DWindow::openSessionDirectory);

    clear_track_action_ = toolbar->addAction(mapText(QStringLiteral("清空轨迹")));
    clear_track_action_->setObjectName(QStringLiteral("map3DClearTrackAction"));
    connect(clear_track_action_, &QAction::triggered, this, &Map3DWindow::clearTrack);

    toolbar->addSeparator();

    auto* displayPanel = new QDialog(this, Qt::Tool);
    displayPanel->setObjectName(QStringLiteral("map3DDisplayPanel"));
    displayPanel->setWindowTitle(mapText(QStringLiteral("显示设置")));
    display_refresh_status_ = new QLabel(mapText(QStringLiteral("实时更新")), displayPanel);
    display_refresh_status_->setObjectName(QStringLiteral("map3DDisplayRefreshStatus"));
    display_refresh_status_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    auto* displayRoot = new QVBoxLayout(displayPanel);
    displayRoot->setContentsMargins(0, 0, 0, 0);
    auto* displayContent = new QWidget(displayPanel);
    displayContent->setObjectName(QStringLiteral("map3DDisplayContent"));
    displayRoot->addWidget(displayContent);
    auto* displaySections = new QVBoxLayout(displayContent);
    displaySections->setContentsMargins(12, 12, 12, 12);
    displaySections->setSpacing(10);

    const auto makeDisplayCard = [&](const QString& title, QFormLayout*& outForm) {
        auto* card = new QFrame(displayContent);
        card->setProperty("mapDisplayCard", true);
        auto* cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(12, 10, 12, 12);
        cardLayout->setSpacing(8);
        auto* titleLabel = new QLabel(title, card);
        titleLabel->setProperty("mapDisplayCardTitle", true);
        cardLayout->addWidget(titleLabel);
        outForm = new QFormLayout;
        outForm->setContentsMargins(0, 0, 0, 0);
        outForm->setHorizontalSpacing(12);
        outForm->setVerticalSpacing(8);
        outForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        outForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        cardLayout->addLayout(outForm);
        displaySections->addWidget(card);
        return card;
    };

    QFormLayout* heatForm = nullptr;
    QFormLayout* appearanceForm = nullptr;
    auto* heatCard = makeDisplayCard(mapText(QStringLiteral("轨迹与热力")), heatForm);
    auto* appearanceCard = makeDisplayCard(mapText(QStringLiteral("外观与采样")), appearanceForm);

    display_action_ = toolbar->addAction(mapText(QStringLiteral("显示设置")));
    display_action_->setObjectName(QStringLiteral("map3DDisplayAction"));
    connect(display_action_, &QAction::triggered, this, [this, displayPanel]() {
        VaporView::installCustomTitleBar(displayPanel, false);
        if (display_refresh_status_->parentWidget() != displayPanel->findChild<QWidget*>(QStringLiteral("customTitleBar"))) {
            VaporView::addWidgetToCustomTitleBar(displayPanel, display_refresh_status_);
            display_refresh_status_->show();
        }
        refreshLayerMenuTheme();
        displayPanel->adjustSize();
        displayPanel->move(mapToGlobal(QPoint(16, 86)));
        displayPanel->show();
        displayPanel->raise();
    });
    QSettings settings = map3DSettings();
    satellite_imagery_source_ = settings.value(QStringLiteral("satelliteImagerySource")).toString();
    base_map_source_ = settings.value(QStringLiteral("baseMapSource")).toString();
    dem_source_ = settings.value(QStringLiteral("demSource")).toString();
    osm_source_ = settings.value(QStringLiteral("osmSource")).toString();
    buildings_source_ = settings.value(QStringLiteral("buildingsSource")).toString();
    max_visible_samples_ = sanitizeMaxVisibleSamples(settings.value(QStringLiteral("maxVisibleSamples"), 200000).toInt());
    heat_metric_ = heatMetricFromComboIndex(settings.value(QStringLiteral("heatMetric"), 0).toInt());
    heat_palette_ = heatPaletteFromComboIndex(settings.value(QStringLiteral("heatPalette"), 0).toInt());
    const bool trackLineVisible =
        settings.value(QStringLiteral("trackLineVisible"), true).toBool();
    const bool trackPointsVisible =
        settings.value(QStringLiteral("trackPointsVisible"), true).toBool();
    const int trackLineWidth =
        std::clamp(settings.value(QStringLiteral("trackLineWidth"), 5).toInt(), 1, 20);
    const int trackPointSize =
        std::clamp(settings.value(QStringLiteral("trackPointSize"), 7).toInt(), 1, kMaxTrackPointSizePx);

    auto *navigationSourceCombo = new VaporView::SingleLevelPopupComboBox(heatCard);
    navigation_source_combo_ = navigationSourceCombo;
    navigation_source_combo_->setObjectName(QStringLiteral("map3DNavigationSourceCombo"));
    navigation_source_combo_->addItems({mapText(QStringLiteral("原始")),mapText(QStringLiteral("PPK 修正"))});
    navigation_source_combo_->setEnabled(false);
    heatForm->addRow(mapText(QStringLiteral("轨迹来源")),navigation_source_combo_);
    connect(navigation_source_combo_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
        if(loaded_session_directory_.isEmpty())return;
        QString error;
        if(!VaporView::Ppk::setSessionNavigationSource(loaded_session_directory_,index?VaporView::Ppk::NavigationSource::Ppk:VaporView::Ppk::NavigationSource::Original,&error)) {
            statusBar()->showMessage(error,6000);
            const QSignalBlocker blocker(navigation_source_combo_);
            navigation_source_combo_->setCurrentIndex(VaporView::Ppk::sessionNavigationSource(loaded_session_directory_) == VaporView::Ppk::NavigationSource::Ppk ? 1 : 0);
            display_source_refresh_pending_ = false;
            setDisplayRefreshStatus(QStringLiteral("刷新失败"));
        } else {
            display_source_refresh_pending_ = true;
            setDisplayRefreshStatus(QStringLiteral("刷新中…"));
        }
    });
    connect(VaporView::Ppk::SessionNavigationEvents::instance(),&VaporView::Ppk::SessionNavigationEvents::changed,
        this,[this](const QString& session){
            if(!loaded_session_directory_.isEmpty() && QFileInfo(loaded_session_directory_).absoluteFilePath()==session)
                loadSessionDirectory(loaded_session_directory_);
        },Qt::QueuedConnection);

    auto *heatMetricCombo = new VaporView::SingleLevelPopupComboBox(heatCard);
    heatMetricCombo->setShowSelectionCheck(false);
    heat_metric_combo_ = heatMetricCombo;
    heat_metric_combo_->setObjectName(QStringLiteral("map3DHeatMetricCombo"));
    for (int index = 0; index <= heatMetricComboIndex(VaporView::Geo::HeatMetric::PathMeanWaterConcentration); ++index)
        heat_metric_combo_->addItem(VaporView::Geo::heatMetricName(heatMetricFromComboIndex(index), qApp->property("vaporViewEnglish").toBool()));
    heat_metric_combo_->setCurrentIndex(heatMetricComboIndex(heat_metric_));
    heat_metric_combo_->setToolTip(mapText(QStringLiteral("3D 轨迹热力指标")));
    heatForm->addRow(mapText(QStringLiteral("热力指标")), heat_metric_combo_);
    connect(heat_metric_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        heat_metric_ = heatMetricFromComboIndex(index);
        applyHeatControlsToView();
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("heatMetric"), index);
        updateHeatLegend();
        updateStatus(nullptr);
        markDisplaySettingsApplied();
    });

    auto *heatPaletteCombo = new VaporView::SingleLevelPopupComboBox(heatCard);
    heatPaletteCombo->setShowSelectionCheck(false);
    heat_palette_combo_ = heatPaletteCombo;
    heat_palette_combo_->setObjectName(QStringLiteral("map3DHeatPaletteCombo"));
    heat_palette_combo_->addItems({mapText(QStringLiteral("糖果色")),
                                   mapText(QStringLiteral("蓝红渐变")),
                                   mapText(QStringLiteral("反向光谱"))});
    heat_palette_combo_->setCurrentIndex(heatPaletteComboIndex(heat_palette_));
    heat_palette_combo_->setToolTip(mapText(QStringLiteral("3D 轨迹热力调色板")));
    auto* paletteField = new QWidget(heatCard);
    paletteField->setObjectName(QStringLiteral("map3DPaletteField"));
    auto* paletteLayout = new QVBoxLayout(paletteField);
    paletteLayout->setContentsMargins(0, 0, 0, 0);
    paletteLayout->setSpacing(6);
    paletteLayout->addWidget(heat_palette_combo_);
    auto* palettePreview = new HeatPalettePreview(paletteField);
    palettePreview->setHeatPalette(heat_palette_);
    paletteLayout->addWidget(palettePreview);
    heatForm->addRow(mapText(QStringLiteral("配色")), paletteField);
    connect(heat_palette_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, palettePreview](int index) {
        heat_palette_ = heatPaletteFromComboIndex(index);
        palettePreview->setHeatPalette(heat_palette_);
        applyHeatControlsToView();
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("heatPalette"), index);
        updateHeatLegend();
        updateStatus(nullptr);
        markDisplaySettingsApplied();
    });

    heat_legend_label_ = new QLabel(heatCard);
    heat_legend_label_->setObjectName(QStringLiteral("map3DHeatLegendLabel"));
    heat_legend_label_->setMinimumWidth(260);
    heat_legend_label_->setWordWrap(true);
    heatForm->addRow(mapText(QStringLiteral("热力范围")), heat_legend_label_);

    track_line_visible_action_ = new QAction(mapText(QStringLiteral("轨迹线")), this);
    track_line_visible_action_->setObjectName(QStringLiteral("map3DTrackLineVisibleAction"));
    track_line_visible_action_->setCheckable(true);
    track_line_visible_action_->setChecked(trackLineVisible);
    connect(track_line_visible_action_, &QAction::toggled, this, [this](bool visible) {
        if (view_)
        {
            view_->setTrackLineVisible(visible);
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("trackLineVisible"), visible);
        updateStatus(nullptr);
        markDisplaySettingsApplied();
    });

    track_points_visible_action_ = new QAction(mapText(QStringLiteral("轨迹点")), this);
    track_points_visible_action_->setObjectName(QStringLiteral("map3DTrackPointsVisibleAction"));
    track_points_visible_action_->setCheckable(true);
    track_points_visible_action_->setChecked(trackPointsVisible);
    connect(track_points_visible_action_, &QAction::toggled, this, [this](bool visible) {
        if (view_)
        {
            view_->setTrackPointsVisible(visible);
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("trackPointsVisible"), visible);
        updateStatus(nullptr);
        markDisplaySettingsApplied();
    });

    auto* trackVisibilityRow = new QWidget(appearanceCard);
    trackVisibilityRow->setObjectName(QStringLiteral("map3DTrackVisibilityRow"));
    auto* trackVisibilityLayout = new QHBoxLayout(trackVisibilityRow);
    trackVisibilityLayout->setContentsMargins(0, 0, 0, 0);
    trackVisibilityLayout->setSpacing(24);
    const auto addTrackCheckBox = [trackVisibilityRow, trackVisibilityLayout](QAction* action, const QString& name) {
        auto* checkBox = new DeviceEnabledCheckBox(trackVisibilityRow);
        checkBox->setText(action->text());
        checkBox->setObjectName(name);
        checkBox->setLayoutDirection(Qt::RightToLeft);
        checkBox->setChecked(action->isChecked());
        QObject::connect(checkBox, &QCheckBox::toggled, action, &QAction::setChecked);
        QObject::connect(action, &QAction::toggled, checkBox, &QCheckBox::setChecked);
        trackVisibilityLayout->addWidget(checkBox);
    };
    addTrackCheckBox(track_line_visible_action_, QStringLiteral("map3DTrackLineVisibleCheckBox"));
    addTrackCheckBox(track_points_visible_action_, QStringLiteral("map3DTrackPointsVisibleCheckBox"));
    trackVisibilityLayout->addStretch();
    appearanceForm->addRow(trackVisibilityRow);

    curtain_mode_combo_ = new VaporView::SingleLevelPopupComboBox(appearanceCard);
    curtain_mode_combo_->setObjectName(QStringLiteral("map3DColumnCurtainModeCombo"));
    curtain_mode_combo_->addItem(mapText(QStringLiteral("自动（柱浓度时开启）")), int(ColumnCurtainMode::Auto));
    curtain_mode_combo_->addItem(mapText(QStringLiteral("关闭")), int(ColumnCurtainMode::Off));
    curtain_mode_combo_->addItem(mapText(QStringLiteral("总柱浓度（816 nm）")), int(ColumnCurtainMode::ColumnTotal));
    curtain_mode_combo_->addItem(mapText(QStringLiteral("路径平均浓度（816 nm / 2L）")), int(ColumnCurtainMode::PathMean));
    const int modeIndex = curtain_mode_combo_->findData(settings.value(QStringLiteral("columnCurtainMode"), int(ColumnCurtainMode::Auto)).toInt());
    curtain_mode_combo_->setCurrentIndex(std::max(0, modeIndex));
    appearanceForm->addRow(mapText(QStringLiteral("气柱垂幕")), curtain_mode_combo_);
    curtain_opacity_spin_ = new QSpinBox(appearanceCard);
    curtain_opacity_spin_->setObjectName(QStringLiteral("map3DColumnCurtainOpacitySpin"));
    curtain_opacity_spin_->setRange(10, 85);
    curtain_opacity_spin_->setSingleStep(5);
    curtain_opacity_spin_->setSuffix(QStringLiteral("%"));
    curtain_opacity_spin_->setValue(settings.value(QStringLiteral("columnCurtainOpacityPct"), 45).toInt());
    appearanceForm->addRow(mapText(QStringLiteral("垂幕透明度")), curtain_opacity_spin_);
    connect(curtain_mode_combo_, &QComboBox::currentIndexChanged, this, [this] {
        auto settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("columnCurtainMode"), curtain_mode_combo_->currentData());
        applyHeatControlsToView();
        markDisplaySettingsApplied();
    });
    connect(curtain_opacity_spin_, &QSpinBox::valueChanged, this, [this](int value) {
        auto settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("columnCurtainOpacityPct"), value);
        if (view_) view_->setColumnCurtainOpacity(value / 100.f);
        markDisplaySettingsApplied();
    });

    track_line_width_spin_ = new QSpinBox(appearanceCard);
    track_line_width_spin_->setObjectName(QStringLiteral("map3DTrackLineWidthSpin"));
    track_line_width_spin_->setRange(1, 20);
    track_line_width_spin_->setValue(trackLineWidth);
    track_line_width_spin_->setPrefix(mapText(QStringLiteral("线宽 ")));
    track_line_width_spin_->setSuffix(QStringLiteral(" px"));
    appearanceForm->addRow(mapText(QStringLiteral("线宽")), track_line_width_spin_);
    connect(track_line_width_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        if (view_)
        {
            view_->setTrackLineWidth(static_cast<float>(value));
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("trackLineWidth"), value);
        markDisplaySettingsApplied();
    });

    track_point_size_spin_ = new QSpinBox(appearanceCard);
    track_point_size_spin_->setObjectName(QStringLiteral("map3DTrackPointSizeSpin"));
    track_point_size_spin_->setRange(1, kMaxTrackPointSizePx);
    track_point_size_spin_->setValue(trackPointSize);
    track_point_size_spin_->setPrefix(mapText(QStringLiteral("点 ")));
    track_point_size_spin_->setSuffix(QStringLiteral(" px"));
    appearanceForm->addRow(mapText(QStringLiteral("点大小")), track_point_size_spin_);
    connect(track_point_size_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        if (view_)
        {
            view_->setTrackPointSize(static_cast<float>(value));
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("trackPointSize"), value);
        markDisplaySettingsApplied();
    });

    max_visible_samples_spin_ = new QSpinBox(appearanceCard);
    max_visible_samples_spin_->setObjectName(QStringLiteral("map3DMaxVisibleSamplesSpin"));
    max_visible_samples_spin_->setRange(1000, 1000000);
    max_visible_samples_spin_->setSingleStep(1000);
    max_visible_samples_spin_->setValue(max_visible_samples_);
    max_visible_samples_spin_->setPrefix(mapText(QStringLiteral("可见点 ")));
    max_visible_samples_spin_->setSuffix(mapText(QStringLiteral(" 点")));
    max_visible_samples_spin_->setToolTip(mapText(QStringLiteral("最大可见轨迹点数")));
    max_visible_samples_spin_->setStatusTip(max_visible_samples_spin_->toolTip());
    appearanceForm->addRow(mapText(QStringLiteral("可见点数量")), max_visible_samples_spin_);
    connect(max_visible_samples_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        max_visible_samples_ = sanitizeMaxVisibleSamples(value);
        if (view_)
        {
            view_->setMaxVisibleSamples(max_visible_samples_);
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("maxVisibleSamples"), max_visible_samples_);
        updateStatus(nullptr);
        markDisplaySettingsApplied();
    });

    replay_timer_->setTimerType(Qt::PreciseTimer);
    replay_timer_->setInterval(static_cast<int>(replay_.interval().count()));
    connect(replay_timer_, &QTimer::timeout, this, &Map3DWindow::onReplayTick);

    sentinel2_auto_load_timer_->setTimerType(Qt::CoarseTimer);
    sentinel2_auto_load_timer_->setInterval(300);
    connect(sentinel2_auto_load_timer_, &QTimer::timeout, this, [this]() {
        if (view_)
        {
            maybeLoadSentinel2ImageryForRange(view_->earthCameraRangeM());
        }
    });

    QAction* loadEarthAction = toolbar->addAction(mapText(QStringLiteral("加载 Earth 文件")));
    connect(loadEarthAction, &QAction::triggered, this, &Map3DWindow::openEarthFile);



    local_imagery_menu_ = new MapOptionsMenu(this);
    local_imagery_menu_->setTitle(mapText(QStringLiteral("卫星影像")));
    local_imagery_menu_->setObjectName(QStringLiteral("map3DLocalImageryMenu"));
    local_imagery_action_ = toolbar->addAction(mapText(QStringLiteral("卫星影像")));
    local_imagery_action_->setObjectName(QStringLiteral("map3DLocalImageryAction"));
    local_imagery_action_->setMenu(local_imagery_menu_);
    connect(local_imagery_menu_, &QMenu::aboutToShow, this, &Map3DWindow::refreshSatelliteImageryMenu);

    local_3d_tiles_action_ = toolbar->addAction(mapText(QStringLiteral("本地 OSG 建筑")));
    local_3d_tiles_action_->setObjectName(QStringLiteral("map3DLocal3DTilesAction"));
    local_3d_tiles_action_->setEnabled(false);
    local_3d_tiles_action_->setToolTip(mapText(QStringLiteral("加载 VaporView 原生 OSG 建筑瓦片；不支持通用 Cesium 3D Tiles")));
    local_3d_tiles_action_->setStatusTip(local_3d_tiles_action_->toolTip());
    connect(local_3d_tiles_action_, &QAction::triggered, this, &Map3DWindow::loadLocal3DTilesPreview);

    clear_local_3d_tiles_action_ = toolbar->addAction(mapText(QStringLiteral("清除 OSG 建筑")));
    clear_local_3d_tiles_action_->setObjectName(QStringLiteral("map3DClearLocal3DTilesAction"));
    clear_local_3d_tiles_action_->setEnabled(false);
    clear_local_3d_tiles_action_->setToolTip(mapText(QStringLiteral("清除当前本地 OSG 建筑叠加层")));
    clear_local_3d_tiles_action_->setStatusTip(clear_local_3d_tiles_action_->toolTip());
    connect(clear_local_3d_tiles_action_, &QAction::triggered, this, &Map3DWindow::clearLocal3DTilesPreview);

    load_aircraft_model_action_ = toolbar->addAction(mapText(QStringLiteral("加载飞机模型")));
    load_aircraft_model_action_->setObjectName(QStringLiteral("map3DLoadAircraftModelAction"));
    load_aircraft_model_action_->setToolTip(mapText(QStringLiteral("选择本地 .osgb/.osg/.glb/.gltf 飞机模型")));
    load_aircraft_model_action_->setStatusTip(load_aircraft_model_action_->toolTip());
    connect(load_aircraft_model_action_, &QAction::triggered, this, &Map3DWindow::openAircraftModel);

    reset_aircraft_model_action_ = toolbar->addAction(mapText(QStringLiteral("内置飞机标记")));
    reset_aircraft_model_action_->setObjectName(QStringLiteral("map3DResetAircraftModelAction"));
    reset_aircraft_model_action_->setToolTip(mapText(QStringLiteral("清除自定义飞机模型设置并恢复内置标记")));
    reset_aircraft_model_action_->setStatusTip(reset_aircraft_model_action_->toolTip());
    connect(reset_aircraft_model_action_, &QAction::triggered, this, &Map3DWindow::resetAircraftModel);

    QAction* reloadBestMapAction = toolbar->addAction(mapText(QStringLiteral("重载最佳本地地图")));
    reloadBestMapAction->setObjectName(QStringLiteral("map3DReloadBestMapAction"));
    connect(reloadBestMapAction, &QAction::triggered, this, &Map3DWindow::reloadBestLocalMap);

    QAction* flyToAircraftAction = toolbar->addAction(mapText(QStringLiteral("飞到飞机")));
    flyToAircraftAction->setObjectName(QStringLiteral("map3DFlyToAircraftAction"));
    connect(flyToAircraftAction, &QAction::triggered, this, &Map3DWindow::flyToAircraft);

    QAction* flyToTrackAction = toolbar->addAction(mapText(QStringLiteral("飞到轨迹")));
    flyToTrackAction->setObjectName(QStringLiteral("map3DFlyToTrackAction"));
    connect(flyToTrackAction, &QAction::triggered, this, &Map3DWindow::flyToTrack);

    QAction* resetViewAction = toolbar->addAction(mapText(QStringLiteral("重置视角")));
    resetViewAction->setObjectName(QStringLiteral("map3DResetViewAction"));
    connect(resetViewAction, &QAction::triggered, this, &Map3DWindow::resetView);

    diagnostics_action_ = toolbar->addAction(mapText(QStringLiteral("地图诊断")));
    diagnostics_action_->setObjectName(QStringLiteral("map3DDiagnosticsAction"));
    connect(diagnostics_action_, &QAction::triggered, this, &Map3DWindow::showMapDiagnostics);

    map_resources_action_ = toolbar->addAction(mapText(QStringLiteral("地图资源")));
    map_resources_action_->setObjectName(QStringLiteral("map3DMapResourcesAction"));
    map_resources_action_->setToolTip(mapText(QStringLiteral("读取、下载和校验 3D 地图资源")));
    map_resources_action_->setStatusTip(map_resources_action_->toolTip());
    map_resource_manager_ = new MapResourceManager(this);
    map_resource_dialog_ = new MapResourceDialog(map_resource_manager_, this);
    connect(map_resources_action_, &QAction::triggered, this, &Map3DWindow::showMapResources);
    connect(map_resource_dialog_, &MapResourceDialog::resourcesChanged, this, [this]() {
        const MapDataSelection discoveredSelection = map_data_manager_.selectBestAvailableMap(
            view_ ? MapDataScanMode::Full : MapDataScanMode::LightweightStartup);
        const MapDataSelection selection = view_
            ? discoveredSelection
            : selectionForLightweightStartup(discoveredSelection);
        setMapSelection(selection, view_ ? MapDataScanMode::Full : MapDataScanMode::LightweightStartup);
        sentinel2_missing_since_.invalidate();
        if (view_ && selection.hasEarthFile())
        {
            sentinel2_auto_load_timer_->stop();
            reloadBestLocalMap();
        }
        else
        {
            updateSentinel2AutoLoadTimer();
            updateStatus(nullptr);
        }
    });

    auto* moreMenu = new MapOptionsMenu(this);
    moreMenu->setObjectName(QStringLiteral("map3DMoreMenu"));
    auto* resourcesMenu = new MapOptionsMenu(moreMenu);
    resourcesMenu->setTitle(mapText(QStringLiteral("地图资源")));
    moreMenu->addMenu(resourcesMenu);
    local_imagery_menu_->setParent(resourcesMenu, local_imagery_menu_->windowFlags());

    base_map_source_menu_ = new MapOptionsMenu(resourcesMenu);
    base_map_source_menu_->setTitle(mapText(QStringLiteral("基础底图")));
    base_map_source_menu_->setObjectName(QStringLiteral("map3DBaseMapSourceMenu"));
    connect(base_map_source_menu_, &QMenu::aboutToShow, this, &Map3DWindow::refreshBaseMapSourceMenu);

    dem_source_menu_ = new MapOptionsMenu(resourcesMenu);
    dem_source_menu_->setTitle(mapText(QStringLiteral("高程地形 (DEM)")));
    dem_source_menu_->setObjectName(QStringLiteral("map3DDemSourceMenu"));
    connect(dem_source_menu_, &QMenu::aboutToShow, this, &Map3DWindow::refreshDemSourceMenu);

    osm_source_menu_ = new MapOptionsMenu(resourcesMenu);
    osm_source_menu_->setTitle(mapText(QStringLiteral("OSM 道路与水系")));
    osm_source_menu_->setObjectName(QStringLiteral("map3DOsmSourceMenu"));
    connect(osm_source_menu_, &QMenu::aboutToShow, this, &Map3DWindow::refreshOsmSourceMenu);

    buildings_source_menu_ = new MapOptionsMenu(resourcesMenu);
    buildings_source_menu_->setTitle(mapText(QStringLiteral("三维建筑")));
    buildings_source_menu_->setObjectName(QStringLiteral("map3DBuildingsSourceMenu"));
    connect(buildings_source_menu_, &QMenu::aboutToShow, this, &Map3DWindow::refreshBuildingsSourceMenu);

    auto* modelMenu = new MapOptionsMenu(moreMenu);
    modelMenu->setTitle(mapText(QStringLiteral("飞机模型")));
    moreMenu->addMenu(modelMenu);
    auto* viewMenu = new MapOptionsMenu(moreMenu);
    viewMenu->setTitle(mapText(QStringLiteral("视角与诊断")));
    moreMenu->addMenu(viewMenu);
    for (QAction* action : {mapFilesAction, loadEarthAction, local_imagery_action_,
                            local_3d_tiles_action_, clear_local_3d_tiles_action_,
                            reloadBestMapAction, map_resources_action_})
    {
        toolbar->removeAction(action);
    }
    resourcesMenu->addAction(mapFilesAction);
    resourcesMenu->addAction(map_resources_action_);
    resourcesMenu->addAction(loadEarthAction);
    resourcesMenu->addAction(reloadBestMapAction);
    base_map_source_action_ = resourcesMenu->addMenu(base_map_source_menu_);
    base_map_source_action_->setObjectName(QStringLiteral("map3DBaseMapSourceAction"));
    resourcesMenu->addAction(local_imagery_action_);
    dem_source_action_ = resourcesMenu->addMenu(dem_source_menu_);
    dem_source_action_->setObjectName(QStringLiteral("map3DDemSourceAction"));
    osm_source_action_ = resourcesMenu->addMenu(osm_source_menu_);
    osm_source_action_->setObjectName(QStringLiteral("map3DOsmSourceAction"));
    buildings_source_action_ = resourcesMenu->addMenu(buildings_source_menu_);
    buildings_source_action_->setObjectName(QStringLiteral("map3DBuildingsSourceAction"));
    resourcesMenu->addAction(local_3d_tiles_action_);
    resourcesMenu->addAction(clear_local_3d_tiles_action_);
    for (QAction* action : {load_aircraft_model_action_, reset_aircraft_model_action_})
    {
        toolbar->removeAction(action);
        modelMenu->addAction(action);
    }
    for (QAction* action : {flyToAircraftAction, flyToTrackAction, resetViewAction, diagnostics_action_})
    {
        toolbar->removeAction(action);
        viewMenu->addAction(action);
    }
    more_action_ = toolbar->addAction(mapText(QStringLiteral("更多")));
    more_action_->setObjectName(QStringLiteral("map3DMoreAction"));
    more_action_->setMenu(moreMenu);
    if (auto* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(more_action_)))
    {
        button->setObjectName(QStringLiteral("map3DMoreButton"));
        button->setPopupMode(QToolButton::InstantPopup);
    }

    // The shared title bar belongs above the toolbar in this QMainWindow.
    QWidget* mapCanvas = centralWidget();
    VaporView::installCustomTitleBar(this);
    QWidget* titleWrapper = takeCentralWidget();
    QWidget* titleBar = titleWrapper->findChild<QWidget*>(QStringLiteral("customTitleBar"));
    titleWrapper->layout()->removeWidget(mapCanvas);
    titleWrapper->layout()->removeWidget(titleBar);
    auto* body = new QWidget(this);
    body->setObjectName(QStringLiteral("map3DBody"));
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);

    main_splitter_ = new QSplitter(Qt::Horizontal, body);
    main_splitter_->setObjectName(QStringLiteral("map3DMainSplitter"));
    main_splitter_->setChildrenCollapsible(false);
    main_splitter_->setHandleWidth(6);
    map_canvas_ = mapCanvas;
    main_splitter_->addWidget(mapCanvas);
    live_panel_ = new MapLiveDataPanel(this);
    main_splitter_->addWidget(live_panel_);
    main_splitter_->setStretchFactor(0, 1);
    main_splitter_->setStretchFactor(1, 0);
    main_splitter_->setSizes({856, 338});
    bodyLayout->addWidget(main_splitter_, 1);

    setCentralWidget(body);
    setMenuWidget(titleBar);
    titleWrapper->deleteLater();

    // Place the heat legend inline inside the toolbar to eliminate wasted horizontal bands
    // and give the full vertical viewport back to the 3D map and live telemetry panel.
    auto* legend = new QFrame(toolbar);
    legend->setObjectName(QStringLiteral("map3DMainHeatLegendBar"));
    legend->setAutoFillBackground(true);
    legend->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    legend->setMinimumWidth(128);
    auto* legendOuter = new QHBoxLayout(legend);
    legendOuter->setContentsMargins(6, 2, 6, 2);
    legendOuter->setSpacing(0);
    legendOuter->addStretch(1);
    auto* legendPill = new QFrame(legend);
    legendPill->setObjectName(QStringLiteral("map3DMainHeatLegendPill"));
    legendPill->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* legendLayout = new QHBoxLayout(legendPill);
    legendLayout->setContentsMargins(10, 4, 10, 4);
    legendLayout->setSpacing(8);
    auto* gradient = new HeatPalettePreview(legendPill);
    gradient->setObjectName(QStringLiteral("map3DMainHeatGradient"));
    gradient->setFixedWidth(76);
    gradient->setHeatPalette(heat_palette_);
    connect(heat_palette_combo_, &QComboBox::currentIndexChanged, gradient, [gradient](int index) {
        gradient->setHeatPalette(heatPaletteFromComboIndex(index));
    });
    legendLayout->addWidget(gradient);
    main_legend_label_ = new QLabel(legendPill);
    main_legend_label_->setObjectName(QStringLiteral("map3DMainHeatLegendText"));
    main_legend_label_->setTextFormat(Qt::PlainText);
    main_legend_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    main_legend_label_->setMinimumWidth(40);
    legendLayout->addWidget(main_legend_label_, 1);
    legendOuter->addWidget(legendPill, 1);
    toolbar->addWidget(legend);

    side_panel_toggle_ = new QToolButton(toolbar);
    side_panel_toggle_->setObjectName(QStringLiteral("map3DSidePanelToggleButton"));
    side_panel_toggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    side_panel_toggle_->setIconSize(QSize(15, 15));
    side_panel_toggle_->setText(liveText("实时数据", "Live data"));
    side_panel_toggle_->setCheckable(true);
    side_panel_toggle_->setChecked(true);
    toolbar->addWidget(side_panel_toggle_);
    connect(side_panel_toggle_, &QToolButton::toggled, this, [this](bool visible) {
        live_panel_->setVisible(visible);
        if (visible) live_panel_->setReadings(live_snapshot_, track_data_mode_ != TrackDataMode::Live);
        const bool dark = isDarkThemeEnabled();
        side_panel_toggle_->setIcon(map3DIcon(
            visible ? QStringLiteral("panel-right-close") : QStringLiteral("panel-right-open"),
            appThemeColor(visible ? AppThemeColor::Primary : AppThemeColor::TextSecondary, dark)));
    });

    map_mode_button_ = new QToolButton(this);
    map_mode_button_->setObjectName(QStringLiteral("map3DModeButton"));
    map_mode_button_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    map_mode_button_->setIconSize(QSize(22, 22));
    map_mode_button_->setFixedHeight(34);
    applyMapModeButtonStyle(map_mode_button_, isDarkThemeEnabled());
    connect(map_mode_button_, &QToolButton::clicked, this, [this]() {
        setSessionMapActive(track_data_mode_ == TrackDataMode::Live);
    });
    VaporView::addWidgetToCustomTitleBar(this, map_mode_button_);
    updateMapModeUi();

    statusBar()->setSizeGripEnabled(false);
    statusBar()->addPermanentWidget(status_label_, 1);
    auto* statusMessage = new MapStatusMessage(statusBar());
    // A stretched first item occupies Qt's native message area. Render the
    // temporary message there ourselves so it can wrap while credits stay visible.
    statusBar()->addPermanentWidget(statusMessage, 1);
    statusMessage->hide();
    connect(statusBar(), &QStatusBar::messageChanged, this, [this, statusMessage](const QString& message) {
        status_label_->setVisible(message.isEmpty());
        statusMessage->setMessage(message);
        statusMessage->setVisible(!message.isEmpty());
    });
    esri_attribution_ = new QLabel(QStringLiteral("Esri, Vantor, Earthstar Geographics, GIS User Community"), this);
    esri_attribution_->setObjectName(QStringLiteral("map3DEsriAttribution"));
    statusBar()->addPermanentWidget(esri_attribution_);
    esri_attribution_->hide();
    eox_attribution_ = new QLabel(this);
    eox_attribution_->setObjectName(QStringLiteral("map3DEoxAttribution"));
    eox_attribution_->setOpenExternalLinks(true);
    eox_attribution_->setTextFormat(Qt::RichText);
    eox_attribution_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    eox_attribution_->setText(QStringLiteral("<a href=\"%1\">EOX 2024</a>").arg(QLatin1String(Detail::kEoxSentinel2UsageUrl)));
    eox_attribution_->setToolTip(QStringLiteral("%1 · %2").arg(
        QLatin1String(Detail::kEoxSentinel2Attribution),
        mapText(QStringLiteral("2024 版非商业许可（CC BY-NC-SA 4.0）"))));
    statusBar()->addPermanentWidget(eox_attribution_);
    eox_attribution_->hide();
    osm_attribution_ = new QLabel(QStringLiteral("<a href=\"https://www.openstreetmap.org/copyright\">© OpenStreetMap contributors</a>"), this);
    osm_attribution_->setObjectName(QStringLiteral("map3DOsmAttribution"));
    osm_attribution_->setOpenExternalLinks(true);
    statusBar()->addPermanentWidget(osm_attribution_);
    osm_attribution_->hide();
    cesium_attribution_ = new QLabel(this);
    cesium_attribution_->setOpenExternalLinks(true);
    statusBar()->addPermanentWidget(cesium_attribution_);
    cesium_attribution_->hide();
    updateReplayUi();
    updateHeatLegend();
    refreshLayerMenuTheme();
    if (isMap3DHeadlessTest())
    {
        setMapSelection(map_data_manager_.selectBestAvailableMap());
        latest_earth_load_.requestedPath = map_selection_.earthFile;
        latest_earth_load_.failureReason = mapText(QStringLiteral("无渲染测试模式；未尝试加载地图场景。"));
        updateStatus(nullptr);
    }
    else
    {
        const auto startup = map_data_manager_.selectBestAvailableMap(MapDataScanMode::LightweightStartup);
        setMapSelection(selectionForLightweightStartup(startup), MapDataScanMode::LightweightStartup);
        latest_earth_load_.requestedPath = map_selection_.earthFile;
        latest_earth_load_.failureReason = mapText(QStringLiteral("尚未启动三维渲染。"));
        updateStatus(nullptr);
        statusBar()->showMessage(mapText(QStringLiteral("3D 地图窗口已打开；点击“启动渲染”后加载地图。")), 8000);
    }
}

void Map3DWindow::showMapNotice(const QString& text)
{
    if (!map_notice_label_) return;
    if (map_notice_clock_.isValid() && map_notice_clock_.elapsed() < 15000) return;
    map_notice_clock_.start();
    map_notice_label_->setStyleSheet(QStringLiteral(
        "QLabel { background: transparent; color: white; border: none; padding: 8px 14px; }"));
    map_notice_label_->setText(text);
    positionMapNotice();
    map_notice_label_->show();
    map_notice_label_->raise();
    map_notice_timer_->start();
}

void Map3DWindow::positionMapNotice()
{
    if (!map_notice_label_) return;
    QWidget* host = map_notice_label_->parentWidget();
    if (!host) host = centralWidget();
    if (!host) return;
    map_notice_label_->setMaximumWidth((std::max)(100, host->width() - 24));
    map_notice_label_->adjustSize();
    map_notice_label_->move((host->width() - map_notice_label_->width()) / 2, 12);
}

void Map3DWindow::positionMapOverlays()
{
    positionMapNotice();
    if (map_loading_bubble_)
    {
        QWidget* host = map_loading_bubble_->parentWidget();
        if (!host) host = centralWidget();
        if (host)
        {
            map_loading_bubble_->setMaximumWidth((std::max)(180, host->width() - 32));
            map_loading_bubble_->adjustSize();
            map_loading_bubble_->move((std::max)(12, host->width() - map_loading_bubble_->width() - 16), 12);
            if (map_loading_bubble_->isVisible())
            {
                map_loading_bubble_->raise();
            }
        }
    }
    if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
    {
        QWidget* host = controls->parentWidget();
        if (!host) host = centralWidget();
        if (host)
        {
            controls->move((std::max)(0, host->width() - controls->width() - 16),
                           (std::max)(0, host->height() - controls->height() - 16));
            controls->raise();
        }
    }
}

void Map3DWindow::updateLoadingProgressBubble(bool force)
{
    if (!map_loading_bubble_ || !map_loading_label_ || !map_loading_bar_)
    {
        return;
    }
    const MapLoadProgressSnapshot snapshot = Map3DLoadTracker::instance().snapshot();
    if (!force && snapshot.revision == last_loading_revision_)
    {
        return;
    }
    last_loading_revision_ = snapshot.revision;
    if (!snapshot.active)
    {
        if (map_loading_bubble_->isVisible())
        {
            map_loading_bubble_->hide();
        }
        return;
    }

    QStringList names;
    const auto addNameIfActive = [&](MapLoadCategory category, const QString& label) {
        if (snapshot.activeByCategory[static_cast<std::size_t>(category)] > 0)
        {
            names.push_back(mapText(label));
        }
    };
    addNameIfActive(MapLoadCategory::Earth, QStringLiteral("地图场景"));
    addNameIfActive(MapLoadCategory::Imagery, QStringLiteral("卫星影像"));
    addNameIfActive(MapLoadCategory::Dem, QStringLiteral("高程地形"));
    addNameIfActive(MapLoadCategory::Osm, QStringLiteral("OSM 矢量"));
    addNameIfActive(MapLoadCategory::Buildings, QStringLiteral("三维建筑"));
    const QString resourceText = names.isEmpty()
        ? mapText(QStringLiteral("地图资源"))
        : names.join(mapText(QStringLiteral("、")));

    if (snapshot.totalTasks > 1)
    {
        const int percent = snapshot.percent();
        if (map_loading_bar_->minimum() != 0 || map_loading_bar_->maximum() != 100)
        {
            map_loading_bar_->setRange(0, 100);
        }
        map_loading_bar_->setValue(percent);
        map_loading_label_->setText(
            mapText(QStringLiteral("正在加载 %1 (%2/%3 · %4%)"))
                .arg(resourceText)
                .arg(snapshot.completedTasks)
                .arg(snapshot.totalTasks)
                .arg(percent));
    }
    else
    {
        if (map_loading_bar_->minimum() != 0 || map_loading_bar_->maximum() != 0)
        {
            map_loading_bar_->setRange(0, 0);
        }
        map_loading_label_->setText(mapText(QStringLiteral("正在加载 %1…")).arg(resourceText));
    }

    if (!map_loading_bubble_->isVisible())
    {
        map_loading_bubble_->show();
    }
    positionMapOverlays();
}

void Map3DWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    if (side_panel_toggle_ && width() < 960 && event->oldSize().width() >= 960)
        side_panel_toggle_->setChecked(false);
    positionMapOverlays();
}

Map3DWindow::~Map3DWindow()
{
    if (UiStallTracer::isEnabled()) UiStallTracer::setMapBucket(MapTraceBucket::MapClosed);
    local_tiles_validation_ = nullptr;
    invalidateSessionLoadRequest();
    if (session_load_watcher_)
    {
        auto* watcher = static_cast<QFutureWatcher<
            VaporView::Ground::Session::SessionTrajectoryRenderLoadResult>*>(session_load_watcher_);
        QObject::disconnect(watcher, nullptr, this, nullptr);
        watcher->cancel();
        watcher->setParent(nullptr);
        watcher->deleteLater();
        session_load_watcher_ = nullptr;
    }
    if (sentinel2_auto_load_timer_)
    {
        sentinel2_auto_load_timer_->stop();
    }
    if (view_)
    {
        view_->shutdown();
    }
}

void Map3DWindow::configureViewSignals()
{
    if (!view_)
    {
        return;
    }

    view_->setObjectName(QStringLiteral("map3DView"));
    connect(view_, &OsgEarthViewWidget::imageryFallbackNotice, this, [this]() {
        showMapNotice(mapText(QStringLiteral("部分影像缺失：周边区域统一使用同源较低级别影像；仍无数据处显示灰色。")));
    });
    connect(view_, &OsgEarthViewWidget::performanceUpdated, this, [this]() { updateStatus(nullptr); });
    connect(view_,
            &OsgEarthViewWidget::trajectorySampleSelected,
            this,
            &Map3DWindow::showSelectedTrajectorySample);
    connect(view_, &OsgEarthViewWidget::trajectorySampleSelectionCleared, this, [this]() {
        clearSelectedTrajectorySample();
        updateStatus(nullptr);
    });
}

void Map3DWindow::applyCurrentControlsToView()
{
    if (!view_)
    {
        return;
    }

    view_->setFollowAircraft(follow_action_ && follow_action_->isChecked());
    view_->setMaxVisibleSamples(max_visible_samples_);
    applyHeatControlsToView();
    if (track_line_visible_action_)
    {
        view_->setTrackLineVisible(track_line_visible_action_->isChecked());
    }
    if (track_points_visible_action_)
    {
        view_->setTrackPointsVisible(track_points_visible_action_->isChecked());
    }
    if (track_line_width_spin_)
    {
        view_->setTrackLineWidth(static_cast<float>(track_line_width_spin_->value()));
    }
    if (track_point_size_spin_)
    {
        view_->setTrackPointSize(static_cast<float>(track_point_size_spin_->value()));
    }
    for (std::size_t index = 0; index < kMap3DLayerCount; ++index)
    {
        view_->setLayerVisible(static_cast<Map3DLayer>(index), layer_visibility_[index]);
    }
    view_->setBaseMapSource(base_map_source_);
    view_->setDemSource(dem_source_);
    view_->setOsmSource(osm_source_);
    view_->setBuildingsSource(buildings_source_);
}

void Map3DWindow::startRendering()
{
    if (isMap3DHeadlessTest())
    {
        return;
    }
    if (view_)
    {
        statusBar()->showMessage(mapText(QStringLiteral("3D 渲染已启动。")), 3000);
        return;
    }
    if (!render_stack_)
    {
        statusBar()->showMessage(mapText(QStringLiteral("无法创建 3D 渲染视图。")), 8000);
        return;
    }

    statusBar()->showMessage(mapText(QStringLiteral("正在启动 3D 渲染视图...")));
    // Create GL only after the loading state has painted. Its native child
    // owns RHI composition, so enabling GL does not recreate the raster window.
    render_host_ = new QWidget;
    render_host_->setCursor(Qt::ArrowCursor);
    render_host_->installEventFilter(this);
    auto* viewLayout = new QVBoxLayout(render_host_);
    viewLayout->setContentsMargins(0, 0, 0, 0);
    view_ = new OsgEarthViewWidget(render_host_, true);
    view_->setObjectName(QStringLiteral("map3DView"));
    view_->setCursor(Qt::ArrowCursor);
    view_->installEventFilter(this);
    viewLayout->addWidget(view_);
    // Reparent overlays into view_ before render_host_ becomes a native child
    // HWND in render_stack_, so Qt does not promote those sibling overlays (and
    // transitively view_ and TrajectorySampleInfoCard) into native Win32 child
    // HWNDs whose alpha=0 corners/gaps render as opaque black.
    map_notice_label_->setParent(view_);
    if (map_loading_bubble_)
    {
        map_loading_bubble_->setParent(view_);
    }
    if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
    {
        controls->setParent(view_);
    }
#ifdef Q_OS_WIN
    render_host_->setAttribute(Qt::WA_DontCreateNativeAncestors);
    render_host_->setAttribute(Qt::WA_NativeWindow);
#endif
    render_stack_->addWidget(render_host_);
    configureViewSignals();
    // Showing the native GL child under a stationary pointer can leave a
    // previous window's or resize handle's diagonal resize cursor cached.
    connect(view_, &QOpenGLWidget::frameSwapped, this, &Map3DWindow::syncCursorUnderPointer,
            Qt::SingleShotConnection);
    connect(view_, &OsgEarthViewWidget::renderingFailed, this, [this](const QString& reason) {
        render_placeholder_label_->setText(mapText(QStringLiteral("3D 渲染已停止：%1\n可关闭窗口或查看地图文件状态。")).arg(reason));
        render_stack_->setCurrentWidget(render_placeholder_label_);
        render_host_->hide();
        render_placeholder_label_->show();
        if (map_notice_label_)
        {
            map_notice_label_->setParent(map_canvas_);
        }
        if (map_loading_bubble_)
        {
            map_loading_bubble_->setParent(map_canvas_);
            map_loading_bubble_->hide();
        }
        if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
        {
            controls->setParent(map_canvas_);
            controls->show();
            controls->raise();
        }
        positionMapOverlays();
        statusBar()->showMessage(reason);
    });
    view_->startRendering();
    if (!view_->isRenderingStarted())
    {
        return;
    }
    render_stack_->setCurrentWidget(render_host_);
    syncCursorUnderPointer();
    if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
    {
        controls->show();
        controls->raise();
    }
    positionMapOverlays();
    applyCurrentControlsToView();
    if (track_data_mode_ == TrackDataMode::Live && !live_samples_.empty())
    {
        view_->appendRenderSamples(std::vector<Geo::TrajectoryRenderSample>(live_samples_.begin(), live_samples_.end()));
        updateHeatLegend();
    }
    refreshLayerMenuAvailability();
    updateStatus(nullptr);

    QTimer::singleShot(0, this, [this]() {
        if (!view_ || !view_->isRenderingStarted()) return;
        loadInitialEarthFile();
        const QString aircraftModelPath =
            map3DSettings()
                .value(QStringLiteral("aircraftModelPath"))
                .toString();
        if (!aircraftModelPath.isEmpty() && view_)
        {
            statusBar()->showMessage(mapText(QStringLiteral("正在后台加载飞机模型: %1")).arg(aircraftModelPath));
            view_->loadAircraftModelAsync(aircraftModelPath, [this, aircraftModelPath](bool loaded) {
                statusBar()->showMessage(
                    loaded
                        ? mapText(QStringLiteral("已加载飞机模型: %1")).arg(aircraftModelPath)
                        : mapText(QStringLiteral("飞机模型加载失败，已保留当前标记: %1")).arg(aircraftModelPath),
                    7000);
                refreshDiagnosticsText();
            });
        }
    });
}

void Map3DWindow::createLayerMenu(QToolBar* toolbar)
{
    if (!toolbar)
    {
        return;
    }

    layers_menu_ = new VaporView::SingleLevelPopupMenu(this);
    layers_menu_->setTitle(mapText(QStringLiteral("地图图层")));
    layers_menu_->setObjectName(QStringLiteral("map3DLayersMenu"));
    layers_menu_->setPanelPadding(12);
    layers_menu_->setCornerRadius(10);

    auto* controls = new QWidget(centralWidget());
    controls->setObjectName(QStringLiteral("map3DCornerControls"));
    controls->setAutoFillBackground(false);
    auto* layout = new QVBoxLayout(controls);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* locate = new QToolButton(controls);
    locate->setObjectName(QStringLiteral("map3DLocateButton"));
    locate->setToolTip(mapText(QStringLiteral("定位到飞机")));
    locate->setAccessibleName(mapText(QStringLiteral("定位到飞机")));
    locate->setFixedSize(40, 40);
    locate->setIconSize(QSize(22, 22));
    connect(locate, &QToolButton::clicked, this, &Map3DWindow::flyToAircraft);
    layout->addWidget(locate);
    layers_action_ = new QAction(mapText(QStringLiteral("图层")), this);
    layers_action_->setObjectName(QStringLiteral("map3DLayersAction"));
    layers_action_->setMenu(layers_menu_);
    layers_action_->setToolTip(mapText(QStringLiteral("地图图层")));
    layers_action_->setStatusTip(mapText(QStringLiteral("选择 3D 地图中显示的基础、专题与任务图层")));
    auto* button = new QToolButton(controls);
    button->setDefaultAction(layers_action_);
    button->setObjectName(QStringLiteral("map3DLayersButton"));
    button->setAccessibleName(mapText(QStringLiteral("地图图层")));
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setFixedSize(40, 40);
    button->setIconSize(QSize(22, 22));
    layout->addWidget(button);
    controls->adjustSize();

    for (std::size_t index = 0; index < kMap3DLayerCount; ++index)
    {
        const auto layer = static_cast<Map3DLayer>(index);
        const bool visible = layerVisible(layer);

        auto* row = new VaporView::SingleLevelPopupMenuRow(layers_menu_);
        row->setObjectName(QStringLiteral("map3DLayerRow_%1").arg(layerObjectName(layer)));
        row->setText(layerLabel(layer));
        row->setChecked(visible);
        configureLayerMenuRow(row);
        layer_rows_[index] = row;

        QWidgetAction* action = layers_menu_->addRow(row);
        action->setObjectName(QStringLiteral("map3DLayer_%1").arg(layerObjectName(layer)));
        action->setText(layerLabel(layer));
        action->setCheckable(true);
        action->setChecked(visible);
        action->setStatusTip(layerDescription(layer));
        layer_actions_[index] = action;
        // Triggering the QWidgetAction makes QMenu hide before the shared
        // keep-open fallback reopens it. Layer rows only toggle state, so use
        // a separate button action and update the menu action without triggering.
        auto* toggleAction = new QAction(action->text(), row);
        toggleAction->setCheckable(true);
        toggleAction->setChecked(visible);
        row->setDefaultAction(toggleAction);
        disconnect(row, &QToolButton::pressed, layers_menu_, nullptr);
        connect(toggleAction, &QAction::toggled, action, &QAction::setChecked);
        connect(action, &QAction::toggled, toggleAction, &QAction::setChecked);
        connect(action, &QAction::toggled, this, [this, layer](bool checked) {
            setLayerVisible(layer, checked, true);
        });

        if (view_)
        {
            view_->setLayerVisible(layer, visible);
        }
    }

    connect(layers_menu_, &QMenu::aboutToShow, this, [this]() {
        refreshLayerMenuTheme();
        refreshLayerMenuAvailability();
    });
    refreshLayerMenuTheme();
    refreshLayerMenuAvailability();
}

void Map3DWindow::setLayerVisible(Map3DLayer layer, bool visible, bool announce)
{
    const std::size_t index = layerIndex(layer);
    if (index >= layer_visibility_.size())
    {
        return;
    }

    layer_visibility_[index] = visible;
    if (layer_actions_[index] && layer_actions_[index]->isChecked() != visible)
    {
        const QSignalBlocker blocker(layer_actions_[index]);
        layer_actions_[index]->setChecked(visible);
    }
    if (layer_rows_[index])
    {
        layer_rows_[index]->setChecked(visible);
    }
    if (view_)
    {
        view_->setLayerVisible(layer, visible);
        if (visible && (layer == Map3DLayer::RoadNetwork || layer == Map3DLayer::Hydrography
                        || layer == Map3DLayer::DigitalElevation || layer == Map3DLayer::Buildings3D)
            && map_selection_.mode == MapDataMode::LocalGridOnly && !view_->hasEarthMap()
            && view_->isRenderingStarted() && !VaporView::settingsWritesSuspended() && view_->loadOnlineGlobe())
        {
            latest_earth_load_ = view_->earthLoadDiagnostics();
            applySelectedSatelliteImagery(false);
        }
    }

    QSettings layerSettings = map3DSettings();
    VaporView::setPersistentSetting(layerSettings, layerSettingKey(layer), visible);

    if (layer == Map3DLayer::SatelliteImagery)
    {
        if (visible && view_ && view_->hasEarthMap() && !view_->layerAvailable(Map3DLayer::SatelliteImagery))
        {
            applySelectedSatelliteImagery(false);
        }
        updateSentinel2AutoLoadTimer();
    }
    else if (layer == Map3DLayer::Buildings3D
             && visible
             && view_
             && !view_->hasLocal3DTilesPreview()
             && canLoadLocal3DTiles())
    {
        loadConfiguredLocal3DTiles(false);
    }

    refreshLayerMenuAvailability();
    updateStatus(nullptr, true);
    if (announce)
    {
        const bool available = view_ ? view_->layerAvailable(layer) : false;
        const QString state = visible ? mapText(QStringLiteral("显示")) : mapText(QStringLiteral("隐藏"));
        statusBar()->showMessage(
            available || !visible
                ? QStringLiteral("%1：%2").arg(layerLabel(layer), state)
                : mapText(QStringLiteral("%1：已设为显示，当前场景加载该数据后自动生效")).arg(layerLabel(layer)),
            4500);
    }
}

bool Map3DWindow::layerVisible(Map3DLayer layer) const
{
    const std::size_t index = layerIndex(layer);
    return index < layer_visibility_.size() && layer_visibility_[index];
}

void Map3DWindow::refreshLayerMenuTheme()
{
    const bool dark = isDarkThemeEnabled();
    const QColor primary = appThemeColor(AppThemeColor::Primary, dark);
    const QColor textSecondary = appThemeColor(AppThemeColor::TextSecondary, dark);
    applyMapModeButtonStyle(map_mode_button_, dark);
    const bool sessionTarget = track_data_mode_ == TrackDataMode::Live
        && (replay_render_storage_ || (session_load_watcher_ && !session_load_watcher_->isCanceled()));
    applyMapModeButtonIcon(map_mode_button_, sessionTarget, dark);
    applyMapSessionProgressStyle(session_progress_dialog_, dark);

    if (open_session_action_)
        open_session_action_->setIcon(map3DIcon(QStringLiteral("folder-open"), primary));
    if (clear_track_action_)
        clear_track_action_->setIcon(map3DIcon(QStringLiteral("trash-2"), textSecondary));
    if (display_action_)
        display_action_->setIcon(map3DIcon(QStringLiteral("sliders-horizontal"), primary));
    if (side_panel_toggle_)
    {
        const bool expanded = side_panel_toggle_->isChecked();
        side_panel_toggle_->setIcon(map3DIcon(
            expanded ? QStringLiteral("panel-right-close") : QStringLiteral("panel-right-open"),
            expanded ? primary : textSecondary));
    }

    if (auto* toolbar = findChild<QToolBar*>(QStringLiteral("map3DToolbar")))
    {
        const QString arrow = QDir::fromNativeSeparators(firstExistingMap3DFile(
            map3DRuntimeRootCandidates(), {dark ? QStringLiteral("resources/lucide/chevron-down-primary-dark.svg")
                                               : QStringLiteral("resources/lucide/chevron-down-primary.svg")}));
        const QString style = applyAppThemeTokens(QStringLiteral(
            "QToolBar#map3DToolbar { background: @vv-surface; border: none; border-bottom: 1px solid @vv-border; spacing: 6px; padding: 5px 10px; }"
            "QToolBar#map3DToolbar::separator { width: 1px; background: @vv-border; margin: 4px 2px; }"
            "QToolBar#map3DToolbar QToolButton { background: transparent; color: @vv-text; border: 1px solid transparent; border-radius: 6px; padding: 5px 10px; font-size: 13px; font-weight: 500; min-height: 22px; }"
            "QToolBar#map3DToolbar QToolButton:hover { background: @vv-title-hover; border-color: @vv-border; }"
            "QToolBar#map3DToolbar QToolButton:pressed { background: @vv-surface-alt; border-color: @vv-border-strong; }"
            "QToolBar#map3DToolbar QToolButton:checked { background: @vv-primary-subtle; border-color: @vv-primary; color: @vv-primary; font-weight: 600; }"
            "QToolBar#map3DToolbar QToolButton:checked:hover { background: @vv-primary-subtle-pressed; border-color: @vv-primary; color: @vv-primary; }"
            "QToolBar#map3DToolbar QToolButton:disabled { background: transparent; color: @vv-text-disabled; border-color: transparent; }"
            "QToolBar#map3DToolbar QToolButton#map3DMoreButton { background: transparent; border: 1px solid transparent; padding: 5px 28px 5px 10px; }"
            "QToolBar#map3DToolbar QToolButton#map3DMoreButton:hover { background: @vv-title-hover; border-color: @vv-border; }"
            "QToolBar#map3DToolbar QToolButton#map3DSidePanelToggleButton { padding: 5px 10px; }"
            "QToolButton#map3DMoreButton::menu-indicator { image: url(\"%1\"); width: 15px; height: 15px; subcontrol-origin: padding; subcontrol-position: right center; right: 7px; }").arg(arrow), dark);
        if (toolbar->styleSheet() != style) toolbar->setStyleSheet(style);
    }
    if (main_splitter_)
    {
        const QString splitterStyle = applyAppThemeTokens(QStringLiteral(
            "QSplitter#map3DMainSplitter { background: @vv-surface; }"
            "QSplitter#map3DMainSplitter::handle:horizontal { width: 6px; background: @vv-surface; border-left: 1px solid @vv-border; }"
            "QSplitter#map3DMainSplitter::handle:horizontal:hover { background: @vv-primary-subtle; border-left: 1px solid @vv-primary; }"), dark);
        if (main_splitter_->styleSheet() != splitterStyle) main_splitter_->setStyleSheet(splitterStyle);
    }
    if (auto* panel = findChild<QWidget*>(QStringLiteral("map3DLiveDataSidePanel")))
    {
        const QPalette palette = appThemePalette(dark);
        panel->setPalette(palette);
        panel->setAutoFillBackground(true);
        const QString comboChevron = QDir::fromNativeSeparators(firstExistingMap3DFile(
            map3DRuntimeRootCandidates(), {QStringLiteral("resources/lucide/combo-chevron.svg")}));
        panel->setStyleSheet(applyAppThemeTokens(QStringLiteral(
            "QFrame#map3DLiveDataSidePanel { background: @vv-surface; color: @vv-text; border: none; }"
            "QScrollArea#map3DLiveDataScroll { background: @vv-surface; border: none; }"
            "QWidget#map3DLiveDataScrollViewport, QWidget#map3DLiveDataScrollContent { background: @vv-surface; }"
            "QLabel#map3DSessionBanner { background: @vv-primary-subtle; color: @vv-primary; border: 1px solid @vv-primary; border-radius: 8px; padding: 6px 10px; font-size: 12px; font-weight: 600; }"
            "QFrame[mapSectionCard=\"true\"] { background: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 10px; }"
            "QWidget[mapCardHeader=\"true\"] { background: @vv-surface-raised; border: none; border-bottom: 1px solid @vv-border; border-top-left-radius: 9px; border-top-right-radius: 9px; }"
            "QWidget#map3DLiveReadingsBody, QWidget#map3DProfileBody { background: transparent; border: none; }"
            "QLabel#map3DLiveDataHeading, QLabel#map3DProfileHeading { background: transparent; color: @vv-text-strong; font-size: 13px; }"
            "QLabel#map3DProfileCaption { background: transparent; color: @vv-text-secondary; font-size: 12px; }"
            "QFrame[mapMetricTile=\"hero\"] { background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame[mapMetricTile=\"wide\"] { background: @vv-field-bg; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame[mapMetricTile=\"cell\"] { background: @vv-field-bg; border: 1px solid @vv-border; border-radius: 8px; }"
            "QFrame#map3DLiveDataSidePanel QLabel { background: transparent; color: @vv-text; }"
            "QFrame#map3DLiveDataSidePanel QComboBox { background: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 8px; padding: 0px 8px; min-height: 28px; max-height: 28px; font-size: 12px; }"
            "QFrame#map3DLiveDataSidePanel QComboBox:hover { border-color: @vv-border-strong; }"
            "QFrame#map3DLiveDataSidePanel QComboBox:focus { border-color: @vv-primary; }"
            "QFrame#map3DLiveDataSidePanel QComboBox::drop-down { border: none; width: 18px; }"
            "QFrame#map3DLiveDataSidePanel QComboBox::down-arrow { image: url(\"%1\"); width: 13px; height: 13px; margin-right: 4px; }").arg(comboChevron), dark));
        if (auto* scroll = panel->findChild<QScrollArea*>(QStringLiteral("map3DLiveDataScroll")))
        {
            scroll->setPalette(palette);
            scroll->viewport()->setPalette(palette);
            scroll->viewport()->setAutoFillBackground(true);
            if (auto* content = scroll->widget()) content->setPalette(palette);
        }
        if (live_panel_) live_panel_->refreshTheme();
    }
    if (auto* legend = findChild<QFrame*>(QStringLiteral("map3DMainHeatLegendBar")))
    {
        legend->setPalette(appThemePalette(dark));
        legend->setAutoFillBackground(true);
        legend->setStyleSheet(applyAppThemeTokens(QStringLiteral(
            "QFrame#map3DMainHeatLegendBar { background: @vv-surface; color: @vv-text; border: none; }"
            "QFrame#map3DMainHeatLegendPill { background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 8px; }"
            "QLabel#map3DMainHeatLegendText { background: transparent; color: @vv-text-secondary; font-size: 12px; font-family: \"Cascadia Mono\", \"Consolas\", \"Segoe UI\", sans-serif; }"), dark));
    }
    if (auto* bar = statusBar())
    {
        const QString statusStyle = applyAppThemeTokens(QStringLiteral(
            "QStatusBar { background: @vv-surface; border-top: 1px solid @vv-border; color: @vv-text-secondary; font-size: 12px; padding: 2px 10px; }"
            "QStatusBar::item { border: none; }"
            "QStatusBar QLabel { background: transparent; color: @vv-text-secondary; font-size: 12px; }"), dark);
        if (bar->styleSheet() != statusStyle) bar->setStyleSheet(statusStyle);
    }
    if (auto* panel = findChild<QDialog*>(QStringLiteral("map3DDisplayPanel")))
    {
        panel->setPalette(appThemePalette(dark));
        const QString comboChevron = QDir::fromNativeSeparators(firstExistingMap3DFile(
            map3DRuntimeRootCandidates(), {QStringLiteral("resources/lucide/combo-chevron.svg")}));
        const QString upArrow = QDir::fromNativeSeparators(firstExistingMap3DFile(
            map3DRuntimeRootCandidates(), {dark ? QStringLiteral("resources/lucide/chevron-up-dark.svg")
                                               : QStringLiteral("resources/lucide/chevron-up.svg")}));
        const QString downArrow = QDir::fromNativeSeparators(firstExistingMap3DFile(
            map3DRuntimeRootCandidates(), {dark ? QStringLiteral("resources/lucide/chevron-down-dark.svg")
                                               : QStringLiteral("resources/lucide/chevron-down.svg")}));
        panel->setStyleSheet(applyAppThemeTokens(QStringLiteral(
            "QDialog#map3DDisplayPanel, QWidget#customTitleBarContent, QWidget#map3DDisplayContent { background: @vv-surface; color: @vv-text; }"
            "QFrame[mapDisplayCard=\"true\"] { background: @vv-surface-raised; border: 1px solid @vv-border; border-radius: 10px; }"
            "QWidget#map3DPaletteField, QWidget#map3DTrackVisibilityRow { background: transparent; border: none; }"
            "QLabel[mapDisplayCardTitle=\"true\"] { color: @vv-primary; font-size: 13px; font-weight: 700; padding-bottom: 2px; }"
            "QLabel { background: transparent; color: @vv-text; font-size: 13px; }"
            "QLabel#map3DHeatLegendLabel { background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 6px; padding: 5px 8px; color: @vv-text-secondary; font-size: 12px; font-family: \"Cascadia Mono\", \"Consolas\", monospace; }"
            "QLabel#map3DDisplayRefreshStatus { background: @vv-surface-alt; border: 1px solid @vv-border; border-radius: 9px; padding: 2px 8px; color: @vv-text-secondary; font-size: 11px; font-weight: 600; }"
            "QComboBox, QSpinBox { background: @vv-field-bg; color: @vv-text; border: 1px solid @vv-border; border-radius: 8px; padding: 0px 10px; min-height: 28px; max-height: 28px; font-size: 13px; }"
            "QComboBox:hover, QSpinBox:hover { border-color: @vv-border-strong; }"
            "QComboBox:focus, QSpinBox:focus { border-color: @vv-primary; }"
            "QComboBox:disabled, QSpinBox:disabled { background: @vv-surface-alt; color: @vv-text-muted; }"
            "QComboBox::drop-down { border: none; width: 20px; }"
            "QComboBox::down-arrow { image: url(\"%1\"); width: 14px; height: 14px; margin-right: 4px; }"
            "QSpinBox::up-button, QSpinBox::down-button { width: 20px; border: none; background: transparent; }"
            "QSpinBox::up-arrow { image: url(\"%2\"); width: 12px; height: 12px; margin-right: 4px; }"
            "QSpinBox::down-arrow { image: url(\"%3\"); width: 12px; height: 12px; margin-right: 4px; }"
            "QToolButton { background: @vv-surface-alt; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; padding: 6px 12px; }"
            "QToolButton:checked, QToolButton:hover { background: @vv-primary-subtle; color: @vv-primary; border-color: @vv-primary; }"
            "QToolButton[customTitleBarButton=\"true\"] { background: transparent; border: none; padding: 0px; }"
            "QToolButton[customTitleBarButton=\"true\"]:hover, QToolButton[customTitleBarButton=\"true\"][titleBarHover=\"true\"] { background: @vv-title-hover; }"
            "QToolButton#windowCloseButton:hover, QToolButton#windowCloseButton[titleBarHover=\"true\"] { background: @vv-close-hover; }"
            "QCheckBox { background: transparent; color: @vv-text; spacing: 8px; font-size: 13px; }").arg(comboChevron, upArrow, downArrow), dark));
    }
    if (auto* menu = findChild<QMenu*>(QStringLiteral("map3DMoreMenu")))
    {
        const QString style = applyAppThemeTokens(QStringLiteral(
            "QMenu { background: @vv-menu-panel; color: @vv-menu-text; border: 1px solid @vv-border; border-radius: 10px; padding: 12px 0px; }"
            "QMenu::item { margin: 0px; padding: 8px 32px 8px 16px; border-radius: 0px; min-width: 190px; }"
            "QMenu::item:selected { background: @vv-menu-hover; }"
            "QMenu::item:disabled { color: @vv-menu-disabled; }"
            "QMenu::indicator { image: none; width: 18px; height: 18px; }"), dark);
        menu->setStyleSheet(style);
        for (auto* child : menu->findChildren<QMenu*>())
            child->setStyleSheet(style);
    }
    if (layers_action_)
    {
        layers_action_->setIcon(map3DIcon(QStringLiteral("layers-3"), primary));
    }
    if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
    {
        controls->setStyleSheet(applyAppThemeTokens(QStringLiteral(
            "QWidget#map3DCornerControls { background: transparent; border: none; }"
            "QToolButton { background: @vv-surface-raised; color: @vv-text; border: 1px solid @vv-border; border-radius: 8px; padding: 0px; }"
            "QToolButton:hover { background: @vv-title-hover; border-color: @vv-border-strong; }"
            "QToolButton:pressed { background: @vv-surface-alt; }"
            "QToolButton::menu-indicator { image: none; width: 0px; height: 0px; }"), dark));
        controls->findChild<QToolButton*>(QStringLiteral("map3DLocateButton"))->setIcon(
            map3DIcon(QStringLiteral("locate-fixed"), primary));
        controls->raise();
    }
    if (map_loading_bubble_)
    {
        map_loading_bubble_->setStyleSheet(applyAppThemeTokens(QStringLiteral(
            "QFrame#map3DLoadingProgressBubble { background: transparent; border: none; }"
            "QLabel#map3DLoadingProgressLabel { background: transparent; color: @vv-text; font-size: 12px; font-weight: 500; }"
            "QProgressBar#map3DLoadingProgressBar { background: @vv-surface-alt; border: none; border-radius: 3px; }"
            "QProgressBar#map3DLoadingProgressBar::chunk { background: @vv-primary; border-radius: 3px; }"), dark));
        map_loading_bubble_->update();
    }
    if (map_resource_dialog_)
    {
        for (auto* button : map_resource_dialog_->findChildren<QPushButton*>())
        {
            const QString iconName = button->property("mapResourceIcon").toString();
            if (iconName.isEmpty()) continue;
            button->setIcon(map3DIcon(iconName, primary));
            button->setStyleSheet(applyAppThemeTokens(QStringLiteral(
                "QPushButton { background: @vv-surface; color: @vv-text; border: 1px solid @vv-border; border-radius: 6px; padding: 6px 12px; }"
                "QPushButton:hover { background: @vv-title-hover; color: @vv-text; }"
                "QPushButton:disabled { color: @vv-text-muted; }"), dark));
        }
    }
    const QIcon checkIcon = map3DIcon(QStringLiteral("check"),
                                     appThemeColor(AppThemeColor::MenuCheckText, dark));
    if (auto* moreMenu = findChild<QMenu*>(QStringLiteral("map3DMoreMenu")))
    {
        if (auto* styledMenu = dynamic_cast<MapOptionsMenu*>(moreMenu)) styledMenu->setCheckIcon(checkIcon);
        for (QMenu* child : moreMenu->findChildren<QMenu*>())
            if (auto* styledMenu = dynamic_cast<MapOptionsMenu*>(child)) styledMenu->setCheckIcon(checkIcon);
    }
    for (VaporView::SingleLevelPopupMenuRow* row : layer_rows_)
    {
        if (row)
        {
            row->setCheckIcon(checkIcon);
            row->refreshTheme();
        }
    }
    if (layers_menu_)
    {
        layers_menu_->refreshTheme();
    }
}

void Map3DWindow::refreshLayerMenuAvailability()
{
    for (std::size_t index = 0; index < kMap3DLayerCount; ++index)
    {
        const auto layer = static_cast<Map3DLayer>(index);
        bool available = view_ && view_->layerAvailable(layer);
        if (!available)
        {
            switch (layer)
            {
            case Map3DLayer::BaseMap:
                available = QFileInfo(map_selection_.earthFile).isFile();
                break;
            case Map3DLayer::SatelliteImagery:
                available = onlineMapResourceConfigured(OnlineMapProvider::Tianditu)
                    || std::any_of(map_selection_.diagnostics.localImageryOptions.cbegin(),
                                   map_selection_.diagnostics.localImageryOptions.cend(),
                                   [](const LocalImageryOption& option) { return option.available; });
                break;
            case Map3DLayer::DigitalElevation:
                available = map_selection_.diagnostics.selectedDemLayerAvailable;
                break;
            case Map3DLayer::Hydrography:
            case Map3DLayer::RoadNetwork:
                available = map_selection_.mode == MapDataMode::LocalGridOnly
                    || map_selection_.diagnostics.selectedOsmLayersAvailable;
                break;
            case Map3DLayer::Buildings3D:
                available = canLoadLocal3DTiles()
                    || map_selection_.mode == MapDataMode::LocalGridOnly;
                break;
            case Map3DLayer::FlightElements:
                available = true;
                break;
            case Map3DLayer::Count:
                break;
            }
        }

        const QString availability = available
            ? mapText(QStringLiteral("当前可用"))
            : mapText(QStringLiteral("当前场景未加载；数据可用时按此设置显示"));
        QString tooltip = QStringLiteral("%1\n%2").arg(layerDescription(layer), availability);
        if ((layer == Map3DLayer::Hydrography || layer == Map3DLayer::RoadNetwork)
            && (latest_earth_load_.onlineOsmAvailable || map_selection_.mode == MapDataMode::LocalGridOnly))
            tooltip += QLatin1Char('\n') + mapText(QStringLiteral("在线 OpenStreetMap，按需加载，无需密钥"));
        if (layer_rows_[index])
        {
            layer_rows_[index]->setToolTip(tooltip);
        }
        if (layer_actions_[index])
        {
            layer_actions_[index]->setToolTip(tooltip);
        }
    }
}

void Map3DWindow::applyHeatControlsToView()
{
    if (!view_)
    {
        return;
    }
    view_->setHeatCalibrationEpochFilter(currentHeatEpoch());
    view_->setHeatMetric(heat_metric_);
    view_->setColumnCurtainMode(static_cast<ColumnCurtainMode>(curtain_mode_combo_->currentData().toInt()));
    view_->setColumnCurtainOpacity(curtain_opacity_spin_->value() / 100.f);
    view_->setWaterUnitLabel(currentWaterUnit(), currentWaterUnit(true));
    view_->setHeatPalette(heat_palette_);
    if (track_line_visible_action_)
    {
        view_->setTrackLineVisible(track_line_visible_action_->isChecked());
    }
    if (track_points_visible_action_)
    {
        view_->setTrackPointsVisible(track_points_visible_action_->isChecked());
    }
    if (track_line_width_spin_)
    {
        view_->setTrackLineWidth(static_cast<float>(track_line_width_spin_->value()));
    }
    if (track_point_size_spin_)
    {
        view_->setTrackPointSize(static_cast<float>(track_point_size_spin_->value()));
    }
}

void Map3DWindow::setDisplayRefreshStatus(const QString& status)
{
    if (display_refresh_status_)
        display_refresh_status_->setText(mapText(status));
}

void Map3DWindow::markDisplaySettingsApplied()
{
    if (!display_source_refresh_pending_)
        setDisplayRefreshStatus(view_ ? QStringLiteral("已刷新") : QStringLiteral("已设置"));
}

void Map3DWindow::focusLivePositionOnOpen(const Geo::NavSample* latest)
{
    if (!live_focus_pending_ || track_data_mode_ != TrackDataMode::Live || !isVisible()) return;
    // A position may arrive before the asynchronous Earth load, or after it.
    if (!headless_view_ && (!view_ || !view_->hasEarthMap())) return;
    Geo::NavSample target;
    if (latest) {
        if (!latest->hasLlh() || latest->fixQuality == Geo::FixQuality::Invalid) return;
        target = *latest;
    } else {
        if (!live_snapshot_.sourceConnected || !live_snapshot_.hasPosition || live_snapshot_.navStale) return;
        target.latDeg = live_snapshot_.latDeg;
        target.lonDeg = live_snapshot_.lonDeg;
        target.heightM = live_snapshot_.heightM;
        if (!target.hasLlh()) return;
    }
    if (view_ && !view_->flyToPosition(target)) return;
    live_focus_pending_ = false;
    setCameraNote(mapText(QStringLiteral("飞行器")));
}

void Map3DWindow::setLiveTelemetrySnapshot(const Map3DLiveTelemetrySnapshot& snapshot)
{
    const bool changedCalibration = live_snapshot_.calibrationEpoch != snapshot.calibrationEpoch
        || live_snapshot_.waterUnit != snapshot.waterUnit || live_snapshot_.inSituUnit != snapshot.inSituUnit;
    live_snapshot_ = snapshot;
    focusLivePositionOnOpen();
    const bool live = track_data_mode_ == TrackDataMode::Live;
    if (live_panel_->isVisible()) live_panel_->setReadings(snapshot, !live);
    if (live && changedCalibration) {
        if (view_) {
            view_->setWaterUnitLabel(currentWaterUnit(), currentWaterUnit(true));
            view_->setHeatCalibrationEpochFilter(currentHeatEpoch());
        }
        if (Geo::isWaterConcentrationMetric(heat_metric_)) updateHeatLegend();
    }
}

void Map3DWindow::setWaterProfileProviders(Map3DProfileRevisionProvider revisionProvider, Map3DWaterProfileProvider snapshotProvider)
{
    live_panel_->setProviders(std::move(revisionProvider), std::move(snapshotProvider));
}

std::optional<std::uint32_t> Map3DWindow::currentHeatEpoch() const
{
    const auto mode = curtain_mode_combo_ ? static_cast<ColumnCurtainMode>(curtain_mode_combo_->currentData().toInt()) : ColumnCurtainMode::Auto;
    if (!Geo::isWaterConcentrationMetric(heat_metric_) && mode != ColumnCurtainMode::ColumnTotal
        && mode != ColumnCurtainMode::PathMean) return std::nullopt;
    return track_data_mode_ == TrackDataMode::Live ? live_snapshot_.calibrationEpoch : 1u;
}

QString Map3DWindow::currentWaterUnit(bool inSitu) const
{
    const auto& inSituUnit = track_data_mode_ == TrackDataMode::Live ? live_snapshot_.inSituUnit : session_in_situ_unit_;
    if (inSitu && !inSituUnit.isEmpty()) return inSituUnit;
    return track_data_mode_ == TrackDataMode::Live ? live_snapshot_.waterUnit : session_water_unit_;
}

void Map3DWindow::updateHeatLegend()
{
    if (!heat_legend_label_) return;
    using namespace VaporView::Geo;
    HeatRange range;
    if (view_) range = view_->heatRange();
    else if (headless_view_) range = calculateHeatRange(headless_render_samples_, heat_metric_, currentHeatEpoch());
    else if (track_data_mode_ == TrackDataMode::Live && isVisible()) {
        const auto epoch = currentHeatEpoch();
        for (const auto& sample : live_samples_)
            accumulateHeatRange(range, metricValueForEpoch(sample, heat_metric_, epoch));
    }
    const bool english = qApp->property("vaporViewEnglish").toBool();
    const QString name = heatMetricName(heat_metric_, english);
    const QString text = range.valid
        ? QStringLiteral("%1 · %2 – %3 %4 · n=%5").arg(name, formatHeatValue(range.minimum),
            formatHeatValue(range.maximum), heatMetricUnit(heat_metric_, currentWaterUnit(heat_metric_ == Geo::HeatMetric::InSituWaterConcentration))).arg(range.validCount)
        : name + (english ? QStringLiteral(" · No valid heat data (n=0)") : QStringLiteral(" · 暂无有效热力数据 (n=0)"));
    heat_legend_label_->setText(range.valid || english ? text : name + QStringLiteral(" · 无有效数据 (n=0)"));
    if (main_legend_label_)
    {
        main_legend_label_->setText(text);
        main_legend_label_->setToolTip(text);
        if (auto* pill = main_legend_label_->parentWidget())
        {
            const int textWidth = main_legend_label_->fontMetrics().horizontalAdvance(text);
            pill->setMaximumWidth(76 + 8 + 20 + textWidth + 10);
        }
    }
}

void Map3DWindow::updateMapModeUi()
{
    const bool live = track_data_mode_ == TrackDataMode::Live;
    live_panel_->setReadings(live_snapshot_, !live);
    const bool loading = session_load_watcher_ && !session_load_watcher_->isCanceled();
    map_mode_button_->setText(mapText(live
        ? (replay_render_storage_ || loading
            ? QStringLiteral("返回 Session 回放") : QStringLiteral("实时地图"))
        : QStringLiteral("回到实时地图")));
    map_mode_button_->setEnabled(!live || replay_render_storage_ || loading);
    applyMapModeButtonIcon(map_mode_button_, live && (replay_render_storage_ || loading), isDarkThemeEnabled());
    map_mode_button_->setMinimumWidth(map_mode_button_->fontMetrics().horizontalAdvance(map_mode_button_->text())
                                      + map_mode_button_->iconSize().width() + 30);
    map_mode_button_->setAccessibleName(map_mode_button_->text());
    setWindowTitle(mapText(live ? QStringLiteral("VaporView 三维地图 - 实时")
                               : QStringLiteral("VaporView 三维地图 - Session 回放")));
    navigation_source_combo_->setEnabled(!live && !loaded_session_directory_.isEmpty());
    if (auto* clear = findChild<QAction*>(QStringLiteral("map3DClearTrackAction")))
        clear->setEnabled(live);
}

void Map3DWindow::setSessionMapActive(bool active)
{
    live_focus_pending_ = false;
    track_data_mode_ = active ? TrackDataMode::Session : TrackDataMode::Live;
    replay_timer_->stop();
    replay_.pause();
    replay_tick_clock_.invalidate();
    clearSelectedTrajectorySample();
    has_latest_status_sample_ = false;
    latest_camera_note_.clear();
    if (view_) {
        view_->clearTrack();
        view_->setHeatCalibrationEpochFilter(currentHeatEpoch());
        view_->setWaterUnitLabel(currentWaterUnit(), currentWaterUnit(true));
    }
    headless_sample_count_ = 0;
    headless_samples_.clear();
    headless_render_samples_.clear();
    if (active && replay_render_storage_)
    {
        if (view_) view_->setSamples(replay_render_storage_);
        if (headless_view_)
        {
            headless_render_samples_ = *replay_render_storage_;
            for (const auto& sample : *replay_render_storage_)
                headless_samples_.push_back(sample.navigation);
        }
        const QSignalBlocker blocker(navigation_source_combo_);
        auto* model = qobject_cast<QStandardItemModel*>(navigation_source_combo_->model());
        if (model) model->item(1)->setEnabled(VaporView::Ppk::PpkProcessor::status(loaded_session_directory_).completed);
        navigation_source_combo_->setCurrentIndex(
            VaporView::Ppk::sessionNavigationSource(loaded_session_directory_) == VaporView::Ppk::NavigationSource::Ppk ? 1 : 0);
        recordTrackSource(mapText(QStringLiteral("会话")), replay_.currentSample(), session_track_note_);
        if (headless_view_) headless_sample_count_ = static_cast<int>(headless_samples_.size());
        updateStatus(replay_.currentSample());
        autoFocusTrack(mapText(QStringLiteral("自动轨迹视角")));
    }
    else
    {
        const std::vector<VaporView::Geo::TrajectoryRenderSample> samples = active
            ? std::vector<VaporView::Geo::TrajectoryRenderSample>{}
            : std::vector<VaporView::Geo::TrajectoryRenderSample>(live_samples_.begin(), live_samples_.end());
        if (view_ && !samples.empty()) view_->appendRenderSamples(samples);
        if (headless_view_) {
            headless_render_samples_ = samples;
            for (const auto& sample : samples) headless_samples_.push_back(sample.navigation);
        }
        const auto* latest = samples.empty() ? nullptr : &samples.back().navigation;
        recordTrackSource(mapText(samples.empty() ? QStringLiteral("无") : QStringLiteral("实时")), latest);
        if (latest) updateStatus(latest);
        if (!active && view_ && !samples.empty()) view_->flyToAircraft();
    }
    if (headless_view_) headless_sample_count_ = static_cast<int>(headless_samples_.size());
    if (!active && session_progress_dialog_) session_progress_dialog_->hide();
    updateMapModeUi();
    updateHeatLegend();
    updateReplayUi();
    updateStatus(nullptr, true);
}

void Map3DWindow::appendSample(const VaporView::Geo::NavSample& sample)
{
    appendRenderSample(renderSampleFromNavSample(sample));
}

void Map3DWindow::appendSamples(const std::vector<VaporView::Geo::NavSample>& samples)
{
    std::vector<VaporView::Geo::TrajectoryRenderSample> renderSamples;
    renderSamples.reserve(samples.size());
    for (const auto& sample : samples) renderSamples.push_back(renderSampleFromNavSample(sample));
    appendRenderSamples(renderSamples);
}

void Map3DWindow::appendRenderSample(const VaporView::Geo::TrajectoryRenderSample& sample)
{
    appendRenderSamples({sample});
}

void Map3DWindow::appendRenderSamples(const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples)
{
    live_samples_.insert(live_samples_.end(), samples.begin(), samples.end());
    while (static_cast<int>(live_samples_.size()) > max_visible_samples_) live_samples_.pop_front();
    if (track_data_mode_ != TrackDataMode::Live) return;
    if (view_) view_->appendRenderSamples(samples);
    if (headless_view_) {
        headless_render_samples_.insert(headless_render_samples_.end(), samples.begin(), samples.end());
        for (const auto& sample : samples) headless_samples_.push_back(sample.navigation);
        const auto excess = headless_samples_.size() - live_samples_.size();
        headless_samples_.erase(headless_samples_.begin(), headless_samples_.begin() + excess);
        headless_render_samples_.erase(headless_render_samples_.begin(), headless_render_samples_.begin() + excess);
        headless_sample_count_ += static_cast<int>(samples.size());
    }
    const auto* latest = samples.empty() ? nullptr : &samples.back().navigation;
    if (latest) focusLivePositionOnOpen(latest);
    recordTrackSource(mapText(QStringLiteral("实时")), latest,
                      latest ? QString() : mapText(QStringLiteral("实时数据批次为空")));
    updateReplayUi();
    updateHeatLegend();
    updateStatus(latest, false);
}

void Map3DWindow::clearTrack()
{
    // Clearing the live track must not discard the cached Session.
    live_samples_.clear();
    if (track_data_mode_ != TrackDataMode::Live) return;
    replay_timer_->stop();
    clearSelectedTrajectorySample();
    if (view_)
    {
        view_->clearTrack();
    }
    if (headless_view_)
    {
        headless_sample_count_ = 0;
        headless_samples_.clear();
        headless_render_samples_.clear();
    }
    recordTrackSource(mapText(QStringLiteral("无")), nullptr, mapText(QStringLiteral("轨迹已清空")));
    updateReplayUi();
    updateHeatLegend();
    updateStatus(nullptr);
}

void Map3DWindow::loadSessionDirectory(const QString& sessionDir)
{
    if (sessionDir.isEmpty() || !QFileInfo(sessionDir).isDir()) {
        if (display_source_refresh_pending_) {
            display_source_refresh_pending_ = false;
            setDisplayRefreshStatus(QStringLiteral("刷新失败"));
        }
        return;
    }
    if (display_source_refresh_pending_ &&
        QFileInfo(sessionDir).absoluteFilePath() != QFileInfo(loaded_session_directory_).absoluteFilePath()) {
        display_source_refresh_pending_ = false;
        setDisplayRefreshStatus(QStringLiteral("实时更新"));
    }
    if (VaporView::settingsWritesSuspended())
    {
        Q_UNUSED(sessionDir);
        if (display_source_refresh_pending_) {
            display_source_refresh_pending_ = false;
            setDisplayRefreshStatus(QStringLiteral("已设置"));
        }
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟会话轨迹加载；未读取业务文件。")), 6000);
        return;
    }
    if (!view_ && !headless_view_)
    {
        startRendering();
    }
    const quint64 generation = ++session_load_generation_;
    setSessionMapActive(true);
    if (session_load_watcher_)
    {
        pending_session_directory_ = sessionDir;
        statusBar()->showMessage(mapText(QStringLiteral("已排队等待加载最新会话轨迹…")), 3000);
        return;
    }
    startSessionLoad(sessionDir, generation);
}

void Map3DWindow::invalidateSessionLoadRequest()
{
    if (display_source_refresh_pending_)
    {
        display_source_refresh_pending_ = false;
        setDisplayRefreshStatus(QStringLiteral("实时更新"));
    }
    if (!session_load_watcher_ && pending_session_directory_.isEmpty())
    {
        return;
    }
    ++session_load_generation_;
    if (session_progress_dialog_) { session_progress_dialog_->reset(); session_progress_dialog_->hide(); }
    pending_session_directory_.clear();
    if (session_load_watcher_)
    {
        session_load_watcher_->cancel();
    }
}

void Map3DWindow::startSessionLoad(const QString& sessionDir, quint64 generation)
{
    if (session_load_watcher_)
    {
        return;
    }
    statusBar()->showMessage(mapText(QStringLiteral("正在加载会话 轨迹及热力数据，完成后自动定位…")));
    if (!session_progress_dialog_)
    {
        session_progress_dialog_ = new MapSessionProgressDialog(this);
        applyMapSessionProgressStyle(session_progress_dialog_, isDarkThemeEnabled());
    }
    if (session_progress_dialog_)
    {
        session_progress_dialog_->setValue(0);
        session_progress_dialog_->setLabelText(mapText(QStringLiteral("正在读取 Session 数据…")));
        session_progress_dialog_->show();

    }
    auto* watcher = new QFutureWatcher<
        VaporView::Ground::Session::SessionTrajectoryRenderLoadResult>(this);
    session_load_watcher_ = watcher;
    updateStatus(nullptr, true);
    connect(watcher,
            &QFutureWatcher<VaporView::Ground::Session::SessionTrajectoryRenderLoadResult>::finished,
            this,
            [this, watcher, generation, sessionDir]() {
        if (session_load_watcher_ == watcher)
        {
            session_load_watcher_ = nullptr;
        }
        watcher->deleteLater();
        if (generation != session_load_generation_)
        {
            const QString pendingSessionDirectory = std::exchange(pending_session_directory_, {});
            if (!pendingSessionDirectory.isEmpty())
            {
                // Start the newest request in this completed callback.  A queued
                // single-shot could otherwise run after a newer user request and
                // turn an older directory back into the pending request.
                startSessionLoad(pendingSessionDirectory, session_load_generation_);
            }
            return;
        }
        // A cancelled future need not contain a result (even after finished).
        if (watcher->isCanceled() || watcher->future().resultCount() == 0) return;
        auto future = watcher->future();
        auto result = future.takeResult();
        if (!result.success)
        {
            if (display_source_refresh_pending_)
            {
                display_source_refresh_pending_ = false;
                setDisplayRefreshStatus(QStringLiteral("刷新失败"));
            }
            session_progress_dialog_->reset();
            session_progress_dialog_->hide();
            updateStatus(nullptr, true);
            statusBar()->showMessage(mapText(QStringLiteral("Session 轨迹加载失败。")), 8000);
            QMessageBox::warning(this,
                                 mapText(QStringLiteral("会话轨迹")),
                                 mapText(QStringLiteral("无法读取轨迹: %1")).arg(result.error));
            return;
        }

        VV_UI_STALL_SPAN("Map3D::sessionComplete");
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("lastSessionDir"), QFileInfo(sessionDir).absoluteFilePath());

        const QString sourceCsvPath = result.sourceCsvPath;
        const auto renderSamples =
            std::make_shared<const std::vector<VaporView::Geo::TrajectoryRenderSample>>(
                std::move(result.samples));
        const QString trackNote = result.warning.isEmpty()
            ? sourceCsvPath
            : QStringLiteral("%1 | %2").arg(sourceCsvPath, result.warning);
        const QString loadWarning = result.warning;

        if (track_data_mode_ != TrackDataMode::Live)
        {
            session_progress_dialog_->setLabelText(mapText(QStringLiteral("正在准备地图轨迹…")));
            session_progress_dialog_->setValue(90);
            session_progress_dialog_->repaint();
        }
        replay_.setRenderSamples(renderSamples);
        replay_render_storage_ = renderSamples;
        session_water_unit_ = result.waterConcentrationUnit;
        session_in_situ_unit_ = result.inSituUnit;
        loaded_session_directory_ = sessionDir;
        session_track_note_ = trackNote;
        rendered_replay_index_ = -1;
        if (display_source_refresh_pending_)
        {
            display_source_refresh_pending_ = false;
            setDisplayRefreshStatus(QStringLiteral("已刷新"));
        }
        if (track_data_mode_ == TrackDataMode::Live)
        {
            session_progress_dialog_->hide();
            updateMapModeUi();
            updateStatus(nullptr, true);
            return;
        }
        setSessionMapActive(true);
        resetAutomaticSentinel2Imagery();
        applyHeatControlsToView();
        updateHeatLegend();
        const bool focusedTrack = currentTrackSampleCount() > 0;
        applySelectedSatelliteImagery(false);
        updateReplayUi();
        updateStatus(replay_.currentSample());
        updateSentinel2AutoLoadTimer();
        if (sentinel2_auto_load_timer_->isActive())
        {
            QTimer::singleShot(0, this, [this]() {
                if (view_)
                {
                    maybeLoadSentinel2ImageryForRange(view_->earthCameraRangeM());
                }
            });
        }
        session_progress_dialog_->setValue(100);
        session_progress_dialog_->hide();
        const QString warningSuffix = loadWarning.isEmpty()
            ? QString()
            : QStringLiteral("；%1").arg(loadWarning);
        statusBar()->showMessage(mapText(QStringLiteral("已从 %2 加载 %1 个采样点%3%4"))
                                     .arg(renderSamples->size())
                                     .arg(sourceCsvPath,
                                          focusedTrack ? QStringLiteral(" (auto-focused track)") : QString(),
                                          warningSuffix),
                                 5000);
    });
    connect(watcher, &QFutureWatcherBase::progressValueChanged, this, [this, generation](int percent) {
        if (generation == session_load_generation_ && track_data_mode_ != TrackDataMode::Live)
            session_progress_dialog_->setValue(percent);
    });
    connect(watcher, &QFutureWatcherBase::progressTextChanged, this, [this, generation](const QString& stage) {
        if (generation == session_load_generation_ && track_data_mode_ != TrackDataMode::Live)
            session_progress_dialog_->setLabelText(stage);
    });
    // Workers report through the future, never through a raw window pointer.
    watcher->setFuture(QtConcurrent::run([sessionDir](
        QPromise<VaporView::Ground::Session::SessionTrajectoryRenderLoadResult>& promise) {
        promise.setProgressRange(0, 100);
        auto result = VaporView::Ground::Session::SessionTrajectoryRenderLoader::loadSessionDirectory(sessionDir,
            [&promise](int percent, const QString& stage) {
                promise.setProgressValueAndText(percent, stage);
            });
        if (result.success) {
            QString warning;
            VaporView::Ground::Calibration::attachRecordedConcentrationsToSamples(
                sessionDir, result.sampleRecordTimestampsUs, result.samples, result.waterConcentrationUnit, warning, 1'000'000ULL, 1, &result.inSituUnit);
            if (!warning.isEmpty()) {
                if (!result.warning.isEmpty()) result.warning += QStringLiteral(" · ");
                result.warning += warning;
            }
        }
        promise.addResult(std::move(result));
    }));
}

void Map3DWindow::noteLiveSampleDrop(const QString& source, const QString& reason, qint64 recordTimestampUs)
{
    latest_drop_source_ = source.isEmpty() ? mapText(QStringLiteral("实时")) : source;
    latest_drop_reason_ = reason.isEmpty() ? mapText(QStringLiteral("未知")) : reason;
    latest_drop_record_timestamp_us_ = recordTimestampUs;
    refreshDiagnosticsText();
    updateStatus(nullptr);
}
void Map3DWindow::loadInitialEarthFile()
{
    if (VaporView::settingsWritesSuspended())
    {
        latest_earth_load_.requestedPath.clear();
        latest_earth_load_.failureReason = mapText(QStringLiteral("界面测试模式；未尝试加载外部地图场景。"));
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 地图网络加载已禁用；仍可显示模拟轨迹。")), 6000);
        return;
    }
    const MapDataSelection autoSelection =
        map_data_manager_.selectBestAvailableMap(MapDataScanMode::LightweightStartup);
    const MapDataSelection startupSelection = selectionForLightweightStartup(autoSelection);
    QSettings settings = map3DSettings();
    const QString persistedPath = settings.value(QStringLiteral("lastEarthFile")).toString();
    const bool hasPersistedCustomEarth =
        !persistedPath.isEmpty() && !map_data_manager_.isBuiltInEarthFile(persistedPath);
    const QString initialPath = hasPersistedCustomEarth ? persistedPath : startupSelection.earthFile;
    if (!view_ || !QFileInfo(initialPath).isFile())
    {
        if (view_ && startupSelection.mode == MapDataMode::LocalGridOnly
            && (layerVisible(Map3DLayer::RoadNetwork) || layerVisible(Map3DLayer::Hydrography)
                || layerVisible(Map3DLayer::DigitalElevation) || layerVisible(Map3DLayer::Buildings3D))
            && (view_->hasEarthMap() || view_->loadOnlineGlobe()))
        {
            latest_earth_load_ = view_->earthLoadDiagnostics();
            setMapSelection(startupSelection, MapDataScanMode::LightweightStartup);
            resetAutomaticSentinel2Imagery();
            if (canLoadLocal3DTiles()) loadConfiguredLocal3DTiles(false);
            applySelectedSatelliteImagery(false);
            updateSentinel2AutoLoadTimer();
            return;
        }
        latest_earth_load_ = {};
        latest_earth_load_.requestedPath = initialPath;
        latest_earth_load_.failureReason = mapText(QStringLiteral("所选地图场景文件不存在。"));
        setMapSelection(startupSelection, MapDataScanMode::LightweightStartup);
        statusBar()->showMessage(mapText(QStringLiteral("未找到默认 Earth 文件，当前显示本地 NED 网格。")), 8000);
        return;
    }

    statusBar()->showMessage(mapText(QStringLiteral("正在后台加载 Earth 文件: %1")).arg(initialPath));
    view_->loadEarthFileAsync(initialPath, [this, autoSelection, startupSelection, initialPath, hasPersistedCustomEarth](bool loaded) {
        latest_earth_load_ = view_ ? view_->earthLoadDiagnostics() : EarthLoadDiagnostics{};
        if (!loaded && hasPersistedCustomEarth)
        {
            QSettings settings = map3DSettings();
            VaporView::removePersistentSetting(settings, QStringLiteral("lastEarthFile"));
            const QString fallbackPath = startupSelection.earthFile;
            if (view_ && QFileInfo(fallbackPath).isFile())
            {
                statusBar()->showMessage(mapText(QStringLiteral("自定义 Earth 失败，正在加载自动地图: %1")).arg(fallbackPath));
                view_->loadEarthFileAsync(fallbackPath, [this, startupSelection, fallbackPath](bool fallbackLoaded) {
                    latest_earth_load_ = view_ ? view_->earthLoadDiagnostics() : EarthLoadDiagnostics{};
                    if (!fallbackLoaded)
                    {
                        setMapSelection(startupSelection, MapDataScanMode::LightweightStartup);
                        statusBar()->showMessage(mapText(QStringLiteral("自动加载 Earth 文件失败，已保留当前场景。")), 8000);
                        return;
                    }
                    setMapSelection(startupSelection, MapDataScanMode::LightweightStartup);
                    QSettings settings = map3DSettings();
                    VaporView::setPersistentSetting(settings, QStringLiteral("lastEarthFile"), fallbackPath);
                    resetAutomaticSentinel2Imagery();
                    if (canLoadLocal3DTiles())
                    {
                        loadConfiguredLocal3DTiles(false);
                    }
                    applySelectedSatelliteImagery(false);
                    updateSentinel2AutoLoadTimer();
                    updateStatus(nullptr);
                    statusBar()->showMessage(mapText(QStringLiteral("已自动加载 Earth 文件: %1")).arg(fallbackPath), 5000);
                });
                return;
            }
        }
        if (!loaded)
        {
            setMapSelection(startupSelection, MapDataScanMode::LightweightStartup);
            statusBar()->showMessage(mapText(QStringLiteral("自动加载 Earth 文件失败，已保留当前场景: %1")).arg(initialPath), 8000);
            return;
        }
        const MapDataSelection activeSelection = initialPath == startupSelection.earthFile
            ? startupSelection
            : selectionForCustomEarth(autoSelection,
                                      initialPath,
                                      mapText(QStringLiteral("用户选择的自定义地图场景。")),
                                      mapText(QStringLiteral("使用用户选择的自定义地图场景文件。")));
        setMapSelection(activeSelection, MapDataScanMode::LightweightStartup);
        resetAutomaticSentinel2Imagery();
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("lastEarthFile"), initialPath);
        if (canLoadLocal3DTiles())
        {
            loadConfiguredLocal3DTiles(false);
        }
        applySelectedSatelliteImagery(false);
        updateSentinel2AutoLoadTimer();
        updateStatus(nullptr);
        statusBar()->showMessage(mapText(QStringLiteral("已自动加载 Earth 文件: %1")).arg(initialPath), 5000);
    });
}
void Map3DWindow::openSessionDirectory()
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟会话目录选择；未读取业务文件。")), 6000);
        return;
    }
    QSettings settings = map3DSettings();
    QString initial = settings.value(QStringLiteral("lastSessionDir")).toString();
    if (initial.isEmpty() || !QFileInfo(initial).isDir())
    {
        initial = defaultSessionDataDirectory();
    }
    const QString dir = QFileDialog::getExistingDirectory(this,
                                                          mapText(QStringLiteral("选择 Session 目录")),
                                                          initial);
    if (dir.isEmpty())
    {
        return;
    }
    VaporView::setPersistentSetting(settings, QStringLiteral("lastSessionDir"), dir);
    loadSessionDirectory(dir);
}
void Map3DWindow::openEarthFile()
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟 Earth 文件加载；未访问外部资源。")), 6000);
        return;
    }
    QSettings settings = map3DSettings();
    const QString file = QFileDialog::getOpenFileName(
        this, mapText(QStringLiteral("加载 Earth 文件")),
        settings.value(QStringLiteral("lastEarthFile")).toString(),
        mapText(QStringLiteral("osgEarth 场景 (*.earth);;所有文件 (*)")));
    if (file.isEmpty())
    {
        return;
    }
    if (!view_)
    {
        statusBar()->showMessage(mapText(QStringLiteral("请先点击“启动渲染”，再加载 Earth 文件。")), 6000);
        return;
    }
    const MapDataSelection selection =
        selectionForCustomEarth(map_data_manager_.selectBestAvailableMap(), file,
                                mapText(QStringLiteral("用户选择的自定义地图场景。")),
                                mapText(QStringLiteral("已加载用户选择的地图场景文件。")));
    statusBar()->showMessage(mapText(QStringLiteral("正在后台加载 Earth 文件: %1")).arg(file));
    view_->loadEarthFileAsync(file, [this, file, selection](bool loaded) {
        latest_earth_load_ = view_ ? view_->earthLoadDiagnostics() : EarthLoadDiagnostics{};
        if (!loaded)
        {
            QMessageBox::warning(this, QStringLiteral("osgEarth"),
                                 mapText(QStringLiteral("无法加载 Earth 文件: %1")).arg(file));
            return;
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("lastEarthFile"), file);
        setMapSelection(selection);
        resetAutomaticSentinel2Imagery();
        applySelectedSatelliteImagery(false);
        updateSentinel2AutoLoadTimer();
        const bool focusedTrack = autoFocusTrack(mapText(QStringLiteral("自动轨迹视角")));
        updateStatus(nullptr);
        statusBar()->showMessage(mapText(QStringLiteral("已加载地图场景：%1%2"))
                                     .arg(file, focusedTrack ? QStringLiteral(" (auto-focused track)") : QString()),
                                 5000);
    });
}
bool Map3DWindow::editOnlineMapResource(OnlineMapProvider provider)
{
    if (VaporView::settingsWritesSuspended()) return false;
    const auto current = configuredOnlineMapResource(provider);
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("map3DOnlineResourceDialog"));
    dialog.setWindowTitle(mapText(QStringLiteral("配置 %1")).arg(onlineMapProviderName(provider)));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* layout = new QFormLayout(&dialog);
    auto* url = new QLineEdit(current.requestUrl, &dialog);
    url->setObjectName(QStringLiteral("map3DOnlineResourceUrl"));
    auto* credential = new QLineEdit(current.credential, &dialog);
    credential->setObjectName(QStringLiteral("map3DOnlineResourceCredential"));
    credential->setEchoMode(QLineEdit::Password);
    layout->addRow(mapText(QStringLiteral("请求 URL")), url);
    layout->addRow(mapText(provider == OnlineMapProvider::Cesium ? QStringLiteral("访问 Token")
                                                                : QStringLiteral("API Key")), credential);
    const QString hint = provider == OnlineMapProvider::Tianditu
        ? QStringLiteral("使用包含 {z}、{x}、{y} 的 HTTPS 瓦片 URL，并在查询参数值中保留 {key}。")
        : provider == OnlineMapProvider::Esri
            ? QStringLiteral("使用包含 {z}、{x}、{y} 的 HTTPS 瓦片 URL。Key 随授权标头发送。")
            : QStringLiteral("使用 HTTPS Cesium ion 资源端点 URL。Token 随授权标头发送。");
    auto* instructions = new QLabel(mapText(hint), &dialog);
    instructions->setWordWrap(true);
    layout->addRow(instructions);
    auto* error = new QLabel(&dialog);
    error->setObjectName(QStringLiteral("map3DOnlineResourceError"));
    error->setWordWrap(true);
    error->hide();
    layout->addRow(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(mapText(QStringLiteral("保存")));
    buttons->button(QDialogButtonBox::Cancel)->setText(mapText(QStringLiteral("取消")));
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        const Detail::OnlineMapResource updated{url->text().trimmed(), credential->text().trimmed()};
        if (!Detail::validOnlineMapUrl(provider, updated.requestUrl))
        {
            error->setText(mapText(QStringLiteral("请输入符合上述格式的有效 HTTPS URL。")));
            error->show();
            url->setFocus();
            return;
        }
        if (!Detail::validOnlineMapCredential(updated.credential))
        {
            error->setText(mapText(QStringLiteral("请输入有效的 Key 或 Token，不能包含空白字符。")));
            error->show();
            credential->setFocus();
            return;
        }
        if (!(updated == current)) Detail::saveOnlineMapResource(provider, updated);
        dialog.accept();
    });
    dialog.resize(600, dialog.sizeHint().height());
    (current.credential.isEmpty() ? credential : url)->setFocus();
    return dialog.exec() == QDialog::Accepted;
}

void Map3DWindow::refreshOnlineMapResourceEditAction(QMenu* menu, const QString& objectName,
                                                     OnlineMapProvider provider)
{
    auto* action = menu->findChild<QAction*>(objectName);
    if (!action)
    {
        action = menu->addAction(QString());
        action->setObjectName(objectName);
        connect(action, &QAction::triggered, this, [this, provider]() {
            if (!editOnlineMapResource(provider)) return;
            if (provider == OnlineMapProvider::Cesium)
            {
                if (view_ && (dem_source_.isEmpty() || dem_source_ == QStringLiteral("online:cesium")))
                    view_->setDemSource(dem_source_);
                refreshDemSourceMenu();
            }
            else
            {
                if (satellite_imagery_source_ == onlineMapImagerySource(provider)
                    || (provider == OnlineMapProvider::Tianditu && satellite_imagery_source_.isEmpty()))
                    applySelectedSatelliteImagery(true);
                refreshSatelliteImageryMenu();
            }
        });
    }
    action->setText(mapText(QStringLiteral("配置 %1")).arg(onlineMapProviderName(provider)));
}

void Map3DWindow::selectSatelliteImagerySource(const QString& source)
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟影像模板加载；未访问外部资源。")), 6000);
        refreshSatelliteImageryMenu();
        return;
    }
    for (const auto provider : {OnlineMapProvider::Tianditu, OnlineMapProvider::Esri})
    {
        if (source != onlineMapImagerySource(provider) || onlineMapResourceConfigured(provider)) continue;
        refreshSatelliteImageryMenu(); // Undo QAction's toggle until the user saves and selection succeeds.
        if (!editOnlineMapResource(provider)) return;
        break;
    }
    const QString previous = satellite_imagery_source_;
    const bool wasVisible = layerVisible(Map3DLayer::SatelliteImagery);
    satellite_imagery_source_ = source;
    if (source.isEmpty())
    {
        if (view_)
        {
            view_->clearSelectedSatelliteImagery();
        }
        tianditu_satellite_imagery_loaded_ = false;
        resetAutomaticSentinel2Imagery();
        if (view_ && view_->hasEarthMap() && layerVisible(Map3DLayer::SatelliteImagery))
        {
            applyConfiguredTiandituSatelliteImagery(false);
            updateSentinel2AutoLoadTimer();
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("satelliteImagerySource"), source);
        refreshSatelliteImageryMenu();
        updateStatus(nullptr, true);
        statusBar()->showMessage(mapText(QStringLiteral("已恢复卫星影像自动选择。")), 5000);
        return;
    }
    if (!wasVisible) setLayerVisible(Map3DLayer::SatelliteImagery, true, false);
    if (view_ && view_->hasEarthMap() && !applySelectedSatelliteImagery(true))
    {
        satellite_imagery_source_ = previous;
        if (!wasVisible) setLayerVisible(Map3DLayer::SatelliteImagery, false, false);
        refreshSatelliteImageryMenu();
        return;
    }
    if (sentinel2_auto_load_timer_) sentinel2_auto_load_timer_->stop();
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("satelliteImagerySource"), source);
    refreshSatelliteImageryMenu();
}

void Map3DWindow::selectBaseMapSource(const QString& source)
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟影像模板加载；未访问外部资源。")), 6000);
        refreshBaseMapSourceMenu();
        return;
    }
    base_map_source_ = source;
    if (!source.isEmpty() && !layerVisible(Map3DLayer::BaseMap))
    {
        setLayerVisible(Map3DLayer::BaseMap, true, false);
    }
    if (view_)
    {
        view_->setBaseMapSource(base_map_source_);
    }
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("baseMapSource"), base_map_source_);
    refreshBaseMapSourceMenu();
    refreshLayerMenuAvailability();
    updateStatus(nullptr, true);
    const QString label = source.isEmpty() ? mapText(QStringLiteral("自动（默认）"))
        : source == QStringLiteral("local:natural_earth") ? mapText(QStringLiteral("本地 · Natural Earth"))
        : mapText(QStringLiteral("内置 · 纯色地球底图"));
    statusBar()->showMessage(mapText(QStringLiteral("已切换基础底图源：%1")).arg(label), 5000);
}

void Map3DWindow::selectDemSource(const QString& source)
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟影像模板加载；未访问外部资源。")), 6000);
        refreshDemSourceMenu();
        return;
    }
    if (source == QStringLiteral("online:cesium") && !onlineMapResourceConfigured(OnlineMapProvider::Cesium))
    {
        refreshDemSourceMenu();
        if (!editOnlineMapResource(OnlineMapProvider::Cesium)) return;
    }
    dem_source_ = source;
    if (!source.isEmpty() && !layerVisible(Map3DLayer::DigitalElevation))
    {
        setLayerVisible(Map3DLayer::DigitalElevation, true, false);
    }
    if (view_)
    {
        view_->setDemSource(dem_source_);
        const QString activeDem = view_->activeElevationSourceLabel();
        if (!activeDem.isEmpty())
        {
            map_selection_.diagnostics.selectedDemLayerAvailable = true;
            map_selection_.diagnostics.selectedElevationSource = activeDem;
        }
    }
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("demSource"), dem_source_);
    refreshDemSourceMenu();
    refreshLayerMenuAvailability();
    refreshDiagnosticsText();
    updateStatus(nullptr, true);
    const QString label = source.isEmpty() ? mapText(QStringLiteral("自动（默认）"))
        : source == QStringLiteral("local:copernicus") ? mapText(QStringLiteral("本地 · Copernicus DEM GLO-30"))
        : source == QStringLiteral("local:srtm") ? mapText(QStringLiteral("本地 · SRTM"))
        : source == QStringLiteral("online:copernicus") ? mapText(QStringLiteral("在线 · Copernicus GLO-30"))
        : source == QStringLiteral("online:cesium") ? mapText(QStringLiteral("在线 · Cesium World Terrain"))
        : mapText(QStringLiteral("内置 · 全球粗 DEM (ETOPO 2022)"));
    statusBar()->showMessage(mapText(QStringLiteral("已切换高程地形源：%1")).arg(label), 5000);
}

void Map3DWindow::selectOsmSource(const QString& source)
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟影像模板加载；未访问外部资源。")), 6000);
        refreshOsmSourceMenu();
        return;
    }
    osm_source_ = source;
    if (view_)
    {
        view_->setOsmSource(osm_source_);
    }
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("osmSource"), osm_source_);
    refreshOsmSourceMenu();
    refreshLayerMenuAvailability();
    updateStatus(nullptr, true);
    const QString label = source.isEmpty() ? mapText(QStringLiteral("自动（默认）"))
        : source == QStringLiteral("online:osm") ? mapText(QStringLiteral("在线 · OpenStreetMap 矢量"))
        : mapText(QStringLiteral("本地 · OSM GeoPackage"));
    statusBar()->showMessage(mapText(QStringLiteral("已切换 OSM 数据源：%1")).arg(label), 5000);
}

void Map3DWindow::selectBuildingsSource(const QString& source)
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟本地 3D 建筑加载；未读取外部资源。")), 6000);
        refreshBuildingsSourceMenu();
        return;
    }
    buildings_source_ = source;
    if (!source.isEmpty() && !layerVisible(Map3DLayer::Buildings3D))
    {
        setLayerVisible(Map3DLayer::Buildings3D, true, false);
    }
    if (view_)
    {
        view_->setBuildingsSource(buildings_source_);
        if (source == QStringLiteral("local:osg_tiles") && !view_->hasLocal3DTilesPreview()
            && canLoadLocal3DTiles())
        {
            loadConfiguredLocal3DTiles(false);
        }
    }
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("buildingsSource"), buildings_source_);
    refreshBuildingsSourceMenu();
    refreshLayerMenuAvailability();
    updateStatus(nullptr, true);
    const QString label = source.isEmpty() ? mapText(QStringLiteral("自动（默认）"))
        : source == QStringLiteral("local:osg_tiles") ? mapText(QStringLiteral("本地 · OSG 三维建筑"))
        : mapText(QStringLiteral("在线 · OpenFreeMap 三维建筑"));
    statusBar()->showMessage(mapText(QStringLiteral("已切换三维建筑源：%1")).arg(label), 5000);
}

bool Map3DWindow::canProbeSentinel2Imagery() const
{
    return view_ && !VaporView::settingsWritesSuspended() && satellite_imagery_source_.isEmpty()
        && layerVisible(Map3DLayer::SatelliteImagery) && !automatic_sentinel2_imagery_loaded_
        && !tianditu_satellite_imagery_loaded_ && !automatic_eox_imagery_loaded_ && !isSentinel2ImageryActive()
        && (!sentinel2_missing_since_.isValid() || sentinel2_missing_since_.elapsed() >= kSentinel2ProbeCooldownMs);
}

void Map3DWindow::updateSentinel2AutoLoadTimer()
{
    if (!isVisible() || !canProbeSentinel2Imagery() || !view_->hasEarthMap())
        sentinel2_auto_load_timer_->stop();
    else if (!sentinel2_auto_load_timer_->isActive())
        sentinel2_auto_load_timer_->start();
}

void Map3DWindow::maybeLoadSentinel2ImageryForRange(double rangeM)
{
    if (!canProbeSentinel2Imagery())
    {
        sentinel2_auto_load_timer_->stop();
        return;
    }
    if (automatic_sentinel2_imagery_loading_ || !std::isfinite(rangeM) || rangeM > kAutomaticSentinel2ImageryRangeM)
        return;

    const MapDataSelection bestSelection =
        map_data_manager_.selectBestAvailableMap(MapDataScanMode::LightweightStartup);
    const auto optionIt = std::find_if(bestSelection.diagnostics.localImageryOptions.cbegin(),
                                       bestSelection.diagnostics.localImageryOptions.cend(),
                                       [](const LocalImageryOption& option) {
        return option.key == QStringLiteral("sentinel2") && option.available;
    });
    if (optionIt == bestSelection.diagnostics.localImageryOptions.cend())
    {
        sentinel2_missing_since_.start();
        sentinel2_auto_load_timer_->stop();
        return;
    }
    const LocalImageryOption option = *optionIt;

    automatic_sentinel2_imagery_loading_ = true;
    const MapDataSelection selection =
        selectionForCustomEarth(bestSelection,
                                option.earthFilePath,
                                mapText(QStringLiteral("Natural Earth 底图叠加 %1。")).arg(option.label),
                                mapText(QStringLiteral("缩放后自动加载本地影像模板：%1"))
                                    .arg(option.label));
    statusBar()->showMessage(mapText(QStringLiteral("放大到近景，正在自动加载 Sentinel-2 本地影像...")));
    view_->loadEarthFilePreservingViewAsync(option.earthFilePath, [this, option, selection](bool loaded) {
        automatic_sentinel2_imagery_loading_ = false;
        latest_earth_load_ = view_ ? view_->earthLoadDiagnostics() : EarthLoadDiagnostics{};
        if (!loaded)
        {
            if (sentinel2_auto_load_timer_)
            {
                sentinel2_auto_load_timer_->stop();
            }
            statusBar()->showMessage(mapText(QStringLiteral("自动加载 Sentinel-2 本地影像失败: %1")).arg(option.earthFilePath), 8000);
            return;
        }
        automatic_sentinel2_imagery_loaded_ = true;
        setMapSelection(selection);
        if (!satellite_imagery_source_.isEmpty()) applySelectedSatelliteImagery(false);
        if (sentinel2_auto_load_timer_)
        {
            sentinel2_auto_load_timer_->stop();
        }
        updateStatus(nullptr, true);
        if (satellite_imagery_source_.isEmpty())
            statusBar()->showMessage(mapText(QStringLiteral("已自动加载 Sentinel-2 本地影像，已保留当前视角。")), 5000);
    });
}

void Map3DWindow::resetAutomaticSentinel2Imagery()
{
    sentinel2_missing_since_.invalidate();
    automatic_sentinel2_imagery_loaded_ = false;
    automatic_sentinel2_imagery_loading_ = false;
    automatic_eox_imagery_loaded_ = false;
}

bool Map3DWindow::isSentinel2ImageryActive() const
{
    const QString earthPath = !map_selection_.earthFilePath.isEmpty()
        ? map_selection_.earthFilePath
        : map_selection_.earthFile;
    const QString fileName = QFileInfo(earthPath).fileName();
    return fileName.compare(QStringLiteral("vaporview_with_sentinel2_imagery.earth"),
                            Qt::CaseInsensitive) == 0
        || fileName.compare(QStringLiteral("vaporview_real3d_local.earth"),
                            Qt::CaseInsensitive) == 0;
}

void Map3DWindow::loadLocal3DTilesPreview()
{
    loadConfiguredLocal3DTiles(true);
}

bool Map3DWindow::applyConfiguredTiandituSatelliteImagery(bool showStatusMessage,
                                                           bool allowEoxFallback)
{
    if (VaporView::settingsWritesSuspended())
    {
        if (showStatusMessage)
        {
            statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 天地图网络图层已禁用。")), 6000);
        }
        return false;
    }
    const bool hadTiandituLayer = tianditu_satellite_imagery_loaded_;
    tianditu_satellite_imagery_loaded_ = false;
    automatic_eox_imagery_loaded_ = false;
    if (!view_ || !view_->hasEarthMap())
    {
        return false;
    }
    if (!layerVisible(Map3DLayer::SatelliteImagery))
    {
        return false;
    }

    const auto resource = configuredOnlineMapResource(OnlineMapProvider::Tianditu);
    if (allowEoxFallback)
    {
        const auto& diagnostics = map_selection_.diagnostics;
        QStringList paths;
        for (const auto& option : diagnostics.localImageryOptions)
            if (QFileInfo(option.vrtPath).isFile()) paths << option.vrtPath;
        if (!diagnostics.mapsRoot.isEmpty())
        {
            const auto national = QDir(diagnostics.mapsRoot).filePath(QStringLiteral("china2021/rgb.vrt"));
            if (QFileInfo(national).isFile()) paths << national;
        }
        const bool useTianditu = isOnlineMapResourceConfigured(OnlineMapProvider::Tianditu, resource);
        if (view_->applyAutomaticLocalImagery(paths, useTianditu ? resource.requestUrl : QString(),
                                              useTianditu ? resource.credential : QString()))
        {
            tianditu_satellite_imagery_loaded_ = useTianditu;
            automatic_eox_imagery_loaded_ = !useTianditu;
            updateSentinel2AutoLoadTimer();
            if (showStatusMessage)
                statusBar()->showMessage(mapText(QStringLiteral("优先使用本地卫星影像，在线影像按需补充细节。")), 6000);
            updateStatus(nullptr, true);
            return true;
        }
    }
    if (!isOnlineMapResourceConfigured(OnlineMapProvider::Tianditu, resource))
    {
        if (hadTiandituLayer)
        {
            view_->applyTiandituSatelliteImagery({}, {});
            latest_earth_load_ = view_->earthLoadDiagnostics();
            updateStatus(nullptr, true);
        }
        if (!allowEoxFallback)
        {
            if (showStatusMessage)
                statusBar()->showMessage(mapText(QStringLiteral("请配置天地图 Key 以加载所选影像。")), 6000);
            return false;
        }
        const QString activeImagery = view_->activeSatelliteImagerySource();
        if (activeImagery.startsWith(QStringLiteral("local:")) || isSentinel2ImageryActive())
        {
            if (showStatusMessage)
                statusBar()->showMessage(mapText(QStringLiteral("未配置天地图 Key，保留当前离线影像。")), 6000);
            return false;
        }
        automatic_eox_imagery_loaded_ = view_->applyEoxSentinel2Imagery();
        if (automatic_eox_imagery_loaded_ && sentinel2_auto_load_timer_)
            sentinel2_auto_load_timer_->stop();
        if (showStatusMessage)
        {
            statusBar()->showMessage(
                automatic_eox_imagery_loaded_
                    ? mapText(QStringLiteral("未配置天地图 Key，已自动使用 EOX Sentinel-2 cloudless 2024。"))
                    : mapText(QStringLiteral("未配置天地图 Key，3D 地图保留当前影像。")), 6000);
        }
        updateStatus(nullptr, true);
        return automatic_eox_imagery_loaded_;
    }

    tianditu_satellite_imagery_loaded_ = view_->applyTiandituSatelliteImagery(resource.requestUrl, resource.credential);
    latest_earth_load_ = view_->earthLoadDiagnostics();
    if (tianditu_satellite_imagery_loaded_ && sentinel2_auto_load_timer_)
    {
        sentinel2_auto_load_timer_->stop();
    }
    if (showStatusMessage)
    {
        statusBar()->showMessage(
            tianditu_satellite_imagery_loaded_
                ? mapText(QStringLiteral("已加载天地图卫星影像。"))
                : mapText(QStringLiteral("天地图卫星影像加载失败，已保留当前本地影像。")),
            6000);
    }
    updateStatus(nullptr, true);
    return tianditu_satellite_imagery_loaded_;
}

bool Map3DWindow::applySelectedSatelliteImagery(bool showStatusMessage)
{
    if (satellite_imagery_source_.isEmpty())
        return applyConfiguredTiandituSatelliteImagery(showStatusMessage, true);
    if (satellite_imagery_source_ == QStringLiteral("online:tianditu"))
        return applyConfiguredTiandituSatelliteImagery(showStatusMessage, false);
    if (VaporView::settingsWritesSuspended() || !view_ || !view_->hasEarthMap()
        || !layerVisible(Map3DLayer::SatelliteImagery))
        return false;

    if (satellite_imagery_source_ == QStringLiteral("online:openaerialmap"))
    {
        const bool loaded = view_->applyOpenAerialMapImagery();
        automatic_eox_imagery_loaded_ = false;
        if (loaded) tianditu_satellite_imagery_loaded_ = false;
        if (showStatusMessage)
            statusBar()->showMessage(loaded
                ? mapText(QStringLiteral("已选择 OpenAerialMap（免 Key）。放大至 14 级后，有航片的位置显示影像，其余位置显示底图。"))
                : mapText(QStringLiteral("OpenAerialMap 加载失败，已保留当前影像。")), 8000);
        updateStatus(nullptr, true);
        return loaded;
    }
    if (satellite_imagery_source_ == Detail::kEoxSentinel2Source)
    {
        const bool loaded = view_->applyEoxSentinel2Imagery();
        automatic_eox_imagery_loaded_ = false;
        if (loaded) tianditu_satellite_imagery_loaded_ = false;
        if (showStatusMessage)
            statusBar()->showMessage(loaded
                ? mapText(QStringLiteral("已切换至 EOX Sentinel-2 cloudless 2024。"))
                : mapText(QStringLiteral("无法创建 EOX Sentinel-2 cloudless 2024 图层。")), 8000);
        updateStatus(nullptr, true);
        return loaded;
    }
    if (satellite_imagery_source_ == QStringLiteral("online:esri"))
    {
        const auto resource = configuredOnlineMapResource(OnlineMapProvider::Esri);
        const bool loaded = view_->applyEsriWorldImagery(resource.requestUrl, resource.credential);
        automatic_eox_imagery_loaded_ = false;
        if (loaded) tianditu_satellite_imagery_loaded_ = false;
        if (showStatusMessage)
            statusBar()->showMessage(loaded
                ? mapText(QStringLiteral("已切换至 Esri World Imagery，等待影像加载。"))
                : mapText(QStringLiteral("无法创建 Esri World Imagery 图层。")), 8000);
        updateStatus(nullptr, true);
        return loaded;
    }

    const QString key = satellite_imagery_source_.mid(QStringLiteral("local:").size());
    const auto& options = map_selection_.diagnostics.localImageryOptions;
    const auto option = std::find_if(options.cbegin(), options.cend(), [&key](const LocalImageryOption& value) {
        return value.key == key;
    });
    const bool loaded = satellite_imagery_source_.startsWith(QStringLiteral("local:"))
        && option != options.cend() && option->available
        && view_->applyLocalSatelliteImagery(option->vrtPath);
    if (loaded)
    {
        tianditu_satellite_imagery_loaded_ = false;
        automatic_eox_imagery_loaded_ = false;
        latest_earth_load_ = view_->earthLoadDiagnostics();
    }
    if (showStatusMessage)
    {
        const QString label = option != options.cend() ? option->label : key;
        statusBar()->showMessage(loaded
            ? mapText(QStringLiteral("已加载本地影像: %1%2")).arg(label, QString())
            : mapText(QStringLiteral("加载本地影像失败: %1")).arg(label), 6000);
    }
    updateStatus(nullptr, true);
    return loaded;
}

bool Map3DWindow::loadConfiguredLocal3DTiles(bool showStatusMessage)
{
    if (VaporView::settingsWritesSuspended())
    {
        if (showStatusMessage)
        {
            statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟本地 3D 建筑加载；未读取外部资源。")), 6000);
        }
        return false;
    }
    if (!showStatusMessage && !layerVisible(Map3DLayer::Buildings3D))
    {
        return false;
    }
    const MapDataDiagnostics diagnostics = map_selection_.diagnostics;
    if (!view_)
    {
        latest_local_3d_tiles_load_ = {};
        latest_local_3d_tiles_load_.requestedPath = diagnostics.local3DTilesTilesetPath;
        latest_local_3d_tiles_load_.failureReason = mapText(QStringLiteral("尚未启动三维渲染。"));
        refreshDiagnosticsText();
        if (showStatusMessage)
        {
            statusBar()->showMessage(mapText(QStringLiteral("请先点击“启动渲染”，再加载本地 3D 建筑。")), 6000);
        }
        return false;
    }
    if (local_tiles_validation_deferred_)
    {
        if (local_tiles_validation_) return true;
        auto* watcher = new QFutureWatcher<MapDataSelection>(this);
        local_tiles_validation_ = watcher;
        connect(watcher, &QFutureWatcher<MapDataSelection>::finished, this, [this, watcher, showStatusMessage]() {
            watcher->deleteLater();
            if (local_tiles_validation_ != watcher) return;
            applyResourceDiagnostics(watcher->result());
            loadConfiguredLocal3DTiles(showStatusMessage);
        });
        const QStringList roots = diagnostics.projectRoot.isEmpty() ? QStringList{} : QStringList{diagnostics.projectRoot};
        watcher->setFuture(QtConcurrent::run([roots]() {
            return MapDataManager(roots).selectBestAvailableMap(MapDataScanMode::Full);
        }));
        return true;
    }
    if (!diagnostics.local3DTilesTilesetValid)
    {
        latest_local_3d_tiles_load_ = {};
        latest_local_3d_tiles_load_.requestedPath = diagnostics.local3DTilesTilesetPath;
        latest_local_3d_tiles_load_.failureReason =
            mapText(QStringLiteral("原生 OSG 建筑瓦片不符合格式约定；请打开地图诊断查看详情。"));
        refreshDiagnosticsText();
        if (showStatusMessage)
        {
            statusBar()->showMessage(mapText(QStringLiteral("本地 OSG 建筑瓦片契约无效，请先查看地图诊断。")), 8000);
        }
        return false;
    }

    if (!showStatusMessage)
    {
        if (view_->pendingLocal3DTilesPath() == diagnostics.local3DTilesTilesetPath)
            return true;
        if (view_->hasLocal3DTilesPreview())
        {
            const auto preview = view_->local3DTilesLoadDiagnostics();
            if (preview.loaded && preview.requestedPath == diagnostics.local3DTilesTilesetPath)
                return true;
        }
    }
    if (showStatusMessage)
    {
        statusBar()->showMessage(mapText(QStringLiteral("正在后台加载本地 3D 建筑...")));
    }
    view_->loadLocal3DTilesPreviewAsync(
        diagnostics.local3DTilesTilesetPath,
        [this, diagnostics, showStatusMessage](bool loaded) {
            latest_local_3d_tiles_load_ =
                view_ ? view_->local3DTilesLoadDiagnostics() : Local3DTilesLoadDiagnostics{};
            refreshDiagnosticsText();
            updateStatus(nullptr);
            if (clear_local_3d_tiles_action_)
            {
                clear_local_3d_tiles_action_->setEnabled(view_ && view_->hasLocal3DTilesPreview());
            }
            refreshLayerMenuAvailability();
            if (!showStatusMessage)
            {
                return;
            }
            statusBar()->showMessage(
                loaded
                    ? mapText(QStringLiteral("已加载本地 OSG 建筑叠加层: %1 个 payload"))
                          .arg(latest_local_3d_tiles_load_.loadedPayloadCount)
                    : mapText(QStringLiteral("本地 3D 建筑加载失败: %1"))
                          .arg(latest_local_3d_tiles_load_.failureReason.isEmpty()
                                   ? diagnostics.local3DTilesTilesetPath
                                   : latest_local_3d_tiles_load_.failureReason),
                loaded ? 6000 : 9000);
        });
    return true;
}

void Map3DWindow::clearLocal3DTilesPreview()
{
    local_tiles_validation_ = nullptr;
    if (view_)
    {
        view_->clearLocal3DTilesPreview();
    }
    latest_local_3d_tiles_load_ = {};
    latest_local_3d_tiles_load_.failureReason = mapText(QStringLiteral("已清除本地 OSG 建筑叠加层。"));
    if (clear_local_3d_tiles_action_)
    {
        clear_local_3d_tiles_action_->setEnabled(false);
    }
    refreshLayerMenuAvailability();
    refreshDiagnosticsText();
    updateStatus(nullptr);
    statusBar()->showMessage(mapText(QStringLiteral("已清除本地 OSG 建筑叠加层。")), 5000);
}

void Map3DWindow::openAircraftModel()
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟飞机模型选择；未读取外部文件。")), 6000);
        return;
    }
    QSettings settings = map3DSettings();
    const QString initial = settings.value(QStringLiteral("aircraftModelPath")).toString();
    const QString file = QFileDialog::getOpenFileName(this,
                                                      mapText(QStringLiteral("加载飞机模型")),
                                                      initial,
                                                      QStringLiteral("3D Models (*.osgb *.osg *.glb *.gltf);;All Files (*)"));
    if (file.isEmpty())
    {
        return;
    }
    if (!view_)
    {
        statusBar()->showMessage(mapText(QStringLiteral("请先点击“启动渲染”，再加载飞机模型。")), 6000);
        return;
    }

    statusBar()->showMessage(mapText(QStringLiteral("正在后台加载飞机模型: %1")).arg(file));
    view_->loadAircraftModelAsync(file, [this, file](bool loaded) {
        refreshDiagnosticsText();
        updateStatus(nullptr);
        if (!loaded)
        {
            QMessageBox::warning(this,
                                 mapText(QStringLiteral("飞机模型")),
                                 mapText(QStringLiteral("无法加载飞机模型，已保留当前标记: %1")).arg(file));
            return;
        }
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("aircraftModelPath"), file);
        statusBar()->showMessage(mapText(QStringLiteral("已加载飞机模型: %1")).arg(file), 6000);
    });
}

void Map3DWindow::resetAircraftModel()
{
    QSettings settings = map3DSettings();
    VaporView::removePersistentSetting(settings, QStringLiteral("aircraftModelPath"));
    if (view_)
    {
        view_->resetAircraftModelToBuiltIn();
    }
    refreshDiagnosticsText();
    updateStatus(nullptr);
    statusBar()->showMessage(mapText(QStringLiteral("已恢复内置飞机标记。")), 5000);
}

void Map3DWindow::reloadBestLocalMap()
{
    if (VaporView::settingsWritesSuspended())
    {
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 已模拟地图重载；未访问外部资源。")), 6000);
        return;
    }
    const MapDataSelection selection = map_data_manager_.selectBestAvailableMap();
    if (!view_)
    {
        statusBar()->showMessage(mapText(QStringLiteral("请先点击“启动渲染”，再重载最佳本地地图。")), 6000);
        return;
    }
    if (!QFileInfo(selection.earthFile).isFile())
    {
        latest_earth_load_ = {};
        latest_earth_load_.requestedPath = selection.earthFile;
        latest_earth_load_.failureReason = mapText(QStringLiteral("所选地图场景文件不存在。"));
        updateStatus(nullptr);
        statusBar()->showMessage(mapText(QStringLiteral("未找到可用的本地地图数据，已保留当前地图。")), 8000);
        return;
    }

    statusBar()->showMessage(mapText(QStringLiteral("正在后台重载最佳本地地图: %1")).arg(selection.earthFile));
    // Ignore validation of the old scene while loading its replacement. On failure it can be retried.
    local_tiles_validation_ = nullptr;
    view_->loadEarthFileAsync(selection.earthFile, [this, selection](bool loaded) {
        latest_earth_load_ = view_ ? view_->earthLoadDiagnostics() : EarthLoadDiagnostics{};
        if (!loaded)
        {
            updateSentinel2AutoLoadTimer();
            updateStatus(nullptr);
            statusBar()->showMessage(mapText(QStringLiteral("重载最佳本地地图失败，已保留当前地图: %1"))
                                         .arg(selection.earthFile),
                                     8000);
            return;
        }
        setMapSelection(selection);
        resetAutomaticSentinel2Imagery();
        if (selection.diagnostics.local3DTilesTilesetValid)
        {
            loadConfiguredLocal3DTiles(false);
        }
        applySelectedSatelliteImagery(false);
        updateSentinel2AutoLoadTimer();
        QSettings settings = map3DSettings();
        VaporView::setPersistentSetting(settings, QStringLiteral("lastEarthFile"), selection.earthFile);
        const bool focusedTrack = autoFocusTrack(mapText(QStringLiteral("自动轨迹视角")));
        updateStatus(nullptr);
        statusBar()->showMessage(mapText(QStringLiteral("已重载最佳本地地图: %1%2"))
                                     .arg(selection.earthFile,
                                          focusedTrack ? mapText(QStringLiteral(" (已自动定位轨迹)")) : QString()),
                                 6000);
    });
}

void Map3DWindow::flyToAircraft()
{
    const bool ok = view_ ? view_->flyToAircraft() : headless_sample_count_ > 0;
    setCameraNote(ok ? mapText(QStringLiteral("飞行器")) : mapText(QStringLiteral("飞行器不可用")));
    updateStatus(nullptr);
    statusBar()->showMessage(ok ? mapText(QStringLiteral("已定位到飞机。"))
                                : mapText(QStringLiteral("暂无飞机位置可定位。")),
                             3000);
}

void Map3DWindow::flyToTrack()
{
    live_focus_pending_ = false;
    const bool ok = view_ ? view_->flyToTrack() : headless_sample_count_ > 0;
    setCameraNote(ok ? mapText(QStringLiteral("轨迹")) : mapText(QStringLiteral("轨迹不可用")));
    updateStatus(nullptr);
    statusBar()->showMessage(ok ? mapText(QStringLiteral("已定位到完整轨迹。"))
                                : mapText(QStringLiteral("暂无轨迹可定位。")),
                             3000);
}

void Map3DWindow::resetView()
{
    live_focus_pending_ = false;
    if (view_)
    {
        view_->resetView();
    }
    setCameraNote(mapText(QStringLiteral("重置")));
    updateStatus(nullptr);
    statusBar()->showMessage(mapText(QStringLiteral("视角已重置。")), 3000);
}

void Map3DWindow::showMapDiagnostics()
{
    if (local_tiles_validation_deferred_ && !local_tiles_validation_)
    {
        const QString& root = map_selection_.diagnostics.projectRoot;
        const MapDataManager manager(root.isEmpty() ? QStringList{} : QStringList{root});
        applyResourceDiagnostics(manager.selectBestAvailableMap(MapDataScanMode::Full));
    }
    if (!diagnostics_dialog_)
    {
        diagnostics_dialog_ = new QDialog(this);
        diagnostics_dialog_->setWindowTitle(mapText(QStringLiteral("三维地图数据诊断")));
        diagnostics_dialog_->resize(820, 520);

        QVBoxLayout* layout = new QVBoxLayout(diagnostics_dialog_);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(10);
        diagnostics_text_ = new QPlainTextEdit(diagnostics_dialog_);
        diagnostics_text_->setReadOnly(true);
        layout->addWidget(diagnostics_text_);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, diagnostics_dialog_);
        buttons->button(QDialogButtonBox::Close)->setText(mapText(QStringLiteral("关闭")));
        connect(buttons, &QDialogButtonBox::rejected, diagnostics_dialog_, &QDialog::hide);
        layout->addWidget(buttons);
        VaporView::installCustomTitleBar(diagnostics_dialog_);
    }

    refreshDiagnosticsText(true);
    diagnostics_dialog_->show();
    diagnostics_dialog_->raise();
    diagnostics_dialog_->activateWindow();
}

void Map3DWindow::setUiTestMode(bool enabled)
{
    if (ui_test_mode_ == enabled)
    {
        return;
    }
    if (enabled)
    {
        ui_test_saved_max_visible_samples_ = max_visible_samples_spin_ ? max_visible_samples_spin_->value() : max_visible_samples_;
        ui_test_saved_heat_metric_index_ = heat_metric_combo_ ? heat_metric_combo_->currentIndex() : 0;
        ui_test_saved_heat_palette_index_ = heat_palette_combo_ ? heat_palette_combo_->currentIndex() : 0;
        ui_test_saved_follow_aircraft_ = follow_action_ && follow_action_->isChecked();
        ui_test_saved_track_line_visible_ = track_line_visible_action_ && track_line_visible_action_->isChecked();
        ui_test_saved_track_points_visible_ = track_points_visible_action_ && track_points_visible_action_->isChecked();
        ui_test_saved_track_line_width_ = track_line_width_spin_ ? track_line_width_spin_->value() : 5;
        ui_test_saved_track_point_size_ = track_point_size_spin_ ? track_point_size_spin_->value() : 7;
        ui_test_saved_replay_speed_index_ = replay_speed_combo_ ? replay_speed_combo_->currentIndex() : 1;
        ui_test_saved_layer_visibility_ = layer_visibility_;
        ui_test_mode_ = true;
        statusBar()->showMessage(mapText(QStringLiteral("[界面测试] 地图偏好已沙箱化，网络地图和资源写入已禁用。")), 6000);
        return;
    }

    ui_test_mode_ = false;
    if (max_visible_samples_spin_) max_visible_samples_spin_->setValue(ui_test_saved_max_visible_samples_);
    if (heat_metric_combo_) heat_metric_combo_->setCurrentIndex(ui_test_saved_heat_metric_index_);
    if (heat_palette_combo_) heat_palette_combo_->setCurrentIndex(ui_test_saved_heat_palette_index_);
    if (follow_action_) follow_action_->setChecked(ui_test_saved_follow_aircraft_);
    if (track_line_visible_action_) track_line_visible_action_->setChecked(ui_test_saved_track_line_visible_);
    if (track_points_visible_action_) track_points_visible_action_->setChecked(ui_test_saved_track_points_visible_);
    if (track_line_width_spin_) track_line_width_spin_->setValue(ui_test_saved_track_line_width_);
    if (track_point_size_spin_) track_point_size_spin_->setValue(ui_test_saved_track_point_size_);
    if (replay_speed_combo_) replay_speed_combo_->setCurrentIndex(ui_test_saved_replay_speed_index_);
    for (int index = 0; index < static_cast<int>(kMap3DLayerCount); ++index)
    {
        setLayerVisible(static_cast<Map3DLayer>(index),
                        ui_test_saved_layer_visibility_[static_cast<std::size_t>(index)],
                        false);
    }
    statusBar()->showMessage(mapText(QStringLiteral("地图偏好已恢复。")), 4000);
}

void Map3DWindow::showMapFiles()
{
    auto* dialog = findChild<QDialog*>(QStringLiteral("map3DMapFilesDialog"));
    if (!dialog)
    {
        dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("map3DMapFilesDialog"));
        dialog->setWindowTitle(mapText(QStringLiteral("地图文件")));
        dialog->resize(920, 560);
        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(10);
        auto* summary = new QLabel(dialog);
        summary->setObjectName(QStringLiteral("map3DMapFilesSummary"));
        summary->setWordWrap(true);
        layout->addWidget(summary);
        auto* hint = new QLabel(mapText(QStringLiteral("就绪表示本地文件存在且可读，不代表已加载或内容完整；可选数据缺失不影响其他地图使用。完整加载信息可查看“地图诊断”。")), dialog);
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto* table = new QTableWidget(dialog);
        table->setObjectName(QStringLiteral("map3DMapFilesTable"));
        table->setColumnCount(3);
        table->setHorizontalHeaderLabels({mapText(QStringLiteral("地图文件")), mapText(QStringLiteral("状态")), mapText(QStringLiteral("文件路径"))});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setAlternatingRowColors(true);
        table->setWordWrap(false);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        layout->addWidget(table, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
        buttons->button(QDialogButtonBox::Close)->setText(mapText(QStringLiteral("关闭")));
        auto* refresh = buttons->addButton(mapText(QStringLiteral("重新扫描")), QDialogButtonBox::ActionRole);
        refresh->setObjectName(QStringLiteral("map3DMapFilesRefreshButton"));
        connect(refresh, &QPushButton::clicked, this, &Map3DWindow::showMapFiles);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::hide);
        layout->addWidget(buttons);
        VaporView::installCustomTitleBar(dialog);
    }

    const auto diagnostics = map_data_manager_.selectBestAvailableMap().diagnostics;
    QStringList paths = diagnostics.foundFiles + diagnostics.missingFiles;
    // Optional resources must remain visible even when none have been installed.
    paths << diagnostics.real3DLocalEarthPath
          << diagnostics.sentinel2ImageryEarthPath << diagnostics.landsatImageryEarthPath
          << diagnostics.openAerialMapImageryEarthPath << diagnostics.sentinel2ImageryVrtPath
          << diagnostics.landsatImageryVrtPath << diagnostics.openAerialMapImageryVrtPath
          << diagnostics.local3DTilesTilesetPath << diagnostics.local3DTilesMissingResources
          << map_selection_.earthFile;
    const QDir mapsDir(diagnostics.mapsRoot);
    for (const QString& name : mapsDir.entryList({QStringLiteral("*.earth")}, QDir::Files))
    {
        paths << mapsDir.absoluteFilePath(name);
    }
    paths.removeAll(QString());
    paths.removeDuplicates();
    paths.sort(Qt::CaseInsensitive);
    auto* table = dialog->findChild<QTableWidget*>(QStringLiteral("map3DMapFilesTable"));
    table->setRowCount(paths.size());
    int readyCount = 0;
    int missingCount = 0;
    for (int row = 0; row < paths.size(); ++row)
    {
        const QFileInfo file(paths.at(row));
        const bool ready = file.isFile() && file.isReadable();
        const bool missing = !file.exists();
        readyCount += ready ? 1 : 0;
        missingCount += missing ? 1 : 0;
        table->setItem(row, 0, new QTableWidgetItem(file.fileName()));
        table->setItem(row, 1, new QTableWidgetItem(ready ? mapText(QStringLiteral("就绪"))
            : missing ? mapText(QStringLiteral("缺失")) : mapText(QStringLiteral("不可读 / 非文件"))));
        auto* pathItem = new QTableWidgetItem(QDir::toNativeSeparators(file.absoluteFilePath()));
        pathItem->setToolTip(pathItem->text());
        table->setItem(row, 2, pathItem);
    }
    auto* summary = dialog->findChild<QLabel*>(QStringLiteral("map3DMapFilesSummary"));
    summary->setText(mapText(QStringLiteral("地图目录：%1\n当前选择：%2\n共 %3 个文件 · 就绪 %4 · 缺失 %5 · 异常 %6"))
        .arg(QDir::toNativeSeparators(diagnostics.mapsRoot),
             QDir::toNativeSeparators(map_selection_.earthFile))
        .arg(paths.size()).arg(readyCount).arg(missingCount)
        .arg(paths.size() - readyCount - missingCount));
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void Map3DWindow::showMapResources()
{
    if (!map_resource_dialog_)
    {
        return;
    }
    VaporView::installCustomTitleBar(map_resource_dialog_);
    map_resource_dialog_->show();
    map_resource_dialog_->raise();
    map_resource_dialog_->activateWindow();
}

void Map3DWindow::toggleReplay()
{
    if (!replay_.hasSamples())
    {
        updateReplayUi();
        return;
    }

    if (replay_.isPlaying())
    {
        replay_.pause();
        replay_timer_->stop();
        replay_tick_clock_.invalidate();
    }
    else
    {
        replay_.play();
        renderReplayAtCurrentPosition();
        replay_tick_clock_.restart();
        replay_timer_->start(static_cast<int>(replay_.interval().count()));
    }
    updateReplayUi();
}

void Map3DWindow::stopReplay()
{
    replay_timer_->stop();
    replay_tick_clock_.invalidate();
    replay_.stop();
    rebuildReplayAt(replay_.currentIndex(), false);
    updateReplayUi();
}

void Map3DWindow::onReplayTick()
{
    if (!replay_.isPlaying() || !replay_.hasSamples())
    {
        replay_timer_->stop();
        replay_.pause();
        replay_tick_clock_.invalidate();
        updateReplayUi();
        return;
    }

    const qint64 elapsedMs = replay_tick_clock_.isValid()
        ? replay_tick_clock_.restart()
        : static_cast<qint64>(replay_.interval().count());
    const auto delta = VaporView::Geo::TrajectoryReplay::Duration(
        static_cast<qint64>(std::llround(static_cast<double>(elapsedMs) * 1000.0 * replay_.speed())));
    replay_.stepBy(delta);
    renderReplayAtCurrentPosition();
    if (!replay_.isPlaying())
    {
        replay_timer_->stop();
        replay_tick_clock_.invalidate();
    }
    updateReplayUi();
}

void Map3DWindow::onReplaySliderMoved(int value)
{
    if (!replay_.hasSamples())
    {
        return;
    }
    rebuildReplayAtElapsed(replaySliderValueToElapsed(value));
    if (replay_.isPlaying())
    {
        replay_tick_clock_.restart();
    }
    updateReplayUi();
}

void Map3DWindow::onReplaySpeedChanged(int index)
{
    if (!replay_speed_combo_ || index < 0)
    {
        return;
    }
    replay_.setSpeed(VaporView::Geo::TrajectoryReplay::speedFromText(replay_speed_combo_->itemText(index)));
    replay_timer_->setInterval(static_cast<int>(replay_.interval().count()));
    if (replay_.isPlaying())
    {
        replay_tick_clock_.restart();
    }
    QSettings settings = map3DSettings();
    VaporView::setPersistentSetting(settings, QStringLiteral("replaySpeed"), replay_.speed());
    refreshDiagnosticsText();
    updateStatus(nullptr);
}

void Map3DWindow::rebuildReplayAt(int index, bool forceStatus)
{
    if (!replay_.hasSamples())
    {
        return;
    }
    replay_.seek(index);
    renderReplayAtCurrentPosition(forceStatus);
}

void Map3DWindow::closeEvent(QCloseEvent* event)
{
    if (UiStallTracer::isEnabled()) UiStallTracer::setMapBucket(MapTraceBucket::MapClosed);
    invalidateSessionLoadRequest();
    loaded_session_directory_.clear();
    session_track_note_.clear();
    replay_.clear();
    replay_render_storage_.reset();
    rendered_replay_index_ = -1;
    setSessionMapActive(false);
    if (sentinel2_auto_load_timer_)
    {
        sentinel2_auto_load_timer_->stop();
    }
    QMainWindow::closeEvent(event);
}

bool Map3DWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == view_ && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::Wheel))
        live_focus_pending_ = false;
    if (watched == render_placeholder_label_ && event->type() == QEvent::Paint && !view_ && !isMap3DHeadlessTest())
    {
        QTimer::singleShot(0, this, [this]() {
            if (isVisible() && !view_) startRendering();
        });
    }
    if ((watched == render_host_ || watched == view_) && event->type() == QEvent::Enter)
    {
        syncCursorUnderPointer();
    }
    if ((watched == view_ || watched == map_canvas_) && event->type() == QEvent::Resize)
    {
        positionMapOverlays();
    }
    if (watched == this && event->type() == QEvent::WindowActivate)
    {
        syncCursorUnderPointer();
    }
    if (watched == qApp && event->type() == QEvent::DynamicPropertyChange
        && static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "vaporViewEnglish")
        refreshLanguage();
    if (event->type() == QEvent::Show) {
        // Native combo popups, menus and tooltips must not rebuild every resource menu.
        if (auto* dialog = qobject_cast<QDialog*>(watched); dialog && isAncestorOf(dialog))
            QTimer::singleShot(0, this, &Map3DWindow::refreshLanguage);
    }
    return QMainWindow::eventFilter(watched, event);
}

void Map3DWindow::refreshLanguage()
{
    VV_UI_STALL_SPAN("Map3D::refreshLanguage");
    const bool english = qApp->property("vaporViewEnglish").toBool();
    // Translating a property can synchronously destroy other children (for
    // example Qt style animations). Do not retain raw snapshot pointers.
    QList<QPointer<QObject>> objects{this};
    for (QObject* child : findChildren<QObject*>()) objects.append(child);
    for (const QPointer<QObject>& object : objects) {
        for (const char* property : {"windowTitle", "toolTip", "statusTip", "title", "placeholderText", "prefix", "suffix"}) {
            if (!object) break;
            const QVariant value = object->property(property);
            if (value.metaType().id() == QMetaType::QString) {
                const QString translated = mapRenderedText(value.toString(), english);
                if (translated != value.toString()) object->setProperty(property, translated);
            }
        }
        if (!object) continue;
        if (qobject_cast<QAction*>(object.data()) || qobject_cast<QAbstractButton*>(object.data()) || qobject_cast<QLabel*>(object.data())) {
            const QString value = object->property("text").toString();
            const QString translated = mapRenderedText(value, english);
            if (translated != value) object->setProperty("text", translated);
        }
        if (!object) continue;
        if (auto* combo = qobject_cast<QComboBox*>(object.data())) {
            const QSignalBlocker blocker(combo);
            for (int i = 0; i < combo->count(); ++i)
                combo->setItemText(i, mapRenderedText(combo->itemText(i), english));
        }
        if (auto* table = qobject_cast<QTableWidget*>(object.data())) {
            for (int c = 0; c < table->columnCount(); ++c) {
                if (auto* item = table->horizontalHeaderItem(c)) item->setText(mapRenderedText(item->text(), english));
                for (int r = 0; r < table->rowCount(); ++r)
                    if (auto* item = table->item(r, c)) item->setText(mapRenderedText(item->text(), english));
            }
        }
    }
    side_panel_toggle_->setText(liveText("实时数据", "Live data"));
    for (int index = 0; index < heat_metric_combo_->count(); ++index)
        heat_metric_combo_->setItemText(index, Geo::heatMetricName(heatMetricFromComboIndex(index), english));
    if (auto* preview = findChild<QWidget*>(QStringLiteral("map3DHeatPalettePreview")))
        preview->setAccessibleName(mapText(QStringLiteral("配色预览")));
    if (auto* card = findChild<QWidget*>(QStringLiteral("map3DTrajectoryInfoCard"))) {
        QEvent languageChange(QEvent::LanguageChange);
        QCoreApplication::sendEvent(card, &languageChange);
    }
    refreshAllResourceSourceMenus();
    updateLoadingProgressBubble(true);
    latest_track_source_ = mapRenderedText(latest_track_source_, english);
    latest_camera_note_ = mapRenderedText(latest_camera_note_, english);
    updateMapModeUi();
    updateReplayUi();
    updateHeatLegend();
    updateStatus(nullptr, true);
    refreshDiagnosticsText(true);
}

void Map3DWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    if (event && (event->type() == QEvent::ActivationChange || event->type() == QEvent::WindowStateChange))
    {
        updateMapTraceBucket(*this);
    }
    if (event && (event->type() == QEvent::PaletteChange
                  || event->type() == QEvent::ApplicationPaletteChange
                  || event->type() == QEvent::StyleChange))
    {
        refreshLayerMenuTheme();
        if (live_panel_) live_panel_->setReadings(live_snapshot_, track_data_mode_ != TrackDataMode::Live);
    }
}

void Map3DWindow::syncCursorUnderPointer()
{
    if (!isVisible() || QApplication::overrideCursor() || QWidget::mouseGrabber())
    {
        return;
    }

    QWidget* under = QApplication::widgetAt(QCursor::pos());
    if (!under || (under != this && !isAncestorOf(under)))
    {
        return;
    }
    if (under->property("customTitleBarResizeHandle").toBool())
    {
        return;
    }

    const QCursor desired = under->cursor();
    if (QWindow* topWindow = windowHandle())
    {
        if (desired.shape() == Qt::ArrowCursor)
        {
            topWindow->unsetCursor();
        }
        else if (topWindow->cursor().shape() != desired.shape())
        {
            topWindow->setCursor(desired);
        }
    }
    if (render_host_ && render_host_->windowHandle()
        && (under == render_host_ || render_host_->isAncestorOf(under)))
    {
        render_host_->windowHandle()->setCursor(desired);
    }
#ifdef Q_OS_WIN
    if (desired.shape() == Qt::ArrowCursor)
    {
        SetCursor(LoadCursor(nullptr, IDC_ARROW));
    }
#endif
}

void Map3DWindow::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
    if (!event->spontaneous()) {
        live_focus_pending_ = track_data_mode_ == TrackDataMode::Live;
        focusLivePositionOnOpen();
    }
    updateHeatLegend();
    live_panel_->setReadings(live_snapshot_, track_data_mode_ != TrackDataMode::Live);
    updateMapTraceBucket(*this);
    syncCursorUnderPointer();
    QTimer::singleShot(0, this, &Map3DWindow::syncCursorUnderPointer);
    if (auto* controls = findChild<QWidget*>(QStringLiteral("map3DCornerControls")))
    {
        controls->show();
        controls->raise();
    }
    positionMapOverlays();
    QTimer::singleShot(0, this, &Map3DWindow::positionMapOverlays);
    if (map_loading_timer_ && !map_loading_timer_->isActive())
    {
        map_loading_timer_->start();
    }
    updateLoadingProgressBubble(true);
    refreshLayerMenuTheme();
    refreshLayerMenuAvailability();
    updateSentinel2AutoLoadTimer();
    if (replay_.isPlaying() && replay_timer_ && !replay_timer_->isActive())
    {
        replay_tick_clock_.restart();
        replay_timer_->start(static_cast<int>(replay_.interval().count()));
    }
}

void Map3DWindow::hideEvent(QHideEvent* event)
{
    if (UiStallTracer::isEnabled()) UiStallTracer::setMapBucket(MapTraceBucket::MapClosed);
    if (map_loading_timer_)
    {
        map_loading_timer_->stop();
    }
    if (sentinel2_auto_load_timer_)
    {
        sentinel2_auto_load_timer_->stop();
    }
    if (replay_timer_)
    {
        replay_timer_->stop();
    }
    replay_tick_clock_.invalidate();
    QMainWindow::hideEvent(event);
}

void Map3DWindow::renderReplayAtCurrentPosition(bool forceStatus)
{
    if (!replay_.hasSamples())
    {
        return;
    }

    const int targetIndex = replay_.currentIndex();
    track_data_mode_ = TrackDataMode::Replay;
    const auto replayStorage = replay_.sampleStorage();
    if (targetIndex < 0 || targetIndex >= replay_.sampleCount())
    {
        return;
    }
    const auto navigationAt = [this, &replayStorage](int index)
        -> const VaporView::Geo::NavSample& {
        if (replay_render_storage_)
        {
            return (*replay_render_storage_)[static_cast<std::size_t>(index)].navigation;
        }
        return (*replayStorage)[static_cast<std::size_t>(index)];
    };

    if (rendered_replay_index_ < 0 || targetIndex < rendered_replay_index_)
    {
        if (view_)
        {
            if (replay_render_storage_)
            {
                view_->setSamples(replay_render_storage_, targetIndex + 1);
            }
            else
            {
                view_->setSamples(replayStorage, targetIndex + 1);
            }
        }
        if (headless_view_)
        {
            if (replay_render_storage_)
            {
                headless_samples_.clear();
                headless_samples_.reserve(static_cast<std::size_t>(targetIndex + 1));
                for (int index = 0; index <= targetIndex; ++index)
                {
                    headless_samples_.push_back(navigationAt(index));
                }
                headless_render_samples_.assign(replay_render_storage_->cbegin(),
                                                replay_render_storage_->cbegin() + targetIndex + 1);
            }
            else
            {
                const auto& replaySamples = replay_.samples();
                const auto end = replaySamples.cbegin() + targetIndex + 1;
                headless_samples_.assign(replaySamples.cbegin(), end);
                headless_render_samples_.clear();
                headless_render_samples_.reserve(headless_samples_.size());
                for (const VaporView::Geo::NavSample& sample : headless_samples_)
                {
                    headless_render_samples_.push_back(renderSampleFromNavSample(sample));
                }
            }
            headless_sample_count_ = static_cast<int>(headless_samples_.size());
        }
    }
    else if (targetIndex > rendered_replay_index_)
    {
        for (int index = rendered_replay_index_ + 1; index <= targetIndex; ++index)
        {
            const VaporView::Geo::NavSample& sample = navigationAt(index);
            if (view_)
            {
                if (replay_render_storage_)
                {
                    view_->appendSampleFromStorage(replay_render_storage_, index);
                }
                else
                {
                    view_->appendSampleFromStorage(replayStorage, index);
                }
            }
            if (headless_view_)
            {
                headless_samples_.push_back(sample);
                if (replay_render_storage_)
                {
                    headless_render_samples_.push_back(
                        (*replay_render_storage_)[static_cast<std::size_t>(index)]);
                }
                else
                {
                    headless_render_samples_.push_back(renderSampleFromNavSample(sample));
                }
                headless_sample_count_ = static_cast<int>(headless_samples_.size());
            }
        }
    }

    rendered_replay_index_ = targetIndex;
    const VaporView::Geo::NavSample& currentSample = navigationAt(targetIndex);
    recordTrackSource(mapText(QStringLiteral("回放")),
                      &currentSample);
    updateHeatLegend();
    updateStatus(&currentSample, forceStatus);
}

void Map3DWindow::rebuildReplayAtElapsed(VaporView::Geo::TrajectoryReplay::Duration elapsed)
{
    if (!replay_.hasSamples())
    {
        return;
    }
    replay_.seekElapsed(elapsed);
    renderReplayAtCurrentPosition();
}

void Map3DWindow::setReplayEnabled(bool enabled)
{
    if (replay_action_)
    {
        replay_action_->setEnabled(enabled);
    }
    if (replay_stop_action_)
    {
        replay_stop_action_->setEnabled(enabled);
    }
    if (replay_slider_)
    {
        replay_slider_->setEnabled(enabled);
    }
    if (replay_speed_combo_)
    {
        replay_speed_combo_->setEnabled(enabled);
    }
}

void Map3DWindow::updateReplayUi()
{
    const bool hasReplay = replay_.hasSamples();
    setReplayEnabled(hasReplay);
    if (replay_action_)
    {
        const QSignalBlocker blocker(replay_action_);
        replay_action_->setChecked(replay_.isPlaying());
        replay_action_->setText(replay_.isPlaying() ? mapText(QStringLiteral("暂停")) : mapText(QStringLiteral("播放")));
    }
    if (replay_stop_action_)
    {
        replay_stop_action_->setText(mapText(QStringLiteral("停止回放")));
    }
    if (replay_slider_)
    {
        const QSignalBlocker blocker(replay_slider_);
        replay_slider_->setRange(0, hasReplay ? replaySliderMaximum() : 0);
        replay_slider_->setValue(hasReplay ? replaySliderValue() : 0);
    }
}

int Map3DWindow::replaySliderMaximum() const
{
    const qint64 durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        replay_.duration() + std::chrono::microseconds(999)).count();
    return static_cast<int>(std::clamp<qint64>(durationMs, 0, (std::numeric_limits<int>::max)()));
}

int Map3DWindow::replaySliderValue() const
{
    const qint64 elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        replay_.elapsed() + std::chrono::microseconds(999)).count();
    return static_cast<int>(std::clamp<qint64>(elapsedMs, 0, replaySliderMaximum()));
}

VaporView::Geo::TrajectoryReplay::Duration Map3DWindow::replaySliderValueToElapsed(int value) const
{
    return std::chrono::duration_cast<VaporView::Geo::TrajectoryReplay::Duration>(
        std::chrono::milliseconds(std::clamp(value, 0, replaySliderMaximum())));
}

QString Map3DWindow::replayTimeLabel() const
{
    const double elapsedS = std::chrono::duration<double>(replay_.elapsed()).count();
    const double durationS = std::chrono::duration<double>(replay_.duration()).count();
    return QStringLiteral("t %1/%2 s").arg(elapsedS, 0, 'f', 3).arg(durationS, 0, 'f', 3);
}

bool Map3DWindow::canLoadLocal3DTiles() const
{
    return local_tiles_validation_deferred_ || map_selection_.diagnostics.local3DTilesTilesetValid;
}

void Map3DWindow::applyResourceDiagnostics(MapDataSelection scanned)
{
    // A full scan can recommend another Earth file. Keep the scene actually on screen.
    const auto& active = map_selection_;
    if (active.diagnostics.local3DTilesTilesetPath.isEmpty() && !active.earthFile.isEmpty())
    {
        scanned = selectionForCustomEarth(scanned, active.earthFile, active.description,
                                          active.diagnostics.messages.value(active.diagnostics.messages.size() - 1));
    }
    scanned.mode = active.mode;
    scanned.description = active.description;
    scanned.earthFile = active.earthFile;
    scanned.earthFilePath = active.earthFilePath;
    auto& diagnostics = scanned.diagnostics;
    diagnostics.earthFilePath = active.diagnostics.earthFilePath;
    diagnostics.selectedBaseMode = active.diagnostics.selectedBaseMode;
    diagnostics.selectedBaseModeLabel = active.diagnostics.selectedBaseModeLabel;
    diagnostics.selectedBaseModeKey = active.diagnostics.selectedBaseModeKey;
    diagnostics.selectedBaseEarthFilePath = active.diagnostics.selectedBaseEarthFilePath;
    diagnostics.selectedDemLayerAvailable = active.diagnostics.selectedDemLayerAvailable;
    diagnostics.selectedOsmLayersAvailable = active.diagnostics.selectedOsmLayersAvailable;
    diagnostics.selectedOsmLayerCount = active.diagnostics.selectedOsmLayerCount;
    diagnostics.selectedElevationSource = active.diagnostics.selectedElevationSource;
    diagnostics.selectedFullLocalEarthPath = active.diagnostics.selectedFullLocalEarthPath;
    diagnostics.localGridFallbackActive = active.diagnostics.localGridFallbackActive;
    setMapSelection(scanned);
}

void Map3DWindow::setMapSelection(const MapDataSelection& selection, MapDataScanMode mode)
{
    local_tiles_validation_ = nullptr;
    local_tiles_validation_deferred_ = mode == MapDataScanMode::LightweightStartup
        && selection.diagnostics.local3DTilesAvailable;
    map_selection_ = selection;
    focusLivePositionOnOpen();
    if (view_ && map_data_manager_.isLocalImageryEarthFile(selection.earthFile))
    {
        const EarthLoadDiagnostics loaded = view_->earthLoadDiagnostics();
        if (loaded.loaded && QFileInfo(loaded.requestedPath) == QFileInfo(selection.earthFile))
        {
            auto& diagnostics = map_selection_.diagnostics;
            diagnostics.selectedDemLayerAvailable = !loaded.openElevationLayerName.isEmpty();
            diagnostics.selectedElevationSource = loaded.openElevationLayerName;
            if (loaded.openElevationLayerName == QStringLiteral("Copernicus DEM GLO-30"))
                map_selection_.mode = MapDataMode::NaturalEarthWithCopernicusDem;
            else if (loaded.openElevationLayerName == QStringLiteral("SRTM"))
                map_selection_.mode = MapDataMode::NaturalEarthWithSrtm;
            diagnostics.selectedBaseMode = map_selection_.mode;
            diagnostics.selectedBaseModeLabel = MapDataManager::modeLabel(map_selection_.mode);
            diagnostics.selectedBaseModeKey = MapDataManager::modeKey(map_selection_.mode);
        }
    }
    if (view_ && view_->earthLoadDiagnostics().onlineCopernicusConfigured)
    {
        auto& diagnostics = map_selection_.diagnostics;
        diagnostics.selectedDemLayerAvailable = true;
        const QString activeDem = view_->activeElevationSourceLabel();
        diagnostics.selectedElevationSource = !activeDem.isEmpty()
            ? activeDem
            : view_->earthLoadDiagnostics().openElevationLayerName;
    }
    refreshAllResourceSourceMenus();
    if (local_3d_tiles_action_)
    {
        const bool enabled = canLoadLocal3DTiles();
        local_3d_tiles_action_->setEnabled(enabled);
        local_3d_tiles_action_->setToolTip(
            enabled
                ? mapText(QStringLiteral("加载本地 OSG 建筑瓦片: %1"))
                      .arg(map_selection_.diagnostics.local3DTilesTilesetPath)
                : mapText(QStringLiteral("本地 OSG 建筑瓦片不可用或契约无效；请查看地图诊断")));
        local_3d_tiles_action_->setStatusTip(local_3d_tiles_action_->toolTip());
    }
    refreshLayerMenuAvailability();
    refreshDiagnosticsText();
}

void Map3DWindow::refreshSatelliteImageryMenu()
{
    if (!local_imagery_menu_ || !local_imagery_action_) return;
    const QString title = mapText(QStringLiteral("卫星影像"));
    local_imagery_menu_->setTitle(title);
    local_imagery_action_->setText(title);
    local_imagery_action_->setEnabled(true);

    auto* autoImagery = local_imagery_menu_->findChild<QAction*>(QStringLiteral("map3DAutoImageryAction"));
    if (!autoImagery)
    {
        autoImagery = local_imagery_menu_->addAction(QString());
        autoImagery->setObjectName(QStringLiteral("map3DAutoImageryAction"));
        autoImagery->setCheckable(true);
        connect(autoImagery, &QAction::triggered, this, [this]() {
            selectSatelliteImagerySource(QString());
        });
    }
    autoImagery->setText(mapText(QStringLiteral("自动（默认）")));
    autoImagery->setChecked(satellite_imagery_source_.isEmpty());

    auto* eox = local_imagery_menu_->findChild<QAction*>(QStringLiteral("map3DOnlineImagery_eoxSentinel2_2024"));
    if (!eox)
    {
        eox = local_imagery_menu_->addAction(QString());
        eox->setObjectName(QStringLiteral("map3DOnlineImagery_eoxSentinel2_2024"));
        eox->setCheckable(true);
        connect(eox, &QAction::triggered, this, [this]() {
            selectSatelliteImagerySource(Detail::kEoxSentinel2Source);
        });
    }
    eox->setText(mapText(QStringLiteral("在线 · EOX Sentinel-2 cloudless 2024（免 Key）")));
    eox->setChecked(satellite_imagery_source_ == Detail::kEoxSentinel2Source);
    eox_attribution_->setToolTip(QStringLiteral("%1 · %2")
        .arg(QLatin1String(Detail::kEoxSentinel2Attribution),
             mapText(QStringLiteral("2024 版非商业许可（CC BY-NC-SA 4.0）"))));

    auto* online = local_imagery_menu_->findChild<QAction*>(QStringLiteral("map3DOnlineImagery_tianditu"));
    if (!online)
    {
        online = local_imagery_menu_->addAction(QString());
        online->setObjectName(QStringLiteral("map3DOnlineImagery_tianditu"));
        online->setCheckable(true);
        connect(online, &QAction::triggered, this, [this]() {
            selectSatelliteImagerySource(QStringLiteral("online:tianditu"));
        });
    }
    const bool onlineAvailable = onlineMapResourceConfigured(OnlineMapProvider::Tianditu);
    online->setText(mapText(onlineAvailable ? QStringLiteral("在线 · 天地图卫星")
                                           : QStringLiteral("在线 · 天地图卫星（未配置 Key）")));
    online->setChecked(satellite_imagery_source_ == QStringLiteral("online:tianditu"));

    auto* openAerialMap = local_imagery_menu_->findChild<QAction*>(QStringLiteral("map3DOnlineImagery_openaerialmap"));
    if (!openAerialMap)
    {
        openAerialMap = local_imagery_menu_->addAction(QString());
        openAerialMap->setObjectName(QStringLiteral("map3DOnlineImagery_openaerialmap"));
        openAerialMap->setCheckable(true);
        connect(openAerialMap, &QAction::triggered, this, [this]() {
            selectSatelliteImagerySource(QStringLiteral("online:openaerialmap"));
        });
    }
    openAerialMap->setText(mapText(QStringLiteral("在线 · OpenAerialMap")));
    openAerialMap->setChecked(satellite_imagery_source_ == QStringLiteral("online:openaerialmap"));

    auto* esri = local_imagery_menu_->findChild<QAction*>(QStringLiteral("map3DOnlineImagery_esri"));
    if (!esri)
    {
        esri = local_imagery_menu_->addAction(QString());
        esri->setObjectName(QStringLiteral("map3DOnlineImagery_esri"));
        esri->setCheckable(true);
        connect(esri, &QAction::triggered, this, [this]() {
            selectSatelliteImagerySource(QStringLiteral("online:esri"));
        });
    }
    const bool esriAvailable = onlineMapResourceConfigured(OnlineMapProvider::Esri);
    esri->setText(mapText(esriAvailable ? QStringLiteral("在线 · Esri World Imagery")
                                       : QStringLiteral("在线 · Esri World Imagery（未配置 Key）")));
    esri->setChecked(satellite_imagery_source_ == QStringLiteral("online:esri"));
    refreshOnlineMapResourceEditAction(local_imagery_menu_, QStringLiteral("map3DEsriKeyAction"), OnlineMapProvider::Esri);

    for (const LocalImageryOption& option : map_selection_.diagnostics.localImageryOptions)
    {
        const QString objectName = QStringLiteral("map3DLocalImagery_%1").arg(option.key);
        auto* action = local_imagery_menu_->findChild<QAction*>(objectName);
        if (!action)
        {
            action = local_imagery_menu_->addAction(QString());
            action->setObjectName(objectName);
            action->setCheckable(true);
            const QString source = QStringLiteral("local:") + option.key;
            connect(action, &QAction::triggered, this, [this, source]() {
                selectSatelliteImagerySource(source);
            });
        }
        const bool available = option.available;
        const QString name = option.key == QStringLiteral("sentinel2") ? QStringLiteral("Sentinel-2")
            : option.key == QStringLiteral("landsat") ? QStringLiteral("Landsat")
            : option.key == QStringLiteral("openaerialmap") ? QStringLiteral("OpenAerialMap") : option.key;
        action->setText(mapText(available ? QStringLiteral("本地 · %1")
                                        : QStringLiteral("本地 · %1（缺少数据）")).arg(name));
        action->setEnabled(available);
        action->setChecked(satellite_imagery_source_ == QStringLiteral("local:") + option.key);
    }
    refreshOnlineMapResourceEditAction(local_imagery_menu_, QStringLiteral("map3DTiandituKeyAction"), OnlineMapProvider::Tianditu);
}

void Map3DWindow::refreshBaseMapSourceMenu()
{
    if (!base_map_source_menu_ || !base_map_source_action_) return;
    const QString title = mapText(QStringLiteral("基础底图"));
    base_map_source_menu_->setTitle(title);
    base_map_source_action_->setText(title);

    const auto ensureAction = [&](const QString& objName, const QString& source) {
        auto* action = base_map_source_menu_->findChild<QAction*>(objName);
        if (!action)
        {
            action = base_map_source_menu_->addAction(QString());
            action->setObjectName(objName);
            action->setCheckable(true);
            connect(action, &QAction::triggered, this, [this, source]() {
                selectBaseMapSource(source);
            });
        }
        action->setChecked(base_map_source_ == source);
        return action;
    };

    ensureAction(QStringLiteral("map3DBaseMapSource_auto"), QString())
        ->setText(mapText(QStringLiteral("自动（默认）")));
    auto* naturalEarth = ensureAction(QStringLiteral("map3DBaseMapSource_local_natural_earth"),
                                      QStringLiteral("local:natural_earth"));
    const bool neAvailable = map_selection_.diagnostics.naturalEarthAvailable;
    naturalEarth->setText(mapText(neAvailable ? QStringLiteral("本地 · Natural Earth")
                                              : QStringLiteral("本地 · Natural Earth（缺少数据）")));
    naturalEarth->setEnabled(neAvailable);
    ensureAction(QStringLiteral("map3DBaseMapSource_builtin_globe"), QStringLiteral("builtin:globe"))
        ->setText(mapText(QStringLiteral("内置 · 纯色地球底图")));
}

void Map3DWindow::refreshDemSourceMenu()
{
    if (!dem_source_menu_ || !dem_source_action_) return;
    const QString title = mapText(QStringLiteral("高程地形 (DEM)"));
    dem_source_menu_->setTitle(title);
    dem_source_action_->setText(title);

    const auto ensureAction = [&](const QString& objName, const QString& source) {
        auto* action = dem_source_menu_->findChild<QAction*>(objName);
        if (!action)
        {
            action = dem_source_menu_->addAction(QString());
            action->setObjectName(objName);
            action->setCheckable(true);
            connect(action, &QAction::triggered, this, [this, source]() {
                selectDemSource(source);
            });
        }
        action->setChecked(dem_source_ == source);
        return action;
    };

    ensureAction(QStringLiteral("map3DDemSource_auto"), QString())
        ->setText(mapText(QStringLiteral("自动（默认）")));

    auto* localCopernicus = ensureAction(QStringLiteral("map3DDemSource_local_copernicus"),
                                         QStringLiteral("local:copernicus"));
    const bool copernicusAvailable = map_selection_.diagnostics.copernicusDemAvailable;
    localCopernicus->setText(mapText(copernicusAvailable ? QStringLiteral("本地 · Copernicus DEM GLO-30")
                                                         : QStringLiteral("本地 · Copernicus DEM GLO-30（缺少数据）")));
    localCopernicus->setEnabled(copernicusAvailable);

    auto* localSrtm = ensureAction(QStringLiteral("map3DDemSource_local_srtm"),
                                   QStringLiteral("local:srtm"));
    const bool srtmAvailable = map_selection_.diagnostics.srtmDemAvailable;
    localSrtm->setText(mapText(srtmAvailable ? QStringLiteral("本地 · SRTM")
                                             : QStringLiteral("本地 · SRTM（缺少数据）")));
    localSrtm->setEnabled(srtmAvailable);

    ensureAction(QStringLiteral("map3DDemSource_online_copernicus"), QStringLiteral("online:copernicus"))
        ->setText(mapText(QStringLiteral("在线 · Copernicus GLO-30")));

    auto* onlineCesium = ensureAction(QStringLiteral("map3DDemSource_online_cesium"),
                                      QStringLiteral("online:cesium"));
    const bool cesiumAvailable = onlineMapResourceConfigured(OnlineMapProvider::Cesium);
    onlineCesium->setText(mapText(cesiumAvailable ? QStringLiteral("在线 · Cesium World Terrain")
                                                  : QStringLiteral("在线 · Cesium World Terrain（未配置 Token）")));

    auto* builtinEtopo = ensureAction(QStringLiteral("map3DDemSource_builtin_etopo2022"),
                                      QStringLiteral("builtin:etopo2022"));
    const bool etopoAvailable = !firstExistingMap3DFile(
        map3DRuntimeRootCandidates(), {QString::fromLatin1(kGlobalBaseDemRelativePath)}).isEmpty();
    builtinEtopo->setText(mapText(etopoAvailable ? QStringLiteral("内置 · 全球粗 DEM (ETOPO 2022)")
                                                 : QStringLiteral("内置 · 全球粗 DEM (ETOPO 2022)（缺少数据）")));
    builtinEtopo->setEnabled(etopoAvailable);
    refreshOnlineMapResourceEditAction(dem_source_menu_, QStringLiteral("map3DCesiumTokenAction"), OnlineMapProvider::Cesium);
}

void Map3DWindow::refreshOsmSourceMenu()
{
    if (!osm_source_menu_ || !osm_source_action_) return;
    const QString title = mapText(QStringLiteral("OSM 道路与水系"));
    osm_source_menu_->setTitle(title);
    osm_source_action_->setText(title);

    const auto ensureAction = [&](const QString& objName, const QString& source) {
        auto* action = osm_source_menu_->findChild<QAction*>(objName);
        if (!action)
        {
            action = osm_source_menu_->addAction(QString());
            action->setObjectName(objName);
            action->setCheckable(true);
            connect(action, &QAction::triggered, this, [this, source]() {
                selectOsmSource(source);
            });
        }
        action->setChecked(osm_source_ == source);
        return action;
    };

    ensureAction(QStringLiteral("map3DOsmSource_auto"), QString())
        ->setText(mapText(QStringLiteral("自动（默认）")));
    ensureAction(QStringLiteral("map3DOsmSource_online_osm"), QStringLiteral("online:osm"))
        ->setText(mapText(QStringLiteral("在线 · OpenStreetMap 矢量")));
    auto* localOsm = ensureAction(QStringLiteral("map3DOsmSource_local_osm"), QStringLiteral("local:osm"));
    const bool localOsmAvailable = map_selection_.diagnostics.osmRoadsAvailable
        || map_selection_.diagnostics.osmWaterAvailable;
    localOsm->setText(mapText(localOsmAvailable ? QStringLiteral("本地 · OSM GeoPackage")
                                                : QStringLiteral("本地 · OSM GeoPackage（缺少数据）")));
    localOsm->setEnabled(localOsmAvailable);
}

void Map3DWindow::refreshBuildingsSourceMenu()
{
    if (!buildings_source_menu_ || !buildings_source_action_) return;
    const QString title = mapText(QStringLiteral("三维建筑"));
    buildings_source_menu_->setTitle(title);
    buildings_source_action_->setText(title);

    const auto ensureAction = [&](const QString& objName, const QString& source) {
        auto* action = buildings_source_menu_->findChild<QAction*>(objName);
        if (!action)
        {
            action = buildings_source_menu_->addAction(QString());
            action->setObjectName(objName);
            action->setCheckable(true);
            connect(action, &QAction::triggered, this, [this, source]() {
                selectBuildingsSource(source);
            });
        }
        action->setChecked(buildings_source_ == source);
        return action;
    };

    ensureAction(QStringLiteral("map3DBuildingsSource_auto"), QString())
        ->setText(mapText(QStringLiteral("自动（默认）")));
    auto* localOsg = ensureAction(QStringLiteral("map3DBuildingsSource_local_osg"),
                                  QStringLiteral("local:osg_tiles"));
    const bool localOsgAvailable = canLoadLocal3DTiles();
    localOsg->setText(mapText(localOsgAvailable ? QStringLiteral("本地 · OSG 三维建筑")
                                                : QStringLiteral("本地 · OSG 三维建筑（缺少数据）")));
    localOsg->setEnabled(localOsgAvailable);
    ensureAction(QStringLiteral("map3DBuildingsSource_online_openfreemap"), QStringLiteral("online:openfreemap"))
        ->setText(mapText(QStringLiteral("在线 · OpenFreeMap 三维建筑")));
}

void Map3DWindow::refreshAllResourceSourceMenus()
{
    refreshBaseMapSourceMenu();
    refreshSatelliteImageryMenu();
    refreshDemSourceMenu();
    refreshOsmSourceMenu();
    refreshBuildingsSourceMenu();
}

int Map3DWindow::currentTrackSampleCount() const
{
    if (view_)
    {
        return view_->sampleCount();
    }
    return headless_sample_count_;
}

bool Map3DWindow::autoFocusTrack(const QString& note)
{
    if (currentTrackSampleCount() <= 0)
    {
        return false;
    }

    const bool ok = view_ ? view_->flyToTrack() : true;
    if (ok)
    {
        setCameraNote(note);
    }
    return ok;
}

void Map3DWindow::setCameraNote(const QString& note)
{
    latest_camera_note_ = note;
    refreshDiagnosticsText();
}

void Map3DWindow::refreshDiagnosticsText(bool force)
{
    if (!diagnostics_text_ || !diagnostics_dialog_)
    {
        return;
    }
    if (force || diagnostics_dialog_->isVisible())
    {
        diagnostics_text_->setPlainText(diagnosticsText());
    }
}
QString Map3DWindow::diagnosticsText() const
{
    const Map3DPerformanceStats stats = view_ ? view_->performanceStats() : Map3DPerformanceStats{};
    Map3DDiagnosticsContext context;
    context.mapSelection = map_selection_;
    context.earthLoad = latest_earth_load_;
    context.tilesLoad = latest_local_3d_tiles_load_;
    context.aircraftModel = view_ ? view_->aircraftModelDiagnostics() : AircraftModelDiagnostics{};
    context.performance = stats;
    context.totalSamples = view_ ? stats.totalSamples : headless_sample_count_;
    context.visibleSamples = view_
        ? stats.visibleSamples
        : (std::min)(headless_sample_count_, max_visible_samples_);
    context.maxVisibleSamples = view_ ? stats.maxVisibleSamples : max_visible_samples_;
    context.qualityStats = view_
        ? stats.qualityStats
        : qualityStatsForSamples(headless_samples_, max_visible_samples_);
    context.trackSource = latest_track_source_;
    context.replayState = replayStateLabel(replay_);
    context.hasReplay = replay_.hasSamples();
    context.replayIndex = replay_.currentIndex();
    context.replaySampleCount = replay_.sampleCount();
    context.replaySpeed = replay_.speed();
    context.replayTime = replayTimeLabel();
    context.latestRecordTimestampUs = latest_track_record_timestamp_us_;
    context.latestDeviceTimestampUs = latest_track_device_timestamp_us_;
    context.attitudeSource =
        attitudeSourceLabel(has_latest_status_sample_ ? &latest_status_sample_ : nullptr);
    context.followAircraft = follow_action_ && follow_action_->isChecked();
    if (view_) context.framebufferSize = view_->framebufferSize();
    else if (headless_view_) context.framebufferSize = headless_view_->size();
    if (has_latest_status_sample_ && latest_status_sample_.hasLlh())
    {
        context.latestSample = &latest_status_sample_;
        context.heightReference = heightReferenceLabel(latest_status_sample_.heightReference);
        context.fixQuality = fixQualityLabel(latest_status_sample_.fixQuality);
        context.heightSafetyNote = heightSafetyNote();
    }
    if (has_selected_track_sample_)
        context.selectedSampleDetail = trajectorySampleDetailText(selected_track_sample_index_, selected_track_sample_);
    context.trackNote = latest_track_note_;
    context.dropSource = latest_drop_source_;
    context.dropReason = latest_drop_reason_;
    context.dropRecordTimestampUs = latest_drop_record_timestamp_us_;
    context.cameraNote = latest_camera_note_;
    return formatMap3DDiagnostics(context);
}
void Map3DWindow::recordTrackSource(const QString& source,
                                    const VaporView::Geo::NavSample* latest,
                                    const QString& note)
{
    latest_track_source_ = source.isEmpty() ? mapText(QStringLiteral("无")) : source;
    latest_track_note_ = note;
    latest_track_record_timestamp_us_ = latest ? latest->recordTimestampUs : 0;
    latest_track_device_timestamp_us_ = latest ? latest->deviceTimestampUs : 0;
    has_latest_status_sample_ = latest != nullptr;
    if (latest) latest_status_sample_ = *latest;
    latest_drop_source_.clear();
    latest_drop_reason_.clear();
    latest_drop_record_timestamp_us_ = 0;
    refreshDiagnosticsText();
}

void Map3DWindow::showSelectedTrajectorySample(int sampleIndex, const VaporView::Geo::NavSample& sample)
{
    selected_track_sample_index_ = sampleIndex;
    selected_track_sample_ = sample;
    has_selected_track_sample_ = true;
    const QString detail = trajectorySampleDetailText(sampleIndex, sample);
    statusBar()->showMessage(detail, 12000);
    updateStatus(nullptr);
    refreshDiagnosticsText();
}

void Map3DWindow::clearSelectedTrajectorySample()
{
    selected_track_sample_index_ = -1;
    has_selected_track_sample_ = false;
}

void Map3DWindow::updateStatus(const VaporView::Geo::NavSample* latest, bool force)
{
    const VaporView::Geo::NavSample* displayLatest = latest;
    if (latest)
    {
        latest_status_sample_ = *latest;
        has_latest_status_sample_ = true;
    }
    else if (has_latest_status_sample_)
    {
        displayLatest = &latest_status_sample_;
    }
    if (!force)
    {
        if (status_update_clock_.isValid() && status_update_clock_.elapsed() < kStatusUpdateIntervalMs)
        {
            return;
        }
        status_update_clock_.restart();
    }
    else
    {
        status_update_clock_.invalidate();
    }

    const Map3DPerformanceStats stats = view_ ? view_->performanceStats() : Map3DPerformanceStats{};
    const int totalSamples = view_ ? stats.totalSamples : headless_sample_count_;
    const int visibleSamples = view_ ? stats.visibleSamples : (std::min)(headless_sample_count_, max_visible_samples_);
    QString text = mapText(QStringLiteral("采样点：%1/%2")).arg(visibleSamples).arg(totalSamples);
    text += mapText(QStringLiteral(" | 来源 %1")).arg(latest_track_source_.isEmpty() ? mapText(QStringLiteral("无")) : latest_track_source_);
    if (view_ || headless_view_)
    {
        const QString mapMode = map_selection_.mode == MapDataMode::LocalGridOnly && latest_earth_load_.onlineOsmAvailable
            ? mapText(QStringLiteral("在线地球")) : MapDataManager::modeLabel(map_selection_.mode);
        text += mapText(QStringLiteral(" | 地图 %1")).arg(mapMode);
        QString demLabel = view_ ? view_->activeElevationSourceLabel() : QString();
        if (demLabel.isEmpty()) demLabel = selectedDemLabel(map_selection_.diagnostics);
        const int arrowIdx = demLabel.indexOf(QStringLiteral("→"));
        if (arrowIdx >= 0) demLabel = demLabel.left(arrowIdx).trimmed();
        text += QStringLiteral(" | DEM %1").arg(demLabel);
    }
    if (displayLatest && displayLatest->hasLlh())
        text += QStringLiteral(" | ") + mapText(QStringLiteral("定位 %1")).arg(fixQualityLabel(displayLatest->fixQuality));
    if (has_selected_track_sample_)
        text += mapText(QStringLiteral(" | 选中 #%1")).arg(selected_track_sample_index_ + 1);
    status_label_->setText(text);
    const QString activeImagery = view_ ? view_->activeSatelliteImagerySource() : QString();
    if (esri_attribution_)
        esri_attribution_->setVisible(activeImagery == QStringLiteral("online:esri"));
    if (eox_attribution_)
        eox_attribution_->setVisible(activeImagery == Detail::kEoxSentinel2Source);
    if (cesium_attribution_)
    {
        const QString credit = view_ && view_->isCesiumTerrainActive()
            ? view_->cesiumTerrainCredit(false) : QString();
        if (credit != cesium_attribution_->text())
        {
            cesium_attribution_->setText(credit);
            cesium_attribution_->setToolTip(view_ ? view_->cesiumTerrainCredit(true) : QString());
        }
        cesium_attribution_->setVisible(!credit.isEmpty());
    }
    if (osm_attribution_)
    {
        const bool buildings = view_ && view_->isOpenFreeMapBuildingsActive();
        const QString credit = (buildings ? QStringLiteral("<a href=\"https://openfreemap.org/\">OpenFreeMap</a> · "
            "<a href=\"https://openmaptiles.org/\">© OpenMapTiles</a> · ") : QString())
            + QStringLiteral("<a href=\"https://www.openstreetmap.org/copyright\">© OpenStreetMap contributors</a>");
        if (osm_attribution_->text() != credit) osm_attribution_->setText(credit);
        osm_attribution_->setVisible(view_ && (buildings || view_->isOnlineOsmActive()));
    }
}

} // namespace VaporView::Map3D
