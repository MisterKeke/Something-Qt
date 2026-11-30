#include "favorites_repository.h"
#include "repository_sql_helpers_p.h"
#include "favorites_repository_helpers_p.h"
#include "repository_name_helpers_p.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::normalizeCategoryColor;
using repository_detail::normalizedName;
using repository_detail::nullableString;
using repository_detail::queryFailure;
using repository_detail::validSource;

FavoritesRepository::FavoritesRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<QVector<FavoriteCategory>> FavoritesRepository::categories(QString source) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source)) return failure<QVector<FavoriteCategory>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id,name,source,COALESCE(color,''),created_at,display_order,COALESCE(updated_at,created_at) FROM favorite_categories WHERE source=? ORDER BY display_order,name_normalized,id"));
    query.addBindValue(source);
    if (!query.exec()) return failure<QVector<FavoriteCategory>>(queryFailure(query));
    RepositoryResult<QVector<FavoriteCategory>> result;
    while (query.next()) {
        result.value.push_back({query.value(0).toLongLong(), query.value(1).toString(), query.value(2).toString(),
                                query.value(3).toString(), query.value(4).toString(), query.value(5).toInt(), query.value(6).toString()});
    }
    return result;
}

RepositoryResult<FavoriteCategory> FavoritesRepository::createCategory(QString source, QString name, QString color)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    name = name.trimmed();
    QString normalizedColor;
    if (!validSource(source) || name.isEmpty() || name.toUcs4().size() > 80
        || !normalizeCategoryColor(std::move(color), &normalizedColor))
        return failure<FavoriteCategory>(domain::ErrorCategory::Validation);
    QSqlQuery order(m_database);
    order.prepare(QStringLiteral("SELECT COALESCE(MAX(display_order),-1)+1 FROM favorite_categories WHERE source=?"));
    order.addBindValue(source);
    if (!order.exec() || !order.next()) return failure<FavoriteCategory>(queryFailure(order));
    const int nextOrder = order.value(0).toInt();
    order.finish();
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO favorite_categories(name,name_normalized,source,color,display_order) VALUES(?,?,?,?,?)"));
    query.addBindValue(name);
    query.addBindValue(normalizedName(name));
    query.addBindValue(source);
    query.addBindValue(nullableString(normalizedColor));
    query.addBindValue(nextOrder);
    if (!query.exec()) {
        if (queryFailure(query) != domain::ErrorCategory::Conflict) return failure<FavoriteCategory>(queryFailure(query));
        QSqlQuery existing(m_database);
        existing.prepare(QStringLiteral("SELECT id,name,source,COALESCE(color,''),created_at,display_order,COALESCE(updated_at,created_at) FROM favorite_categories WHERE source=? AND name_normalized=?"));
        existing.addBindValue(source);
        existing.addBindValue(normalizedName(name));
        if (!existing.exec()) return failure<FavoriteCategory>(queryFailure(existing));
        if (!existing.next()) return failure<FavoriteCategory>(domain::ErrorCategory::Conflict);
        return {FavoriteCategory{existing.value(0).toLongLong(), existing.value(1).toString(),
            existing.value(2).toString(), existing.value(3).toString(), existing.value(4).toString(), existing.value(5).toInt(), existing.value(6).toString()}, {}};
    }
    const qint64 id = query.lastInsertId().toLongLong();
    QSqlQuery timestamps(m_database);
    timestamps.prepare(QStringLiteral("SELECT created_at,COALESCE(updated_at,created_at) FROM favorite_categories WHERE id=?"));
    timestamps.addBindValue(id);
    if (!timestamps.exec() || !timestamps.next()) return failure<FavoriteCategory>(queryFailure(timestamps));
    return {FavoriteCategory{id, name, source, normalizedColor, timestamps.value(0).toString(), nextOrder, timestamps.value(1).toString()}, {}};
}

