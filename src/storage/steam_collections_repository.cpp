#include "repositories.h"
#include "repository_sql_helpers_p.h"
#include "steam_catalog_repository_helpers_p.h"

#include "../domain/steam_collections.h"
#include "../domain/steam_game_catalog.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <algorithm>
#include <utility>

namespace something::storage {
using repository_detail::Transaction;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
using repository_detail::upsertSteamCatalogDetails;

namespace {
bool decodeSteamCollectionGame(const QSqlQuery &query,
                               domain::SteamCollectionGameEntry *entry)
{
    entry->collectionId = query.value(0).toLongLong();
    const QString status = query.value(1).toString();
    if (!status.isEmpty()) {
        entry->status = domain::steamCollectionGameStatusFromName(status);
        if (!entry->status) return false;
    }
    if (!query.value(2).isNull()) entry->personalRating = query.value(2).toInt();
    entry->personalComment = query.value(3).toString();
    entry->createdAt = query.value(4).toString();
    entry->updatedAt = query.value(5).toString();
    entry->game.appId = query.value(6).toUInt();
    entry->game.canonicalStoreUrl = query.value(7).toString();
    entry->game.name = query.value(8).toString();
    entry->game.artwork.sourceUrl = query.value(9).toString();
    entry->game.artwork.cachedFilename = query.value(10).toString();
    entry->game.artwork.mimeType = query.value(11).toString();
    entry->game.artwork.byteSize = query.value(12).toLongLong();
    entry->game.createdAt = query.value(13).toString();
    entry->game.updatedAt = query.value(14).toString();
    return domain::isValidSteamCollectionGameEntry(*entry);
}

QString steamCollectionGameSelect()
{
    return QStringLiteral(
        "SELECT cg.collection_id,cg.status,cg.personal_rating,cg.personal_comment,"
        "cg.created_at,cg.updated_at,c.steam_app_id,c.store_url,c.name,"
        "c.artwork_source_url,c.artwork_filename,c.artwork_mime_type,c.artwork_byte_size,"
        "c.created_at,c.updated_at FROM steam_collection_games cg "
        "JOIN steam_game_catalog c ON c.steam_app_id=cg.steam_app_id "
        "JOIN steam_collections col ON col.id=cg.collection_id");
}

} // namespace
SteamCollectionsRepository::SteamCollectionsRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<domain::SteamCollection> SteamCollectionsRepository::load(
    qint64 collectionId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT id,name,description,color,icon,display_order,created_at,updated_at "
        "FROM steam_collections WHERE id=?"));
    query.addBindValue(collectionId);
    if (!query.exec()) return failure<domain::SteamCollection>(queryFailure(query));
    if (!query.next()) return failure<domain::SteamCollection>(domain::ErrorCategory::NotFound);
    domain::SteamCollection collection;
    collection.id = query.value(0).toLongLong();
    collection.name = query.value(1).toString();
    collection.description = query.value(2).toString();
    collection.color = query.value(3).toString();
    collection.icon = query.value(4).toString();
    collection.displayOrder = query.value(5).toInt();
    collection.createdAt = query.value(6).toString();
    collection.updatedAt = query.value(7).toString();
    if (!domain::isValidSteamCollection(collection))
        return failure<domain::SteamCollection>(domain::ErrorCategory::Storage);
    RepositoryResult<domain::SteamCollection> result;
    result.value = std::move(collection);
    return result;
}

