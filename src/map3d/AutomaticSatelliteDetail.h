#pragma once

#include "EoxSentinel2ImageLayer.h"
#include "TiandituImageLayer.h"

#include <osgEarth/GDAL>
#include <osgEarth/VirtualProgram>
#include <osgEarth/TerrainEngineNode>
#include <osgEarth/TerrainResources>
#include <osg/Texture2D>
#include <osgEarth/ModelLayer>
#include <QElapsedTimer>
#include <QSize>
#include <QFuture>
#include <algorithm>
#include <cmath>
#include <QtConcurrent/QtConcurrentRun>

namespace VaporView::Map3D::Detail {

// Publish one draped texture for the whole view. Terrain pager completion order
// cannot expose a partial replacement when switching imagery sources.
class AutomaticSatelliteDetail final : public osgEarth::ModelLayer
{
public:
    static constexpr auto layerName = "Automatic satellite detail";
    using Sources = std::vector<osg::ref_ptr<osgEarth::GDALImageLayer>>;

    AutomaticSatelliteDetail(Sources sources, const OnlineMapResource& resource)
        : local(std::move(sources)), tianditu(resource),
          profile(osgEarth::Profile::create(usesTianditu() ? osgEarth::Profile::SPHERICAL_MERCATOR
                                                           : osgEarth::Profile::GLOBAL_GEODETIC))
    {
        setName(layerName);
        setNode(new osg::Group);
        selected = local.back().get();
        showLocal(true);
    }

    bool usesTianditu() const { return !tianditu.credential.isEmpty(); }
    const Sources local;
    const OnlineMapResource tianditu;
    const osg::ref_ptr<const osgEarth::Profile> profile;
    osgEarth::GDALImageLayer* selected = nullptr;
    osgEarth::GDALImageLayer* pendingLocal = nullptr;
    bool publishedOnline = false;
    osg::observer_ptr<osg::StateSet> surface;
    osgEarth::TextureImageUnitReservation unit;
    osgEarth::GeoExtent publishedExtent;
    unsigned publishedLevel = 0, pendingLevel = 0;

    // REX presents tile coordinates from the southwest. Bind the complete
    // mosaic directly on the terrain surface, below road and building passes.
    void publish(osgEarth::TerrainEngine* engine, osgEarth::GeoImage mosaic)
    {
        const bool replacing = surface.valid();
        if (!mosaic.valid() || !engine) return;
        if (!replacing && !engine->getResources()->reserveTextureImageUnit(unit, layerName)) return;
        publishedOnline = !pendingLocal;
        if (pendingLocal && selected != pendingLocal)
        {
            selected = pendingLocal;
            showLocal(true);
        }
        surface = engine->getSurfaceStateSet();
        const auto extent = mosaic.getExtent();
        publishedExtent = extent;
        publishedLevel = pendingLevel;
        osg::ref_ptr<osg::Texture2D> texture = new osg::Texture2D(mosaic.takeImage());
        texture->setResizeNonPowerOfTwoHint(false);
        texture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR);
        texture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        surface->setTextureAttributeAndModes(unit.unit(),texture,osg::StateAttribute::ON);
        surface->getOrCreateUniform("vv_local_uid", osg::Uniform::INT)->set(selected ? int(selected->getUID()) : -1);
        surface->getOrCreateUniform("vv_view_rect", osg::Uniform::FLOAT_VEC4)->set(osg::Vec4(
            (extent.xMin()+180.0)/180.0,(extent.yMin()+90.0)/180.0,
            180.0/extent.width(),180.0/extent.height()));
        if (replacing) return;
        surface->addUniform(new osg::Uniform("vv_view_image", unit.unit()));
        auto* program = osgEarth::VirtualProgram::getOrCreate(surface.get());
        program->setFunction("vv_view_coords", R"(
            uniform vec4 oe_tile_key_u, vv_view_rect;
            out vec2 vv_view_uv;
            void vv_view_coords(inout vec4 vertex) {
                float scale = exp2(oe_tile_key_u.z);
                vv_view_uv = ((oe_tile_key_u.xy - vv_view_rect.xy*scale) + gl_MultiTexCoord0.xy)
                    * (vv_view_rect.zw/scale);
            })", osgEarth::VirtualProgram::LOCATION_VERTEX_MODEL);
        program->setFunction("vv_view_color", R"(
            uniform sampler2D vv_view_image;
            uniform int vv_local_uid, oe_layer_uid, oe_layer_order;
            in vec2 vv_view_uv;
            void vv_view_color(inout vec4 color) {
                if ((oe_layer_order == 0 || oe_layer_uid == vv_local_uid) &&
                    all(greaterThanEqual(vv_view_uv, vec2(0))) && all(lessThanEqual(vv_view_uv, vec2(1))))
                    color = texture(vv_view_image, vv_view_uv);
            })", osgEarth::VirtualProgram::LOCATION_FRAGMENT_COLORING, 0.6f);
    }

