#include "steam_game_updates_repository.h"
#include "repository_sql_helpers_p.h"
#include "steam_catalog_repository_helpers_p.h"
#include "steam_refresh_helpers_p.h"

#include "../domain/steam_game.h"

#include <QHash>
#include <QRegularExpression>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QUrl>
#include <QVariant>

#include <functional>
#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::nullableString;
using repository_detail::queryFailure;
using repository_detail::setSteamCatalogArtwork;
using repository_detail::sqlContainsPattern;
using repository_detail::sqlText;
using repository_detail::upsertSteamCatalogDetails;
using repository_detail::validUtcInstant;

namespace {

bool validSteamNewsId(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{1,32}$"));
    return pattern.match(value).hasMatch();
}

bool validSteamNewsSourceUrl(const QString &value)
{
    if (value.isEmpty() || value.toUtf8().size() > 4096) return false;
    const QUrl url(value, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    return url.isValid()
        && (scheme == QStringLiteral("https") || scheme == QStringLiteral("http"))
        && !url.host().isEmpty() && url.userInfo().isEmpty() && url.fragment().isEmpty()
        && (url.port(-1) == -1
            || url.port(-1) == (scheme == QStringLiteral("https") ? 443 : 80));
}

bool validCachedSteamNewsArticle(const domain::SteamNewsArticle &article, quint32 appId)
{
    return appId != 0 && article.appId == appId && validSteamNewsId(article.newsId)
        && !article.title.trimmed().isEmpty() && article.title.size() <= 500
        && article.publishedAtUnixSeconds > 0
        && article.publishedAtUnixSeconds <= 253402300799LL
        && validSteamNewsSourceUrl(article.sourceUrl)
        && article.author.size() <= 500 && article.feedLabel.size() <= 200
        && article.feedName.size() <= 200
        && (!article.feedType || *article.feedType >= 0)
        && article.contentText.size()
            <= SteamGameUpdatesRepository::maximumArticleContentCharacters;
}

} // namespace

SteamGameUpdatesRepository::SteamGameUpdatesRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<QVector<domain::SteamGameUpdateFollow>> SteamGameUpdatesRepository::list(
    const std::function<bool()> &cancellationRequested) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT steam_app_id FROM steam_game_update_follows "
            "ORDER BY name COLLATE NOCASE,steam_app_id"))) {
        return failure<QVector<domain::SteamGameUpdateFollow>>(queryFailure(query));
    }
    QVector<quint32> appIds;
    while (query.next()) {
        if (cancellationRequested && cancellationRequested())
            return failure<QVector<domain::SteamGameUpdateFollow>>(
                domain::ErrorCategory::Cancelled);
        appIds.push_back(query.value(0).toUInt());
    }
    query.finish();

    RepositoryResult<QVector<domain::SteamGameUpdateFollow>> result;
    result.value.reserve(appIds.size());
    for (quint32 appId : appIds) {
        if (cancellationRequested && cancellationRequested())
            return failure<QVector<domain::SteamGameUpdateFollow>>(
                domain::ErrorCategory::Cancelled);
        const auto follow = load(appId);
        if (!follow.succeeded())
            return failure<QVector<domain::SteamGameUpdateFollow>>(
                follow.error.category());
        result.value.push_back(follow.value);
    }
    return result;
}

RepositoryResult<domain::SteamGameUpdateFollow> SteamGameUpdatesRepository::get(
    quint32 appId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0)
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Validation);
    return load(appId);
}

