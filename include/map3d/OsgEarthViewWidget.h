#pragma once

#include "geo/CoordinateTransform.h"
#include "geo/GeoTypes.h"
#include "geo/TrajectoryHeatmap.h"
#include "map3d/Trajectory3DLayer.h"

#include <QOpenGLWidget>
#include <QMetaObject>
#include <QElapsedTimer>
#include <QPointF>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <osg/Group>
#include <osg/MatrixTransform>
#include <osg/Node>
#include <osg/ref_ptr>
#include <osgViewer/GraphicsWindow>
#include <deque>
#include <array>
#include <functional>
#include <memory>
#include <vector>

class QMouseEvent;
class QWheelEvent;
class QKeyEvent;
class QHideEvent;
class QShowEvent;
class QFutureWatcherBase;

namespace osgViewer {
class Viewer;
}

namespace osgEarth {
class MapNode;
}

namespace VaporView::Map3D {

namespace Detail { struct GroundDetailEllipse; }

enum class Map3DLayer
{
    BaseMap,
    SatelliteImagery,
    DigitalElevation,
    Hydrography,
    RoadNetwork,
    Buildings3D,
    FlightElements,
    Count
};

inline constexpr std::size_t kMap3DLayerCount =
    static_cast<std::size_t>(Map3DLayer::Count);

class Aircraft3DLayer;
class Trajectory3DLayer;

struct Map3DPerformanceStats {
    int totalSamples = 0;
    int visibleSamples = 0;
    int maxVisibleSamples = 0;
    int segmentCount = 0;
    int segmentSize = 0;
    TrajectoryQualityStats qualityStats;
    double frameMs = 0.0;
    double framesPerSecond = 0.0;
    bool idleRendering = false;
    double frameIntervalP95Ms = 0.0;
    double presentMs = 0.0;
    unsigned imageryRequests = 0;
    unsigned imageryFailures = 0;
    int pendingJobs = 0;
    int runningJobs = 0;
    double trackUpdateMs = 0.0;
    QString heightReferenceStatus;
};

struct EarthLoadDiagnostics {
    QString requestedPath;
    bool attempted = false;
    bool loaded = false;
    bool usedTexturedFallback = false;
    bool foundMapNode = false;
    bool onlineOsmAvailable = false;
    bool onlineCopernicusConfigured = false;
    bool cesiumTerrainConfigured = false;
    int layerCount = 0;
    int openLayerCount = 0;
    QString openElevationLayerName;
    QString failureReason;
    QStringList layerSummaries;
};

struct Local3DTilesLoadDiagnostics {
    QString requestedPath;
    bool attempted = false;
    bool loaded = false;
    bool clearedPreviousPreview = false;
    QString failureReason;
    QString nodeDescription;
    int tileCount = 0;
    int payloadCount = 0;
    int loadedPayloadCount = 0;
    int failedPayloadCount = 0;
    QStringList warnings;
};

struct AircraftModelDiagnostics {
    QString requestedPath;
    bool attempted = false;
    bool loaded = false;
    bool usingBuiltInMarker = true;
    QString failureReason;
    QString nodeDescription;
};

class OsgEarthViewWidget final : public QOpenGLWidget {
    Q_OBJECT

public:
    struct FramePacingState {
        int nextDelayMs(bool paused, bool activeWindow, bool hasWork, double costMs);

    private:
        int tier_ = 0;
        int over_normal_ = 0;
        int over_heavy_ = 0;
        int below_recovery_ = 0;
    };

    explicit OsgEarthViewWidget(QWidget* parent = nullptr, bool deferRendering = false);
    ~OsgEarthViewWidget() override;

