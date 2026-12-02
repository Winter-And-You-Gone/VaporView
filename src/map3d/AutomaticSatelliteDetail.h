#pragma once

#include "EoxSentinel2ImageLayer.h"
#include "TiandituImageLayer.h"

#include <osgEarth/GDAL>
#include <osgEarth/ImageUtils>

namespace VaporView::Map3D::Detail {

// Local GDAL layers draw independently underneath. This asynchronous overlay
// contributes online pixels only where the local imagery needs more detail.
class AutomaticSatelliteDetail final : public osgEarth::ImageLayer
{
public:
    static constexpr auto layerName = "Automatic satellite detail";
    using Sources = std::vector<osg::ref_ptr<osgEarth::GDALImageLayer>>;

    AutomaticSatelliteDetail(Sources layers, const OnlineMapResource& resource)
        : ImageLayer(&options_, &originalOptions_), local(std::move(layers)), tianditu(resource)
    {
        ImageLayer::init();
        setName(layerName);
        setProfile(osgEarth::Profile::create(usesTianditu() ? osgEarth::Profile::SPHERICAL_MERCATOR
                                                             : osgEarth::Profile::GLOBAL_GEODETIC));
        // EOX's Sentinel-2 RGB is ~10 m native. Higher service levels
        // oversample it. WGS84 level 13 is ~9.6 m/px at the equator.
        options().maxDataLevel() = usesTianditu() ? 18u : 13u;
        setAsyncLoading(true);
        setCachePolicy(osgEarth::CachePolicy::NO_CACHE);
    }

    bool usesTianditu() const { return !tianditu.credential.isEmpty(); }
    const Sources local;
    const OnlineMapResource tianditu;

    osgEarth::GeoImage createImageImplementation(const osgEarth::TileKey& key,
                                                  osgEarth::ProgressCallback* progress) const override
    {
        using namespace osgEarth;
        const unsigned size = getTileSize();
        // A local pixel may be magnified by 2x (one LOD) before fetching.
        // Use the actual GDAL coverage/alpha, including holes in a mosaic.
        std::vector<unsigned char> keepLocal(size * size, 0);
        unsigned covered = 0;
        for (const auto& source : local)
        {
            if (progress && progress->isCanceled()) return GeoImage::INVALID;
            const auto best = source->getBestAvailableTileKey(key);
            if (!best.valid() || key.getLOD() > best.getLOD() + 1u) continue;
            auto image = source->createImage(best, progress);
            if (!image.valid()) continue;
            if (best != key) image = image.crop(key.getExtent(), true, size, size);
            if (!image.valid()) continue;
            const auto* pixels = image.getImage();
            if (pixels->s() != int(size) || pixels->t() != int(size)) continue;
            ImageUtils::PixelReader read(pixels);
            for (unsigned y = 0; y < size; ++y)
                for (unsigned x = 0; x < size; ++x)
                {
                    auto& keep = keepLocal[y * size + x];
                    if (!keep && read(x, y).a() > 0.99f) { keep = 1; ++covered; }
                }
            if (covered == keepLocal.size()) break;
        }

        const auto transparent = [&] { return GeoImage(ImageUtils::createEmptyImage(), key.getExtent()); };
        if (covered == keepLocal.size() || (usesTianditu() && key.getLOD() == 0u))
            return transparent();
        if (progress && progress->isCanceled()) return GeoImage::INVALID;
        ScopedMapLoadTask task(MapLoadCategory::Imagery);
        auto tile = usesTianditu()
            ? readCredentialedImageryTile(OnlineMapProvider::Tianditu, tianditu, key, progress)
            : readMapImageryTile(eoxSentinel2TileRequest(key), key, progress);
        if (progress && progress->isCanceled()) { task.cancel(); return GeoImage::INVALID; }
        task.finish();
        if (!tile.valid() || (usesTianditu() && isTiandituNoImageryTile(tile.getImage())))
            return transparent();
        if (!covered) return tile;
        // MapHttp returns a fresh RGBA8 image for each decoded response.
        osg::ref_ptr<osg::Image> pixels = new osg::Image(*tile.getImage(), osg::CopyOp::DEEP_COPY_ALL);
        if (pixels->s() != int(size) || pixels->t() != int(size)) return transparent();
        for (unsigned y = 0; y < size; ++y)
            for (unsigned x = 0; x < size; ++x)
                if (keepLocal[y * size + x]) pixels->data(x, y)[3] = 0;
        return GeoImage(pixels.get(), key.getExtent());
    }
private:
    Options options_, originalOptions_;
};

} // namespace VaporView::Map3D::Detail
