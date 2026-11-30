#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <optional>

namespace something::storage {

class TaskHistoryRepository final {
public:
    explicit TaskHistoryRepository(QSqlDatabase &database);
    RepositoryResult<TaskHistoryPage> forTask(
        qint64 taskId, std::optional<domain::TaskHistoryEventType> eventType,
        int pageSize, const TaskHistoryCursor &before = {}) const;
    RepositoryResult<TaskHistoryPage> recent(
        QString taskTitleQuery, std::optional<domain::TaskHistoryEventType> eventType,
        int pageSize, const TaskHistoryCursor &before = {}) const;

private:
    RepositoryResult<TaskHistoryPage> list(
        std::optional<qint64> taskId, QString taskTitleQuery,
        std::optional<domain::TaskHistoryEventType> eventType,
        int pageSize, const TaskHistoryCursor &before) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
