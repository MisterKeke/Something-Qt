#include "setups_repository.h"
#include "repository_sql_helpers_p.h"
#include "repository_asset_helpers_p.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::bindAsset;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
using repository_detail::sqlText;
using repository_detail::validAsset;

namespace {

QString placeholderList(int count)
{
    QStringList values;
    values.reserve(count);
    for (int i = 0; i < count; ++i) values.push_back(QStringLiteral("?"));
    return values.join(QLatin1Char(','));
}

} // namespace

SetupsRepository::SetupsRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<QVector<Setup>> SetupsRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT id FROM setups ORDER BY name COLLATE NOCASE,id")))
        return failure<QVector<Setup>>(queryFailure(query));
    QVector<qint64> ids;
    while (query.next()) ids.push_back(query.value(0).toLongLong());
    query.finish();
    RepositoryResult<QVector<Setup>> result;
    for (qint64 id : ids) {
        auto item = load(id);
        if (!item.succeeded()) return failure<QVector<Setup>>(item.error.category());
        result.value.push_back(item.value);
    }
    return result;
}

RepositoryResult<Setup> SetupsRepository::get(qint64 id) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    return load(id);
}

RepositoryResult<Setup> SetupsRepository::load(qint64 id) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id,name,description,created_at,updated_at FROM setups WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failure<Setup>(queryFailure(query));
    if (!query.next()) return failure<Setup>(domain::ErrorCategory::NotFound);
    Setup setup;
    setup.id = query.value(0).toLongLong();
    setup.name = query.value(1).toString();
    setup.description = query.value(2).toString();
    setup.createdAt = query.value(3).toString();
    setup.updatedAt = query.value(4).toString();
    query.finish();
    QSqlQuery apps(m_database);
    apps.prepare(QStringLiteral("SELECT app_id FROM setup_apps WHERE setup_id=? ORDER BY position,app_id"));
    apps.addBindValue(id);
    if (!apps.exec()) return failure<Setup>(queryFailure(apps));
    while (apps.next()) setup.applicationIds.push_back(apps.value(0).toLongLong());
    QSqlQuery icon(m_database);
    icon.prepare(QStringLiteral("SELECT filename,mime_type,byte_size FROM setup_icons WHERE setup_id=?"));
    icon.addBindValue(id);
    if (!icon.exec()) return failure<Setup>(queryFailure(icon));
    if (icon.next()) setup.icon = AssetMetadata{icon.value(0).toString(), icon.value(1).toString(), icon.value(2).toLongLong()};
    RepositoryResult<Setup> result;
    result.value = std::move(setup);
    return result;
}