RepositoryResult<domain::SteamGameUpdateFollow> SteamGameUpdatesRepository::load(
    quint32 appId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT steam_app_id,store_url,name,artwork_source_url,artwork_filename,"
        "artwork_mime_type,artwork_byte_size,ownership_status,added_at_utc,"
        "last_successful_news_check_at_utc,last_attempted_news_check_at_utc,"
        "refresh_state,last_refresh_error "
        "FROM steam_game_update_follows WHERE steam_app_id=?"));
    query.addBindValue(appId);
    if (!query.exec()) return failure<domain::SteamGameUpdateFollow>(queryFailure(query));
    if (!query.next())
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::NotFound);

    domain::SteamGameUpdateFollow follow;
    follow.appId = query.value(0).toUInt();
    follow.canonicalStoreUrl = query.value(1).toString();
    follow.name = query.value(2).toString();
    follow.artwork.sourceUrl = query.value(3).toString();
    follow.artwork.cachedFilename = query.value(4).toString();
    follow.artwork.mimeType = query.value(5).toString();
    follow.artwork.byteSize = query.value(6).toLongLong();
    const auto ownership = domain::steamGameUpdateOwnershipStatusFromName(
        query.value(7).toString());
    follow.addedAtUtc = query.value(8).toString();
    follow.lastSuccessfulNewsCheckAtUtc = query.value(9).toString();
    follow.lastAttemptedNewsCheckAtUtc = query.value(10).toString();
    const auto refreshState = domain::steamGameUpdateRefreshStateFromName(
        query.value(11).toString());
    follow.lastRefreshError = query.value(12).toString();
    if (!ownership || !refreshState)
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Storage);
    follow.ownershipStatus = *ownership;
    follow.refreshState = *refreshState;
    if (!domain::isValidSteamGameUpdateFollow(follow))
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Storage);

    RepositoryResult<domain::SteamGameUpdateFollow> result;
    result.value = std::move(follow);
    return result;
}

RepositoryResult<domain::SteamGameUpdateFollow> SteamGameUpdatesRepository::add(
    domain::SteamGameUpdateFollow follow,
    const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    follow.name = follow.name.trimmed();
    const domain::SteamStoreUrl normalized =
        domain::normalizeSteamStoreUrl(follow.canonicalStoreUrl);
    if (normalized.isValid()) follow.canonicalStoreUrl = normalized.canonicalUrl;
    if (!domain::isValidSteamGameUpdateFollow(follow))
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Validation);
    if (cancellationRequested && cancellationRequested())
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Cancelled);

    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO steam_game_update_follows(steam_app_id,store_url,name,"
        "artwork_source_url,artwork_filename,artwork_mime_type,artwork_byte_size,"
        "ownership_status,added_at_utc,last_successful_news_check_at_utc,"
        "last_attempted_news_check_at_utc,refresh_state,last_refresh_error) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)"));
    query.addBindValue(follow.appId);
    query.addBindValue(follow.canonicalStoreUrl);
    query.addBindValue(follow.name);
    query.addBindValue(sqlText(follow.artwork.sourceUrl));
    query.addBindValue(sqlText(follow.artwork.cachedFilename));
    query.addBindValue(sqlText(follow.artwork.mimeType));
    query.addBindValue(follow.artwork.byteSize);
    query.addBindValue(domain::steamGameUpdateOwnershipStatusName(follow.ownershipStatus));
    query.addBindValue(follow.addedAtUtc);
    query.addBindValue(nullableString(follow.lastSuccessfulNewsCheckAtUtc));
    query.addBindValue(nullableString(follow.lastAttemptedNewsCheckAtUtc));
    query.addBindValue(domain::steamGameUpdateRefreshStateName(follow.refreshState));
    query.addBindValue(sqlText(follow.lastRefreshError));
    if (!query.exec())
        return failure<domain::SteamGameUpdateFollow>(queryFailure(query));
    query.finish();
    const auto catalog = upsertSteamCatalogDetails(m_database, {
        follow.appId, follow.canonicalStoreUrl, follow.name, follow.artwork.sourceUrl});
    if (!catalog.succeeded())
        return failure<domain::SteamGameUpdateFollow>(catalog.error.category());
    if (cancellationRequested && cancellationRequested())
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Cancelled);
    const auto inserted = load(follow.appId);
    if (!inserted.succeeded())
        return failure<domain::SteamGameUpdateFollow>(inserted.error.category());
    if (!transaction.commit())
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Storage);
    return inserted;
}

RepositoryResult<domain::SteamGameUpdateFollow>
SteamGameUpdatesRepository::setOwnershipStatus(
    quint32 appId, domain::SteamGameUpdateOwnershipStatus status)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0
        || (status != domain::SteamGameUpdateOwnershipStatus::Owned
            && status != domain::SteamGameUpdateOwnershipStatus::NotOwned)) {
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Validation);
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_update_follows SET ownership_status=?,"
        "updated_at=CURRENT_TIMESTAMP WHERE steam_app_id=?"));
    query.addBindValue(domain::steamGameUpdateOwnershipStatusName(status));
    query.addBindValue(appId);
    if (!query.exec())
        return failure<domain::SteamGameUpdateFollow>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::NotFound);
    return load(appId);
}

