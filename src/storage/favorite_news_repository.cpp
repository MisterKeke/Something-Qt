#include "favorite_news_repository.h"
#include "repository_sql_helpers_p.h"
#include "favorites_repository_helpers_p.h"

#include <QDateTime>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <functional>
#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::nullableString;
using repository_detail::queryFailure;
using repository_detail::validSource;

FavoriteNewsRepository::FavoriteNewsRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<void> FavoriteNewsRepository::recordAppOpen(QString now, QString retentionCutoff)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (now.trimmed().isEmpty() || retentionCutoff.trimmed().isEmpty())
        return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);

    QString previousCurrent = now;
    QSqlQuery current(m_database);
    current.prepare(QStringLiteral("SELECT value FROM preferences WHERE key='favorite_updates.current_opened_at'"));
    if (!current.exec()) return failureVoid(queryFailure(current));
    if (current.next()) previousCurrent = current.value(0).toString();
    current.finish();

    QSqlQuery previous(m_database);
    previous.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES('favorite_updates.previous_opened_at',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    previous.addBindValue(previousCurrent);
    if (!previous.exec()) return failureVoid(queryFailure(previous));
    QSqlQuery opened(m_database);
    opened.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES('favorite_updates.current_opened_at',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    opened.addBindValue(now);
    if (!opened.exec()) return failureVoid(queryFailure(opened));
    for (const QString &key : {QStringLiteral("favorite_updates.previous_refresh_at"),
                               QStringLiteral("favorite_updates.last_refresh_at")}) {
        QSqlQuery initial(m_database);
        initial.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES(?,?) ON CONFLICT(key) DO NOTHING"));
        initial.addBindValue(key);
        initial.addBindValue(now);
        if (!initial.exec()) return failureVoid(queryFailure(initial));
    }
    QSqlQuery prune(m_database);
    prune.prepare(QStringLiteral("DELETE FROM favorite_news_items WHERE discovered_at<?"));
    prune.addBindValue(retentionCutoff);
    if (!prune.exec()) return failureVoid(queryFailure(prune));
    QSqlQuery resetScan(m_database);
    if (!resetScan.exec(QStringLiteral("DELETE FROM favorite_news_state WHERE id=1")))
        return failureVoid(queryFailure(resetScan));

    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<std::optional<FavoriteCheckpoint>> FavoriteNewsRepository::checkpoint(QString source,
                                                                                        QString sourceId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source) || sourceId.trimmed().isEmpty())
        return failure<std::optional<FavoriteCheckpoint>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT source,source_id,checked_through,COALESCE(last_success_at,''),COALESCE(last_attempted_at,''),COALESCE(last_error,'') FROM favorite_update_checkpoints WHERE source=? AND source_id=?"));
    query.addBindValue(source);
    query.addBindValue(sourceId.trimmed());
    if (!query.exec()) return failure<std::optional<FavoriteCheckpoint>>(queryFailure(query));
    RepositoryResult<std::optional<FavoriteCheckpoint>> result;
    if (query.next()) result.value = FavoriteCheckpoint{query.value(0).toString(), query.value(1).toString(),
        query.value(2).toString(), query.value(3).toString(), query.value(4).toString(), query.value(5).toString()};
    return result;
}

RepositoryResult<void> FavoriteNewsRepository::saveCheckpoint(const FavoriteCheckpoint &checkpoint)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(checkpoint.source) || checkpoint.sourceId.trimmed().isEmpty()
        || checkpoint.checkedThrough.isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO favorite_update_checkpoints(source,source_id,checked_through,last_success_at,last_attempted_at,last_error,updated_at) VALUES(?,?,?,?,?,?,CURRENT_TIMESTAMP) ON CONFLICT(source,source_id) DO UPDATE SET checked_through=excluded.checked_through,last_success_at=excluded.last_success_at,last_attempted_at=excluded.last_attempted_at,last_error=excluded.last_error,updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(checkpoint.source);
    query.addBindValue(checkpoint.sourceId.trimmed());
    query.addBindValue(checkpoint.checkedThrough);
    query.addBindValue(nullableString(checkpoint.lastSuccessAt));
    query.addBindValue(nullableString(checkpoint.lastAttemptedAt));
    query.addBindValue(nullableString(checkpoint.lastError));
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<bool> FavoriteNewsRepository::hasSeen(QString source, QString sourceId, QString itemId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source) || sourceId.trimmed().isEmpty() || itemId.trimmed().isEmpty())
        return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT 1 FROM favorite_update_seen_items WHERE source=? AND source_id=? AND item_id=?"));
    query.addBindValue(source);
    query.addBindValue(sourceId.trimmed());
    query.addBindValue(itemId.trimmed());
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.next();
    return result;
}

