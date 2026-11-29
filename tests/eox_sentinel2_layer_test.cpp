#include "map3d/EoxSentinel2ImageLayer.h"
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
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    osg::ref_ptr<VaporView::Map3D::Detail::EoxSentinel2ImageLayer> layer = new VaporView::Map3D::Detail::EoxSentinel2ImageLayer;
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