    void appendNavigationSample(const VaporView::Geo::NavSample& sample);
    void appendRenderSample(const VaporView::Geo::TrajectoryRenderSample& sample);
    void appendNavigationSamples(const std::vector<VaporView::Geo::NavSample>& samples);
    void appendRenderSamples(const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples);
    void setSamples(const std::vector<VaporView::Geo::NavSample>& samples);
    void setSamples(const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples);
    void setSamples(std::shared_ptr<const std::vector<VaporView::Geo::NavSample>> samples,
                    int sampleCount = -1);
    void setSamples(std::shared_ptr<const std::vector<VaporView::Geo::TrajectoryRenderSample>> samples,
                    int sampleCount = -1);
    void appendSampleFromStorage(
        const std::shared_ptr<const std::vector<VaporView::Geo::NavSample>>& samples,
        int sampleIndex);
    void appendSampleFromStorage(
        const std::shared_ptr<const std::vector<VaporView::Geo::TrajectoryRenderSample>>& samples,
        int sampleIndex);
    void clearTrack();
    bool loadEarthFile(const QString& earthPath);
    bool loadOnlineGlobe();
    QString cesiumTerrainCredit(bool collapsible) const;
    void loadEarthFileAsync(const QString& earthPath, std::function<void(bool)> finished);
    void loadEarthFilePreservingViewAsync(const QString& earthPath, std::function<void(bool)> finished);
    bool applyTiandituSatelliteImagery(const QString& requestUrl, const QString& key);
    bool applyEoxSentinel2Imagery();
    bool applyAutomaticLocalImagery(const QStringList& paths, const QString& url, const QString& key);
    bool applyOpenAerialMapImagery();
    bool applyEsriWorldImagery(const QString& requestUrl, const QString& key);
    bool applyLocalSatelliteImagery(const QString& vrtPath);
    void clearSelectedSatelliteImagery();
    QString activeSatelliteImagerySource() const;
    void setBaseMapSource(const QString& source);
    QString baseMapSource() const { return base_map_source_; }
    void setDemSource(const QString& source);
    QString demSource() const { return dem_source_; }
    QString activeElevationSourceLabel() const;
    void setOsmSource(const QString& source);
    QString osmSource() const { return osm_source_; }
    bool isOnlineOsmActive() const;
    void setBuildingsSource(const QString& source);
    QString buildingsSource() const { return buildings_source_; }
    bool isOpenFreeMapBuildingsActive() const;
    bool isCesiumTerrainActive() const;
    bool loadLocal3DTilesPreview(const QString& tilesetPath);
    void loadLocal3DTilesPreviewAsync(const QString& tilesetPath,
                                      std::function<void(bool)> finished);
    void clearLocal3DTilesPreview();
    bool loadAircraftModel(const QString& modelPath);
    void loadAircraftModelAsync(const QString& modelPath, std::function<void(bool)> finished);
    void resetAircraftModelToBuiltIn();
    void setLayerVisible(Map3DLayer layer, bool visible);
    void setFollowAircraft(bool enabled);
    void setMaxVisibleSamples(int maxVisibleSamples);
    void setHeatCalibrationEpochFilter(std::optional<std::uint32_t> epoch);
    std::optional<std::uint32_t> heatCalibrationEpochFilter() const;
    void setWaterUnitLabel(const QString& unit, const QString& inSituUnit = {});
    void setColumnCurtainMode(ColumnCurtainMode mode);
    ColumnCurtainMode columnCurtainMode() const;
    void setColumnCurtainOpacity(float opacity);
    float columnCurtainOpacity() const;
    VaporView::Geo::HeatRange columnCurtainHeatRange() const;
    void setHeatMetric(VaporView::Geo::HeatMetric metric);
    VaporView::Geo::HeatMetric heatMetric() const;
    void setHeatPalette(VaporView::Geo::HeatPalette palette);
    VaporView::Geo::HeatPalette heatPalette() const;
    VaporView::Geo::HeatRange heatRange() const;
    void setTrackLineVisible(bool visible);
    bool trackLineVisible() const;
    void setTrackPointsVisible(bool visible);
    bool trackPointsVisible() const;
    void setTrackLineWidth(float width);
    float trackLineWidth() const;
    void setTrackPointSize(float size);
    float trackPointSize() const;
    void startRendering();
    bool isRenderingStarted() const;
    bool isRenderPaused() const;
    int currentFrameTimerIntervalMs() const;
    quint64 renderUpdateRequestCount() const { return render_update_request_count_; }
    bool flyToAircraft();
    bool flyToPosition(const Geo::NavSample& sample);
    bool flyToTrack();
    void resetView();
    void shutdown();

