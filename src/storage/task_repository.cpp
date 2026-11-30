#include "task_repository.h"
#include "repository_sql_helpers_p.h"
#include "repository_name_helpers_p.h"
#include "task_automation_repository.h"
#include "task_history_repository_helpers_p.h"

#include "../domain/task_rules.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QVariantList>

#include <algorithm>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::appendHistoryChange;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::historyValue;
using repository_detail::insertTaskHistory;
using repository_detail::normalizedName;
using repository_detail::nullableString;
using repository_detail::queryFailure;

namespace {

QString sqlLikePattern(QString value)
{
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    value.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    return QStringLiteral("%") + value.toCaseFolded() + QStringLiteral("%");
}

domain::TaskHistoryValue historyString(const QString &value, bool nullable)
{
    if (nullable && value.isEmpty()) return domain::TaskHistoryValue::null();
    return historyValue(QJsonValue(value));
}

QJsonArray taskTagsJson(const QStringList &tags)
{
    QJsonArray result;
    for (const QString &tag : tags) result.push_back(tag);
    return result;
}

QJsonArray taskSubtasksJson(const QVector<Subtask> &subtasks)
{
    QJsonArray result;
    for (const Subtask &subtask : subtasks) {
        result.push_back(QJsonObject{
            {QStringLiteral("id"), QString::number(subtask.id)},
            {QStringLiteral("title"), subtask.title},
            {QStringLiteral("completed"), subtask.completed},
            {QStringLiteral("position"), subtask.position},
        });
    }
    return result;
}

QJsonObject subtaskHistoryJson(const Subtask &subtask)
{
    return {{QStringLiteral("id"), QString::number(subtask.id)},
            {QStringLiteral("title"), subtask.title},
            {QStringLiteral("completed"), subtask.completed},
            {QStringLiteral("position"), subtask.position}};
}

QVector<domain::TaskHistoryChange> taskChanges(const Task &before, const Task &after)
{
    QVector<domain::TaskHistoryChange> changes;
    if (before.title != after.title)
        appendHistoryChange(&changes, QStringLiteral("title"), historyString(before.title, false),
                           historyString(after.title, false));
    if (before.description != after.description)
        appendHistoryChange(&changes, QStringLiteral("description"), historyString(before.description, false),
                           historyString(after.description, false));
    if (before.dueDate != after.dueDate)
        appendHistoryChange(&changes, QStringLiteral("dueDate"), historyString(before.dueDate, true),
                           historyString(after.dueDate, true));
    if (before.priority != after.priority)
        appendHistoryChange(&changes, QStringLiteral("priority"), historyString(before.priority, false),
                           historyString(after.priority, false));
    if (before.difficulty != after.difficulty)
        appendHistoryChange(&changes, QStringLiteral("difficulty"), historyString(before.difficulty, true),
                           historyString(after.difficulty, true));
    if (before.completed != after.completed)
        appendHistoryChange(&changes, QStringLiteral("completed"),
                           historyValue(QJsonValue(before.completed)),
                           historyValue(QJsonValue(after.completed)));
    if (before.tags != after.tags)
        appendHistoryChange(&changes, QStringLiteral("tags"), historyValue(taskTagsJson(before.tags)),
                           historyValue(taskTagsJson(after.tags)));
    if (taskSubtasksJson(before.subtasks) != taskSubtasksJson(after.subtasks))
        appendHistoryChange(&changes, QStringLiteral("subtasks"),
                           historyValue(taskSubtasksJson(before.subtasks)),
                           historyValue(taskSubtasksJson(after.subtasks)));
    return changes;
}

QVector<domain::TaskHistoryChange> taskCreatedChanges(const Task &task)
{
    QVector<domain::TaskHistoryChange> changes;
    changes.push_back({QStringLiteral("title"), domain::TaskHistoryValue::unset(),
                       historyString(task.title, false)});
    changes.push_back({QStringLiteral("description"), domain::TaskHistoryValue::unset(),
                       historyString(task.description, false)});
    changes.push_back({QStringLiteral("dueDate"), domain::TaskHistoryValue::unset(),
                       historyString(task.dueDate, true)});
    changes.push_back({QStringLiteral("priority"), domain::TaskHistoryValue::unset(),
                       historyString(task.priority, false)});
    changes.push_back({QStringLiteral("difficulty"), domain::TaskHistoryValue::unset(),
                       historyString(task.difficulty, true)});
    changes.push_back({QStringLiteral("completed"), domain::TaskHistoryValue::unset(),
                       historyValue(QJsonValue(task.completed))});
    changes.push_back({QStringLiteral("tags"), domain::TaskHistoryValue::unset(),
                       historyValue(taskTagsJson(task.tags))});
    changes.push_back({QStringLiteral("subtasks"), domain::TaskHistoryValue::unset(),
                       historyValue(taskSubtasksJson(task.subtasks))});
    return changes;
}

QVector<domain::TaskHistoryChange> taskDeletedChanges(const Task &task)
{
    QVector<domain::TaskHistoryChange> changes = taskCreatedChanges(task);
    for (auto &change : changes) {
        change.previous = std::move(change.current);
        change.current = domain::TaskHistoryValue::unset();
    }
    return changes;
}

domain::TaskHistoryEventType taskUpdateEventType(
    const Task &before, const Task &after,
    const QVector<domain::TaskHistoryChange> &changes)
{
    if (changes.size() == 1) {
        const QString &field = changes.front().field;
        if (field == QStringLiteral("title")) return domain::TaskHistoryEventType::TaskTitleChanged;
        if (field == QStringLiteral("description")) return domain::TaskHistoryEventType::DescriptionChanged;
        if (field == QStringLiteral("dueDate")) return domain::TaskHistoryEventType::DueDateChanged;
        if (field == QStringLiteral("priority")) return domain::TaskHistoryEventType::PriorityChanged;
        if (field == QStringLiteral("difficulty")) return domain::TaskHistoryEventType::DifficultyChanged;
        if (field == QStringLiteral("tags")) return domain::TaskHistoryEventType::TagsChanged;
        if (field == QStringLiteral("subtasks")) {
            QVector<const Subtask *> added;
            QVector<const Subtask *> removed;
            QVector<QPair<const Subtask *, const Subtask *>> modified;
            for (const Subtask &oldSubtask : before.subtasks) {
                const auto found = std::find_if(after.subtasks.cbegin(), after.subtasks.cend(),
                    [&oldSubtask](const Subtask &candidate) { return candidate.id == oldSubtask.id; });
                if (found == after.subtasks.cend()) {
                    removed.push_back(&oldSubtask);
                } else {
                    if (oldSubtask.title != found->title || oldSubtask.completed != found->completed)
                        modified.push_back({&oldSubtask, &*found});
                }
            }
            for (const Subtask &newSubtask : after.subtasks) {
                const auto found = std::find_if(before.subtasks.cbegin(), before.subtasks.cend(),
                    [&newSubtask](const Subtask &candidate) { return candidate.id == newSubtask.id; });
                if (found == before.subtasks.cend()) added.push_back(&newSubtask);
            }
            if (added.size() == 1 && removed.isEmpty() && modified.isEmpty())
                return domain::TaskHistoryEventType::SubtaskCreated;
            if (removed.size() == 1 && added.isEmpty() && modified.isEmpty())
                return domain::TaskHistoryEventType::SubtaskRemoved;
            if (added.isEmpty() && removed.isEmpty() && modified.size() == 1) {
                const Subtask *oldSubtask = modified.front().first;
                const Subtask *newSubtask = modified.front().second;
                if (oldSubtask->title == newSubtask->title
                    && oldSubtask->position == newSubtask->position
                    && oldSubtask->completed != newSubtask->completed) {
                    return newSubtask->completed
                        ? domain::TaskHistoryEventType::SubtaskCompleted
                        : domain::TaskHistoryEventType::SubtaskReopened;
                }
                return domain::TaskHistoryEventType::SubtaskUpdated;
            }
            if (added.isEmpty() && removed.isEmpty() && modified.isEmpty())
                return domain::TaskHistoryEventType::SubtaskUpdated;
        }
    }
    return domain::TaskHistoryEventType::TaskUpdated;
}

} // namespace

