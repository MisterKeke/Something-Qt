#pragma once

#include <QImage>
#include <QSize>

#include <algorithm>

namespace something::providers::image_sizing {

inline QSize boundedTarget(QSize requested, const QSize &fallback, const QSize &maximum)
{
    if (!requested.isValid() || requested.isEmpty()) requested = fallback;
    requested.setWidth(std::clamp(requested.width(), 1, maximum.width()));
    requested.setHeight(std::clamp(requested.height(), 1, maximum.height()));
    return requested;
}

inline QSize boundedDecodeSize(QSize source, const QSize &target)
{
    source.scale(target, Qt::KeepAspectRatio);
    source.setWidth(std::clamp(source.width(), 1, target.width()));
    source.setHeight(std::clamp(source.height(), 1, target.height()));
    return source;
}

inline int rgbaCostKiB(const QImage &image)
{
    return std::max(1, static_cast<int>(
        (static_cast<qint64>(image.width()) * image.height() * 4 + 1023) / 1024));
}

} // namespace something::providers::image_sizing
