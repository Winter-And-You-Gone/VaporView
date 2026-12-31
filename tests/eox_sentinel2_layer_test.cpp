#include "map3d/AutomaticSatelliteDetail.h"
#include "map3d/Map3DRuntime.h"
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <osgEarth/MapNode>
#include <osgEarth/Profile>
#include <osgEarth/TileKey>
#include <QCoreApplication>
#include <iostream>

namespace {
void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void checkLocalFirstTiles()
{
    using namespace osgEarth;
    using namespace VaporView::Map3D::Detail;
    QTemporaryDir directory;
    const auto png = directory.filePath("local.png");
    QImage localImage(256, 256, QImage::Format_RGBA8888);
    localImage.fill(Qt::green);
    for (int y = 0; y < 256; ++y)
        for (int x = 128; x < 256; ++x)
            localImage.setPixelColor(x, y, Qt::transparent);
    require(localImage.save(png), "write a half-covered local tile");
    QImage online(256, 256, QImage::Format_RGB32);
    online.fill(Qt::blue);
    const auto onlinePath = directory.filePath("online.png");
    require(online.save(onlinePath), "write simulated online tile");

    const auto* profile = Profile::create(Profile::SPHERICAL_MERCATOR);
    const TileKey root(8, 128, 100, profile);
    const auto extent = root.getExtent();
    QFile vrt(directory.filePath("local.vrt"));
    require(vrt.open(QIODevice::WriteOnly), "create georeferenced local fixture");
    QString xml = QStringLiteral("<VRTDataset rasterXSize='256' rasterYSize='256'><SRS>%5</SRS>"
        "<GeoTransform>%1,%2,0,%3,0,%4</GeoTransform>")
        .arg(extent.xMin(), 0, 'g', 17).arg(extent.width()/256, 0, 'g', 17)
        .arg(extent.yMax(), 0, 'g', 17).arg(-extent.height()/256, 0, 'g', 17)
        .arg(QString::fromStdString(profile->getSRS()->getWKT()).toHtmlEscaped());
    const QStringList channels{"Red", "Green", "Blue", "Alpha"};
    for (int band = 1; band <= 4; ++band)
        xml += QStringLiteral("<VRTRasterBand dataType='Byte' band='%1'><ColorInterp>%2</ColorInterp>"
            "<SimpleSource><SourceFilename relativeToVRT='1'>local.png</SourceFilename>"
            "<SourceBand>%1</SourceBand></SimpleSource></VRTRasterBand>").arg(band).arg(channels[band-1]);
    vrt.write((xml + "</VRTDataset>").toUtf8());
    vrt.close();
    osg::ref_ptr<GDALImageLayer> local = new GDALImageLayer;
    local->setURL(URI(vrt.fileName().toStdString()));
    const auto status = local->open();
    require(status.isOK(), status.toString().c_str());
    osg::ref_ptr<AutomaticSatelliteDetail> detail = new AutomaticSatelliteDetail(
        {local}, {QUrl::fromLocalFile(onlinePath).toString(), QStringLiteral("fixture")});
    require(detail->open().isOK(), "open automatic imagery");
    const auto center = extent.getCentroid();
    auto prepare = [&](double resolution) {
        detail->plan(extent, center, resolution);
        require(detail->selected == local.get(), "select one local source for the viewport");
    };
    prepare(extent.height()/512);
    require(!detail->progress, "one-level gap retains local imagery");
    prepare(extent.height()/1024);
    require(detail->progress.valid(), "two-level gap starts a complete online mosaic");
    require(detail->pending.result().valid(), "complete mosaic ready");
    require(!detail->surface.valid(), "worker never publishes partial overlays");
    osg::ref_ptr<MapNode> node = new MapNode;
    require(node->open() && node->getTerrainEngine(), "open a terrain surface for imagery transitions");
    auto* engine = node->getTerrainEngine();
    detail->publish(engine, detail->pending.result());
    const auto unit = detail->unit.unit();
    auto texture = [&] { return engine->getSurfaceStateSet()->getTextureAttribute(unit, osg::StateAttribute::TEXTURE); };
    osg::ref_ptr<osg::StateAttribute> original = texture();
    detail->cameraChanged();
    prepare(extent.height()/512);
    require(original && texture() == original.get(), "zoom out keeps online pixels until local pixels are ready");
    require(detail->progress && !detail->pending.result().valid(), "a half-transparent local view cannot replace the mosaic");
    require(texture() == original.get(), "missing local pixels leave the online image intact");

    // The left quarter is fully covered, even though the rest of the tile has holes.
    const auto covered = GeoExtent(extent.getSRS(), extent.xMin()+extent.width()*0.1, extent.yMin()+extent.height()*0.2,
                                   extent.xMin()+extent.width()*0.35, extent.yMax()-extent.height()*0.2);
    detail->cameraChanged();
    detail->plan(covered, covered.getCentroid(), extent.height()/512);
    require(detail->progress && detail->pending.result().valid(), "prepare complete local pixels for the viewport");
    detail->cameraChanged();
    require(!detail->progress && texture() == original.get(), "motion supersedes a ready but unpublished local view");
    detail->plan(covered, covered.getCentroid(), extent.height()/512);
    require(detail->progress && detail->pending.result().valid(), "replan after motion");
    detail->publish(engine, detail->pending.result());
    require(texture() && texture() != original.get(), "local image replaces online texture in one step");
    osg::ref_ptr<osg::StateAttribute> localTexture = texture();
    detail->cameraChanged();
    QFile::remove(onlinePath);
    prepare(extent.height()/1024);
    require(!detail->pending.result().valid(), "missing tile discards whole replacement");
    require(local->getVisible() && texture() == localTexture.get(), "local imagery stays visible after failure");
    detail->reset();

    osg::ref_ptr<GDALImageLayer> fallback = new GDALImageLayer;
    fallback->setURL(local->getURL());
    require(fallback->open().isOK(), "open a second local layer");
    detail = new AutomaticSatelliteDetail({local, fallback}, detail->tianditu);
    require(detail->open().isOK(), "open automatic imagery with two local sources");
    detail->plan(covered, covered.getCentroid(), extent.height()/512);
    require(fallback->getVisible() && !local->getVisible(), "keep the previous local layer while loading");
    require(detail->progress && detail->pending.result().valid(), "prepare the preferred local layer");
    detail->publish(engine, detail->pending.result());
    require(!fallback->getVisible() && local->getVisible(), "change the local layer only with a complete mosaic");
    detail->reset();
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    osg::ref_ptr<VaporView::Map3D::Detail::EoxSentinel2ImageLayer> layer = new VaporView::Map3D::Detail::EoxSentinel2ImageLayer;

    QTemporaryDir cache;
    qputenv("OSGEARTH_CACHE_PATH", cache.path().toUtf8());
    VaporView::Map3D::initializeMap3DRuntime();
    checkLocalFirstTiles();
    const auto* profile = layer->getProfile();
    require(profile && layer->getAsyncLoading(), "EOX streams independently of terrain loading");
    const auto xihu = profile->createTileKey(120.143340, 30.256637, 12);
    const auto request = VaporView::Map3D::Detail::eoxSentinel2TileRequest(xihu);
    require(request.url().toString() == QStringLiteral(
                "https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless-2024/default/WGS84/12/1359/6829.jpg"),
            "EOX WMTS expands z/y/x in row/column order");
    const osgEarth::TileKey unsupported(18, 0, 0, profile);
    require(VaporView::Map3D::Detail::eoxSentinel2TileRequest(unsupported).url().isEmpty(),
            "EOX 2024 imagery rejects levels beyond its available data");
    require(QString::fromLatin1(VaporView::Map3D::Detail::kEoxSentinel2Attribution)
                == QStringLiteral("EOxCloudless https://cloudless.eox.at by EOX IT Services GmbH (Contains modified Copernicus Sentinel data 2024)"),
            "EOX attribution names the modified 2024 Copernicus data and provider");
    require(QString::fromLatin1(VaporView::Map3D::Detail::kEoxSentinel2UsageUrl)
                == QStringLiteral("https://cloudless.eox.at/license-non-commercial"),
            "EOX attribution points to the usage and license source");
    return 0;
}
