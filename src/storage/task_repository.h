#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

namespace something::storage {

class TaskRepository final {
public:
    static constexpr int OverdueAutomationBatchSize = 200;

    explicit TaskRepository(QSqlDatabase &database);
    RepositoryResult<QVector<Task>> list(const TaskFilter &filter = {}) const;
    RepositoryResult<QVector<OverdueAutomationTask>> overdueForAutomation(
        const QString &afterDueDate, qint64 afterId, int limit) const;
    RepositoryResult<Task> get(qint64 id) const;
    RepositoryResult<Task> create(const TaskInput &input);
    RepositoryResult<Task> update(qint64 id, qint64 expectedRevision, const TaskInput &input);
    RepositoryResult<Task> setCompleted(qint64 id, qint64 expectedRevision, bool completed);
    RepositoryResult<Task> setSubtaskCompleted(qint64 id, qint64 subtaskId,
                                               qint64 expectedRevision, bool completed);
    RepositoryResult<void> remove(qint64 id, qint64 expectedRevision);

private:
    RepositoryResult<Task> load(qint64 id) const;
    bool replaceTags(qint64 taskId, const QStringList &tags, domain::AppError *error);
    bool replaceSubtasks(qint64 taskId, const QVector<SubtaskInput> &subtasks,
                         domain::AppError *error);
    QSqlDatabase &m_database;
};

} // namespace something::storage