    int sampleCount() const;
    int visibleSampleCount() const;
    int maxVisibleSamples() const;
    Map3DPerformanceStats performanceStats() const;
    EarthLoadDiagnostics earthLoadDiagnostics() const;
    Local3DTilesLoadDiagnostics local3DTilesLoadDiagnostics() const;
    AircraftModelDiagnostics aircraftModelDiagnostics() const;
    QSize framebufferSize() const;
    bool hasEarthMap() const;
    bool hasLocal3DTilesPreview() const;
    const QString& pendingLocal3DTilesPath() const { return pending_local_tiles_path_; }
    bool layerVisible(Map3DLayer layer) const;
    bool layerAvailable(Map3DLayer layer) const;
    double earthCameraRangeM() const;

signals:
    void renderingFailed(const QString& reason);
    void imageryFallbackNotice();
    void performanceUpdated();
    void trajectorySampleSelected(int sampleIndex, VaporView::Geo::NavSample sample);
    void trajectoryRenderSampleSelected(int sampleIndex, VaporView::Geo::TrajectoryRenderSample sample);
    void trajectorySampleSelectionCleared();

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    friend struct Map3DFramePacingTest;
    friend struct Map3DWindowSmokeTest;
    enum class TrackDataMode {
        LiveNavigation,
        RenderSamples,
    };
    void registerAsyncWatcher(QFutureWatcherBase* watcher);
    void unregisterAsyncWatcher(QFutureWatcherBase* watcher);
    void cancelAsyncWatchers();
    void initializeSceneIfNeeded();
    void updateCameraViewport(int w, int h);
    void updateCameraProjectionForCurrentView();
    void prioritizeSatelliteImagery();
    void loadDefaultAircraftModelIfAvailable();
    void loadEarthFileAsync(const QString& earthPath,
                            bool preserveCurrentEarthView,
                            std::function<void(bool)> finished);
    bool loadAircraftModelFile(const QString& modelPath, const QString& fallbackReasonPrefix);
    void loadAircraftModelFileAsync(const QString& modelPath,
                                    const QString& fallbackReasonPrefix,
                                    std::function<void(bool)> finished = {});
    bool applyEarthLoad(EarthLoadDiagnostics diagnostics,
                        osg::ref_ptr<osg::Node> node,
                        osgEarth::MapNode* mapNode,
                        bool useXihuInitialView,
                        bool preserveCurrentEarthView);
    bool applyLocal3DTilesLoad(Local3DTilesLoadDiagnostics diagnostics,
                               osg::ref_ptr<osg::Group> node);
    bool applyAircraftModelLoad(AircraftModelDiagnostics diagnostics,
                                osg::ref_ptr<osg::Node> node);
    void updateFollowCamera(const VaporView::Geo::NavSample& sample);
    void setInitialEarthView();
    void clearTrackData();
    void prepareLiveNavigationAppend();
    void rebuildDisplayTrack(bool updateLatestAircraft = true);
    void detachSharedSamplesForLiveAppend();
    const VaporView::Geo::NavSample* latestRawSample() const;
    VaporView::Geo::TrajectoryRenderSample toDisplaySample(
        const VaporView::Geo::TrajectoryRenderSample& sample);
    VaporView::Geo::NavSample toDisplaySample(const VaporView::Geo::NavSample& sample);
    VaporView::Geo::NavSample toLocalSample(const VaporView::Geo::NavSample& sample);
    VaporView::Geo::NavSample toWorldSample(const VaporView::Geo::NavSample& sample);
    void resetWorldOverlayOrigin();
    void updateWorldOverlayOriginFromSample(const VaporView::Geo::NavSample& sample);
    void applyLayerVisibility(Map3DLayer layer);
    void applyAllLayerVisibility();
    void setLookAt(const osg::Vec3d& center, double distanceM);
    bool selectTrajectorySampleAt(const QPointF& widgetPosition);
    void clearTrajectorySampleSelection();
    void showTrajectoryInfoCard(int sampleIndex, const VaporView::Geo::TrajectoryRenderSample& sample);
    void updateTrajectoryInfoCardPosition();
    void placeTrajectoryInfoCard(const QPointF& anchor);
    void releaseGlObjectsForContextDestruction();

