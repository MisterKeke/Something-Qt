#include "steam_game_catalog_repository.h"
#include "repository_sql_helpers_p.h"
#include "steam_catalog_repository_helpers_p.h"

#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
using repository_detail::setSteamCatalogArtwork;
using repository_detail::upsertSteamCatalogDetails;

namespace repository_detail {

RepositoryResult<void> upsertSteamCatalogDetails(
    QSqlDatabase &database, domain::SteamGameCatalogDetails details)
{
    if (domain::normalizeSteamGameCatalogDetails(details).isError())
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO steam_game_catalog(steam_app_id,store_url,name,artwork_source_url) "
        "VALUES(?,?,?,?) ON CONFLICT(steam_app_id) DO UPDATE SET "
        "store_url=excluded.store_url,name=excluded.name,"
        "artwork_filename=CASE WHEN excluded.artwork_source_url<>'' AND "
        "steam_game_catalog.artwork_source_url<>excluded.artwork_source_url "
        "THEN '' ELSE steam_game_catalog.artwork_filename END,"
        "artwork_mime_type=CASE WHEN excluded.artwork_source_url<>'' AND "
        "steam_game_catalog.artwork_source_url<>excluded.artwork_source_url "
        "THEN '' ELSE steam_game_catalog.artwork_mime_type END,"
        "artwork_byte_size=CASE WHEN excluded.artwork_source_url<>'' AND "
        "steam_game_catalog.artwork_source_url<>excluded.artwork_source_url "
        "THEN 0 ELSE steam_game_catalog.artwork_byte_size END,"
        "artwork_source_url=CASE WHEN excluded.artwork_source_url<>'' "
        "THEN excluded.artwork_source_url ELSE steam_game_catalog.artwork_source_url END,"
        "updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(details.appId);
    query.addBindValue(details.canonicalStoreUrl);
    query.addBindValue(details.name);
    query.addBindValue(sqlText(details.artworkUrl));
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> setSteamCatalogArtwork(
    QSqlDatabase &database, quint32 appId, const QString &expectedSourceUrl,
    const domain::SteamGameCatalogArtwork &artwork)
{
    if (appId == 0 || expectedSourceUrl.isEmpty()
        || artwork.sourceUrl != expectedSourceUrl
        || !domain::isValidSteamGameCatalogArtwork(appId, artwork)) {
        return failureVoid(domain::ErrorCategory::Validation);
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "UPDATE steam_game_catalog SET artwork_filename=?,artwork_mime_type=?,"
        "artwork_byte_size=?,updated_at=CURRENT_TIMESTAMP "
        "WHERE steam_app_id=? AND artwork_source_url=?"));
    query.addBindValue(sqlText(artwork.cachedFilename));
    query.addBindValue(sqlText(artwork.mimeType));
    query.addBindValue(artwork.byteSize);
    query.addBindValue(appId);
    query.addBindValue(expectedSourceUrl);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() == 1) return {};
    query.finish();
    QSqlQuery exists(database);
    exists.prepare(QStringLiteral("SELECT 1 FROM steam_game_catalog WHERE steam_app_id=?"));
    exists.addBindValue(appId);
    if (!exists.exec()) return failureVoid(queryFailure(exists));
    return failureVoid(exists.next() ? domain::ErrorCategory::Conflict
                                     : domain::ErrorCategory::NotFound);
}

} // namespace repository_detail

SteamGameCatalogRepository::SteamGameCatalogRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<domain::SteamGameCatalogEntry> SteamGameCatalogRepository::load(
    quint32 appId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT steam_app_id,store_url,name,artwork_source_url,artwork_filename,"
        "artwork_mime_type,artwork_byte_size,created_at,updated_at "
        "FROM steam_game_catalog WHERE steam_app_id=?"));
    query.addBindValue(appId);
    if (!query.exec())
        return failure<domain::SteamGameCatalogEntry>(queryFailure(query));
    if (!query.next())
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::NotFound);
    domain::SteamGameCatalogEntry entry;
    entry.appId = query.value(0).toUInt();
    entry.canonicalStoreUrl = query.value(1).toString();
    entry.name = query.value(2).toString();
    entry.artwork.sourceUrl = query.value(3).toString();
    entry.artwork.cachedFilename = query.value(4).toString();
    entry.artwork.mimeType = query.value(5).toString();
    entry.artwork.byteSize = query.value(6).toLongLong();
    entry.createdAt = query.value(7).toString();
    entry.updatedAt = query.value(8).toString();
    if (!domain::isValidSteamGameCatalogEntry(entry))
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::Storage);
    RepositoryResult<domain::SteamGameCatalogEntry> result;
    result.value = std::move(entry);
    return result;
}

