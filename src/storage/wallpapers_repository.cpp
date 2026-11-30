#include "wallpapers_repository.h"
#include "repository_sql_helpers_p.h"
#include "repository_asset_helpers_p.h"

#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <functional>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::bindAsset;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
using repository_detail::validAsset;

WallpapersRepository::WallpapersRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<QVector<Wallpaper>> WallpapersRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT id,display_name,filename,mime_type,byte_size,created_at FROM wallpapers ORDER BY created_at,id")))
        return failure<QVector<Wallpaper>>(queryFailure(query));
    RepositoryResult<QVector<Wallpaper>> result;
    while (query.next()) {
        result.value.push_back({query.value(0).toString(), query.value(1).toString(),
            {query.value(2).toString(), query.value(3).toString(), query.value(4).toLongLong()}, query.value(5).toString()});
    }
    return result;
}

RepositoryResult<void> WallpapersRepository::add(const Wallpaper &wallpaper)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (wallpaper.id.trimmed().isEmpty() || wallpaper.displayName.trimmed().isEmpty()
        || !validAsset(wallpaper.asset, {QStringLiteral("image/jpeg"), QStringLiteral("image/png"), QStringLiteral("image/webp")}))
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO wallpapers(id,display_name,filename,mime_type,byte_size) VALUES(?,?,?,?,?)"));
    query.addBindValue(wallpaper.id.trimmed());
    query.addBindValue(wallpaper.displayName.trimmed());
    bindAsset(query, 2, wallpaper.asset);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> WallpapersRepository::addAndSelect(const Wallpaper &wallpaper,
                                                           QString selection,
                                                           const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    selection = selection.trimmed();
    if (wallpaper.id.trimmed().isEmpty() || wallpaper.displayName.trimmed().isEmpty()
        || !validAsset(wallpaper.asset, {QStringLiteral("image/jpeg"),
                                        QStringLiteral("image/png"),
                                        QStringLiteral("image/webp")})
        || selection != QStringLiteral("custom:") + wallpaper.id) {
        return failureVoid(domain::ErrorCategory::Validation);
    }
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery insert(m_database);
    insert.prepare(QStringLiteral(
        "INSERT INTO wallpapers(id,display_name,filename,mime_type,byte_size) VALUES(?,?,?,?,?)"));
    insert.addBindValue(wallpaper.id.trimmed());
    insert.addBindValue(wallpaper.displayName.trimmed());
    bindAsset(insert, 2, wallpaper.asset);
    if (!insert.exec()) return failureVoid(queryFailure(insert));
    QSqlQuery preference(m_database);
    preference.prepare(QStringLiteral(
        "INSERT INTO preferences(key,value) VALUES('appearance.selected_wallpaper',?) "
        "ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    preference.addBindValue(selection);
    if (!preference.exec()) return failureVoid(queryFailure(preference));
    if (cancellationRequested && cancellationRequested())
        return failureVoid(domain::ErrorCategory::Cancelled);
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<void> WallpapersRepository::remove(
    QString id, const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM wallpapers WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::NotFound);
    QSqlQuery selection(m_database);
    selection.prepare(QStringLiteral(
        "UPDATE preferences SET value='builtin:hu-tao' "
        "WHERE key='appearance.selected_wallpaper' AND value=?"));
    selection.addBindValue(QStringLiteral("custom:") + id);
    if (!selection.exec()) return failureVoid(queryFailure(selection));
    if (cancellationRequested && cancellationRequested())
        return failureVoid(domain::ErrorCategory::Cancelled);
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

} // namespace something::storage