TaskRepository::TaskRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<Task> TaskRepository::get(qint64 id) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    return load(id);
}

RepositoryResult<Task> TaskRepository::load(qint64 id) const
{
    if (id <= 0) return failure<Task>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id,title,description,is_completed,created_at,updated_at,due_date,priority,difficulty,revision FROM tasks WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failure<Task>(queryFailure(query));
    if (!query.next()) return failure<Task>(domain::ErrorCategory::NotFound);

    Task task;
    task.id = query.value(0).toLongLong();
    task.title = query.value(1).toString();
    task.description = query.value(2).toString();
    task.completed = query.value(3).toBool();
    task.createdAt = query.value(4).toString();
    task.updatedAt = query.value(5).toString();
    task.dueDate = query.value(6).toString();
    task.priority = query.value(7).toString();
    task.difficulty = query.value(8).toString();
    task.revision = query.value(9).toLongLong();
    query.finish();

    QSqlQuery tags(m_database);
    tags.prepare(QStringLiteral("SELECT g.name FROM task_tags x JOIN tags g ON g.id=x.tag_id WHERE x.task_id=? ORDER BY g.name_normalized, g.id"));
    tags.addBindValue(id);
    if (!tags.exec()) return failure<Task>(queryFailure(tags));
    while (tags.next()) task.tags.push_back(tags.value(0).toString());

    QSqlQuery subtasks(m_database);
    subtasks.prepare(QStringLiteral("SELECT id,title,is_completed,position FROM task_subtasks WHERE task_id=? ORDER BY position,id"));
    subtasks.addBindValue(id);
    if (!subtasks.exec()) return failure<Task>(queryFailure(subtasks));
    while (subtasks.next()) {
        task.subtasks.push_back(Subtask{subtasks.value(0).toLongLong(), subtasks.value(1).toString(),
                                        subtasks.value(2).toBool(), subtasks.value(3).toInt()});
    }
    const auto automation = TaskAutomationRepository(m_database).getForTask(id);
    if (!automation.succeeded()) return failure<Task>(automation.error.category());
    task.automation = automation.value;
    RepositoryResult<Task> result;
    result.value = std::move(task);
    return result;
}