RepositoryResult<QVector<domain::SteamCollection>> SteamCollectionsRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT id,name,description,color,icon,display_order,created_at,updated_at "
            "FROM steam_collections ORDER BY display_order,id"))) {
        return failure<QVector<domain::SteamCollection>>(queryFailure(query));
    }
    QVector<domain::SteamCollection> collections;
    while (query.next()) {
        domain::SteamCollection collection;
        collection.id = query.value(0).toLongLong();
        collection.name = query.value(1).toString();
        collection.description = query.value(2).toString();
        collection.color = query.value(3).toString();
        collection.icon = query.value(4).toString();
        collection.displayOrder = query.value(5).toInt();
        collection.createdAt = query.value(6).toString();
        collection.updatedAt = query.value(7).toString();
        if (!domain::isValidSteamCollection(collection))
            return failure<QVector<domain::SteamCollection>>(domain::ErrorCategory::Storage);
        collections.push_back(std::move(collection));
    }
    RepositoryResult<QVector<domain::SteamCollection>> result;
    result.value = std::move(collections);
    return result;
}

RepositoryResult<domain::SteamCollection> SteamCollectionsRepository::get(
    qint64 collectionId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0) return failure<domain::SteamCollection>(domain::ErrorCategory::Validation);
    return load(collectionId);
}

RepositoryResult<domain::SteamCollection> SteamCollectionsRepository::create(
    domain::SteamCollectionInput input)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (domain::normalizeSteamCollectionInput(input).isError())
        return failure<domain::SteamCollection>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<domain::SteamCollection>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO steam_collections(name,name_normalized,description,color,icon,display_order) "
        "VALUES(?,?,?,?,?,(SELECT COALESCE(MAX(display_order),-1)+1 FROM steam_collections))"));
    query.addBindValue(input.name);
    query.addBindValue(domain::steamCollectionNameKey(input.name));
    query.addBindValue(input.description);
    query.addBindValue(input.color);
    query.addBindValue(input.icon);
    if (!query.exec()) return failure<domain::SteamCollection>(queryFailure(query));
    const qint64 id = query.lastInsertId().toLongLong();
    query.finish();
    const auto collection = load(id);
    if (!collection.succeeded()) return collection;
    if (!transaction.commit()) return failure<domain::SteamCollection>(domain::ErrorCategory::Storage);
    return collection;
}

RepositoryResult<domain::SteamCollection> SteamCollectionsRepository::update(
    qint64 collectionId, domain::SteamCollectionInput input)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0 || domain::normalizeSteamCollectionInput(input).isError())
        return failure<domain::SteamCollection>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<domain::SteamCollection>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_collections SET name=?,name_normalized=?,description=?,color=?,icon=?,"
        "updated_at=CURRENT_TIMESTAMP WHERE id=?"));
    query.addBindValue(input.name);
    query.addBindValue(domain::steamCollectionNameKey(input.name));
    query.addBindValue(input.description);
    query.addBindValue(input.color);
    query.addBindValue(input.icon);
    query.addBindValue(collectionId);
    if (!query.exec()) return failure<domain::SteamCollection>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<domain::SteamCollection>(domain::ErrorCategory::NotFound);
    query.finish();
    const auto collection = load(collectionId);
    if (!collection.succeeded()) return collection;
    if (!transaction.commit()) return failure<domain::SteamCollection>(domain::ErrorCategory::Storage);
    return collection;
}

