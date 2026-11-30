#include "favorites_controller.h"

#include "../domain/favorite_rules.h"

#include <QBuffer>
#include <QImageReader>

#include <utility>

namespace something::controllers {

namespace {

constexpr int kMaximumQueuedFavoriteMediaRequests = 256;
constexpr int kMaximumActiveFavoriteMediaRequests = 2;

QString itemCacheKey(const QVariantMap &item)
{
    const QString itemId = item.value(QStringLiteral("itemId")).toString();
    return itemId;
}

} // namespace

void FavoritesController::startMediaLoads(const QString &source,
                                          const QVariantList &items,
                                          models::ProviderItemsModel *model)
{
    if (!model) return;
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        const QString itemId = itemCacheKey(item);
        const QVariantList images = item.value(QStringLiteral("images")).toList();
        for (qsizetype index = 0; index < images.size(); ++index) {
            const QString imageUrl = images.at(index).toString();
            if (imageUrl.isEmpty()) continue;
            const QString cachedSource = m_images->cachedSource(imageUrl);
            if (!cachedSource.isEmpty()) {
                model->updateImageSource(itemId, int(index), cachedSource);
                continue;
            }
            if (m_waitingMediaRequests.size() >= kMaximumQueuedFavoriteMediaRequests) break;
            const providers::ProviderId provider = source == QStringLiteral("telegram")
                ? providers::ProviderId::TelegramMedia : providers::ProviderId::YouTubeMedia;
            if (!providers::isAllowedProviderUrl(provider, QUrl(imageUrl, QUrl::StrictMode))) continue;
            Pending pending;
            pending.kind = PendingKind::MediaRequest;
            pending.source = source;
            pending.itemId = itemId;
            pending.imageIndex = int(index);
            pending.imageUrl = imageUrl;
            m_waitingMediaRequests.enqueue(std::move(pending));
        }
        if (m_waitingMediaRequests.size() >= kMaximumQueuedFavoriteMediaRequests) break;
    }
    dispatchMediaRequests();
}

void FavoritesController::loadNewsImages(QVariantList items)
{
    startDashboardMediaLoads(items);
}

void FavoritesController::startDashboardMediaLoads(const QVariantList &items)
{
    if (!m_dashboardNews) return;
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        const QString source = domain::normalizeFavoriteSource(
            item.value(QStringLiteral("source")).toString());
        const providers::ProviderId provider = source == QStringLiteral("telegram")
            ? providers::ProviderId::TelegramMedia : providers::ProviderId::YouTubeMedia;
        const QString itemId = item.value(QStringLiteral("itemId")).toString();
        const QVariantList imageUrls = item.value(QStringLiteral("images")).toList();
        for (qsizetype index = 0; index < imageUrls.size(); ++index) {
            const QString imageUrl = imageUrls.at(index).toString();
            if (imageUrl.isEmpty()) continue;
            const QString cachedSource = m_images->cachedSource(imageUrl);
            if (!cachedSource.isEmpty()) {
                m_dashboardNews->updateImageSource(itemId, int(index), cachedSource);
                continue;
            }
            if (m_waitingMediaRequests.size() >= kMaximumQueuedFavoriteMediaRequests) break;
            if (!providers::isAllowedProviderUrl(provider, QUrl(imageUrl, QUrl::StrictMode))) continue;
            Pending pending;
            pending.kind = PendingKind::MediaRequest;
            pending.source = source;
            pending.itemId = itemId;
            pending.imageIndex = int(index);
            pending.imageUrl = imageUrl;
            pending.dashboardImage = true;
            m_waitingMediaRequests.enqueue(std::move(pending));
        }
        if (m_waitingMediaRequests.size() >= kMaximumQueuedFavoriteMediaRequests) break;
    }
    dispatchMediaRequests();
}

