#pragma once

#include "geo/GeoTypes.h"
#include "geo/TrajectoryHeatmap.h"
#include "geo/TrajectoryReplay.h"
#include "map3d/Map3DLiveSnapshot.h"
#include "map3d/MapDataManager.h"
#include "map3d/OsgEarthViewWidget.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QString>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

class QAction;
class QComboBox;
class QDialog;
class QFrame;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QProgressBar;
class QProgressDialog;
class QSlider;
class QSpinBox;
class QSplitter;
class QStackedLayout;
class QTimer;
class QCloseEvent;
class QEvent;
class QHideEvent;
class QShowEvent;
class QToolBar;
class QToolButton;
class QFutureWatcherBase;

namespace VaporView {
class SingleLevelPopupMenu;
class SingleLevelPopupMenuRow;
}

namespace VaporView::Map3D {

class OsgEarthViewWidget;
class MapLiveDataPanel;
class MapResourceDialog;
class MapResourceManager;
namespace Detail { enum class OnlineMapProvider; }

} // namespace VaporView::Map3D

namespace VaporView::Map3D {

class Map3DWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit Map3DWindow(QWidget* parent = nullptr);
    ~Map3DWindow() override;
    void setUiTestMode(bool enabled);
    void setLiveTelemetrySnapshot(const Map3DLiveTelemetrySnapshot& snapshot);
    void setWaterProfileProviders(Map3DProfileRevisionProvider revisionProvider,
                                  Map3DWaterProfileProvider snapshotProvider);

public slots:
    void appendSample(const VaporView::Geo::NavSample& sample);
    void appendSamples(const std::vector<VaporView::Geo::NavSample>& samples);
    void appendRenderSample(const VaporView::Geo::TrajectoryRenderSample& sample);
    void appendRenderSamples(const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples);
    void clearTrack();
    void loadSessionDirectory(const QString& sessionDir);
    void noteLiveSampleDrop(const QString& source, const QString& reason, qint64 recordTimestampUs = 0);
    void showMapDiagnostics();
    void showMapResources();
    void showMapFiles();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    friend struct Map3DWindowSmokeTest;
    void refreshLanguage();
    void setSessionMapActive(bool active);
    void updateMapModeUi();
    enum class TrackDataMode {
        Live,
        Session,
        Replay,
    };
    void loadInitialEarthFile();
    void startRendering();
    void configureViewSignals();
    void applyCurrentControlsToView();
    void openSessionDirectory();
    void openEarthFile();
    void selectSatelliteImagerySource(const QString& source);
    void refreshSatelliteImageryMenu();
    void selectBaseMapSource(const QString& source);
    void refreshBaseMapSourceMenu();
    void selectDemSource(const QString& source);
    void refreshDemSourceMenu();
    void selectOsmSource(const QString& source);
    void refreshOsmSourceMenu();
    void selectBuildingsSource(const QString& source);
    void refreshBuildingsSourceMenu();
    void refreshAllResourceSourceMenus();
    bool editOnlineMapResource(Detail::OnlineMapProvider provider);
    void refreshOnlineMapResourceEditAction(QMenu* menu, const QString& objectName,
                                            Detail::OnlineMapProvider provider);
    void loadLocal3DTilesPreview();
    bool loadConfiguredLocal3DTiles(bool showStatusMessage);
    void clearLocal3DTilesPreview();
    bool applyConfiguredTiandituSatelliteImagery(bool showStatusMessage,
                                                  bool allowEoxFallback = true);
    bool applySelectedSatelliteImagery(bool showStatusMessage);
    void openAircraftModel();
    void resetAircraftModel();
    void reloadBestLocalMap();
    bool canProbeSentinel2Imagery() const;
    void updateSentinel2AutoLoadTimer();
    void maybeLoadSentinel2ImageryForRange(double rangeM);
    void resetAutomaticSentinel2Imagery();
    bool isSentinel2ImageryActive() const;
    void createLayerMenu(QToolBar* toolbar);
    void setLayerVisible(Map3DLayer layer, bool visible, bool announce);
    bool layerVisible(Map3DLayer layer) const;
    void refreshLayerMenuTheme();
    void refreshLayerMenuAvailability();
    void applyHeatControlsToView();
    void setDisplayRefreshStatus(const QString& status);
    void markDisplaySettingsApplied();
    std::optional<std::uint32_t> currentHeatEpoch() const;
    QString currentWaterUnit(bool inSitu = false) const;
    void updateHeatLegend();
    void flyToAircraft();
    void flyToTrack();
    void resetView();
    void toggleReplay();
    void stopReplay();
    void onReplayTick();
    void onReplaySliderMoved(int value);
    void onReplaySpeedChanged(int index);
    void rebuildReplayAt(int index, bool forceStatus = true);
    void rebuildReplayAtElapsed(VaporView::Geo::TrajectoryReplay::Duration elapsed);
    void renderReplayAtCurrentPosition(bool forceStatus = true);
    void setReplayEnabled(bool enabled);
    void updateReplayUi();
    int replaySliderMaximum() const;
    int replaySliderValue() const;
    VaporView::Geo::TrajectoryReplay::Duration replaySliderValueToElapsed(int value) const;
    QString replayTimeLabel() const;
    void setMapSelection(const MapDataSelection& selection, MapDataScanMode mode = MapDataScanMode::Full);
    void applyResourceDiagnostics(MapDataSelection scanned);
    bool canLoadLocal3DTiles() const;
    QString diagnosticsText() const;
    void refreshDiagnosticsText(bool force = false);
    int currentTrackSampleCount() const;
    bool autoFocusTrack(const QString& note);
    void focusLivePositionOnOpen(const Geo::NavSample* latest = nullptr);
    void setCameraNote(const QString& note);
    void recordTrackSource(const QString& source,
                           const VaporView::Geo::NavSample* latest,
                           const QString& note = {});
    void showSelectedTrajectorySample(int sampleIndex, const VaporView::Geo::NavSample& sample);
    void clearSelectedTrajectorySample();
    void updateStatus(const VaporView::Geo::NavSample* latest = nullptr, bool force = true);
    void invalidateSessionLoadRequest();
    void startSessionLoad(const QString& sessionDir, quint64 generation);
    void showMapNotice(const QString& text);
    void positionMapNotice();
    void positionMapOverlays();
    void updateLoadingProgressBubble(bool force = false);
    void syncCursorUnderPointer();