RepositoryResult<void> SteamCollectionsRepository::reorder(
    const QVector<qint64> &orderedIds)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT id,display_order FROM steam_collections")))
        return failureVoid(queryFailure(query));
    QSet<qint64> existing;
    qint64 largestOrder = -1;
    while (query.next()) {
        existing.insert(query.value(0).toLongLong());
        largestOrder = std::max(largestOrder, query.value(1).toLongLong());
    }
    query.finish();
    QSet<qint64> requested;
    for (const qint64 id : orderedIds) {
        if (id <= 0 || requested.contains(id))
            return failureVoid(domain::ErrorCategory::Validation);
        requested.insert(id);
    }
    if (requested != existing) return failureVoid(domain::ErrorCategory::Validation);
    if (orderedIds.isEmpty()) {
        if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
        return {};
    }
    const qint64 offset = largestOrder + orderedIds.size() + 1;
    QSqlQuery shift(m_database);
    shift.prepare(QStringLiteral("UPDATE steam_collections SET display_order=display_order+?"));
    shift.addBindValue(offset);
    if (!shift.exec()) return failureVoid(queryFailure(shift));
    shift.finish();
    QSqlQuery assign(m_database);
    assign.prepare(QStringLiteral(
        "UPDATE steam_collections SET display_order=?,updated_at=CURRENT_TIMESTAMP WHERE id=?"));
    for (int order = 0; order < orderedIds.size(); ++order) {
        assign.bindValue(0, order);
        assign.bindValue(1, orderedIds[order]);
        if (!assign.exec() || assign.numRowsAffected() != 1)
            return failureVoid(assign.lastError().isValid()
                ? queryFailure(assign) : domain::ErrorCategory::Storage);
        assign.finish();
    }
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<SteamCollectionDeleteResult> SteamCollectionsRepository::remove(
    qint64 collectionId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0) return failure<SteamCollectionDeleteResult>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<SteamCollectionDeleteResult>(domain::ErrorCategory::Storage);
    QSqlQuery count(m_database);
    count.prepare(QStringLiteral(
        "SELECT COUNT(*) FROM steam_collection_games WHERE collection_id=?"));
    count.addBindValue(collectionId);
    if (!count.exec() || !count.next())
        return failure<SteamCollectionDeleteResult>(queryFailure(count));
    const int membershipCount = count.value(0).toInt();
    count.finish();
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM steam_collections WHERE id=?"));
    query.addBindValue(collectionId);
    if (!query.exec()) return failure<SteamCollectionDeleteResult>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<SteamCollectionDeleteResult>(domain::ErrorCategory::NotFound);
    if (!transaction.commit())
        return failure<SteamCollectionDeleteResult>(domain::ErrorCategory::Storage);
    RepositoryResult<SteamCollectionDeleteResult> result;
    result.value = {collectionId, membershipCount};
    return result;
}

RepositoryResult<QVector<domain::SteamCollectionGameEntry>>
SteamCollectionsRepository::games(qint64 collectionId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0)
        return failure<QVector<domain::SteamCollectionGameEntry>>(
            domain::ErrorCategory::Validation);
    const auto collection = load(collectionId);
    if (!collection.succeeded())
        return failure<QVector<domain::SteamCollectionGameEntry>>(
            collection.error.category());
    QSqlQuery query(m_database);
    query.prepare(steamCollectionGameSelect()
        + QStringLiteral(" WHERE cg.collection_id=? ORDER BY c.name COLLATE NOCASE,c.steam_app_id"));
    query.addBindValue(collectionId);
    if (!query.exec())
        return failure<QVector<domain::SteamCollectionGameEntry>>(queryFailure(query));
    QVector<domain::SteamCollectionGameEntry> entries;
    while (query.next()) {
        domain::SteamCollectionGameEntry entry;
        if (!decodeSteamCollectionGame(query, &entry))
            return failure<QVector<domain::SteamCollectionGameEntry>>(
                domain::ErrorCategory::Storage);
        entries.push_back(std::move(entry));
    }
    RepositoryResult<QVector<domain::SteamCollectionGameEntry>> result;
    result.value = std::move(entries);
    return result;
}

RepositoryResult<QVector<domain::SteamCollectionGameEntry>>
SteamCollectionsRepository::allGames() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(steamCollectionGameSelect()
            + QStringLiteral(" ORDER BY c.name COLLATE NOCASE,c.steam_app_id,cg.collection_id"))) {
        return failure<QVector<domain::SteamCollectionGameEntry>>(queryFailure(query));
    }
    QVector<domain::SteamCollectionGameEntry> entries;
    while (query.next()) {
        domain::SteamCollectionGameEntry entry;
        if (!decodeSteamCollectionGame(query, &entry))
            return failure<QVector<domain::SteamCollectionGameEntry>>(
                domain::ErrorCategory::Storage);
        entries.push_back(std::move(entry));
    }
    RepositoryResult<QVector<domain::SteamCollectionGameEntry>> result;
    result.value = std::move(entries);
    return result;
}

