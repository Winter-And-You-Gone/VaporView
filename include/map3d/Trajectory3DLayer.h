#pragma once

#include "geo/GeoTypes.h"
#include "geo/TrajectoryHeatmap.h"

#include <osg/Geode>
#include <osg/Geometry>
#include <osg/Matrixd>
#include <osg/Program>
#include <osg/Texture1D>
#include <osg/Uniform>
#include <osg/ref_ptr>
#include <deque>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace osg {
class Node;
}

namespace VaporView::Map3D {

inline constexpr int kMaxTrackPointSizePx = 128;

struct TrajectoryQualityStats {
    int fixedSamples = 0;
    int floatSamples = 0;
    int dgpsSamples = 0;
    int singleSamples = 0;
    int unknownSamples = 0;
    int invalidSamples = 0;
    int jumpSamples = 0;
    int lineSamples = 0;
    int markerSamples = 0;
};

struct TrajectoryPickResult {
    int sampleIndex = -1;
    VaporView::Geo::NavSample sample;
    VaporView::Geo::TrajectoryRenderSample renderSample;
    double screenDistancePx = 0.0;
};

enum class ColumnCurtainMode { Off = 0, Auto = 1, ColumnTotal = 2, PathMean = 3 };

class Trajectory3DLayer {
public:
    Trajectory3DLayer();

    void clear();
    void appendNavigationSample(const VaporView::Geo::NavSample& sample);
    void appendRenderSample(const VaporView::Geo::TrajectoryRenderSample& sample);
    void appendNavigationSamples(const std::vector<VaporView::Geo::NavSample>& samples);
    void appendRenderSamples(const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples);
    void setUseWorldCoordinates(bool enabled);
    void setWorldOrigin(const osg::Vec3d& origin);
    void clearWorldOrigin();
    void setMaxVisibleSamples(int maxVisibleSamples);
    void setColumnCurtainMode(ColumnCurtainMode mode);
    ColumnCurtainMode columnCurtainMode() const;
    void setColumnCurtainOpacity(float opacity);
    float columnCurtainOpacity() const;
    VaporView::Geo::HeatRange columnCurtainHeatRange() const;
    void setHeatMetric(VaporView::Geo::HeatMetric metric);
    VaporView::Geo::HeatMetric heatMetric() const;
    void setHeatCalibrationEpochFilter(std::optional<std::uint32_t> epoch);
    std::optional<std::uint32_t> heatCalibrationEpochFilter() const;
    void setHeatPalette(VaporView::Geo::HeatPalette palette);
    VaporView::Geo::HeatPalette heatPalette() const;
    void setHeatRange(const VaporView::Geo::HeatRange& range);
    void clearHeatRangeOverride();
    VaporView::Geo::HeatRange heatRange() const;
    void setTrackLineVisible(bool visible);
    bool trackLineVisible() const;
    void setTrackPointsVisible(bool visible);
    bool trackPointsVisible() const;
    void setTrackLineWidth(float width);
    float trackLineWidth() const;
    void setTrackPointSize(float size);
    float trackPointSize() const;

    bool columnCurtainActive() const;
    std::optional<Geo::HeatMetric> activeColumnCurtainMetric() const;
    int curtainQuadCount() const;
    bool hasLiveColumnBeam() const;
    bool hasSelectedColumnHighlight() const;
    int sampleCount() const;
    int visibleSampleCount() const;
    int maxVisibleSamples() const;
    int segmentCount() const;
    int segmentSize() const;
    int fullRebuildCount() const;
    int segmentGeometryRebuildCount() const;
    int heatRangeFullScanCount() const;
    int heatRangeIncrementalAppendCount() const;
    int heatRangeEvictionCount() const;
    void resetHeatRangeInstrumentation();
    bool heatRenderingEnabled() const;
    int sphereMarkerCount() const;
    int selectedSampleIndex() const;
    TrajectoryQualityStats qualityStats() const;
    bool displayPositionForSample(int sampleIndex, osg::Vec3d& position) const;
    std::optional<TrajectoryPickResult> pickNearestSample(
        const osg::Matrixd& localToWindow,
        double screenX,
        double screenY,
        double maxDistancePx) const;
    void setSelectedSampleIndex(int sampleIndex);
    void setSelectedMarkerHovered(bool hovered);
    bool selectedMarkerHovered() const;
    void setViewportMetrics(int widthPx, int heightPx, float devicePixelRatio);
    osg::Node* node();
    const osg::Node* node() const;

private:
    struct TrajectorySegment {
        int firstSampleIndex = 0;
        int sampleCount = 0;
        int sphereMarkerCount = 0;
        int retiredHeatSamples = 0; // Bound the backing arrays even when one segment spans the window.
        bool hasLineDiscontinuity = false;
        osg::ref_ptr<osg::Geometry> geometry;
        osg::ref_ptr<osg::Geometry> sphereGeometry;
        osg::ref_ptr<osg::Geometry> curtainGeometry;
    };

