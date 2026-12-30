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
// cannot expose a partially downloaded online layer.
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
    osg::observer_ptr<osg::StateSet> surface;
    osgEarth::TextureImageUnitReservation unit;
    osgEarth::GeoExtent publishedExtent;
    unsigned publishedLevel = 0, pendingLevel = 0;

    // REX presents tile coordinates from the southwest. Bind the complete
    // mosaic directly on the terrain surface, below road and building passes.
    void publish(osgEarth::TerrainEngine* engine, osgEarth::GeoImage mosaic)
    {
        const bool replacing = surface.valid();
        if (!engine || (!replacing && !engine->getResources()->reserveTextureImageUnit(unit, layerName))) return;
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
                                    const OnlineMapResource& resource, osgEarth::ProgressCallback* cancel)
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
            auto tile = resource.credential.isEmpty()
                ? readMapImageryTile(eoxSentinel2TileRequest(key), key, cancel)
                : readCredentialedImageryTile(OnlineMapProvider::Tianditu, resource, key, cancel);
            auto* image = tile.getImage();
            if (!image || image->s() != 256 || image->t() != 256 || image->isImageTranslucent()
                || (!resource.credential.isEmpty() && isTiandituNoImageryTile(image)))
            {
                if (cancel->isCanceled()) task.cancel(); else task.finish();
                return GeoImage::INVALID;
            }
            pixels->copySubImage(col*256, (rows-1-row)*256, 0, image);
        }
        if (cancel->isCanceled()) { task.cancel(); return GeoImage::INVALID; }
        task.finish();
        GeoImage mosaic(pixels, bounds);
        return bounds.getSRS()->isGeographic() ? mosaic : mosaic.reproject(SpatialReference::get("wgs84"));
    }

    void plan(const osgEarth::GeoExtent& footprint, const osgEarth::GeoPoint& center, double pixelSize)
    {
        using namespace osgEarth;
        selected = nullptr;
        for (const auto& source : local)
            if (source->getExtent().contains(footprint))
            {
                selected = source.get();
                break;
            }
        showLocal(true);
        const auto projected = footprint.transform(profile->getSRS());
        if (!projected.isValid() || projected.crossesAntimeridian() || !std::isfinite(pixelSize) || pixelSize <= 0.0) return;
        double tileWidth, tileHeight;
        profile->getTileDimensions(0, tileWidth, tileHeight);
        unsigned level = unsigned(std::clamp(std::lround(std::log2(tileHeight / (pixelSize * 256))), 0L,
                                             usesTianditu() ? 18L : 13L));
        for (; level > 0; --level)
        {
            const auto nw = profile->createTileKey(projected.xMin(), projected.yMax(), level);
            const auto se = profile->createTileKey(projected.xMax(), projected.yMin(), level);
            if (!nw.valid() || !se.valid()) return;
            if (se.getTileX()-nw.getTileX() >= 8 || se.getTileY()-nw.getTileY() >= 8) continue;
            if (selected)
            {
                const auto target = profile->createTileKey(center, level);
                const auto best = selected->getBestAvailableTileKey(target);
                if (best.valid() && target.getLOD() <= best.getLOD()+1) {
                    unpublish();
                    return;
                }
            }
            if (surface.valid() && level == publishedLevel && publishedExtent.contains(footprint)) return;
            pendingLevel = level;
            progress = new ProgressCallback;
            pending = QtConcurrent::run([nw, se, resource = tianditu, cancel = progress] {
                return fetch(nw, se, resource, cancel);
            });
            return;
        }
        unpublish();
    }
};

} // namespace VaporView::Map3D::Detail
