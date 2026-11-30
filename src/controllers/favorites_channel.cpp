#include "favorites_controller.h"

#include "../domain/favorite_rules.h"
#include "../services/favorites_service.h"

#include <utility>

namespace something::controllers {

namespace {

QVariantList imageSources(qsizetype count)
{
    QVariantList result;
    for (qsizetype i = 0; i < count; ++i) result.push_back(QString());
    return result;
}

QVariantMap normalizeImageItem(const QString &source, QVariantMap item)
{
    QVariantList images = item.value(QStringLiteral("images")).toList();
    item.insert(QStringLiteral("imageSources"), imageSources(images.size()));
    if (source == QStringLiteral("telegram")) {
        const QString channel = item.value(QStringLiteral("sourceId")).toString();
        const QString postId = item.value(QStringLiteral("itemId")).toString();
        item.insert(QStringLiteral("externalUrl"),
                    domain::telegramPostUrl(channel, postId).toString());
    } else {
        item.insert(QStringLiteral("externalUrl"),
                    domain::youTubeVideoUrl(item.value(QStringLiteral("itemId")).toString()).toString());
    }
    return item;
}

} // namespace

void FavoritesController::cancelChannelOperations(const QString &source)
{
    const auto ids = m_pending.keys();
    for (quint64 id : ids) {
        const auto it = m_pending.constFind(id);
        if (it == m_pending.cend() || it->source != source) continue;
        if (it->kind == PendingKind::ChannelRequest || it->kind == PendingKind::ChannelParse)
            cancelPending(id);
    }
    m_channelOperations.remove(source);
}

void FavoritesController::loadChannel(QString source, QString reference, bool refresh)
{
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty() || m_graph->lifecycle().state() != application::ApplicationLifecycle::State::Running)
        return;
    if (source == QStringLiteral("telegram")) {
        const QString normalized = domain::normalizeTelegramChannel(std::move(reference));
        if (normalized.isEmpty()) {
            m_telegramError = QStringLiteral("Enter a valid Telegram channel username.");
            m_telegramLoading = false;
            emit telegramStateChanged();
            return;
        }
        const bool changed = normalized != m_telegramChannel;
        m_telegramChannel = normalized;
        emit channelReferenceChanged(source, normalized);
        if (changed) {
            discardPendingPageMedia(source);
            m_telegramPosts.replace({});
            m_telegramHasOlder = false;
        }
        m_telegramError.clear();
        emit telegramStateChanged();
        startTelegramRequest(normalized, 0, refresh, false);
    } else {
        bool isId = false;
        const QString normalized = domain::normalizeYouTubeReference(std::move(reference), &isId);
        if (normalized.isEmpty()) {
            m_youTubeError = QStringLiteral("Enter a valid YouTube channel ID or handle.");
            m_youTubeLoading = false;
            emit youTubeStateChanged();
            return;
        }
        const bool changed = normalized != m_youTubeChannel;
        m_youTubeChannel = normalized;
        emit channelReferenceChanged(source, normalized);
        if (changed) {
            discardPendingPageMedia(source);
            m_youTubeChannelId.clear();
            m_youTubeVideos.replace({});
        }
        m_youTubeError.clear();
        emit youTubeStateChanged();
        startYouTubeRequest(normalized, refresh);
    }
}

void FavoritesController::refreshChannel()
{
    if (m_activeSource == QStringLiteral("telegram"))
        loadChannel(m_activeSource, m_telegramChannel, true);
    else
        loadChannel(m_activeSource, m_youTubeChannel, true);
}

void FavoritesController::loadOlderTelegramPosts()
{
    if (m_telegramLoading || !m_telegramHasOlder || m_telegramPosts.count() == 0) return;
    // Pages and the model are newest first. Use the oldest valid ID as the
    // exclusive cursor, including when pages overlap or contain invalid rows.
    QStringList postIds;
    postIds.reserve(m_telegramPosts.count());
    for (int row = 0; row < m_telegramPosts.count(); ++row) {
        postIds.push_back(m_telegramPosts.itemAt(row).value(QStringLiteral("itemId")).toString());
    }
    const quint64 cursor = domain::oldestTelegramPostId(postIds);
    if (cursor == 0) {
        m_telegramHasOlder = false;
        emit telegramStateChanged();
        return;
    }
    startTelegramRequest(m_telegramChannel, cursor, false, true);
}