RepositoryResult<domain::SteamCollectionGameEntry> SteamCollectionsRepository::loadGame(
    qint64 collectionId, quint32 appId) const
{
    QSqlQuery query(m_database);
    query.prepare(steamCollectionGameSelect()
        + QStringLiteral(" WHERE cg.collection_id=? AND cg.steam_app_id=?"));
    query.addBindValue(collectionId);
    query.addBindValue(appId);
    if (!query.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(query));
    if (!query.next())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::NotFound);
    domain::SteamCollectionGameEntry entry;
    if (!decodeSteamCollectionGame(query, &entry))
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    RepositoryResult<domain::SteamCollectionGameEntry> result;
    result.value = std::move(entry);
    return result;
}

RepositoryResult<domain::SteamCollectionGameEntry> SteamCollectionsRepository::addGame(
    qint64 collectionId, domain::SteamGameCatalogDetails catalogDetails,
    domain::SteamCollectionGameInput input)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0
        || domain::normalizeSteamGameCatalogDetails(catalogDetails).isError()
        || domain::normalizeSteamCollectionGameInput(input).isError()
        || catalogDetails.appId != input.steamAppId) {
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Validation);
    }
    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    const auto collection = load(collectionId);
    if (!collection.succeeded())
        return failure<domain::SteamCollectionGameEntry>(collection.error.category());
    const auto catalog = upsertSteamCatalogDetails(m_database, std::move(catalogDetails));
    if (!catalog.succeeded())
        return failure<domain::SteamCollectionGameEntry>(catalog.error.category());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO steam_collection_games(collection_id,steam_app_id,status,personal_rating,"
        "personal_comment) VALUES(?,?,?,?,?)"));
    query.addBindValue(collectionId);
    query.addBindValue(input.steamAppId);
    query.addBindValue(input.status
        ? QVariant(domain::steamCollectionGameStatusName(*input.status)) : QVariant());
    query.addBindValue(input.personalRating ? QVariant(*input.personalRating) : QVariant());
    query.addBindValue(input.personalComment);
    if (!query.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(query));
    query.finish();
    const auto entry = loadGame(collectionId, input.steamAppId);
    if (!entry.succeeded()) return entry;
    if (!transaction.commit())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    return entry;
}

RepositoryResult<domain::SteamCollectionGameEntry> SteamCollectionsRepository::updateGame(
    qint64 collectionId, domain::SteamCollectionGameInput input)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0 || domain::normalizeSteamCollectionGameInput(input).isError())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE steam_collection_games SET status=?,personal_rating=?,personal_comment=?,"
        "updated_at=CURRENT_TIMESTAMP WHERE collection_id=? AND steam_app_id=?"));
    query.addBindValue(input.status
        ? QVariant(domain::steamCollectionGameStatusName(*input.status)) : QVariant());
    query.addBindValue(input.personalRating ? QVariant(*input.personalRating) : QVariant());
    query.addBindValue(input.personalComment);
    query.addBindValue(collectionId);
    query.addBindValue(input.steamAppId);
    if (!query.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::NotFound);
    query.finish();
    return loadGame(collectionId, input.steamAppId);
}

