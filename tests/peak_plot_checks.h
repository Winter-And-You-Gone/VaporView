#pragma once

#include <QImage>

namespace PeakPlotChecks
{
// Fixtures have three or four widely spaced samples. A connecting stroke fills
// the intervening columns even when antialiasing blends it with the grid.
inline bool matchesMode(const QImage &image, const QImage &hidden, bool scatter)
{
    if (image.size() != hidden.size()) return false;
    int blue = 0, orange = 0;
    for (int x = 0; x < image.width(); ++x) {
        bool hasBlue = false, hasOrange = false;
        for (int y = 0; y < image.height(); ++y) {
            if (image.pixel(x, y) == hidden.pixel(x, y)) continue;
            const QColor pixel = image.pixelColor(x, y);
            hasBlue |= pixel.blue() - pixel.red() > 40;
            hasOrange |= pixel.red() - pixel.blue() > 40;
        }
        blue += hasBlue;
        orange += hasOrange;
    }
    const auto matches = [&](int columns) {
        return scatter ? columns >= 4 && columns <= 28 * image.devicePixelRatio()
                       : columns > image.width() / 3;
    };
    return matches(blue) && matches(orange);
}
}