RepositoryResult<domain::SteamGameUpdateFollow>
SteamGameUpdatesRepository::recordNewsCheck(
    quint32 appId, QString attemptedAtUtc, bool succeeded, QString safeError)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    attemptedAtUtc = attemptedAtUtc.trimmed();
    safeError = safeError.trimmed();
    if (appId == 0 || !validUtcInstant(attemptedAtUtc)
        || (succeeded && !safeError.isEmpty())
        || (!succeeded && (safeError.isEmpty() || safeError.size() > 500))) {
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::Validation);
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_update_follows SET "
        "last_successful_news_check_at_utc=CASE WHEN ?=1 THEN ? "
        "ELSE last_successful_news_check_at_utc END,"
        "last_attempted_news_check_at_utc=?,refresh_state=?,last_refresh_error=?,"
        "updated_at=CURRENT_TIMESTAMP WHERE steam_app_id=?"));
    query.addBindValue(succeeded ? 1 : 0);
    query.addBindValue(succeeded ? QVariant(attemptedAtUtc) : QVariant());
    query.addBindValue(attemptedAtUtc);
    query.addBindValue(domain::steamGameUpdateRefreshStateName(
        succeeded ? domain::SteamGameUpdateRefreshState::Succeeded
                  : domain::SteamGameUpdateRefreshState::Failed));
    query.addBindValue(sqlText(safeError));
    query.addBindValue(appId);
    if (!query.exec())
        return failure<domain::SteamGameUpdateFollow>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<domain::SteamGameUpdateFollow>(domain::ErrorCategory::NotFound);
    return load(appId);
}

RepositoryResult<void> SteamGameUpdatesRepository::setArtwork(
    quint32 appId, const QString &expectedSourceUrl,
    const domain::SteamGameUpdateArtworkMetadata &artwork)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const auto current = get(appId);
    if (!current.succeeded()) return failureVoid(current.error.category());
    if (expectedSourceUrl.isEmpty()
        || domain::normalizeSteamArtworkUrl(expectedSourceUrl) != expectedSourceUrl
        || current.value.artwork.sourceUrl != expectedSourceUrl) {
        return failureVoid(domain::ErrorCategory::Conflict);
    }
    domain::SteamGameUpdateFollow updated = current.value;
    updated.artwork = artwork;
    if (!domain::isValidSteamGameUpdateFollow(updated))
        return failureVoid(domain::ErrorCategory::Validation);

    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    const auto catalog = upsertSteamCatalogDetails(m_database, {
        appId, current.value.canonicalStoreUrl, current.value.name, expectedSourceUrl});
    if (!catalog.succeeded()) return failureVoid(catalog.error.category());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_update_follows SET artwork_filename=?,artwork_mime_type=?,"
        "artwork_byte_size=?,updated_at=CURRENT_TIMESTAMP "
        "WHERE steam_app_id=? AND artwork_source_url=?"));
    query.addBindValue(sqlText(artwork.cachedFilename));
    query.addBindValue(sqlText(artwork.mimeType));
    query.addBindValue(artwork.byteSize);
    query.addBindValue(appId);
    query.addBindValue(expectedSourceUrl);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failureVoid(domain::ErrorCategory::Conflict);
    query.finish();
    const auto sharedArtwork = setSteamCatalogArtwork(m_database, appId,
        expectedSourceUrl, {expectedSourceUrl, artwork.cachedFilename,
                            artwork.mimeType, artwork.byteSize});
    if (!sharedArtwork.succeeded())
        return failureVoid(sharedArtwork.error.category());
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<bool> SteamGameUpdatesRepository::hasArtworkFilename(
    const QString &filename) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (filename.isEmpty()) return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT 1 FROM steam_game_update_follows WHERE artwork_filename=? LIMIT 1"));
    query.addBindValue(filename);
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.next();
    return result;
}