    bool isHostWindowActive() const;
    bool hasActiveFrameWork() const;
    void bindHostWindow();
    void pauseFrameTimer();
    void syncFrameVisibility();
    bool deferInactiveUpdate(const QElapsedTimer& clock);
    void requestRenderUpdate(bool liveSampleActivity = false);
    QPointer<QWidget> watched_window_;
    FramePacingState frame_pacing_;
    QTimer frameTimer_;
    QTimer online_terrain_timer_;
    QElapsedTimer present_clock_;
    QElapsedTimer performance_publish_clock_;
    QElapsedTimer camera_activity_clock_;
    QElapsedTimer live_sample_activity_clock_;
    QElapsedTimer last_update_clock_;
    bool pending_update_on_resume_ = true;
    bool inactive_update_pending_ = false;
    quint64 render_update_request_count_ = 0;
    osg::Matrixd last_view_matrix_;
    std::deque<double> frame_intervals_;
    double present_ms_ = 0.0;
    bool frame_pending_presentation_ = false;
    bool idle_rendering_ = false;
    bool initialized_ = false;
    void failRendering(const QString& reason);
    bool rendering_failed_ = false;
    bool rendering_started_ = false;
    bool shutdown_ = false;
    bool follow_aircraft_ = false;
    bool use_xihu_initial_view_ = false;
    QMetaObject::Connection gl_context_destruction_connection_;
    QSize framebuffer_size_;
    double last_frame_ms_ = 0.0;
    double smoothed_frame_ms_ = 0.0;
    double frames_per_second_ = 0.0;
    QElapsedTimer frame_interval_clock_;
    double smoothed_frame_interval_ms_ = 0.0;
    double last_track_update_ms_ = 0.0;
    VaporView::Geo::LocalTangentPlane local_frame_;
    bool has_world_overlay_origin_ = false;
    osg::Vec3d world_overlay_origin_;
    QPointF mouse_press_position_;
    bool mouse_press_tracks_selection_ = false;
    bool mouse_dragged_since_press_ = false;
    QString water_unit_, in_situ_unit_;
    QWidget* trajectory_info_card_ = nullptr;
    std::unique_ptr<osgViewer::Viewer> viewer_;
    std::shared_ptr<Detail::GroundDetailEllipse> ground_detail_ellipse_;
    bool terrain_detail_callback_pending_ = false;
    osg::ref_ptr<osgViewer::GraphicsWindowEmbedded> graphics_window_;
    osg::ref_ptr<osg::Group> root_;
    osg::ref_ptr<osg::MatrixTransform> overlay_transform_;
    osg::ref_ptr<osg::Node> earth_node_;
    osg::ref_ptr<osg::Node> local_3d_tiles_node_;
    osgEarth::MapNode* map_node_ = nullptr;
    EarthLoadDiagnostics earth_load_diagnostics_;
    Local3DTilesLoadDiagnostics local_3d_tiles_load_diagnostics_;
    AircraftModelDiagnostics aircraft_model_diagnostics_;
    std::deque<VaporView::Geo::TrajectoryRenderSample> raw_samples_;
    std::shared_ptr<const std::vector<VaporView::Geo::TrajectoryRenderSample>> shared_samples_;
    std::shared_ptr<const std::vector<VaporView::Geo::NavSample>> shared_nav_samples_;
    int shared_sample_count_ = 0;
    bool preserve_full_track_extent_ = false;
    TrackDataMode track_data_mode_ = TrackDataMode::LiveNavigation;
    QString height_reference_status_;
    QString esri_imagery_key_;
    QString esri_imagery_request_url_;
    QString base_map_source_;
    QString dem_source_;
    QString osm_source_;
    QString buildings_source_;
    std::unique_ptr<Trajectory3DLayer> trajectory_layer_;
    std::unique_ptr<Aircraft3DLayer> aircraft_layer_;
    std::array<bool, kMap3DLayerCount> layer_visibility_{};
    quint64 earth_load_generation_ = 0;
    quint64 local_3d_tiles_load_generation_ = 0;
    QString pending_local_tiles_path_;
    quint64 aircraft_load_generation_ = 0;
    QSet<QFutureWatcherBase*> async_watchers_;
};

} // namespace VaporView::Map3D
