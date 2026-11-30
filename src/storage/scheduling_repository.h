#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <functional>

namespace something::storage {

class SchedulingRepository final {
public:
    explicit SchedulingRepository(QSqlDatabase &database);
    RepositoryResult<TaskSchedule> taskSchedule(qint64 taskId) const;
    RepositoryResult<QVector<TaskSchedule>> taskSchedules() const;
    RepositoryResult<TaskSchedule> setTaskSchedule(const TaskSchedule &schedule,
                                                   qint64 expectedRevision);
    RepositoryResult<TaskScheduleBatchResult> applyTaskSchedules(
        const QVector<TaskScheduleProposal> &proposals,
        const QVector<TaskScheduleSnapshot> &taskSnapshot,
        qint64 expectedPreferencesRevision,
        const std::function<bool()> &cancelled = {});
    RepositoryResult<SchedulingPreferences> schedulingPreferences() const;
    RepositoryResult<SchedulingPreferences> setSchedulingPreferences(
        const SchedulingPreferences &preferences, qint64 expectedRevision);
private:
    RepositoryResult<TaskSchedule> loadTaskSchedule(qint64 taskId) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