RepositoryResult<Setup> SetupsRepository::save(Setup setup, bool removeIcon)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    setup.name = setup.name.trimmed();
    setup.description = setup.description.trimmed();
    if (setup.id < 0 || setup.name.isEmpty() || setup.name.toUcs4().size() > 120 || setup.description.toUcs4().size() > 300
        || setup.applicationIds.isEmpty() || (setup.icon && removeIcon))
        return failure<Setup>(domain::ErrorCategory::Validation);
    if (setup.icon && !validAsset(*setup.icon, {QStringLiteral("image/jpeg"), QStringLiteral("image/png"),
                                                 QStringLiteral("image/webp"), QStringLiteral("image/x-icon")}))
        return failure<Setup>(domain::ErrorCategory::Validation);
    QSet<qint64> uniqueIds;
    for (qint64 id : setup.applicationIds) {
        if (id <= 0 || uniqueIds.contains(id)) return failure<Setup>(domain::ErrorCategory::Validation);
        uniqueIds.insert(id);
    }
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<Setup>(domain::ErrorCategory::Storage);
    QSqlQuery duplicateName(m_database);
    duplicateName.prepare(QStringLiteral("SELECT name FROM setups WHERE id<>?"));
    duplicateName.addBindValue(setup.id);
    if (!duplicateName.exec()) return failure<Setup>(queryFailure(duplicateName));
    while (duplicateName.next()) {
        if (QString::compare(duplicateName.value(0).toString(), setup.name,
                             Qt::CaseInsensitive) == 0)
            return failure<Setup>(domain::ErrorCategory::Conflict);
    }
    duplicateName.finish();
    if (setup.id <= 0) {
        QSqlQuery insert(m_database);
        insert.prepare(QStringLiteral("INSERT INTO setups(name,description) VALUES(?,?)"));
        insert.addBindValue(setup.name);
        insert.addBindValue(sqlText(setup.description));
        if (!insert.exec()) return failure<Setup>(queryFailure(insert));
        setup.id = insert.lastInsertId().toLongLong();
    } else {
        QSqlQuery update(m_database);
        update.prepare(QStringLiteral("UPDATE setups SET name=?,description=?,updated_at=CURRENT_TIMESTAMP WHERE id=?"));
        update.addBindValue(setup.name);
        update.addBindValue(sqlText(setup.description));
        update.addBindValue(setup.id);
        if (!update.exec()) return failure<Setup>(queryFailure(update));
        if (update.numRowsAffected() != 1) return failure<Setup>(domain::ErrorCategory::NotFound);
    }
    QSqlQuery exists(m_database);
    exists.prepare(QStringLiteral("SELECT COUNT(*) FROM desktop_apps WHERE id IN (%1)").arg(placeholderList(setup.applicationIds.size())));
    for (qint64 id : setup.applicationIds) exists.addBindValue(id);
    if (!exists.exec() || !exists.next()) return failure<Setup>(queryFailure(exists));
    if (exists.value(0).toInt() != setup.applicationIds.size()) return failure<Setup>(domain::ErrorCategory::Validation);
    exists.finish();
    QSqlQuery clearApps(m_database);
    clearApps.prepare(QStringLiteral("DELETE FROM setup_apps WHERE setup_id=?"));
    clearApps.addBindValue(setup.id);
    if (!clearApps.exec()) return failure<Setup>(queryFailure(clearApps));
    for (int position = 0; position < setup.applicationIds.size(); ++position) {
        QSqlQuery relation(m_database);
        relation.prepare(QStringLiteral("INSERT INTO setup_apps(setup_id,app_id,position) VALUES(?,?,?)"));
        relation.addBindValue(setup.id);
        relation.addBindValue(setup.applicationIds[position]);
        relation.addBindValue(position);
        if (!relation.exec()) return failure<Setup>(queryFailure(relation));
    }
    if (removeIcon) {
        QSqlQuery remove(m_database);
        remove.prepare(QStringLiteral("DELETE FROM setup_icons WHERE setup_id=?"));
        remove.addBindValue(setup.id);
        if (!remove.exec()) return failure<Setup>(queryFailure(remove));
    } else if (setup.icon) {
        QSqlQuery icon(m_database);
        icon.prepare(QStringLiteral("INSERT INTO setup_icons(setup_id,filename,mime_type,byte_size) VALUES(?,?,?,?) ON CONFLICT(setup_id) DO UPDATE SET filename=excluded.filename,mime_type=excluded.mime_type,byte_size=excluded.byte_size,updated_at=CURRENT_TIMESTAMP"));
        icon.addBindValue(setup.id);
        bindAsset(icon, 1, *setup.icon);
        if (!icon.exec()) return failure<Setup>(queryFailure(icon));
    }
    if (!transaction.commit()) return failure<Setup>(domain::ErrorCategory::Storage);
    return load(setup.id);
}

RepositoryResult<void> SetupsRepository::setIcon(qint64 setupId, const AssetMetadata &asset)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (setupId <= 0 || !validAsset(asset, {QStringLiteral("image/jpeg"), QStringLiteral("image/png"),
                                             QStringLiteral("image/webp"), QStringLiteral("image/x-icon")}))
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO setup_icons(setup_id,filename,mime_type,byte_size) VALUES(?,?,?,?) ON CONFLICT(setup_id) DO UPDATE SET filename=excluded.filename,mime_type=excluded.mime_type,byte_size=excluded.byte_size,updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(setupId);
    bindAsset(query, 1, asset);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> SetupsRepository::removeIcon(qint64 setupId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM setup_icons WHERE setup_id=?"));
    query.addBindValue(setupId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> SetupsRepository::remove(qint64 id)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM setups WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
                                        : failureVoid(domain::ErrorCategory::NotFound);
}

} // namespace something::storage
