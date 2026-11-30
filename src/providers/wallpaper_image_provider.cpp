#include "wallpaper_image_provider.h"

#include "image_sizing_p.h"
#include "../services/managed_asset_path.h"

#include <QDir>
#include <QImage>
#include <QFileInfo>
#include <QImageReader>
#include <QMutexLocker>
#include <QRegularExpression>

#include <utility>

namespace something::providers {

WallpaperImageProvider::WallpaperImageProvider(QString profileDirectory)
    : QQuickImageProvider(QQuickImageProvider::Image,
                          QQuickImageProvider::ForceAsynchronousImageLoading)
    , m_profileDirectory(std::move(profileDirectory))
    , m_directory(QDir(m_profileDirectory).filePath(QStringLiteral("assets/wallpapers")))
    , m_cache(32 * 1024) // QCache cost units are KiB; cap decoded wallpapers near 32 MiB.
{
}

QImage WallpaperImageProvider::requestImage(const QString &id, QSize *size,
                                             const QSize &requestedSize)
{
    static const QRegularExpression idPattern(QStringLiteral("^[a-f0-9]{32}$"));
    if (!idPattern.match(id).hasMatch()) return {};

    const QSize target = image_sizing::boundedTarget(requestedSize, QSize(1920, 1080), QSize(2560, 1600));
    const QString cacheKey = id + QLatin1Char(':')
        + QString::number(target.width()) + QLatin1Char('x') + QString::number(target.height());
    {
        QMutexLocker lock(&m_cacheMutex);
        if (const QImage *cached = m_cache.object(cacheKey)) {
            if (size) *size = cached->size();
            return *cached;
        }
    }

    QString path;
    for (const QString &extension : {QStringLiteral("jpg"), QStringLiteral("png"),
                                     QStringLiteral("webp")}) {
        const QString candidate = QDir(m_directory).filePath(id + QLatin1Char('.') + extension);
        const QFileInfo info(candidate);
        if (info.isFile()
            && services::managedassets::managedAssetPath(m_profileDirectory, candidate)) {
            path = candidate;
            break;
        }
    }
    if (path.isEmpty()) return {};

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize originalSize = reader.size();
    if (!originalSize.isValid() || originalSize.isEmpty()) return {};
    reader.setScaledSize(image_sizing::boundedDecodeSize(originalSize, target));
    QImage image = reader.read();
    if (image.isNull()) return {};
    if (size) *size = originalSize.isValid() ? originalSize : image.size();

    const int costKiB = image_sizing::rgbaCostKiB(image);
    {
        QMutexLocker lock(&m_cacheMutex);
        m_cache.insert(cacheKey, new QImage(image), costKiB);
    }
    return image;
}

void WallpaperImageProvider::invalidate(const QString &id)
{
    QMutexLocker lock(&m_cacheMutex);
    const auto keys = m_cache.keys();
    for (const QString &key : keys) {
        if (key.startsWith(id + QLatin1Char(':'))) m_cache.remove(key);
    }
}

} // namespace something::providers