RepositoryResult<QVector<Task>> TaskRepository::list(const TaskFilter &requested) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    TaskFilter filter = requested;
    if (domain::normalizeTaskFilter(filter).isError()) {
        return failure<QVector<Task>>(domain::ErrorCategory::Validation);
    }
    static const QMap<QString, QString> orderExpressions{
        {QStringLiteral("created_at"), QStringLiteral("created_at %1")},
        {QStringLiteral("updated_at"), QStringLiteral("updated_at %1")},
        {QStringLiteral("due_date"), QStringLiteral("CASE WHEN due_date IS NULL THEN 1 ELSE 0 END %1, due_date %1")},
        {QStringLiteral("priority"), QStringLiteral("CASE priority WHEN 'high' THEN 0 WHEN 'medium' THEN 1 WHEN 'low' THEN 2 ELSE 3 END %1")},
        {QStringLiteral("title"), QStringLiteral("title COLLATE NOCASE %1")},
        {QStringLiteral("id"), QStringLiteral("id %1")},
    };

    QString sql = QStringLiteral("SELECT id FROM tasks WHERE 1=1");
    QVariantList binds;
    if (filter.completion == QStringLiteral("complete")) sql += QStringLiteral(" AND is_completed=1");
    if (filter.completion == QStringLiteral("incomplete")) sql += QStringLiteral(" AND is_completed=0");
    if (!filter.priority.isEmpty()) { sql += QStringLiteral(" AND priority=?"); binds << filter.priority; }
    if (filter.difficulty == QStringLiteral("unset")) sql += QStringLiteral(" AND (difficulty IS NULL OR difficulty='')");
    else if (!filter.difficulty.isEmpty()) { sql += QStringLiteral(" AND difficulty=?"); binds << filter.difficulty; }
    if (!filter.query.isEmpty()) {
        sql += QStringLiteral(" AND (lower(title) LIKE ? ESCAPE '\\' OR lower(description) LIKE ? ESCAPE '\\' "
                              "OR EXISTS (SELECT 1 FROM task_tags x JOIN tags g ON g.id=x.tag_id "
                              "WHERE x.task_id=tasks.id AND g.name_normalized LIKE ? ESCAPE '\\') "
                              "OR EXISTS (SELECT 1 FROM task_subtasks s WHERE s.task_id=tasks.id "
                              "AND lower(s.title) LIKE ? ESCAPE '\\'))");
        binds << sqlLikePattern(filter.query) << sqlLikePattern(filter.query)
              << sqlLikePattern(filter.query) << sqlLikePattern(filter.query);
    }
    for (const QString &tag : filter.tags) {
        sql += QStringLiteral(" AND EXISTS (SELECT 1 FROM task_tags tx JOIN tags tg ON tg.id=tx.tag_id "
                              "WHERE tx.task_id=tasks.id AND tg.name_normalized=?)");
        binds << tag.toCaseFolded();
    }
    if (!filter.dueDate.isEmpty()) { sql += QStringLiteral(" AND due_date=?"); binds << filter.dueDate; }
    if (!filter.dueFrom.isEmpty()) { sql += QStringLiteral(" AND due_date>=?"); binds << filter.dueFrom; }
    if (!filter.dueTo.isEmpty()) { sql += QStringLiteral(" AND due_date<=?"); binds << filter.dueTo; }
    if (filter.overdue) sql += QStringLiteral(" AND due_date<date('now','localtime') AND is_completed=0");
    if (filter.undated) sql += QStringLiteral(" AND due_date IS NULL");
    sql += QStringLiteral(" ORDER BY %1, id %2 LIMIT ? OFFSET ?")
               .arg(orderExpressions.value(filter.sort).arg(filter.direction), filter.direction);
    binds << filter.limit << filter.offset;

    QSqlQuery query(m_database);
    query.prepare(sql);
    for (const auto &bind : binds) query.addBindValue(bind);
    if (!query.exec()) return failure<QVector<Task>>(queryFailure(query));
    QVector<qint64> ids;
    while (query.next()) ids.push_back(query.value(0).toLongLong());
    query.finish();

    RepositoryResult<QVector<Task>> result;
    result.value.reserve(ids.size());
    for (qint64 id : ids) {
        const auto item = load(id);
        if (!item.succeeded()) return failure<QVector<Task>>(item.error.category());
        result.value.push_back(item.value);
    }
    return result;
}

