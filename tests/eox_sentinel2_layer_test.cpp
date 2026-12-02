#include "map3d/AutomaticSatelliteDetail.h"
#include "map3d/Map3DRuntime.h"
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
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
    auto read = [&](const TileKey& key) {
        auto result = detail->createImageImplementation(key, nullptr);
        require(result.valid(), "produce online overlay or transparent fallback");
        return result;
    };
    const auto mixed = read(root);
    require(mixed.getImage()->s() == 256 && mixed.getImage()->getColor(32,64).a() == 0
            && mixed.getImage()->getColor(200,64).b() > 0.9f && mixed.getImage()->getColor(200,64).a() > 0.9f,
            "keep covered local pixels and fill only holes with online imagery");
    const auto child = root.createChildKey(0);
    auto childImage = read(child);
    require(childImage.getImage()->getColor(childImage.getImage()->s()/2, childImage.getImage()->t()/2).a() == 0, "one level of magnification keeps local imagery");
    const auto near = child.createChildKey(0);
    require(!ImageUtils::isEmptyImage(read(near).getImage()), "two-level detail gap displays available online tile");
    QFile::remove(onlinePath);
    require(ImageUtils::isEmptyImage(read(near).getImage()), "online failure leaves local underlay visible");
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