RepositoryResult<QVector<domain::SteamGameCatalogEntry>>
SteamGameCatalogRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT steam_app_id,store_url,name,artwork_source_url,artwork_filename,"
            "artwork_mime_type,artwork_byte_size,created_at,updated_at "
            "FROM steam_game_catalog ORDER BY name COLLATE NOCASE,steam_app_id"))) {
        return failure<QVector<domain::SteamGameCatalogEntry>>(queryFailure(query));
    }
    QVector<domain::SteamGameCatalogEntry> entries;
    while (query.next()) {
        domain::SteamGameCatalogEntry entry;
        entry.appId = query.value(0).toUInt();
        entry.canonicalStoreUrl = query.value(1).toString();
        entry.name = query.value(2).toString();
        entry.artwork.sourceUrl = query.value(3).toString();
        entry.artwork.cachedFilename = query.value(4).toString();
        entry.artwork.mimeType = query.value(5).toString();
        entry.artwork.byteSize = query.value(6).toLongLong();
        entry.createdAt = query.value(7).toString();
        entry.updatedAt = query.value(8).toString();
        if (!domain::isValidSteamGameCatalogEntry(entry))
            return failure<QVector<domain::SteamGameCatalogEntry>>(
                domain::ErrorCategory::Storage);
        entries.push_back(std::move(entry));
    }
    RepositoryResult<QVector<domain::SteamGameCatalogEntry>> result;
    result.value = std::move(entries);
    return result;
}

RepositoryResult<domain::SteamGameCatalogEntry> SteamGameCatalogRepository::get(
    quint32 appId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0)
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::Validation);
    return load(appId);
}

RepositoryResult<domain::SteamGameCatalogEntry> SteamGameCatalogRepository::upsert(
    domain::SteamGameCatalogDetails details)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const quint32 appId = details.appId;
    if (domain::normalizeSteamGameCatalogDetails(details).isError())
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::Storage);
    const auto saved = upsertSteamCatalogDetails(m_database, std::move(details));
    if (!saved.succeeded())
        return failure<domain::SteamGameCatalogEntry>(saved.error.category());
    const auto entry = load(appId);
    if (!entry.succeeded()) return entry;
    if (!transaction.commit())
        return failure<domain::SteamGameCatalogEntry>(domain::ErrorCategory::Storage);
    return entry;
}

RepositoryResult<void> SteamGameCatalogRepository::setArtwork(
    quint32 appId, const QString &expectedSourceUrl,
    const domain::SteamGameCatalogArtwork &artwork)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    return setSteamCatalogArtwork(m_database, appId, expectedSourceUrl, artwork);
}

RepositoryResult<bool> SteamGameCatalogRepository::hasArtworkFilename(
    const QString &filename) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (filename.isEmpty()) return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT 1 FROM steam_game_catalog WHERE artwork_filename=? LIMIT 1"));
    query.addBindValue(filename);
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.next();
    return result;
}

RepositoryResult<void> SteamGameCatalogRepository::remove(quint32 appId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (appId == 0) return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery references(m_database);
    references.prepare(QStringLiteral(
        "SELECT (SELECT COUNT(*) FROM steam_collection_games WHERE steam_app_id=?)"
        "+(SELECT COUNT(*) FROM steam_games WHERE steam_app_id=?)"
        "+(SELECT COUNT(*) FROM steam_release_follows WHERE steam_app_id=?)"
        "+(SELECT COUNT(*) FROM steam_game_update_follows WHERE steam_app_id=?)"));
    for (int i = 0; i < 4; ++i) references.addBindValue(appId);
    if (!references.exec()) return failureVoid(queryFailure(references));
    if (!references.next()) return failureVoid(domain::ErrorCategory::Storage);
    if (references.value(0).toLongLong() != 0)
        return failureVoid(domain::ErrorCategory::Conflict);
    references.finish();
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM steam_game_catalog WHERE steam_app_id=?"));
    query.addBindValue(appId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::NotFound);
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

} // namespace something::storage