RepositoryResult<QVector<OverdueAutomationTask>> TaskRepository::overdueForAutomation(
    const QString &afterDueDate, qint64 afterId, int limit) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (limit < 1 || limit > OverdueAutomationBatchSize
        || (afterDueDate.isEmpty() ? afterId != 0 : afterId <= 0))
        return failure<QVector<OverdueAutomationTask>>(domain::ErrorCategory::Validation);

    const bool hasCursor = !afterDueDate.isEmpty();
    QSqlQuery query(m_database);
    // Limit tasks before expanding their tags so no page can split a task's tags.
    query.prepare(QStringLiteral(
        "WITH overdue AS (SELECT id,title,due_date,priority FROM tasks "
        "WHERE is_completed=0 AND due_date<date('now','localtime')")
        + (hasCursor ? QStringLiteral(" AND (due_date,id)>(?,?)") : QString{})
        + QStringLiteral(
        " ORDER BY due_date,id LIMIT ?) "
        "SELECT o.id,o.title,o.due_date,o.priority,g.name FROM overdue o "
        "LEFT JOIN task_tags x ON x.task_id=o.id LEFT JOIN tags g ON g.id=x.tag_id "
        "ORDER BY o.due_date,o.id,g.name_normalized,g.id"));
    if (hasCursor) {
        query.addBindValue(afterDueDate);
        query.addBindValue(afterId);
    }
    query.addBindValue(limit);
    if (!query.exec()) return failure<QVector<OverdueAutomationTask>>(queryFailure(query));

    RepositoryResult<QVector<OverdueAutomationTask>> result;
    while (query.next()) {
        const qint64 id = query.value(0).toLongLong();
        if (result.value.isEmpty() || result.value.back().id != id)
            result.value.push_back({id, query.value(1).toString(), query.value(2).toString(),
                                    query.value(3).toString(), {}});
        if (!query.isNull(4)) result.value.back().tags.push_back(query.value(4).toString());
    }
    if (query.lastError().isValid())
        return failure<QVector<OverdueAutomationTask>>(queryFailure(query));
    return result;
}