RepositoryResult<SteamGameUpdateNewsPage> SteamGameUpdatesRepository::newsPage(
    std::optional<quint32> appId, bool unreadOnly, QString titleQuery, int pageSize,
    const SteamGameUpdateNewsCursor &before,
    const std::function<bool()> &cancellationRequested) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const bool hasCursor = before.publishedAtUnixSeconds != 0 || before.appId != 0
        || !before.newsId.isEmpty();
    if ((appId && *appId == 0) || pageSize <= 0 || pageSize > maximumNewsPageSize
        || titleQuery.size() > 120
        || (hasCursor && (!before.isValid() || !validSteamNewsId(before.newsId)))
        || (appId && hasCursor && before.appId != *appId)) {
        return failure<SteamGameUpdateNewsPage>(domain::ErrorCategory::Validation);
    }
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGameUpdateNewsPage>(domain::ErrorCategory::Cancelled);

    QString sql = QStringLiteral(
        "SELECT n.steam_app_id,n.news_id,n.title,n.published_at_unix_seconds,n.source_url,"
        "n.author,n.feed_label,n.feed_name,n.feed_type,n.content_text,n.external_url,"
        "n.is_read,n.discovered_at_utc,f.name "
        "FROM steam_game_update_news_items n "
        "JOIN steam_game_update_follows f ON f.steam_app_id=n.steam_app_id WHERE 1=1");
    if (appId) sql += QStringLiteral(" AND n.steam_app_id=?");
    if (unreadOnly) sql += QStringLiteral(" AND n.is_read=0");
    if (!titleQuery.trimmed().isEmpty())
        sql += QStringLiteral(" AND n.title COLLATE NOCASE LIKE ? ESCAPE '\\'");
    if (hasCursor) {
        sql += QStringLiteral(
            " AND (n.published_at_unix_seconds<? OR "
            "(n.published_at_unix_seconds=? AND n.steam_app_id<?) OR "
            "(n.published_at_unix_seconds=? AND n.steam_app_id=? AND n.news_id<?))");
    }
    sql += QStringLiteral(
        " ORDER BY n.published_at_unix_seconds DESC,n.steam_app_id DESC,n.news_id DESC LIMIT ?");

    QSqlQuery query(m_database);
    query.prepare(sql);
    if (appId) query.addBindValue(*appId);
    if (!titleQuery.trimmed().isEmpty())
        query.addBindValue(sqlContainsPattern(titleQuery.trimmed()));
    if (hasCursor) {
        query.addBindValue(before.publishedAtUnixSeconds);
        query.addBindValue(before.publishedAtUnixSeconds);
        query.addBindValue(before.appId);
        query.addBindValue(before.publishedAtUnixSeconds);
        query.addBindValue(before.appId);
        query.addBindValue(before.newsId);
    }
    query.addBindValue(pageSize + 1);
    if (!query.exec()) return failure<SteamGameUpdateNewsPage>(queryFailure(query));

    RepositoryResult<SteamGameUpdateNewsPage> result;
    result.value.items.reserve(pageSize);
    while (query.next()) {
        if (cancellationRequested && cancellationRequested())
            return failure<SteamGameUpdateNewsPage>(domain::ErrorCategory::Cancelled);
        if (result.value.items.size() == pageSize) {
            result.value.hasMore = true;
            break;
        }
        SteamGameUpdateNewsItem item;
        item.article.appId = query.value(0).toUInt();
        item.article.newsId = query.value(1).toString();
        item.article.title = query.value(2).toString();
        item.article.publishedAtUnixSeconds = query.value(3).toLongLong();
        item.article.sourceUrl = query.value(4).toString();
        item.article.author = query.value(5).toString();
        item.article.feedLabel = query.value(6).toString();
        item.article.feedName = query.value(7).toString();
        if (!query.value(8).isNull()) item.article.feedType = query.value(8).toInt();
        item.article.contentText = query.value(9).toString();
        item.article.externalUrl = query.value(10).toBool();
        item.isRead = query.value(11).toBool();
        item.discoveredAtUtc = query.value(12).toString();
        item.gameName = query.value(13).toString();
        result.value.items.push_back(std::move(item));
    }
    query.finish();

    if (result.value.hasMore && !result.value.items.isEmpty()) {
        const SteamGameUpdateNewsItem &last = result.value.items.last();
        result.value.nextCursor = {last.article.publishedAtUnixSeconds,
                                   last.article.appId, last.article.newsId};
    }
    return result;
}

