#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <optional>

namespace something::storage {

class TaskAutomationRepository final {
public:
    explicit TaskAutomationRepository(QSqlDatabase &database);
    RepositoryResult<std::optional<TaskAutomation>> getForTask(qint64 taskId) const;
    RepositoryResult<TaskAutomation> saveForTask(qint64 taskId,
                                                  const TaskAutomationInput &input);
    RepositoryResult<void> removeForTask(qint64 taskId);
    RepositoryResult<bool> insertExecution(const TaskAutomationExecution &execution);
    RepositoryResult<void> updateExecution(const QString &executionId,
        QString status, QString executedAtUtc, QString errorMessage);
    RepositoryResult<int> cancelUnfinished(QString executedAtUtc);

private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