    ColumnCurtainMode curtain_mode_ = ColumnCurtainMode::Auto;
    float curtain_opacity_ = 0.45f;
    std::multiset<double> curtain_values_;
    osg::ref_ptr<osg::StateSet> curtain_state_;
    osg::ref_ptr<osg::Geometry> live_beam_geometry_;
    osg::ref_ptr<osg::Geometry> selected_column_geometry_;
    bool columnEndpoints(int index, osg::Vec3d& top, osg::Vec3d& bottom) const;
    void rebuildCurtain(TrajectorySegment& segment);
    void appendCurtainEdge(TrajectorySegment& segment, int index);
    void updateColumnMarker(osg::ref_ptr<osg::Geometry>& geometry, int index, bool selected);
    void refreshCurtainRange();
    void updateCurtainUniforms();
    void appendSampleInternal(const VaporView::Geo::TrajectoryRenderSample& sample,
                              bool enableHeatRendering);
    void appendSamplesInternal(
        const std::vector<VaporView::Geo::TrajectoryRenderSample>& samples,
        bool enableHeatRendering);
    void rebuildSegments();
    void rebuildSegmentGeometry(TrajectorySegment& segment,
                                const VaporView::Geo::HeatRange& heatRange);
    bool appendLineSampleGeometry(TrajectorySegment& segment, int sampleIndex);
    bool appendSphereMarkerGeometry(TrajectorySegment& segment, int sampleIndex);
    bool appendHeatGeometry(osg::Geometry& geometry, GLenum mode, int first, int end,
                            const VaporView::Geo::HeatRange& heatRange) const;
    void configureGeometryState(osg::Geometry& geometry);
    void configureSphereMarkerState(osg::Geometry& geometry);
    void updateSelectedMarkerGeometry();
    void updateSelectedHaloUniforms();
    void appendSegment();
    void evictOldestSampleData();
    void removeOldestSample();
    void adjustQualityStats(int index, int delta);
    void appendHeatStatistics(const VaporView::Geo::TrajectoryRenderSample& sample,
                              std::uint64_t sequence);
    void evictHeatStatistics(std::uint64_t sequence, bool hasValidValue);
    void updateHeatRangeCacheFromExtrema();
    void resetHeatStatistics();
    int firstVisibleIndex() const;
    int sphereMarkerStride() const;
    bool shouldUseAsLineSample(int index) const;
    bool isLineSample(int index) const;
    bool shouldRenderSphereMarker(int index) const;
    void rebuildLineSampleFlags();
    void rebuildQualityStats();
    bool segmentIsVisible(const TrajectorySegment& segment) const;
    void applySegmentVisibility();
    VaporView::Geo::HeatRange resolvedHeatRange() const;
    bool filteringWaterMetric() const;
    void rebuildHeatMetric();
    void invalidateHeatRange();
    void recomputeHeatRange();
    void updateHeatRenderingState();
    void configureHeatRenderingState(osg::Geometry& geometry);

    osg::ref_ptr<osg::Geode> geode_;
    osg::ref_ptr<osg::Geometry> selected_marker_geometry_;
    std::deque<VaporView::Geo::TrajectoryRenderSample> samples_;
    std::deque<std::uint64_t> sample_sequences_;
    std::deque<char> line_sample_flags_;
    int last_line_sample_index_ = -1;
    int selected_sample_index_ = -1;
    int sphere_marker_stride_ = 1;
    std::vector<TrajectorySegment> segments_;
    TrajectoryQualityStats quality_stats_;
    bool use_world_coordinates_ = false;
    bool has_world_origin_ = false;
    osg::Vec3d world_origin_;
    int max_visible_samples_ = 200000;
    bool heat_rendering_enabled_ = false;
    VaporView::Geo::HeatMetric heat_metric_ = VaporView::Geo::HeatMetric::Peak;
    VaporView::Geo::HeatPalette heat_palette_ = VaporView::Geo::HeatPalette::Candy;
    std::optional<std::uint32_t> heat_calibration_epoch_filter_;
    std::optional<VaporView::Geo::HeatRange> heat_range_override_;
    VaporView::Geo::HeatRange heat_range_cache_;
    bool heat_range_cache_valid_ = false;
    struct HeatExtremaEntry
    {
        std::uint64_t sequence = 0;
        double value = 0.0;
    };
    std::deque<HeatExtremaEntry> heat_min_deque_;
    std::deque<HeatExtremaEntry> heat_max_deque_;
    std::size_t heat_valid_count_ = 0;
    std::uint64_t next_sample_sequence_ = 0;
    int heat_range_full_scan_count_ = 0;
    int heat_range_incremental_append_count_ = 0;
    int heat_range_eviction_count_ = 0;
    int full_rebuild_count_ = 0;
    int segment_geometry_rebuild_count_ = 0;
    osg::ref_ptr<osg::Program> heat_program_;
    osg::ref_ptr<osg::Texture1D> heat_palette_texture_;
    osg::ref_ptr<osg::Uniform> heat_minimum_uniform_;
    osg::ref_ptr<osg::Uniform> heat_maximum_uniform_;
    osg::ref_ptr<osg::Uniform> heat_palette_uniform_;
    bool heat_palette_texture_dirty_ = true;
    osg::ref_ptr<osg::Program> selected_halo_program_;
    osg::ref_ptr<osg::Uniform> selected_halo_viewport_uniform_;
    osg::ref_ptr<osg::Uniform> selected_halo_radius_uniform_;
    osg::ref_ptr<osg::Uniform> selected_halo_hovered_uniform_;
    osg::ref_ptr<osg::Uniform> selected_halo_dpr_uniform_;
    bool selected_marker_hovered_ = false;
    int viewport_width_px_ = 1280;
    int viewport_height_px_ = 720;
    float viewport_dpr_ = 1.0f;
    bool track_line_visible_ = true;
    bool track_points_visible_ = true;
    float track_line_width_ = 5.0f;
    float track_point_size_ = 7.0f;
};

} // namespace VaporView::Map3D