bool TaskRepository::replaceTags(qint64 taskId, const QStringList &tags, domain::AppError *error)
{
    QSqlQuery removeLinks(m_database);
    removeLinks.prepare(QStringLiteral("DELETE FROM task_tags WHERE task_id=?"));
    removeLinks.addBindValue(taskId);
    if (!removeLinks.exec()) { *error = domain::AppError(queryFailure(removeLinks)); return false; }
    for (const QString &tag : tags) {
        const QString normalized = normalizedName(tag);
        QSqlQuery insert(m_database);
        insert.prepare(QStringLiteral("INSERT INTO tags(name,name_normalized) VALUES(?,?) ON CONFLICT(name_normalized) DO NOTHING"));
        insert.addBindValue(tag.trimmed());
        insert.addBindValue(normalized);
        if (!insert.exec()) { *error = domain::AppError(queryFailure(insert)); return false; }
        QSqlQuery link(m_database);
        link.prepare(QStringLiteral("INSERT INTO task_tags(task_id,tag_id) SELECT ?,id FROM tags WHERE name_normalized=?"));
        link.addBindValue(taskId);
        link.addBindValue(normalized);
        if (!link.exec()) { *error = domain::AppError(queryFailure(link)); return false; }
    }
    QSqlQuery prune(m_database);
    if (!prune.exec(QStringLiteral("DELETE FROM tags WHERE NOT EXISTS (SELECT 1 FROM task_tags WHERE task_tags.tag_id=tags.id)"))) {
        *error = domain::AppError(queryFailure(prune)); return false;
    }
    return true;
}

bool TaskRepository::replaceSubtasks(qint64 taskId, const QVector<SubtaskInput> &subtasks,
                                     domain::AppError *error)
{
    QSet<qint64> retained;
    for (int position = 0; position < subtasks.size(); ++position) {
        const auto &subtask = subtasks[position];
        QSqlQuery query(m_database);
        if (subtask.id == 0) {
            query.prepare(QStringLiteral("INSERT INTO task_subtasks(task_id,title,is_completed,position) VALUES(?,?,?,?)"));
            query.addBindValue(taskId);
            query.addBindValue(subtask.title.trimmed());
            query.addBindValue(subtask.completed);
            query.addBindValue(position);
        } else {
            query.prepare(QStringLiteral("UPDATE task_subtasks SET title=?,is_completed=?,position=? WHERE task_id=? AND id=?"));
            query.addBindValue(subtask.title.trimmed());
            query.addBindValue(subtask.completed);
            query.addBindValue(position);
            query.addBindValue(taskId);
            query.addBindValue(subtask.id);
        }
        if (!query.exec()) { *error = domain::AppError(queryFailure(query)); return false; }
        if (subtask.id > 0 && query.numRowsAffected() != 1) { *error = domain::AppError(domain::ErrorCategory::Conflict); return false; }
        if (subtask.id > 0) retained.insert(subtask.id);
        else retained.insert(query.lastInsertId().toLongLong());
    }
    QSqlQuery existing(m_database);
    existing.prepare(QStringLiteral("SELECT id FROM task_subtasks WHERE task_id=?"));
    existing.addBindValue(taskId);
    if (!existing.exec()) { *error = domain::AppError(queryFailure(existing)); return false; }
    QVector<qint64> removeIds;
    while (existing.next()) {
        const qint64 id = existing.value(0).toLongLong();
        if (!retained.contains(id)) removeIds.push_back(id);
    }
    existing.finish();
    for (qint64 id : removeIds) {
        QSqlQuery remove(m_database);
        remove.prepare(QStringLiteral("DELETE FROM task_subtasks WHERE task_id=? AND id=?"));
        remove.addBindValue(taskId);
        remove.addBindValue(id);
        if (!remove.exec()) { *error = domain::AppError(queryFailure(remove)); return false; }
    }
    return true;
}

RepositoryResult<Task> TaskRepository::create(const TaskInput &requested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    TaskInput input = requested;
    if (!input.difficulty) input.difficulty = QString{};
    if (domain::normalizeTaskInput(input).isError()) return failure<Task>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<Task>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO tasks(title,description,due_date,priority,difficulty,revision) VALUES(?,?,?,?,?,1)"));
    query.addBindValue(input.title);
    query.addBindValue(input.description);
    query.addBindValue(nullableString(input.dueDate));
    query.addBindValue(input.priority);
    query.addBindValue(nullableString(input.difficulty.value_or(QString{})));
    if (!query.exec()) return failure<Task>(queryFailure(query));
    const qint64 id = query.lastInsertId().toLongLong();
    domain::AppError error;
    if (input.tags && !replaceTags(id, *input.tags, &error)) return failure<Task>(error.category());
    if (input.subtasks && !replaceSubtasks(id, *input.subtasks, &error)) return failure<Task>(error.category());
    if (input.automation && input.automation->configured) {
        const auto savedAutomation = TaskAutomationRepository(m_database).saveForTask(id, *input.automation);
        if (!savedAutomation.succeeded()) return failure<Task>(savedAutomation.error.category());
    }
    const auto created = load(id);
    if (!created.succeeded()) return failure<Task>(created.error.category());
    if (!insertTaskHistory(m_database, id, domain::TaskHistoryEventType::TaskCreated,
                           created.value.revision, created.value.title,
                           taskCreatedChanges(created.value), &error)) {
        return failure<Task>(error.category());
    }
    if (!transaction.commit()) return failure<Task>(domain::ErrorCategory::Storage);
    return created;
}