    OsgEarthViewWidget* view_ = nullptr;
    QWidget* map_canvas_ = nullptr;
    QSplitter* main_splitter_ = nullptr;
    MapLiveDataPanel* live_panel_ = nullptr;
    QToolButton* side_panel_toggle_ = nullptr;
    QAction* open_session_action_ = nullptr;
    QAction* clear_track_action_ = nullptr;
    QAction* display_action_ = nullptr;
    QAction* more_action_ = nullptr;
    QLabel* main_legend_label_ = nullptr;
    Map3DLiveTelemetrySnapshot live_snapshot_;
    bool live_focus_pending_ = false;
    QString session_water_unit_, session_in_situ_unit_;
    QWidget* render_host_ = nullptr;
    QWidget* headless_view_ = nullptr;
    QLabel* render_placeholder_label_ = nullptr;
    QLabel* map_notice_label_ = nullptr;
    QTimer* map_notice_timer_ = nullptr;
    QElapsedTimer map_notice_clock_;
    QFrame* map_loading_bubble_ = nullptr;
    QLabel* map_loading_label_ = nullptr;
    QProgressBar* map_loading_bar_ = nullptr;
    QTimer* map_loading_timer_ = nullptr;
    std::uint64_t last_loading_revision_ = 0;
    QStackedLayout* render_stack_ = nullptr;
    int headless_sample_count_ = 0;
    std::vector<VaporView::Geo::NavSample> headless_samples_;
    std::vector<VaporView::Geo::TrajectoryRenderSample> headless_render_samples_;
    int max_visible_samples_ = 200000;
    VaporView::Geo::HeatMetric heat_metric_ = VaporView::Geo::HeatMetric::Peak;
    VaporView::Geo::HeatPalette heat_palette_ = VaporView::Geo::HeatPalette::Candy;
    QAction* follow_action_ = nullptr;
    QToolButton* map_mode_button_ = nullptr;
    std::deque<VaporView::Geo::TrajectoryRenderSample> live_samples_;
    QString session_track_note_;
    QLabel* status_label_ = nullptr;
    QLabel* esri_attribution_ = nullptr;
    QLabel* eox_attribution_ = nullptr;
    QLabel* cesium_attribution_ = nullptr;
    QLabel* osm_attribution_ = nullptr;
    QLabel* heat_legend_label_ = nullptr;
    QLabel* display_refresh_status_ = nullptr;
    bool display_source_refresh_pending_ = false;
    QAction* diagnostics_action_ = nullptr;
    QAction* map_resources_action_ = nullptr;
    QAction* track_line_visible_action_ = nullptr;
    QAction* track_points_visible_action_ = nullptr;
    QAction* layers_action_ = nullptr;
    QAction* local_imagery_action_ = nullptr;
    QAction* local_3d_tiles_action_ = nullptr;
    QAction* clear_local_3d_tiles_action_ = nullptr;
    QAction* load_aircraft_model_action_ = nullptr;
    QAction* reset_aircraft_model_action_ = nullptr;
    QMenu* local_imagery_menu_ = nullptr;
    QAction* base_map_source_action_ = nullptr;
    QMenu* base_map_source_menu_ = nullptr;
    QAction* dem_source_action_ = nullptr;
    QMenu* dem_source_menu_ = nullptr;
    QAction* osm_source_action_ = nullptr;
    QMenu* osm_source_menu_ = nullptr;
    QAction* buildings_source_action_ = nullptr;
    QMenu* buildings_source_menu_ = nullptr;
    VaporView::SingleLevelPopupMenu* layers_menu_ = nullptr;
    std::array<QAction*, kMap3DLayerCount> layer_actions_{};
    std::array<VaporView::SingleLevelPopupMenuRow*, kMap3DLayerCount> layer_rows_{};
    std::array<bool, kMap3DLayerCount> layer_visibility_{};
    QAction* replay_action_ = nullptr;
    QAction* replay_stop_action_ = nullptr;
    QSlider* replay_slider_ = nullptr;
    QComboBox* replay_speed_combo_ = nullptr;
    QComboBox* curtain_mode_combo_ = nullptr;
    QSpinBox* curtain_opacity_spin_ = nullptr;
    QComboBox* heat_metric_combo_ = nullptr;
    QComboBox* navigation_source_combo_ = nullptr;
    QString loaded_session_directory_;
    QComboBox* heat_palette_combo_ = nullptr;
    QSpinBox* max_visible_samples_spin_ = nullptr;
    QSpinBox* track_line_width_spin_ = nullptr;
    QSpinBox* track_point_size_spin_ = nullptr;
    QTimer* replay_timer_ = nullptr;
    QTimer* sentinel2_auto_load_timer_ = nullptr;
    QProgressDialog* session_progress_dialog_ = nullptr;
    QElapsedTimer replay_tick_clock_;
    QElapsedTimer status_update_clock_;
    QDialog* diagnostics_dialog_ = nullptr;
    QPlainTextEdit* diagnostics_text_ = nullptr;
    MapResourceManager* map_resource_manager_ = nullptr;
    MapResourceDialog* map_resource_dialog_ = nullptr;
    MapDataManager map_data_manager_;
    MapDataSelection map_selection_;
    bool local_tiles_validation_deferred_ = false;
    QFutureWatcherBase* local_tiles_validation_ = nullptr;
    QString satellite_imagery_source_;
    QString base_map_source_;
    QString dem_source_;
    QString osm_source_;
    QString buildings_source_;
    VaporView::Geo::TrajectoryReplay replay_;
    TrackDataMode track_data_mode_ = TrackDataMode::Live;
    std::shared_ptr<const std::vector<VaporView::Geo::TrajectoryRenderSample>> replay_render_storage_;
    int rendered_replay_index_ = -1;
    QString latest_track_source_;
    QString latest_track_note_;
    QString latest_camera_note_;
    EarthLoadDiagnostics latest_earth_load_;
    Local3DTilesLoadDiagnostics latest_local_3d_tiles_load_;
    QString latest_drop_source_;
    QString latest_drop_reason_;
    VaporView::Geo::NavSample latest_status_sample_;
    VaporView::Geo::NavSample selected_track_sample_;
    bool has_latest_status_sample_ = false;
    bool has_selected_track_sample_ = false;
    bool automatic_sentinel2_imagery_loaded_ = false;
    bool automatic_sentinel2_imagery_loading_ = false;
    bool automatic_eox_imagery_loaded_ = false;
    QElapsedTimer sentinel2_missing_since_;
    bool tianditu_satellite_imagery_loaded_ = false;
    qint64 latest_drop_record_timestamp_us_ = 0;
    qint64 latest_track_record_timestamp_us_ = 0;
    qint64 latest_track_device_timestamp_us_ = 0;
    int selected_track_sample_index_ = -1;
    bool ui_test_mode_ = false;
    int ui_test_saved_max_visible_samples_ = 200000;
    int ui_test_saved_heat_metric_index_ = 0;
    int ui_test_saved_heat_palette_index_ = 0;
    bool ui_test_saved_follow_aircraft_ = false;
    bool ui_test_saved_track_line_visible_ = true;
    bool ui_test_saved_track_points_visible_ = true;
    int ui_test_saved_track_line_width_ = 5;
    int ui_test_saved_track_point_size_ = 7;
    int ui_test_saved_replay_speed_index_ = 1;
    std::array<bool, kMap3DLayerCount> ui_test_saved_layer_visibility_{};
    QFutureWatcherBase* session_load_watcher_ = nullptr;
    quint64 session_load_generation_ = 0;
    QString pending_session_directory_;
};

} // namespace VaporView::Map3D
