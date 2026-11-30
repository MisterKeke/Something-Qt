#include "scheduling_repository.h"
#include "repository_sql_helpers_p.h"
#include "task_history_repository_helpers_p.h"

#include <QDate>
#include <QHash>
#include <QJsonValue>
#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QTime>
#include <QVariant>

#include <functional>
#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::appendHistoryChange;
using repository_detail::failure;
using repository_detail::historyValue;
using repository_detail::insertTaskHistory;
using repository_detail::nullableString;
using repository_detail::queryFailure;

namespace {

bool taskHistoryTableExists(QSqlDatabase &database, bool *exists,
                            domain::AppError *error)
{
    QSqlQuery query(database);
    if (!query.exec(QStringLiteral(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='task_history'"))) {
        *error = domain::AppError(queryFailure(query));
        return false;
    }
    *exists = query.next();
    return true;
}

QVector<domain::TaskHistoryChange> taskScheduleHistoryChanges(
    const TaskSchedule &before, const TaskSchedule &after)
{
    QVector<domain::TaskHistoryChange> changes;
    if (before.plannedDate != after.plannedDate) {
        const domain::TaskHistoryValue oldValue = before.plannedDate
            ? historyValue(QJsonValue(before.plannedDate->toString(Qt::ISODate)))
            : domain::TaskHistoryValue::null();
        const domain::TaskHistoryValue newValue = after.plannedDate
            ? historyValue(QJsonValue(after.plannedDate->toString(Qt::ISODate)))
            : domain::TaskHistoryValue::null();
        appendHistoryChange(&changes, QStringLiteral("plannedDate"),
                            oldValue, newValue);
    }
    if (before.plannedStartTime != after.plannedStartTime) {
        const domain::TaskHistoryValue oldValue = before.plannedStartTime
            ? historyValue(QJsonValue(before.plannedStartTime->toString(QStringLiteral("HH:mm"))))
            : domain::TaskHistoryValue::null();
        const domain::TaskHistoryValue newValue = after.plannedStartTime
            ? historyValue(QJsonValue(after.plannedStartTime->toString(QStringLiteral("HH:mm"))))
            : domain::TaskHistoryValue::null();
        appendHistoryChange(&changes, QStringLiteral("plannedStartTime"),
                            oldValue, newValue);
    }
    if (before.estimatedDurationMinutes != after.estimatedDurationMinutes) {
        const domain::TaskHistoryValue oldValue = before.estimatedDurationMinutes
            ? historyValue(QJsonValue(*before.estimatedDurationMinutes))
            : domain::TaskHistoryValue::null();
        const domain::TaskHistoryValue newValue = after.estimatedDurationMinutes
            ? historyValue(QJsonValue(*after.estimatedDurationMinutes))
            : domain::TaskHistoryValue::null();
        appendHistoryChange(&changes, QStringLiteral("estimatedDurationMinutes"),
                            oldValue, newValue);
    }
    return changes;
}

bool sameScheduleValues(const TaskSchedule &left, const TaskSchedule &right)
{
    return left.taskId == right.taskId
        && left.plannedDate == right.plannedDate
        && left.plannedStartTime == right.plannedStartTime
        && left.estimatedDurationMinutes == right.estimatedDurationMinutes;
}

RepositoryResult<TaskSchedule> taskScheduleFromQuery(const QSqlQuery &query,
                                                      int firstColumn,
                                                      bool scheduleRowExists)
{
    TaskSchedule schedule;
    schedule.taskId = query.value(firstColumn).toLongLong();
    if (!scheduleRowExists) return {schedule, {}};

    if (!query.value(firstColumn + 1).isNull()) {
        const QString value = query.value(firstColumn + 1).toString();
        const QDate date = QDate::fromString(value, Qt::ISODate);
        if (!date.isValid() || date.toString(Qt::ISODate) != value)
            return failure<TaskSchedule>(domain::ErrorCategory::Storage);
        schedule.plannedDate = date;
    }
    if (!query.value(firstColumn + 2).isNull()) {
        const QString value = query.value(firstColumn + 2).toString();
        const QTime time = QTime::fromString(value, QStringLiteral("HH:mm"));
        if (!time.isValid() || time.toString(QStringLiteral("HH:mm")) != value)
            return failure<TaskSchedule>(domain::ErrorCategory::Storage);
        schedule.plannedStartTime = time;
    }
    if (!query.value(firstColumn + 3).isNull()) {
        bool durationOk = false;
        const int duration = query.value(firstColumn + 3).toInt(&durationOk);
        if (!durationOk) return failure<TaskSchedule>(domain::ErrorCategory::Storage);
        schedule.estimatedDurationMinutes = duration;
    }
    bool revisionOk = false;
    schedule.revision = query.value(firstColumn + 4).toLongLong(&revisionOk);
    if (!revisionOk) return failure<TaskSchedule>(domain::ErrorCategory::Storage);
    schedule.updatedAt = query.value(firstColumn + 5).toString();
    if (domain::normalizeTaskSchedule(schedule).isError())
        return failure<TaskSchedule>(domain::ErrorCategory::Storage);
    return {std::move(schedule), {}};
}

int workingDaysMask(const QVector<int> &workingDays)
{
    int mask = 0;
    for (const int day : workingDays) mask |= 1 << (day - 1);
    return mask;
}

RepositoryResult<SchedulingPreferences> schedulingPreferencesFromQuery(const QSqlQuery &query)
{
    bool maskOk = false;
    const int mask = query.value(0).toInt(&maskOk);
    if (!maskOk || mask < 0 || mask > 127)
        return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);

    SchedulingPreferences preferences;
    preferences.preferredWorkingDays.clear();
    for (int day = 1; day <= 7; ++day) {
        if ((mask & (1 << (day - 1))) != 0) preferences.preferredWorkingDays.push_back(day);
    }

    const QString start = query.value(1).toString();
    const QString end = query.value(2).toString();
    preferences.workdayStart = QTime::fromString(start, QStringLiteral("HH:mm"));
    preferences.workdayEnd = QTime::fromString(end, QStringLiteral("HH:mm"));
    if (!preferences.workdayStart.isValid() || !preferences.workdayEnd.isValid()
        || preferences.workdayStart.toString(QStringLiteral("HH:mm")) != start
        || preferences.workdayEnd.toString(QStringLiteral("HH:mm")) != end) {
        return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    }
    bool maximumOk = false;
    bool defaultDurationOk = false;
    bool revisionOk = false;
    preferences.maximumPlannedWorkMinutesPerDay = query.value(3).toInt(&maximumOk);
    preferences.defaultEstimatedDurationMinutes = query.value(4).toInt(&defaultDurationOk);
    if (!maximumOk || !defaultDurationOk)
        return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    if (!query.value(5).isNull()) {
        bool breakOk = false;
        const int breakMinutes = query.value(5).toInt(&breakOk);
        if (!breakOk) return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
        preferences.breakBetweenWorkBlocksMinutes = breakMinutes;
    } else {
        preferences.breakBetweenWorkBlocksMinutes.reset();
    }
    preferences.revision = query.value(6).toLongLong(&revisionOk);
    if (!revisionOk) return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    preferences.updatedAt = query.value(7).toString();
    if (domain::normalizeSchedulingPreferences(preferences).isError())
        return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    return {std::move(preferences), {}};
}

} // namespace

SchedulingRepository::SchedulingRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<TaskSchedule> SchedulingRepository::taskSchedule(qint64 taskId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (taskId <= 0) return failure<TaskSchedule>(domain::ErrorCategory::Validation);
    return loadTaskSchedule(taskId);
}

RepositoryResult<TaskSchedule> SchedulingRepository::loadTaskSchedule(qint64 taskId) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT t.id,s.planned_date,s.planned_start_time,s.estimated_duration_minutes,"
        "s.revision,s.updated_at FROM tasks t LEFT JOIN task_schedules s ON s.task_id=t.id "
        "WHERE t.id=?"));
    query.addBindValue(taskId);
    if (!query.exec()) return failure<TaskSchedule>(queryFailure(query));
    if (!query.next()) return failure<TaskSchedule>(domain::ErrorCategory::NotFound);
    return taskScheduleFromQuery(query, 0, !query.value(4).isNull());
}