RepositoryResult<Task> TaskRepository::update(qint64 id, qint64 expectedRevision, const TaskInput &requested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (id <= 0 || expectedRevision <= 0) return failure<Task>(domain::ErrorCategory::Validation);
    TaskInput input = requested;
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<Task>(domain::ErrorCategory::Storage);
    const auto current = load(id);
    if (!current.succeeded()) return failure<Task>(current.error.category());
    if (current.value.revision != expectedRevision) return failure<Task>(domain::ErrorCategory::Conflict);
    if (!input.difficulty) input.difficulty = current.value.difficulty;
    if (domain::normalizeTaskInput(input).isError()) return failure<Task>(domain::ErrorCategory::Validation);
    if (input.difficulty.value_or(QString{}) != QStringLiteral("hard") && !current.value.subtasks.isEmpty()
        && (!input.subtasks || !input.subtasks->isEmpty())) {
        return failure<Task>(domain::ErrorCategory::Validation);
    }
    QSqlQuery updateQuery(m_database);
    updateQuery.prepare(QStringLiteral("UPDATE tasks SET title=?,description=?,due_date=?,priority=?,difficulty=?,revision=revision+1,updated_at=CURRENT_TIMESTAMP WHERE id=? AND revision=?"));
    updateQuery.addBindValue(input.title);
    updateQuery.addBindValue(input.description);
    updateQuery.addBindValue(nullableString(input.dueDate));
    updateQuery.addBindValue(input.priority);
    updateQuery.addBindValue(nullableString(input.difficulty.value_or(QString{})));
    updateQuery.addBindValue(id);
    updateQuery.addBindValue(expectedRevision);
    if (!updateQuery.exec()) return failure<Task>(queryFailure(updateQuery));
    if (updateQuery.numRowsAffected() != 1) return failure<Task>(domain::ErrorCategory::Conflict);
    domain::AppError error;
    if (input.tags && !replaceTags(id, *input.tags, &error)) return failure<Task>(error.category());
    if (input.subtasks && !replaceSubtasks(id, *input.subtasks, &error)) return failure<Task>(error.category());
    if (input.automation) {
        TaskAutomationRepository automations(m_database);
        if (input.automation->configured) {
            const auto savedAutomation = automations.saveForTask(id, *input.automation);
            if (!savedAutomation.succeeded()) return failure<Task>(savedAutomation.error.category());
        } else {
            const auto removedAutomation = automations.removeForTask(id);
            if (!removedAutomation.succeeded()) return failure<Task>(removedAutomation.error.category());
        }
    }
    const auto updated = load(id);
    if (!updated.succeeded()) return failure<Task>(updated.error.category());
    const auto changes = taskChanges(current.value, updated.value);
    if (!changes.isEmpty()
        && !insertTaskHistory(m_database, id,
                              taskUpdateEventType(current.value, updated.value, changes),
                              updated.value.revision, updated.value.title, changes, &error)) {
        return failure<Task>(error.category());
    }
    if (!transaction.commit()) return failure<Task>(domain::ErrorCategory::Storage);
    return updated;
}

RepositoryResult<Task> TaskRepository::setCompleted(qint64 id, qint64 expectedRevision, bool completed)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (id <= 0 || expectedRevision <= 0) return failure<Task>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<Task>(domain::ErrorCategory::Storage);
    const auto current = load(id);
    if (!current.succeeded()) return failure<Task>(current.error.category());
    if (current.value.revision != expectedRevision) return failure<Task>(domain::ErrorCategory::Conflict);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE tasks SET is_completed=?,revision=revision+1,updated_at=CURRENT_TIMESTAMP WHERE id=? AND revision=?"));
    query.addBindValue(completed);
    query.addBindValue(id);
    query.addBindValue(expectedRevision);
    if (!query.exec()) return failure<Task>(queryFailure(query));
    if (query.numRowsAffected() != 1) return failure<Task>(domain::ErrorCategory::Conflict);
    const auto updated = load(id);
    if (!updated.succeeded()) return failure<Task>(updated.error.category());
    if (current.value.completed != completed) {
        const QVector<domain::TaskHistoryChange> changes{{
            QStringLiteral("completed"), historyValue(QJsonValue(current.value.completed)),
            historyValue(QJsonValue(completed))}};
        const auto type = completed ? domain::TaskHistoryEventType::TaskCompleted
                                    : domain::TaskHistoryEventType::TaskReopened;
        domain::AppError error;
        if (!insertTaskHistory(m_database, id, type, updated.value.revision,
                               updated.value.title, changes, &error)) {
            return failure<Task>(error.category());
        }
    }
    if (!transaction.commit()) return failure<Task>(domain::ErrorCategory::Storage);
    RepositoryResult<Task> result;
    result.value = updated.value;
    result.value.previousCompleted = current.value.completed;
    return result;
}