void FavoritesController::startTelegramRequest(QString channel, quint64 before,
                                               bool refresh, bool append)
{
    cancelChannelOperations(QStringLiteral("telegram"));
    if (refresh && before == 0)
        m_graph->providerResponseCache().invalidate(
            providers::ProviderCachePartition::TelegramPosts, channel);
    QByteArray cached;
    if (before == 0 && !refresh && m_graph->providerResponseCache().get(
            providers::ProviderCachePartition::TelegramPosts, channel, &cached)) {
        const QVariantList rows = services::FavoritesService::decodeCachedItems(cached);
        if (!rows.isEmpty()) {
            m_telegramPosts.replace(rows);
            m_telegramHasOlder = true;
            m_telegramLoading = false;
            m_telegramError.clear();
            startMediaLoads(QStringLiteral("telegram"), rows, &m_telegramPosts);
            emit telegramStateChanged();
            return;
        }
    }
    m_telegramLoading = true;
    m_telegramError.clear();
    emit telegramStateChanged();
    Pending pending;
    pending.kind = PendingKind::ChannelRequest;
    pending.source = QStringLiteral("telegram");
    pending.reference = channel;
    pending.cacheKey = channel;
    pending.before = before;
    pending.refresh = refresh;
    pending.append = append;
    const quint64 id = submitNetwork(pending,
        {providers::ProviderId::Telegram, domain::telegramPostsUrl(channel, before), refresh, 0},
        QStringLiteral("favorite-channel:telegram"));
    if (id && m_pending.contains(id)) m_channelOperations.insert(QStringLiteral("telegram"), id);
    else {
        m_telegramLoading = false;
        m_telegramError = QStringLiteral("Telegram data could not be loaded.");
        emit telegramStateChanged();
    }
}

void FavoritesController::startYouTubeRequest(QString reference, bool refresh)
{
    cancelChannelOperations(QStringLiteral("youtube"));
    bool isId = false;
    const QString normalized = domain::normalizeYouTubeReference(reference, &isId);
    if (normalized.isEmpty()) return;
    m_youTubeLoading = true;
    m_youTubeError.clear();
    emit youTubeStateChanged();
    if (isId) {
        m_youTubeChannelId = normalized;
        startYouTubeFeed(normalized, normalized, refresh);
        return;
    }

    const QString handleKey = normalized.toLower();
    QByteArray cachedId;
    if (m_graph->providerResponseCache().get(
            providers::ProviderCachePartition::YouTubeHandleResolution, handleKey, &cachedId)) {
        m_youTubeChannelId = QString::fromUtf8(cachedId);
        startYouTubeFeed(m_youTubeChannelId, normalized, refresh);
        return;
    }

    Pending pending;
    pending.kind = PendingKind::ChannelRequest;
    pending.source = QStringLiteral("youtube");
    pending.reference = normalized;
    pending.cacheKey = handleKey;
    pending.refresh = refresh;
    pending.resolveHandle = true;
    const quint64 id = submitNetwork(pending,
        {providers::ProviderId::YouTubePage,
         domain::youTubeChannelUrl(normalized, false), refresh, 0},
        QStringLiteral("favorite-channel:youtube"));
    if (id && m_pending.contains(id)) m_channelOperations.insert(QStringLiteral("youtube"), id);
    else {
        m_youTubeLoading = false;
        m_youTubeError = QStringLiteral("YouTube channel data could not be loaded.");
        emit youTubeStateChanged();
    }
}

void FavoritesController::startYouTubeFeed(QString channelId, QString originalReference,
                                           bool refresh)
{
    m_youTubeChannelId = channelId;
    if (refresh) m_graph->providerResponseCache().invalidate(
        providers::ProviderCachePartition::YouTubeVideos, channelId);
    QByteArray cached;
    if (!refresh && m_graph->providerResponseCache().get(
            providers::ProviderCachePartition::YouTubeVideos, channelId, &cached)) {
        const QVariantList rows = services::FavoritesService::decodeCachedItems(cached);
        if (!rows.isEmpty()) {
            m_youTubeVideos.replace(rows);
            m_youTubeLoading = false;
            m_youTubeError.clear();
            startMediaLoads(QStringLiteral("youtube"), rows, &m_youTubeVideos);
            emit youTubeStateChanged();
            return;
        }
    }
    Pending pending;
    pending.kind = PendingKind::ChannelRequest;
    pending.source = QStringLiteral("youtube");
    pending.reference = originalReference;
    pending.channelId = channelId;
    pending.cacheKey = channelId;
    pending.refresh = refresh;
    const quint64 id = submitNetwork(pending,
        {providers::ProviderId::YouTubeFeed, domain::youTubeFeedUrl(channelId), refresh, 0},
        QStringLiteral("favorite-channel:youtube"));
    if (id && m_pending.contains(id)) m_channelOperations.insert(QStringLiteral("youtube"), id);
    else {
        m_youTubeLoading = false;
        m_youTubeError = QStringLiteral("YouTube videos could not be loaded.");
        emit youTubeStateChanged();
    }
}

void FavoritesController::setChannelFailure(const QString &source, const QString &message)
{
    if (source == QStringLiteral("telegram")) {
        m_telegramLoading = false;
        m_telegramError = message;
        emit telegramStateChanged();
    } else {
        m_youTubeLoading = false;
        m_youTubeError = message;
        emit youTubeStateChanged();
    }
}