RepositoryResult<QVector<TaskSchedule>> SchedulingRepository::taskSchedules() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT task_id,planned_date,planned_start_time,estimated_duration_minutes,"
            "revision,updated_at FROM task_schedules ORDER BY task_id"))) {
        return failure<QVector<TaskSchedule>>(queryFailure(query));
    }
    RepositoryResult<QVector<TaskSchedule>> result;
    while (query.next()) {
        auto schedule = taskScheduleFromQuery(query, 0, true);
        if (!schedule.succeeded()) return failure<QVector<TaskSchedule>>(schedule.error.category());
        result.value.push_back(std::move(schedule.value));
    }
    return result;
}

RepositoryResult<TaskSchedule> SchedulingRepository::setTaskSchedule(
    const TaskSchedule &requested, qint64 expectedRevision)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    TaskSchedule schedule = requested;
    if (expectedRevision < 0 || schedule.revision != expectedRevision
        || domain::normalizeTaskSchedule(schedule).isError())
        return failure<TaskSchedule>(domain::ErrorCategory::Validation);

    Transaction transaction(m_database);
    if (!transaction.active()) return failure<TaskSchedule>(domain::ErrorCategory::Storage);
    const auto current = loadTaskSchedule(schedule.taskId);
    if (!current.succeeded()) return failure<TaskSchedule>(current.error.category());
    if (current.value.revision != expectedRevision)
        return failure<TaskSchedule>(domain::ErrorCategory::Conflict);

    const QString plannedDate = schedule.plannedDate
        ? schedule.plannedDate->toString(Qt::ISODate) : QString{};
    const QString plannedStart = schedule.plannedStartTime
        ? schedule.plannedStartTime->toString(QStringLiteral("HH:mm")) : QString{};
    QSqlQuery query(m_database);
    if (expectedRevision == 0) {
        query.prepare(QStringLiteral(
            "INSERT INTO task_schedules(task_id,planned_date,planned_start_time,"
            "estimated_duration_minutes,revision) VALUES(?,?,?,?,1)"));
        query.addBindValue(schedule.taskId);
        query.addBindValue(nullableString(plannedDate));
        query.addBindValue(nullableString(plannedStart));
        query.addBindValue(schedule.estimatedDurationMinutes
                               ? QVariant(*schedule.estimatedDurationMinutes) : QVariant{});
    } else {
        query.prepare(QStringLiteral(
            "UPDATE task_schedules SET planned_date=?,planned_start_time=?,"
            "estimated_duration_minutes=?,revision=revision+1,updated_at=CURRENT_TIMESTAMP "
            "WHERE task_id=? AND revision=?"));
        query.addBindValue(nullableString(plannedDate));
        query.addBindValue(nullableString(plannedStart));
        query.addBindValue(schedule.estimatedDurationMinutes
                               ? QVariant(*schedule.estimatedDurationMinutes) : QVariant{});
        query.addBindValue(schedule.taskId);
        query.addBindValue(expectedRevision);
    }
    if (!query.exec()) return failure<TaskSchedule>(queryFailure(query));
    if (query.numRowsAffected() != 1) return failure<TaskSchedule>(domain::ErrorCategory::Conflict);

    auto saved = loadTaskSchedule(schedule.taskId);
    if (!saved.succeeded()) return saved;
    if (!transaction.commit()) return failure<TaskSchedule>(domain::ErrorCategory::Storage);
    return saved;
}