RepositoryResult<Task> TaskRepository::setSubtaskCompleted(qint64 id, qint64 subtaskId,
                                                            qint64 expectedRevision, bool completed)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (id <= 0 || subtaskId <= 0 || expectedRevision <= 0) return failure<Task>(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<Task>(domain::ErrorCategory::Storage);
    const auto task = load(id);
    if (!task.succeeded()) return failure<Task>(task.error.category());
    if (task.value.revision != expectedRevision) return failure<Task>(domain::ErrorCategory::Conflict);
    if (task.value.difficulty != QStringLiteral("hard")) return failure<Task>(domain::ErrorCategory::Validation);
    const Subtask *previousSubtask = nullptr;
    for (const Subtask &candidate : task.value.subtasks) {
        if (candidate.id == subtaskId) {
            previousSubtask = &candidate;
            break;
        }
    }
    QSqlQuery subtask(m_database);
    subtask.prepare(QStringLiteral("UPDATE task_subtasks SET is_completed=? WHERE task_id=? AND id=?"));
    subtask.addBindValue(completed);
    subtask.addBindValue(id);
    subtask.addBindValue(subtaskId);
    if (!subtask.exec()) return failure<Task>(queryFailure(subtask));
    if (subtask.numRowsAffected() != 1) return failure<Task>(domain::ErrorCategory::NotFound);
    QSqlQuery parent(m_database);
    parent.prepare(QStringLiteral("UPDATE tasks SET revision=revision+1,updated_at=CURRENT_TIMESTAMP WHERE id=? AND revision=?"));
    parent.addBindValue(id);
    parent.addBindValue(expectedRevision);
    if (!parent.exec()) return failure<Task>(queryFailure(parent));
    if (parent.numRowsAffected() != 1) return failure<Task>(domain::ErrorCategory::Conflict);
    const auto updated = load(id);
    if (!updated.succeeded()) return failure<Task>(updated.error.category());
    if (previousSubtask && previousSubtask->completed != completed) {
        const QString field = QStringLiteral("subtasks.%1").arg(subtaskId);
        Subtask updatedSubtask = *previousSubtask;
        updatedSubtask.completed = completed;
        const QVector<domain::TaskHistoryChange> changes{{
            field, historyValue(subtaskHistoryJson(*previousSubtask)),
            historyValue(subtaskHistoryJson(updatedSubtask))}};
        const auto type = completed ? domain::TaskHistoryEventType::SubtaskCompleted
                                    : domain::TaskHistoryEventType::SubtaskReopened;
        domain::AppError error;
        if (!insertTaskHistory(m_database, id, type, updated.value.revision,
                               updated.value.title, changes, &error)) {
            return failure<Task>(error.category());
        }
    }
    if (!transaction.commit()) return failure<Task>(domain::ErrorCategory::Storage);
    return updated;
}

RepositoryResult<void> TaskRepository::remove(qint64 id, qint64 expectedRevision)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (id <= 0 || expectedRevision <= 0) return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    const auto task = load(id);
    if (!task.succeeded()) return failureVoid(task.error.category());
    if (task.value.revision != expectedRevision) return failureVoid(domain::ErrorCategory::Conflict);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM tasks WHERE id=? AND revision=?"));
    query.addBindValue(id);
    query.addBindValue(expectedRevision);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::Conflict);
    domain::AppError error;
    if (!insertTaskHistory(m_database, id, domain::TaskHistoryEventType::TaskDeleted,
                           task.value.revision, task.value.title,
                           taskDeletedChanges(task.value), &error)) {
        return failureVoid(error.category());
    }
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

} // namespace something::storage