RepositoryResult<FavoriteCategory> FavoritesRepository::updateCategory(qint64 id, QString source,
                                                                        QString name, QString color)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    name = name.trimmed();
    QString normalizedColor;
    if (id <= 0 || !validSource(source) || name.isEmpty() || name.toUcs4().size() > 80
        || !normalizeCategoryColor(std::move(color), &normalizedColor))
        return failure<FavoriteCategory>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE favorite_categories SET name=?,name_normalized=?,color=?,updated_at=CURRENT_TIMESTAMP WHERE id=? AND source=?"));
    query.addBindValue(name);
    query.addBindValue(normalizedName(name));
    query.addBindValue(nullableString(normalizedColor));
    query.addBindValue(id);
    query.addBindValue(source);
    if (!query.exec()) return failure<FavoriteCategory>(queryFailure(query));
    if (query.numRowsAffected() != 1) return failure<FavoriteCategory>(domain::ErrorCategory::NotFound);
    QSqlQuery resultQuery(m_database);
    resultQuery.prepare(QStringLiteral("SELECT created_at,display_order,COALESCE(updated_at,created_at) FROM favorite_categories WHERE id=?"));
    resultQuery.addBindValue(id);
    if (!resultQuery.exec() || !resultQuery.next()) return failure<FavoriteCategory>(queryFailure(resultQuery));
    return {FavoriteCategory{id, name, source, normalizedColor, resultQuery.value(0).toString(), resultQuery.value(1).toInt(), resultQuery.value(2).toString()}, {}};
}

RepositoryResult<void> FavoritesRepository::reorderCategories(QString source, const QVector<qint64> &orderedIds)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source)) return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery existing(m_database);
    existing.prepare(QStringLiteral("SELECT id FROM favorite_categories WHERE source=? ORDER BY display_order,id"));
    existing.addBindValue(source);
    if (!existing.exec()) return failureVoid(queryFailure(existing));
    QSet<qint64> expected;
    while (existing.next()) expected.insert(existing.value(0).toLongLong());
    existing.finish();
    QSet<qint64> supplied;
    for (qint64 id : orderedIds) {
        if (id <= 0 || supplied.contains(id) || !expected.contains(id)) return failureVoid(domain::ErrorCategory::Validation);
        supplied.insert(id);
    }
    if (supplied != expected) return failureVoid(domain::ErrorCategory::Validation);
    for (int position = 0; position < orderedIds.size(); ++position) {
        QSqlQuery update(m_database);
        update.prepare(QStringLiteral("UPDATE favorite_categories SET display_order=?,updated_at=CURRENT_TIMESTAMP WHERE id=? AND source=?"));
        update.addBindValue(position);
        update.addBindValue(orderedIds[position]);
        update.addBindValue(source);
        if (!update.exec()) return failureVoid(queryFailure(update));
        if (update.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::Conflict);
    }
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<FavoriteCategoryDeleteResult> FavoritesRepository::removeCategory(
    qint64 id, QString mode, std::optional<qint64> targetCategoryId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    mode = mode.trimmed().toLower();
    if (id <= 0 || (mode != QStringLiteral("unassign") && mode != QStringLiteral("move")))
        return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Storage);
    QSqlQuery current(m_database);
    current.prepare(QStringLiteral("SELECT source FROM favorite_categories WHERE id=?"));
    current.addBindValue(id);
    if (!current.exec()) return failure<FavoriteCategoryDeleteResult>(queryFailure(current));
    if (!current.next()) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::NotFound);
    const QString source = current.value(0).toString();
    current.finish();
    if (!validSource(source)) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Storage);

    if (mode == QStringLiteral("move")) {
        if (!targetCategoryId || *targetCategoryId <= 0 || *targetCategoryId == id)
            return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Validation);
        QSqlQuery target(m_database);
        target.prepare(QStringLiteral("SELECT source FROM favorite_categories WHERE id=?"));
        target.addBindValue(*targetCategoryId);
        if (!target.exec()) return failure<FavoriteCategoryDeleteResult>(queryFailure(target));
        if (!target.next()) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::NotFound);
        const QString targetSource = target.value(0).toString();
        target.finish();
        if (targetSource != source)
            return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Validation);
    }

    const QString table = source == QStringLiteral("telegram")
        ? QStringLiteral("telegram_favorites") : QStringLiteral("youtube_favorites");
    QSqlQuery count(m_database);
    count.prepare(QStringLiteral("SELECT COUNT(*) FROM %1 WHERE category_id=?").arg(table));
    count.addBindValue(id);
    if (!count.exec() || !count.next()) return failure<FavoriteCategoryDeleteResult>(queryFailure(count));
    const int affected = count.value(0).toInt();
    count.finish();
    QSqlQuery update(m_database);
    update.prepare(QStringLiteral("UPDATE %1 SET category_id=? WHERE category_id=?").arg(table));
    update.addBindValue(mode == QStringLiteral("move") ? QVariant(*targetCategoryId) : QVariant());
    update.addBindValue(id);
    if (!update.exec()) return failure<FavoriteCategoryDeleteResult>(queryFailure(update));
    QSqlQuery remove(m_database);
    remove.prepare(QStringLiteral("DELETE FROM favorite_categories WHERE id=?"));
    remove.addBindValue(id);
    if (!remove.exec()) return failure<FavoriteCategoryDeleteResult>(queryFailure(remove));
    if (remove.numRowsAffected() != 1) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Conflict);
    if (!transaction.commit()) return failure<FavoriteCategoryDeleteResult>(domain::ErrorCategory::Storage);
    RepositoryResult<FavoriteCategoryDeleteResult> result;
    result.value = {id, source, affected};
    return result;
}