RepositoryResult<domain::SteamCollectionGameEntry> SteamCollectionsRepository::moveGame(
    qint64 sourceCollectionId, qint64 targetCollectionId, quint32 appId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (sourceCollectionId <= 0 || targetCollectionId <= 0
        || sourceCollectionId == targetCollectionId || appId == 0) {
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Validation);
    }
    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    const auto sourceCollection = load(sourceCollectionId);
    if (!sourceCollection.succeeded())
        return failure<domain::SteamCollectionGameEntry>(sourceCollection.error.category());
    const auto targetCollection = load(targetCollectionId);
    if (!targetCollection.succeeded())
        return failure<domain::SteamCollectionGameEntry>(targetCollection.error.category());
    const auto source = loadGame(sourceCollectionId, appId);
    if (!source.succeeded())
        return failure<domain::SteamCollectionGameEntry>(source.error.category());
    const auto target = loadGame(targetCollectionId, appId);
    if (target.succeeded())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Conflict);
    if (target.error.category() != domain::ErrorCategory::NotFound)
        return failure<domain::SteamCollectionGameEntry>(target.error.category());

    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT INTO steam_collection_games(collection_id,steam_app_id,status,personal_rating,"
        "personal_comment) VALUES(?,?,?,?,?)"));
    insert.addBindValue(targetCollectionId);
    insert.addBindValue(appId);
    insert.addBindValue(source.value.status
        ? QVariant(domain::steamCollectionGameStatusName(*source.value.status)) : QVariant());
    insert.addBindValue(source.value.personalRating
        ? QVariant(*source.value.personalRating) : QVariant());
    insert.addBindValue(source.value.personalComment);
    if (!insert.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(insert));
    insert.finish();

    QSqlQuery remove(m_database);
    remove.prepare(QStringLiteral(
        "DELETE FROM steam_collection_games WHERE collection_id=? AND steam_app_id=?"));
    remove.addBindValue(sourceCollectionId);
    remove.addBindValue(appId);
    if (!remove.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(remove));
    if (remove.numRowsAffected() != 1)
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Conflict);
    remove.finish();

    const auto moved = loadGame(targetCollectionId, appId);
    if (!moved.succeeded()) return moved;
    if (!transaction.commit())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    return moved;
}

RepositoryResult<domain::SteamCollectionGameEntry> SteamCollectionsRepository::copyGame(
    qint64 sourceCollectionId, qint64 targetCollectionId, quint32 appId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (sourceCollectionId <= 0 || targetCollectionId <= 0
        || sourceCollectionId == targetCollectionId || appId == 0) {
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Validation);
    }
    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    const auto sourceCollection = load(sourceCollectionId);
    if (!sourceCollection.succeeded())
        return failure<domain::SteamCollectionGameEntry>(sourceCollection.error.category());
    const auto targetCollection = load(targetCollectionId);
    if (!targetCollection.succeeded())
        return failure<domain::SteamCollectionGameEntry>(targetCollection.error.category());
    const auto source = loadGame(sourceCollectionId, appId);
    if (!source.succeeded())
        return failure<domain::SteamCollectionGameEntry>(source.error.category());
    const auto target = loadGame(targetCollectionId, appId);
    if (target.succeeded())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Conflict);
    if (target.error.category() != domain::ErrorCategory::NotFound)
        return failure<domain::SteamCollectionGameEntry>(target.error.category());

    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT INTO steam_collection_games(collection_id,steam_app_id,status,personal_rating,"
        "personal_comment) VALUES(?,?,?,?,?)"));
    insert.addBindValue(targetCollectionId);
    insert.addBindValue(appId);
    insert.addBindValue(source.value.status
        ? QVariant(domain::steamCollectionGameStatusName(*source.value.status)) : QVariant());
    insert.addBindValue(source.value.personalRating
        ? QVariant(*source.value.personalRating) : QVariant());
    insert.addBindValue(source.value.personalComment);
    if (!insert.exec())
        return failure<domain::SteamCollectionGameEntry>(queryFailure(insert));
    insert.finish();

    const auto copied = loadGame(targetCollectionId, appId);
    if (!copied.succeeded()) return copied;
    if (!transaction.commit())
        return failure<domain::SteamCollectionGameEntry>(domain::ErrorCategory::Storage);
    return copied;
}

RepositoryResult<void> SteamCollectionsRepository::removeGame(
    qint64 collectionId, quint32 appId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (collectionId <= 0 || appId == 0)
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "DELETE FROM steam_collection_games WHERE collection_id=? AND steam_app_id=?"));
    query.addBindValue(collectionId);
    query.addBindValue(appId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
        : failureVoid(domain::ErrorCategory::NotFound);
}


} // namespace something::storage