RepositoryResult<bool> FavoriteNewsRepository::sourceHasSeenItems(QString source, QString sourceId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!validSource(source) || sourceId.trimmed().isEmpty())
        return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT 1 FROM favorite_update_seen_items WHERE source=? AND source_id=? LIMIT 1"));
    query.addBindValue(source);
    query.addBindValue(sourceId.trimmed());
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.next();
    return result;
}

RepositoryResult<void> FavoriteNewsRepository::saveSeen(const QVector<FavoriteNewsItem> &items)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    for (const auto &item : items) {
        if (!validSource(item.source) || item.sourceId.isEmpty() || item.itemId.isEmpty() || item.publishedAt.isEmpty())
            return failureVoid(domain::ErrorCategory::Validation);
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("INSERT INTO favorite_update_seen_items(source,source_id,item_id,published_at,first_seen_at) VALUES(?,?,?,?,?) ON CONFLICT(source,source_id,item_id) DO UPDATE SET published_at=excluded.published_at,updated_at=CURRENT_TIMESTAMP"));
        query.addBindValue(item.source);
        query.addBindValue(item.sourceId);
        query.addBindValue(item.itemId);
        query.addBindValue(item.publishedAt);
        query.addBindValue(item.discoveredAt.isEmpty() ? item.publishedAt : item.discoveredAt);
        if (!query.exec()) return failureVoid(queryFailure(query));
    }
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<void> FavoriteNewsRepository::saveNews(const QVector<FavoriteNewsItem> &items)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    for (const auto &item : items) {
        if (!validSource(item.source) || item.sourceId.isEmpty() || item.itemId.isEmpty()
            || item.publishedAt.isEmpty() || item.discoveredAt.isEmpty() || item.payloadJson.isEmpty())
            return failureVoid(domain::ErrorCategory::Validation);
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("INSERT INTO favorite_news_items(source,source_id,item_id,published_at,discovered_at,payload_json) VALUES(?,?,?,?,?,?) ON CONFLICT(source,source_id,item_id) DO UPDATE SET published_at=excluded.published_at,discovered_at=excluded.discovered_at,payload_json=excluded.payload_json,updated_at=CURRENT_TIMESTAMP"));
        query.addBindValue(item.source);
        query.addBindValue(item.sourceId);
        query.addBindValue(item.itemId);
        query.addBindValue(item.publishedAt);
        query.addBindValue(item.discoveredAt);
        query.addBindValue(item.payloadJson);
        if (!query.exec()) return failureVoid(queryFailure(query));
    }
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<QVector<FavoriteNewsItem>> FavoriteNewsRepository::recentNews(int limit) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (limit < 1 || limit > 500) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT source,source_id,item_id,published_at,discovered_at,payload_json FROM favorite_news_items ORDER BY discovered_at DESC,published_at DESC,source,source_id,item_id LIMIT ?"));
    query.addBindValue(limit);
    if (!query.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(query));
    RepositoryResult<QVector<FavoriteNewsItem>> result;
    while (query.next()) result.value.push_back({query.value(0).toString(), query.value(1).toString(),
        query.value(2).toString(), query.value(3).toString(), query.value(4).toString(), query.value(5).toString()});
    return result;
}