RepositoryResult<std::optional<qint64>>
SteamGameUpdatesRepository::oldestNewsPublishedAt(quint32 appId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0)
        return failure<std::optional<qint64>>(domain::ErrorCategory::Validation);

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT MIN(published_at_unix_seconds) FROM steam_game_update_news_items "
        "WHERE steam_app_id=?"));
    query.addBindValue(appId);
    if (!query.exec())
        return failure<std::optional<qint64>>(queryFailure(query));

    RepositoryResult<std::optional<qint64>> result;
    if (query.next() && !query.value(0).isNull())
        result.value = query.value(0).toLongLong();
    return result;
}

RepositoryResult<QHash<quint32, int>> SteamGameUpdatesRepository::unreadNewsCounts() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT steam_app_id,COUNT(*) FROM steam_game_update_news_items "
            "WHERE is_read=0 GROUP BY steam_app_id"))) {
        return failure<QHash<quint32, int>>(queryFailure(query));
    }
    RepositoryResult<QHash<quint32, int>> result;
    while (query.next())
        result.value.insert(query.value(0).toUInt(), query.value(1).toInt());
    return result;
}

RepositoryResult<SteamGameUpdateNewsUpsertResult>
SteamGameUpdatesRepository::upsertNewsPage(
    quint32 appId, const QVector<domain::SteamNewsArticle> &articles,
    const QString &discoveredAtUtc,
    const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0 || articles.size() > maximumNewsPageSize
        || !validUtcInstant(discoveredAtUtc)) {
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Validation);
    }
    for (const domain::SteamNewsArticle &article : articles) {
        if (!validCachedSteamNewsArticle(article, appId))
            return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Validation);
    }
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Cancelled);

    QSqlQuery followQuery(m_database);
    followQuery.prepare(QStringLiteral(
        "SELECT 1 FROM steam_game_update_follows WHERE steam_app_id=? LIMIT 1"));
    followQuery.addBindValue(appId);
    if (!followQuery.exec())
        return failure<SteamGameUpdateNewsUpsertResult>(queryFailure(followQuery));
    if (!followQuery.next())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::NotFound);
    followQuery.finish();

    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Storage);

    SteamGameUpdateNewsUpsertResult counts;
    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT INTO steam_game_update_news_items(steam_app_id,news_id,title,"
        "published_at_unix_seconds,source_url,author,feed_label,feed_name,feed_type,"
        "content_text,external_url,is_read,discovered_at_utc) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,0,?) ON CONFLICT(steam_app_id,news_id) DO NOTHING"));
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral(
        "UPDATE steam_game_update_news_items SET title=?,published_at_unix_seconds=?,"
        "source_url=?,author=?,feed_label=?,feed_name=?,feed_type=?,content_text=?,external_url=? "
        "WHERE steam_app_id=? AND news_id=?"));
    for (const domain::SteamNewsArticle &article : articles) {
        if (cancellationRequested && cancellationRequested())
            return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Cancelled);
        const QVariant feedType = article.feedType ? QVariant(*article.feedType) : QVariant();
        insert.bindValue(0, appId);
        insert.bindValue(1, sqlText(article.newsId));
        insert.bindValue(2, sqlText(article.title));
        insert.bindValue(3, article.publishedAtUnixSeconds);
        insert.bindValue(4, sqlText(article.sourceUrl));
        insert.bindValue(5, sqlText(article.author));
        insert.bindValue(6, sqlText(article.feedLabel));
        insert.bindValue(7, sqlText(article.feedName));
        insert.bindValue(8, feedType);
        insert.bindValue(9, sqlText(article.contentText));
        insert.bindValue(10, article.externalUrl ? 1 : 0);
        insert.bindValue(11, discoveredAtUtc);
        if (!insert.exec())
            return failure<SteamGameUpdateNewsUpsertResult>(queryFailure(insert));
        const bool inserted = insert.numRowsAffected() == 1;
        insert.finish();
        if (inserted) {
            ++counts.insertedCount;
            counts.insertedNewsIds.push_back(article.newsId);
            continue;
        }

        update.bindValue(0, sqlText(article.title));
        update.bindValue(1, article.publishedAtUnixSeconds);
        update.bindValue(2, sqlText(article.sourceUrl));
        update.bindValue(3, sqlText(article.author));
        update.bindValue(4, sqlText(article.feedLabel));
        update.bindValue(5, sqlText(article.feedName));
        update.bindValue(6, feedType);
        update.bindValue(7, sqlText(article.contentText));
        update.bindValue(8, article.externalUrl ? 1 : 0);
        update.bindValue(9, appId);
        update.bindValue(10, sqlText(article.newsId));
        if (!update.exec())
            return failure<SteamGameUpdateNewsUpsertResult>(queryFailure(update));
        update.finish();
        ++counts.refreshedCount;
    }

    if (cancellationRequested && cancellationRequested())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Cancelled);

    QSqlQuery trimGame(m_database);
    trimGame.prepare(QStringLiteral(
        "DELETE FROM steam_game_update_news_items WHERE steam_app_id=? AND news_id IN ("
        "SELECT news_id FROM steam_game_update_news_items WHERE steam_app_id=? "
        "ORDER BY published_at_unix_seconds DESC,news_id DESC LIMIT -1 OFFSET ?)"));
    trimGame.addBindValue(appId);
    trimGame.addBindValue(appId);
    trimGame.addBindValue(maximumArticlesPerGame);
    if (!trimGame.exec())
        return failure<SteamGameUpdateNewsUpsertResult>(queryFailure(trimGame));
    trimGame.finish();

    QSqlQuery trimAll(m_database);
    trimAll.prepare(QStringLiteral(
            "DELETE FROM steam_game_update_news_items WHERE rowid IN ("
            "SELECT rowid FROM steam_game_update_news_items "
            "ORDER BY published_at_unix_seconds DESC,steam_app_id DESC,news_id DESC "
            "LIMIT -1 OFFSET ?)"));
    trimAll.addBindValue(maximumArticlesOverall);
    if (!trimAll.exec()) {
        return failure<SteamGameUpdateNewsUpsertResult>(queryFailure(trimAll));
    }
    trimAll.finish();
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Cancelled);
    if (!transaction.commit())
        return failure<SteamGameUpdateNewsUpsertResult>(domain::ErrorCategory::Storage);

    RepositoryResult<SteamGameUpdateNewsUpsertResult> result;
    result.value = counts;
    return result;
}