    void unpublish()
    {
        if (surface.valid())
        {
            auto* program = osgEarth::VirtualProgram::getOrCreate(surface.get());
            program->removeShader("vv_view_coords");
            program->removeShader("vv_view_color");
            surface->removeUniform("vv_view_rect");
            surface->removeUniform("vv_view_image");
            surface->removeUniform("vv_local_uid");
            surface->removeTextureAttribute(unit.unit(),osg::StateAttribute::TEXTURE);
            surface = nullptr;
        }
        unit.release();
        publishedOnline = false;
    }

    void removedFromMap(const osgEarth::Map* map) override
    {
        reset();
        ModelLayer::removedFromMap(map);
    }
    osg::Matrixd view, projection;
    QSize size;
    QElapsedTimer settled;
    bool planned = false;
    int delayMs = 500;
    osg::ref_ptr<osgEarth::ProgressCallback> progress;
    QFuture<osgEarth::GeoImage> pending;

    void showLocal(bool visible)
    {
        for (const auto& source : local)
            source->setVisible(visible && source.get() == selected);
    }

    // The mosaic is georeferenced. Keep the overlapping pixels on screen while
    // the camera moves and until the entire replacement is ready.
    void cameraChanged()
    {
        if (progress) progress->cancel();
        progress = nullptr;
        pendingLocal = nullptr;
        settled.restart();
        delayMs = 500;
        planned = false;
    }

    void reset()
    {
        cameraChanged();
        unpublish();
    }

    ~AutomaticSatelliteDetail() override { if (progress) progress->cancel(); }

    // Bounded rectangular mosaic. Abandon the entire result on a missing,
    // transparent or placeholder tile, including cancellation during the last request.
    static osgEarth::GeoImage fetch(const osgEarth::TileKey& nw, const osgEarth::TileKey& se,
                                    const OnlineMapResource& resource, osgEarth::ProgressCallback* cancel,
                                    osgEarth::GDALImageLayer* source, const osgEarth::GeoExtent& viewport)
    {
        using namespace osgEarth;
        ScopedMapLoadTask task(MapLoadCategory::Imagery);
        unsigned cols = se.getTileX() - nw.getTileX() + 1, rows = se.getTileY() - nw.getTileY() + 1;
        osg::ref_ptr<osg::Image> pixels = new osg::Image;
        pixels->allocateImage(cols * 256, rows * 256, 1, GL_RGBA, GL_UNSIGNED_BYTE);
        GeoExtent bounds = nw.getExtent();
        bounds.expandToInclude(se.getExtent());
        for (unsigned row = 0; row < rows; ++row)
        for (unsigned col = 0; col < cols; ++col)
        {
            if (cancel->isCanceled()) { task.cancel(); return GeoImage::INVALID; }
            TileKey key(nw.getLOD(), nw.getTileX()+col, nw.getTileY()+row, nw.getProfile());
            GeoImage tile;
            if (source) tile = source->createImage(key, cancel);
            else if (resource.credential.isEmpty()) tile = readMapImageryTile(eoxSentinel2TileRequest(key), key, cancel);
            else tile = readCredentialedImageryTile(OnlineMapProvider::Tianditu, resource, key, cancel);
            auto* image = tile.getImage();
            if (!image || image->s() != 256 || image->t() != 256
                || (!source && image->isImageTranslucent())
                || (!source && !resource.credential.isEmpty() && isTiandituNoImageryTile(image))
                || !ImageUtils::copyAsSubImage(image, pixels, col*256, (rows-1-row)*256))
            {
                if (cancel->isCanceled()) task.cancel(); else task.finish();
                return GeoImage::INVALID;
            }
        }
        if (cancel->isCanceled()) { task.cancel(); return GeoImage::INVALID; }
        task.finish();
        GeoImage mosaic(pixels, bounds);
        // A local raster can end inside a tile. Only holes in the requested
        // viewport should prevent the switch, not transparent outer margins.
        if (source && pixels->isImageTranslucent())
        {
            mosaic = mosaic.crop(viewport);
            if (!mosaic.valid() || mosaic.getImage()->isImageTranslucent()) return GeoImage::INVALID;
        }
        return bounds.getSRS()->isGeographic() ? mosaic : mosaic.reproject(SpatialReference::get("wgs84"));
    }