RepositoryResult<TaskScheduleBatchResult> SchedulingRepository::applyTaskSchedules(
    const QVector<TaskScheduleProposal> &proposals,
    const QVector<TaskScheduleSnapshot> &taskSnapshot,
    qint64 expectedPreferencesRevision,
    const std::function<bool()> &cancelled)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (proposals.isEmpty() || taskSnapshot.isEmpty() || expectedPreferencesRevision <= 0)
        return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Validation);

    QHash<qint64, TaskScheduleSnapshot> expectedTasks;
    expectedTasks.reserve(taskSnapshot.size());
    for (const TaskScheduleSnapshot &snapshot : taskSnapshot) {
        if (snapshot.taskId <= 0 || snapshot.taskRevision <= 0 || snapshot.scheduleRevision < 0
            || expectedTasks.contains(snapshot.taskId)) {
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Validation);
        }
        expectedTasks.insert(snapshot.taskId, snapshot);
    }

    QSet<qint64> seenTaskIds;
    for (const TaskScheduleProposal &proposal : proposals) {
        TaskSchedule schedule = proposal.schedule;
        const auto expectedTask = expectedTasks.constFind(schedule.taskId);
        if (proposal.expectedTaskRevision <= 0 || !schedule.plannedDate
            || schedule.revision < 0 || seenTaskIds.contains(schedule.taskId)
            || expectedTask == expectedTasks.cend()
            || expectedTask->taskRevision != proposal.expectedTaskRevision
            || expectedTask->scheduleRevision != schedule.revision
            || domain::normalizeTaskSchedule(schedule).isError()) {
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Validation);
        }
        seenTaskIds.insert(schedule.taskId);
    }
    const auto isCancelled = [&cancelled] { return cancelled && cancelled(); };
    if (isCancelled()) {
        RepositoryResult<TaskScheduleBatchResult> result;
        result.error = domain::AppError::cancelled();
        return result;
    }

    Transaction transaction(m_database);
    if (!transaction.active())
        return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Storage);

    const auto preferences = schedulingPreferences();
    if (!preferences.succeeded())
        return failure<TaskScheduleBatchResult>(preferences.error.category());
    if (preferences.value.revision != expectedPreferencesRevision)
        return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Conflict);

    struct LiveTask final {
        qint64 revision{0};
        QString title;
    };
    QHash<qint64, LiveTask> liveTasks;
    liveTasks.reserve(taskSnapshot.size());
    QSqlQuery tasksQuery(m_database);
    if (!tasksQuery.exec(QStringLiteral(
            "SELECT id,revision,title FROM tasks WHERE is_completed=0 ORDER BY id"))) {
        return failure<TaskScheduleBatchResult>(queryFailure(tasksQuery));
    }
    while (tasksQuery.next()) {
        if (isCancelled()) {
            RepositoryResult<TaskScheduleBatchResult> result;
            result.error = domain::AppError::cancelled();
            return result;
        }
        bool idOk = false;
        bool revisionOk = false;
        const qint64 taskId = tasksQuery.value(0).toLongLong(&idOk);
        const qint64 revision = tasksQuery.value(1).toLongLong(&revisionOk);
        if (!idOk || !revisionOk || taskId <= 0 || revision <= 0)
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Storage);
        liveTasks.insert(taskId, LiveTask{revision, tasksQuery.value(2).toString()});
    }
    tasksQuery.finish();
    if (liveTasks.size() != expectedTasks.size())
        return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Conflict);
    for (const TaskScheduleSnapshot &snapshot : taskSnapshot) {
        const auto live = liveTasks.constFind(snapshot.taskId);
        if (live == liveTasks.cend() || live->revision != snapshot.taskRevision)
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Conflict);
    }

    QHash<qint64, TaskSchedule> currentSchedules;
    QSqlQuery schedulesQuery(m_database);
    if (!schedulesQuery.exec(QStringLiteral(
            "SELECT task_id,planned_date,planned_start_time,estimated_duration_minutes,"
            "revision,updated_at FROM task_schedules ORDER BY task_id"))) {
        return failure<TaskScheduleBatchResult>(queryFailure(schedulesQuery));
    }
    while (schedulesQuery.next()) {
        if (isCancelled()) {
            RepositoryResult<TaskScheduleBatchResult> result;
            result.error = domain::AppError::cancelled();
            return result;
        }
        const auto schedule = taskScheduleFromQuery(schedulesQuery, 0, true);
        if (!schedule.succeeded())
            return failure<TaskScheduleBatchResult>(schedule.error.category());
        currentSchedules.insert(schedule.value.taskId, schedule.value);
    }
    schedulesQuery.finish();
    for (const TaskScheduleSnapshot &snapshot : taskSnapshot) {
        if (!currentSchedules.contains(snapshot.taskId)) {
            TaskSchedule schedule;
            schedule.taskId = snapshot.taskId;
            currentSchedules.insert(snapshot.taskId, schedule);
        }
        if (currentSchedules.value(snapshot.taskId).revision != snapshot.scheduleRevision)
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Conflict);
    }

    struct CheckedProposal final {
        TaskScheduleProposal proposal;
        TaskSchedule currentSchedule;
        QString taskTitle;
    };
    QVector<CheckedProposal> checked;
    checked.reserve(proposals.size());
    for (const TaskScheduleProposal &proposal : proposals) {
        const LiveTask task = liveTasks.value(proposal.schedule.taskId);
        checked.push_back({proposal, currentSchedules.value(proposal.schedule.taskId), task.title});
    }

    bool historyAvailable = false;
    domain::AppError historyAvailabilityError;
    if (!taskHistoryTableExists(m_database, &historyAvailable, &historyAvailabilityError))
        return failure<TaskScheduleBatchResult>(historyAvailabilityError.category());

    TaskScheduleBatchResult batch;
    batch.schedules.reserve(checked.size());
    for (const CheckedProposal &entry : checked) {
        if (isCancelled()) {
            RepositoryResult<TaskScheduleBatchResult> result;
            result.error = domain::AppError::cancelled();
            return result;
        }

        const TaskSchedule &schedule = entry.proposal.schedule;
        if (sameScheduleValues(entry.currentSchedule, schedule)) {
            batch.schedules.push_back(entry.currentSchedule);
            continue;
        }

        const QString plannedDate = schedule.plannedDate->toString(Qt::ISODate);
        const QString plannedStart = schedule.plannedStartTime
            ? schedule.plannedStartTime->toString(QStringLiteral("HH:mm")) : QString{};
        QSqlQuery writeQuery(m_database);
        if (schedule.revision == 0) {
            writeQuery.prepare(QStringLiteral(
                "INSERT INTO task_schedules(task_id,planned_date,planned_start_time,"
                "estimated_duration_minutes,revision) "
                "SELECT ?,?,?,?,1 WHERE EXISTS(SELECT 1 FROM tasks "
                "WHERE id=? AND revision=? AND is_completed=0) "
                "AND EXISTS(SELECT 1 FROM scheduling_preferences WHERE id=1 AND revision=?)"));
            writeQuery.addBindValue(schedule.taskId);
            writeQuery.addBindValue(plannedDate);
            writeQuery.addBindValue(nullableString(plannedStart));
            writeQuery.addBindValue(schedule.estimatedDurationMinutes
                                        ? QVariant(*schedule.estimatedDurationMinutes)
                                        : QVariant{});
            writeQuery.addBindValue(schedule.taskId);
            writeQuery.addBindValue(entry.proposal.expectedTaskRevision);
            writeQuery.addBindValue(expectedPreferencesRevision);
        } else {
            writeQuery.prepare(QStringLiteral(
                "UPDATE task_schedules SET planned_date=?,planned_start_time=?,"
                "estimated_duration_minutes=?,revision=revision+1,updated_at=CURRENT_TIMESTAMP "
                "WHERE task_id=? AND revision=? AND EXISTS(SELECT 1 FROM tasks "
                "WHERE id=? AND revision=? AND is_completed=0) "
                "AND EXISTS(SELECT 1 FROM scheduling_preferences WHERE id=1 AND revision=?)"));
            writeQuery.addBindValue(plannedDate);
            writeQuery.addBindValue(nullableString(plannedStart));
            writeQuery.addBindValue(schedule.estimatedDurationMinutes
                                        ? QVariant(*schedule.estimatedDurationMinutes)
                                        : QVariant{});
            writeQuery.addBindValue(schedule.taskId);
            writeQuery.addBindValue(schedule.revision);
            writeQuery.addBindValue(schedule.taskId);
            writeQuery.addBindValue(entry.proposal.expectedTaskRevision);
            writeQuery.addBindValue(expectedPreferencesRevision);
        }
        if (!writeQuery.exec())
            return failure<TaskScheduleBatchResult>(queryFailure(writeQuery));
        if (writeQuery.numRowsAffected() != 1)
            return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Conflict);

        if (isCancelled()) {
            RepositoryResult<TaskScheduleBatchResult> result;
            result.error = domain::AppError::cancelled();
            return result;
        }
        if (historyAvailable) {
            const QVector<domain::TaskHistoryChange> changes = taskScheduleHistoryChanges(
                entry.currentSchedule, schedule);
            domain::AppError historyError;
            if (!insertTaskHistory(m_database, schedule.taskId,
                                   domain::TaskHistoryEventType::TaskUpdated, std::nullopt,
                                   entry.taskTitle, changes, &historyError)) {
                return failure<TaskScheduleBatchResult>(historyError.category());
            }
        }

        const auto saved = loadTaskSchedule(schedule.taskId);
        if (!saved.succeeded())
            return failure<TaskScheduleBatchResult>(saved.error.category());
        batch.schedules.push_back(saved.value);
        ++batch.changedCount;
    }

    if (isCancelled()) {
        RepositoryResult<TaskScheduleBatchResult> result;
        result.error = domain::AppError::cancelled();
        return result;
    }
    if (!transaction.commit())
        return failure<TaskScheduleBatchResult>(domain::ErrorCategory::Storage);
    RepositoryResult<TaskScheduleBatchResult> result;
    result.value = std::move(batch);
    return result;
}