void FavoritesController::dispatchMediaRequests()
{
    while (m_activeMediaRequests < kMaximumActiveFavoriteMediaRequests &&
           !m_waitingMediaRequests.isEmpty()) {
        Pending pending = m_waitingMediaRequests.dequeue();
        const providers::ProviderId provider = pending.source == QStringLiteral("telegram")
            ? providers::ProviderId::TelegramMedia : providers::ProviderId::YouTubeMedia;
        const QUrl url(pending.imageUrl, QUrl::StrictMode);
        if (!providers::isAllowedProviderUrl(provider, url)) continue;
        const QString cachedSource = m_images->cachedSource(pending.imageUrl);
        if (!cachedSource.isEmpty()) {
            applyMediaSource(pending, cachedSource);
            continue;
        }
        const quint64 operationId = submitNetwork(pending, {provider, url, false, 0});
        if (!operationId || !m_pending.contains(operationId)) {
            continue;
        }
        ++m_activeMediaRequests;
    }
}

void FavoritesController::discardPendingPageMedia(const QString &source)
{
    QQueue<Pending> retained;
    while (!m_waitingMediaRequests.isEmpty()) {
        Pending pending = m_waitingMediaRequests.dequeue();
        if (pending.dashboardImage || pending.source != source)
            retained.enqueue(std::move(pending));
    }
    m_waitingMediaRequests = std::move(retained);
}

void FavoritesController::applyMediaSource(const Pending &pending, const QString &localSource)
{
    if (pending.dashboardImage) {
        if (!m_dashboardNews) return;
        for (int row = 0; row < m_dashboardNews->count(); ++row) {
            const QVariantMap current = m_dashboardNews->itemAt(row);
            const QVariantList images = current.value(QStringLiteral("images")).toList();
            if (current.value(QStringLiteral("itemId")).toString() != pending.itemId ||
                pending.imageIndex < 0 || pending.imageIndex >= images.size() ||
                images.at(pending.imageIndex).toString() != pending.imageUrl) continue;
            m_dashboardNews->updateImageSource(pending.itemId, pending.imageIndex, localSource);
            break;
        }
        return;
    }
    models::ProviderItemsModel *model = contentModel(pending.source);
    for (int row = 0; row < model->count(); ++row) {
        const QVariantMap current = model->itemAt(row);
        const QVariantList images = current.value(QStringLiteral("images")).toList();
        if (current.value(QStringLiteral("itemId")).toString() != pending.itemId ||
            pending.imageIndex < 0 || pending.imageIndex >= images.size() ||
            images.at(pending.imageIndex).toString() != pending.imageUrl) continue;
        model->updateImageSource(pending.itemId, pending.imageIndex, localSource);
        break;
    }
}

void FavoritesController::handleMediaResponse(Pending pending, const QByteArray &body, domain::AppError error)
{
    if (!error.isError()) {
        pending.kind = PendingKind::MediaDecode;
        submitParse(std::move(pending), body);
    }
}

void FavoritesController::publishMedia(const Pending &pending, const QVariantMap &values)
{
    const QImage image = values.value(QStringLiteral("image")).value<QImage>();
    const QString localSource = m_images->cacheImage(pending.imageUrl, image);
    if (localSource.isEmpty()) return;
    applyMediaSource(pending, localSource);
}

void FavoritesController::releaseMediaRequestSlot(bool wasMediaRequest)
{
    if (wasMediaRequest && m_activeMediaRequests > 0)
        --m_activeMediaRequests;
    QMetaObject::invokeMethod(this, [this] { dispatchMediaRequests(); }, Qt::QueuedConnection);
}

services::BoundedWorkerPool::ValueResult FavoritesController::decodeMediaResponse(
    const QByteArray &body)
{
    services::BoundedWorkerPool::ValueResult result;
    QBuffer buffer;
    buffer.setData(body);
    if (!buffer.open(QIODevice::ReadOnly)) {
        result.error = domain::AppError(domain::ErrorCategory::InvalidResponse);
        return result;
    }
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QSize sourceSize = reader.size();
    if (!sourceSize.isValid() || sourceSize.width() > 12000 || sourceSize.height() > 12000 ||
        qint64(sourceSize.width()) * sourceSize.height() > 48'000'000) {
        result.error = domain::AppError(domain::ErrorCategory::InvalidResponse);
        return result;
    }
    reader.setScaledSize(sourceSize.scaled(QSize(1280, 900), Qt::KeepAspectRatio));
    QImage image = reader.read();
    if (image.isNull()) {
        result.error = domain::AppError(domain::ErrorCategory::InvalidResponse);
        return result;
    }
    result.values.insert(QStringLiteral("image"), QVariant::fromValue(std::move(image)));
    return result;
}

} // namespace something::controllers