    void plan(const osgEarth::GeoExtent& footprint, const osgEarth::GeoPoint& center, double pixelSize)
    {
        using namespace osgEarth;
        osg::ref_ptr<GDALImageLayer> candidate;
        for (const auto& source : local)
            if (source->getExtent().contains(footprint))
            {
                candidate = source;
                break;
            }
        const auto projected = footprint.transform(profile->getSRS());
        if (!projected.isValid() || projected.crossesAntimeridian() || !std::isfinite(pixelSize) || pixelSize <= 0.0) return;
        double tileWidth, tileHeight;
        profile->getTileDimensions(0, tileWidth, tileHeight);
        unsigned level = unsigned(std::clamp(std::lround(std::log2(tileHeight / (pixelSize * 256))), 0L,
                                             usesTianditu() ? 18L : 13L));
        for (; level > 0; --level)
        {
            auto nw = profile->createTileKey(projected.xMin(), projected.yMax(), level);
            auto se = profile->createTileKey(projected.xMax(), projected.yMin(), level);
            if (!nw.valid() || !se.valid()) return;
            if (se.getTileX()-nw.getTileX() >= 8 || se.getTileY()-nw.getTileY() >= 8) continue;
            // Availability metadata is not a guarantee that the terrain pager
            // has drawn the local image. Prepare the replacement before swapping.
            if (candidate)
            {
                const auto target = profile->createTileKey(center, level);
                const auto best = candidate->getBestAvailableTileKey(target);
                if (!best.valid() || level > best.getLOD()+1) candidate = nullptr;
                else if (!surface.valid() && candidate.get() == selected) return;
                else if (level > best.getLOD()) continue;
            }
            const auto* publishedSource = publishedOnline ? nullptr : selected;
            if (surface.valid() && candidate.get() == publishedSource && level == publishedLevel
                && publishedExtent.contains(footprint)) return;
            auto viewport = projected;
            // Read geographic rasters directly on the terrain grid instead of
            // converting each tile to web Mercator and then back to WGS84.
            if (candidate && usesTianditu() && candidate->getProfile()->getSRS()->isGeographic())
            {
                static const osg::ref_ptr<const Profile> grid = Profile::create(Profile::GLOBAL_GEODETIC);
                viewport = footprint.transform(grid->getSRS());
                const auto lod = grid->getEquivalentLOD(profile, level);
                nw = grid->createTileKey(viewport.xMin(), viewport.yMax(), lod);
                se = grid->createTileKey(viewport.xMax(), viewport.yMin(), lod);
                if (!nw.valid() || !se.valid()) return;
                if (se.getTileX()-nw.getTileX() >= 8 || se.getTileY()-nw.getTileY() >= 8) continue;
            }
            pendingLocal = candidate.get();
            pendingLevel = level;
            progress = new ProgressCallback;
            pending = QtConcurrent::run([nw, se, resource = tianditu, cancel = progress, candidate, viewport] {
                return fetch(nw, se, resource, cancel, candidate.get(), viewport);
            });
            return;
        }
    }
};

} // namespace VaporView::Map3D::Detail