RepositoryResult<QVector<Favorite>> FavoritesRepository::favorites(QString source) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source)) return failure<QVector<Favorite>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    const QString sql = source == QStringLiteral("telegram")
        ? QStringLiteral("SELECT username,username,added_at,category_id FROM telegram_favorites ORDER BY added_at ASC,username COLLATE NOCASE")
        : QStringLiteral("SELECT channel_id,COALESCE(username,''),added_at,category_id FROM youtube_favorites ORDER BY added_at ASC,channel_id");
    if (!query.exec(sql)) return failure<QVector<Favorite>>(queryFailure(query));
    RepositoryResult<QVector<Favorite>> result;
    while (query.next()) {
        Favorite item;
        item.source = source;
        item.sourceId = query.value(0).toString();
        item.username = query.value(1).toString();
        item.addedAt = query.value(2).toString();
        if (!query.value(3).isNull()) item.categoryId = query.value(3).toLongLong();
        result.value.push_back(std::move(item));
    }
    return result;
}

RepositoryResult<void> FavoritesRepository::assignFavoriteCategory(
    QString source, QString sourceId, std::optional<qint64> categoryId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    sourceId = sourceId.trimmed();
    if (!validSource(source) || sourceId.isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    if (categoryId) {
        QSqlQuery category(m_database);
        category.prepare(QStringLiteral("SELECT 1 FROM favorite_categories WHERE id=? AND source=?"));
        category.addBindValue(*categoryId);
        category.addBindValue(source);
        if (!category.exec()) return failureVoid(queryFailure(category));
        if (!category.next()) return failureVoid(domain::ErrorCategory::Validation);
        category.finish();
    }
    QSqlQuery query(m_database);
    if (source == QStringLiteral("telegram")) {
        query.prepare(QStringLiteral("UPDATE telegram_favorites SET category_id=? WHERE username=?"));
        query.addBindValue(categoryId ? QVariant(*categoryId) : QVariant());
        query.addBindValue(sourceId);
    } else {
        query.prepare(QStringLiteral("UPDATE youtube_favorites SET category_id=? WHERE channel_id=?"));
        query.addBindValue(categoryId ? QVariant(*categoryId) : QVariant());
        query.addBindValue(sourceId);
    }
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::NotFound);
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<void> FavoritesRepository::addFavorite(QString source, QString sourceId, QString username)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    sourceId = sourceId.trimmed();
    username = username.trimmed();
    if (!validSource(source) || sourceId.isEmpty())
        return failureVoid(domain::ErrorCategory::Validation);

    QSqlQuery query(m_database);
    if (source == QStringLiteral("telegram")) {
        query.prepare(QStringLiteral("INSERT OR IGNORE INTO telegram_favorites(username) VALUES(?)"));
        query.addBindValue(sourceId);
    } else {
        query.prepare(QStringLiteral("INSERT OR IGNORE INTO youtube_favorites(channel_id,username) VALUES(?,?)"));
        query.addBindValue(sourceId);
        query.addBindValue(nullableString(username));
    }
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::Conflict);
    return {};
}

RepositoryResult<void> FavoritesRepository::removeFavorite(QString source, QString sourceId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source) || sourceId.trimmed().isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(source == QStringLiteral("telegram")
                      ? QStringLiteral("DELETE FROM telegram_favorites WHERE username=?")
                      : QStringLiteral("DELETE FROM youtube_favorites WHERE channel_id=?"));
    query.addBindValue(sourceId.trimmed());
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

} // namespace something::storage