void FavoritesController::handleChannelResponse(Pending pending, const QByteArray &body, domain::AppError error)
{
    if (error.isError()) {
        setChannelFailure(pending.source, error.userMessage());
        return;
    }
    pending.kind = PendingKind::ChannelParse;
    const QString freshness = QStringLiteral("favorite-channel:") + pending.source;
    const quint64 parseId = submitParse(pending, body, freshness);
    if (parseId && m_pending.contains(parseId))
        m_channelOperations.insert(pending.source, parseId);
    else if (!parseId)
        setChannelFailure(pending.source, QStringLiteral("Provider data could not be parsed."));
}

void FavoritesController::handleChannelContent(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (error.isError()) {
        setChannelFailure(pending.source, error.userMessage());
        return;
    }
    if (pending.resolveHandle) {
        const QString channelId = values.value(QStringLiteral("channelId")).toString();
        if (channelId.isEmpty()) {
            setChannelFailure(pending.source, QStringLiteral("The YouTube channel could not be resolved."));
            return;
        }
        m_graph->providerResponseCache().put(
            providers::ProviderCachePartition::YouTubeHandleResolution,
            pending.cacheKey, channelId.toUtf8());
        m_youTubeChannelId = channelId;
        emit youTubeStateChanged();
        startYouTubeFeed(channelId, pending.reference, pending.refresh);
        return;
    }

    QVariantList rows = values.value(QStringLiteral("items")).toList();
    for (QVariant &value : rows) value = normalizeImageItem(pending.source, value.toMap());
    if (pending.source == QStringLiteral("telegram")) {
        const int previousCount = m_telegramPosts.count();
        if (pending.append) m_telegramPosts.appendUnique(rows);
        else m_telegramPosts.replace(rows);
        if (rows.isEmpty() || (pending.append && m_telegramPosts.count() == previousCount))
            m_telegramHasOlder = false;
        else
            m_telegramHasOlder = true;
        if (!pending.append && pending.before == 0 && !rows.isEmpty())
            m_graph->providerResponseCache().put(
                providers::ProviderCachePartition::TelegramPosts, pending.cacheKey,
                services::FavoritesService::encodeCachedItems(rows), rows.size());
        startMediaLoads(pending.source, rows, &m_telegramPosts);
        m_telegramLoading = false;
        m_telegramError.clear();
        emit telegramStateChanged();
    } else {
        m_youTubeVideos.replace(rows);
        if (!rows.isEmpty())
            m_graph->providerResponseCache().put(
                providers::ProviderCachePartition::YouTubeVideos, pending.channelId,
                services::FavoritesService::encodeCachedItems(rows), rows.size());
        startMediaLoads(pending.source, rows, &m_youTubeVideos);
        m_youTubeLoading = false;
        m_youTubeError.clear();
        emit youTubeStateChanged();
    }
}

services::BoundedWorkerPool::ValueResult FavoritesController::parseChannelContent(
    const Pending &pending, const QByteArray &body,
    const application::CancellationToken &cancellation)
{
    services::BoundedWorkerPool::ValueResult result;
    QVariantList items;
    if (pending.source == QStringLiteral("telegram")) {
        const auto parsed = providers::parseTelegramPosts(body);
        if (!parsed.succeeded()) {
            result.error = parsed.error;
            return result;
        }
        items.reserve(parsed.items.size());
        for (const auto &post : parsed.items) {
            if (cancellation.isCancellationRequested()) {
                result.error = domain::AppError::cancelled();
                return result;
            }
            QVariantMap row = services::FavoritesService::telegramPostToMap(pending.reference, post);
            if (row.value(QStringLiteral("itemId")).toString().isEmpty()) continue;
            items.push_back(std::move(row));
        }
    } else if (pending.resolveHandle) {
        domain::AppError parseError;
        const QString id = providers::parseYouTubeChannelIdPage(body, &parseError);
        if (id.isEmpty()) {
            result.error = parseError.isError()
                ? parseError : domain::AppError(domain::ErrorCategory::InvalidResponse);
            return result;
        }
        result.values.insert(QStringLiteral("channelId"), id);
        return result;
    } else {
        const auto parsed = providers::parseYouTubeFeed(body, pending.channelId);
        if (!parsed.succeeded()) {
            result.error = parsed.error;
            return result;
        }
        items.reserve(parsed.items.size());
        for (const auto &video : parsed.items) {
            if (cancellation.isCancellationRequested()) {
                result.error = domain::AppError::cancelled();
                return result;
            }
            items.push_back(services::FavoritesService::youTubeVideoToMap(video));
        }
    }
    result.values.insert(QStringLiteral("items"), items);
    return result;
}

} // namespace something::controllers