RepositoryResult<void> SteamGameUpdatesRepository::setNewsRead(
    quint32 appId, const QString &newsId, bool isRead)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0 || !validSteamNewsId(newsId))
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery exists(m_database);
    exists.prepare(QStringLiteral(
        "SELECT 1 FROM steam_game_update_news_items WHERE steam_app_id=? AND news_id=? LIMIT 1"));
    exists.addBindValue(appId);
    exists.addBindValue(newsId);
    if (!exists.exec()) return failureVoid(queryFailure(exists));
    if (!exists.next()) return failureVoid(domain::ErrorCategory::NotFound);
    exists.finish();

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_update_news_items SET is_read=? "
        "WHERE steam_app_id=? AND news_id=?"));
    query.addBindValue(isRead ? 1 : 0);
    query.addBindValue(appId);
    query.addBindValue(newsId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<int> SteamGameUpdatesRepository::setAllNewsRead(
    quint32 appId, bool isRead)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0) return failure<int>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_update_news_items SET is_read=? "
        "WHERE steam_app_id=? AND is_read<>?"));
    query.addBindValue(isRead ? 1 : 0);
    query.addBindValue(appId);
    query.addBindValue(isRead ? 1 : 0);
    if (!query.exec()) return failure<int>(queryFailure(query));
    RepositoryResult<int> result;
    result.value = query.numRowsAffected();
    return result;
}

RepositoryResult<void> SteamGameUpdatesRepository::remove(quint32 appId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "DELETE FROM steam_game_update_follows WHERE steam_app_id=?"));
    query.addBindValue(appId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
                                       : failureVoid(domain::ErrorCategory::NotFound);
}

} // namespace something::storage