RepositoryResult<QVector<FavoriteNewsItem>> FavoriteNewsRepository::newsForScan(
    QString scanStartedAt, int limit) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (scanStartedAt.trimmed().isEmpty() || limit < 1 || limit > 500)
        return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT source,source_id,item_id,published_at,discovered_at,payload_json "
        "FROM favorite_news_items WHERE discovered_at=? "
        "ORDER BY published_at DESC,discovered_at DESC,source,source_id,item_id LIMIT ?"));
    query.addBindValue(scanStartedAt.trimmed());
    query.addBindValue(limit);
    if (!query.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(query));
    RepositoryResult<QVector<FavoriteNewsItem>> result;
    while (query.next()) result.value.push_back({query.value(0).toString(), query.value(1).toString(),
        query.value(2).toString(), query.value(3).toString(), query.value(4).toString(), query.value(5).toString()});
    return result;
}

RepositoryResult<void> FavoriteNewsRepository::saveScanState(const FavoriteNewsState &state)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (state.scanStartedAt.isEmpty() || state.errorsJson.isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO favorite_news_state(id,scan_started_at,errors_json,updated_at) VALUES(1,?,?,CURRENT_TIMESTAMP) ON CONFLICT(id) DO UPDATE SET scan_started_at=excluded.scan_started_at,errors_json=excluded.errors_json,updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(state.scanStartedAt);
    query.addBindValue(state.errorsJson);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<std::optional<FavoriteNewsState>> FavoriteNewsRepository::scanState() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT scan_started_at,errors_json FROM favorite_news_state WHERE id=1")))
        return failure<std::optional<FavoriteNewsState>>(queryFailure(query));
    RepositoryResult<std::optional<FavoriteNewsState>> result;
    if (query.next()) result.value = FavoriteNewsState{query.value(0).toString(), query.value(1).toString()};
    return result;
}