RepositoryResult<SchedulingPreferences> SchedulingRepository::schedulingPreferences() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT preferred_working_days_mask,workday_start_time,workday_end_time,"
            "maximum_planned_work_minutes_per_day,default_estimated_duration_minutes,"
            "break_between_work_blocks_minutes,revision,updated_at "
            "FROM scheduling_preferences WHERE id=1"))) {
        return failure<SchedulingPreferences>(queryFailure(query));
    }
    if (!query.next()) return failure<SchedulingPreferences>(domain::ErrorCategory::NotFound);
    return schedulingPreferencesFromQuery(query);
}

RepositoryResult<SchedulingPreferences> SchedulingRepository::setSchedulingPreferences(
    const SchedulingPreferences &requested, qint64 expectedRevision)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    SchedulingPreferences preferences = requested;
    if (expectedRevision <= 0 || preferences.revision != expectedRevision
        || domain::normalizeSchedulingPreferences(preferences).isError())
        return failure<SchedulingPreferences>(domain::ErrorCategory::Validation);

    Transaction transaction(m_database);
    if (!transaction.active()) return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE scheduling_preferences SET preferred_working_days_mask=?,"
        "workday_start_time=?,workday_end_time=?,maximum_planned_work_minutes_per_day=?,"
        "default_estimated_duration_minutes=?,break_between_work_blocks_minutes=?,"
        "revision=revision+1,updated_at=CURRENT_TIMESTAMP WHERE id=1 AND revision=?"));
    query.addBindValue(workingDaysMask(preferences.preferredWorkingDays));
    query.addBindValue(preferences.workdayStart.toString(QStringLiteral("HH:mm")));
    query.addBindValue(preferences.workdayEnd.toString(QStringLiteral("HH:mm")));
    query.addBindValue(preferences.maximumPlannedWorkMinutesPerDay);
    query.addBindValue(preferences.defaultEstimatedDurationMinutes);
    query.addBindValue(preferences.breakBetweenWorkBlocksMinutes
                           ? QVariant(*preferences.breakBetweenWorkBlocksMinutes) : QVariant{});
    query.addBindValue(expectedRevision);
    if (!query.exec()) return failure<SchedulingPreferences>(queryFailure(query));
    if (query.numRowsAffected() != 1)
        return failure<SchedulingPreferences>(domain::ErrorCategory::Conflict);

    auto saved = schedulingPreferences();
    if (!saved.succeeded()) return saved;
    if (!transaction.commit()) return failure<SchedulingPreferences>(domain::ErrorCategory::Storage);
    return saved;
}

} // namespace something::storage
