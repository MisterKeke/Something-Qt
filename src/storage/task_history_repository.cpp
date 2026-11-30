#include "task_history_repository.h"
#include "repository_sql_helpers_p.h"
#include "task_history_repository_helpers_p.h"

#include <QDateTime>
#include <QJsonValue>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>
#include <QVariantList>

#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::failure;
using repository_detail::queryFailure;
using repository_detail::sqlContainsPattern;

namespace repository_detail {

domain::TaskHistoryValue historyValue(const QJsonValue &value)
{
    return domain::TaskHistoryValue::fromJsonValue(value);
}

void appendHistoryChange(QVector<domain::TaskHistoryChange> *changes,
                         QString field, domain::TaskHistoryValue previous,
                         domain::TaskHistoryValue current)
{
    changes->push_back({std::move(field), std::move(previous), std::move(current)});
}

bool insertTaskHistory(QSqlDatabase &database, qint64 taskId,
                       domain::TaskHistoryEventType type,
                       std::optional<qint64> taskRevision,
                       const QString &taskTitle,
                       const QVector<domain::TaskHistoryChange> &changes,
                       domain::AppError *error)
{
    if (changes.isEmpty()) return true;
    const auto diff = domain::serializeTaskHistoryDiff(changes);
    if (!diff) {
        *error = domain::AppError(domain::ErrorCategory::Internal);
        return false;
    }

    QSqlQuery query(database);
    query.prepare(QStringLiteral(
        "INSERT INTO task_history(task_id,event_type,occurred_at_utc,task_revision,task_title,"
        "serialization_version,changed_fields_json,previous_values_json,new_values_json) "
        "VALUES(?,?,?,?,?,?,?,?,?)"));
    query.addBindValue(taskId);
    query.addBindValue(domain::taskHistoryEventTypeName(type));
    query.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    query.addBindValue(taskRevision ? QVariant(*taskRevision) : QVariant());
    query.addBindValue(taskTitle);
    query.addBindValue(diff->version);
    query.addBindValue(diff->changedFieldsJson);
    query.addBindValue(diff->previousValuesJson);
    query.addBindValue(diff->newValuesJson);
    if (!query.exec()) {
        *error = domain::AppError(queryFailure(query));
        return false;
    }
    return true;
}

} // namespace repository_detail

TaskHistoryRepository::TaskHistoryRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<TaskHistoryPage> TaskHistoryRepository::forTask(
    qint64 taskId, std::optional<domain::TaskHistoryEventType> eventType,
    int pageSize, const TaskHistoryCursor &before) const
{
    if (taskId <= 0) return failure<TaskHistoryPage>(domain::ErrorCategory::Validation);
    return list(taskId, {}, eventType, pageSize, before);
}

RepositoryResult<TaskHistoryPage> TaskHistoryRepository::recent(
    QString taskTitleQuery, std::optional<domain::TaskHistoryEventType> eventType,
    int pageSize, const TaskHistoryCursor &before) const
{
    return list(std::nullopt, std::move(taskTitleQuery), eventType, pageSize, before);
}

RepositoryResult<TaskHistoryPage> TaskHistoryRepository::list(
    std::optional<qint64> taskId, QString taskTitleQuery,
    std::optional<domain::TaskHistoryEventType> eventType,
    int pageSize, const TaskHistoryCursor &before) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (pageSize < 1 || pageSize > 100 || !before.isValid()
        || taskTitleQuery.toUcs4().size() > 256
        || (before.hasValue()
            && (!QDateTime::fromString(before.occurredAtUtc, Qt::ISODateWithMs).isValid()
                || before.occurredAtUtc.size() > 64
                || !before.occurredAtUtc.endsWith(QLatin1Char('Z'))))) {
        return failure<TaskHistoryPage>(domain::ErrorCategory::Validation);
    }

    QString sql = QStringLiteral(
        "SELECT event_id,task_id,event_type,occurred_at_utc,task_revision,task_title,"
        "serialization_version,changed_fields_json,previous_values_json,new_values_json "
        "FROM task_history WHERE 1=1");
    QVariantList binds;
    if (taskId) {
        sql += QStringLiteral(" AND task_id=?");
        binds.push_back(*taskId);
    }
    if (!taskTitleQuery.trimmed().isEmpty()) {
        sql += QStringLiteral(" AND task_title COLLATE NOCASE LIKE ? ESCAPE '\\'");
        binds.push_back(sqlContainsPattern(taskTitleQuery.trimmed()));
    }
    if (eventType) {
        const QString typeName = domain::taskHistoryEventTypeName(*eventType);
        if (typeName.isEmpty()) return failure<TaskHistoryPage>(domain::ErrorCategory::Validation);
        sql += QStringLiteral(" AND event_type=?");
        binds.push_back(typeName);
    }
    if (before.hasValue()) {
        sql += QStringLiteral(
            " AND (occurred_at_utc<? OR (occurred_at_utc=? AND event_id<?))");
        binds << before.occurredAtUtc << before.occurredAtUtc << before.eventId;
    }
    sql += QStringLiteral(" ORDER BY occurred_at_utc DESC,event_id DESC LIMIT ?");
    binds.push_back(pageSize + 1);

    QSqlQuery query(m_database);
    query.prepare(sql);
    for (const QVariant &bind : binds) query.addBindValue(bind);
    if (!query.exec()) return failure<TaskHistoryPage>(queryFailure(query));

    RepositoryResult<TaskHistoryPage> result;
    int scanned = 0;
    while (query.next()) {
        if (scanned == pageSize) {
            result.value.hasMore = true;
            break;
        }
        ++scanned;
        const qint64 eventId = query.value(0).toLongLong();
        const qint64 taskIdValue = query.value(1).toLongLong();
        const QString occurredAtUtc = query.value(3).toString();
        if (eventId <= 0 || taskIdValue <= 0
            || !occurredAtUtc.endsWith(QLatin1Char('Z'))
            || !QDateTime::fromString(occurredAtUtc, Qt::ISODateWithMs).isValid()) {
            return failure<TaskHistoryPage>(domain::ErrorCategory::InvalidResponse);
        }
        result.value.nextCursor = {occurredAtUtc, eventId};

        const auto type = domain::taskHistoryEventTypeFromName(query.value(2).toString());
        const int version = query.value(6).toInt();
        const auto changes = domain::deserializeTaskHistoryDiff(
            version, query.value(7).toString(), query.value(8).toString(),
            query.value(9).toString());
        if (!type || !changes || changes->isEmpty()) {
            ++result.value.invalidEventsSkipped;
            continue;
        }

        domain::TaskHistoryEvent event;
        event.eventId = eventId;
        event.taskId = taskIdValue;
        event.type = *type;
        event.occurredAtUtc = occurredAtUtc;
        if (!query.isNull(4)) event.taskRevision = query.value(4).toLongLong();
        event.taskTitle = query.value(5).toString();
        event.serializationVersion = version;
        event.changes = *changes;
        result.value.events.push_back(std::move(event));
    }
    return result;
}

} // namespace something::storage