RepositoryResult<void> FavoriteNewsRepository::pruneBefore(QString discoveredBefore)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (discoveredBefore.isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM favorite_news_items WHERE discovered_at<?"));
    query.addBindValue(discoveredBefore);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<QVector<FavoriteNewsItem>> FavoriteNewsRepository::commitScan(
    const FavoriteNewsScanCommit &scan,
    const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (scan.scanStartedAt.trimmed().isEmpty() || scan.errorsJson.trimmed().isEmpty())
        return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
    auto parseTimestamp = [](const QString &value) {
        QDateTime time = QDateTime::fromString(value, Qt::ISODateWithMs);
        if (!time.isValid()) time = QDateTime::fromString(value, Qt::ISODate);
        return time;
    };
    const QDateTime scanTime = parseTimestamp(scan.scanStartedAt);
    if (!scanTime.isValid()) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
    const QString scanAt = scanTime.toUTC().toString(Qt::ISODateWithMs);

    Transaction transaction(m_database);
    if (!transaction.active()) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Storage);
    QVector<FavoriteNewsItem> newlyDiscovered;

    auto upsertCheckpoint = [this](const FavoriteCheckpoint &checkpoint) {
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral(
            "INSERT INTO favorite_update_checkpoints(source,source_id,checked_through,last_success_at,last_attempted_at,last_error,updated_at) "
            "VALUES(?,?,?,?,?,?,CURRENT_TIMESTAMP) ON CONFLICT(source,source_id) DO UPDATE SET "
            "checked_through=excluded.checked_through,last_success_at=excluded.last_success_at,"
            "last_attempted_at=excluded.last_attempted_at,last_error=excluded.last_error,updated_at=CURRENT_TIMESTAMP"));
        query.addBindValue(checkpoint.source);
        query.addBindValue(checkpoint.sourceId);
        query.addBindValue(checkpoint.checkedThrough);
        query.addBindValue(nullableString(checkpoint.lastSuccessAt));
        query.addBindValue(nullableString(checkpoint.lastAttemptedAt));
        query.addBindValue(nullableString(checkpoint.lastError));
        return query.exec() ? domain::ErrorCategory::None : queryFailure(query);
    };

    for (const FavoriteNewsSourceScan &source : scan.sources) {
        if (cancellationRequested && cancellationRequested())
            return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Cancelled);
        if (!validSource(source.source) || source.sourceId.trimmed().isEmpty() ||
            source.checkedThrough.trimmed().isEmpty())
            return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
        if (!source.succeeded) {
            QString lastSuccessAt;
            QSqlQuery previous(m_database);
            previous.prepare(QStringLiteral(
                "SELECT COALESCE(last_success_at,'') FROM favorite_update_checkpoints "
                "WHERE source=? AND source_id=?"));
            previous.addBindValue(source.source);
            previous.addBindValue(source.sourceId);
            if (!previous.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(previous));
            if (previous.next()) lastSuccessAt = previous.value(0).toString();
            FavoriteCheckpoint checkpoint{source.source, source.sourceId, source.checkedThrough,
                                           lastSuccessAt, scanAt, source.error};
            const auto checkpointError = upsertCheckpoint(checkpoint);
            if (checkpointError != domain::ErrorCategory::None)
                return failure<QVector<FavoriteNewsItem>>(checkpointError);
            continue;
        }

        const QDateTime checkedTime = parseTimestamp(source.checkedThrough);
        const QString checkedAt = checkedTime.isValid()
            ? checkedTime.toUTC().toString(Qt::ISODateWithMs) : QString();
        if (checkedAt.isEmpty()) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
        const QString windowStartInput = source.updateWindowStart.trimmed().isEmpty()
            ? source.checkedThrough : source.updateWindowStart;
        const QDateTime windowStartTime = parseTimestamp(windowStartInput);
        const QString windowStart = windowStartTime.isValid()
            ? windowStartTime.toUTC().toString(Qt::ISODateWithMs) : QString();
        if (windowStart.isEmpty()) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);

        for (const FavoriteNewsItem &item : source.items) {
            if (cancellationRequested && cancellationRequested())
                return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Cancelled);
            const QDateTime published = parseTimestamp(item.publishedAt);
            if (item.source != source.source || item.sourceId != source.sourceId ||
                item.itemId.trimmed().isEmpty() || item.payloadJson.trimmed().isEmpty() || !published.isValid())
                return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Validation);
            const QString publishedAt = published.toUTC().toString(Qt::ISODateWithMs);

            QString firstSeenAt;
            bool existed = false;
            QSqlQuery seen(m_database);
            seen.prepare(QStringLiteral("SELECT first_seen_at FROM favorite_update_seen_items WHERE source=? AND source_id=? AND item_id=?"));
            seen.addBindValue(source.source);
            seen.addBindValue(source.sourceId);
            seen.addBindValue(item.itemId);
            if (!seen.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(seen));
            if (seen.next()) {
                existed = true;
                firstSeenAt = seen.value(0).toString();
            } else if (!source.sourceHasSeenItems && publishedAt <= checkedAt) {
                firstSeenAt = checkedAt;
            } else {
                firstSeenAt = scanAt;
            }

            QSqlQuery saveSeen(m_database);
            saveSeen.prepare(QStringLiteral(
                "INSERT INTO favorite_update_seen_items(source,source_id,item_id,published_at,first_seen_at) "
                "VALUES(?,?,?,?,?) ON CONFLICT(source,source_id,item_id) DO UPDATE SET "
                "published_at=excluded.published_at,updated_at=CURRENT_TIMESTAMP"));
            saveSeen.addBindValue(item.source);
            saveSeen.addBindValue(item.sourceId);
            saveSeen.addBindValue(item.itemId);
            saveSeen.addBindValue(publishedAt);
            saveSeen.addBindValue(firstSeenAt.isEmpty() ? scanAt : firstSeenAt);
            if (!saveSeen.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(saveSeen));

            const QString firstSeenAtUtc = parseTimestamp(firstSeenAt.isEmpty() ? scanAt : firstSeenAt)
                .toUTC().toString(Qt::ISODateWithMs);
            const bool inWindow = !existed && firstSeenAtUtc > windowStart && firstSeenAtUtc <= scanAt;
            if (inWindow) {
                QSqlQuery saveNews(m_database);
                saveNews.prepare(QStringLiteral(
                    "INSERT INTO favorite_news_items(source,source_id,item_id,published_at,discovered_at,payload_json) "
                    "VALUES(?,?,?,?,?,?) ON CONFLICT(source,source_id,item_id) DO UPDATE SET "
                    "published_at=excluded.published_at,payload_json=excluded.payload_json,updated_at=CURRENT_TIMESTAMP"));
                saveNews.addBindValue(item.source);
                saveNews.addBindValue(item.sourceId);
                saveNews.addBindValue(item.itemId);
                saveNews.addBindValue(publishedAt);
                saveNews.addBindValue(scanAt);
                saveNews.addBindValue(item.payloadJson);
                if (!saveNews.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(saveNews));
                FavoriteNewsItem discovered = item;
                discovered.publishedAt = publishedAt;
                discovered.discoveredAt = scanAt;
                newlyDiscovered.push_back(std::move(discovered));
            } else {
                QSqlQuery updateNews(m_database);
                updateNews.prepare(QStringLiteral(
                    "UPDATE favorite_news_items SET published_at=?,payload_json=?,updated_at=CURRENT_TIMESTAMP "
                    "WHERE source=? AND source_id=? AND item_id=?"));
                updateNews.addBindValue(publishedAt);
                updateNews.addBindValue(item.payloadJson);
                updateNews.addBindValue(item.source);
                updateNews.addBindValue(item.sourceId);
                updateNews.addBindValue(item.itemId);
                if (!updateNews.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(updateNews));
            }
        }

        const auto checkpointError = upsertCheckpoint(FavoriteCheckpoint{
            source.source, source.sourceId, scanAt, scanAt, scanAt, {}});
        if (checkpointError != domain::ErrorCategory::None)
            return failure<QVector<FavoriteNewsItem>>(checkpointError);
    }

    QSqlQuery state(m_database);
    state.prepare(QStringLiteral("INSERT INTO favorite_news_state(id,scan_started_at,errors_json,updated_at) "
                                 "VALUES(1,?,?,CURRENT_TIMESTAMP) ON CONFLICT(id) DO UPDATE SET "
                                 "scan_started_at=excluded.scan_started_at,errors_json=excluded.errors_json,updated_at=CURRENT_TIMESTAMP"));
    state.addBindValue(scanAt);
    state.addBindValue(scan.errorsJson);
    if (!state.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(state));

    QString lastRefresh;
    QSqlQuery current(m_database);
    current.prepare(QStringLiteral("SELECT value FROM preferences WHERE key='favorite_updates.last_refresh_at'"));
    if (!current.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(current));
    if (current.next()) lastRefresh = current.value(0).toString();
    if (lastRefresh.isEmpty()) {
        QSqlQuery opened(m_database);
        opened.prepare(QStringLiteral("SELECT value FROM preferences WHERE key='favorite_updates.current_opened_at'"));
        if (!opened.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(opened));
        if (opened.next()) lastRefresh = opened.value(0).toString();
    }
    if (lastRefresh.isEmpty()) lastRefresh = scanAt;
    QSqlQuery previousRefresh(m_database);
    previousRefresh.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES('favorite_updates.previous_refresh_at',?) "
                                           "ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    previousRefresh.addBindValue(lastRefresh);
    if (!previousRefresh.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(previousRefresh));
    QSqlQuery saveRefresh(m_database);
    saveRefresh.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES('favorite_updates.last_refresh_at',?) "
                                       "ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    saveRefresh.addBindValue(scanAt);
    if (!saveRefresh.exec()) return failure<QVector<FavoriteNewsItem>>(queryFailure(saveRefresh));

    if (cancellationRequested && cancellationRequested())
        return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Cancelled);
    if (!transaction.commit()) return failure<QVector<FavoriteNewsItem>>(domain::ErrorCategory::Storage);
    RepositoryResult<QVector<FavoriteNewsItem>> result;
    result.value = std::move(newlyDiscovered);
    return result;
}

} // namespace something::storage
