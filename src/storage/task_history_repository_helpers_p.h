#pragma once

#include "../domain/app_error.h"
#include "../domain/task_history.h"

#include <QSqlDatabase>

#include <optional>

namespace something::storage::repository_detail {

domain::TaskHistoryValue historyValue(const QJsonValue &value);

void appendHistoryChange(QVector<domain::TaskHistoryChange> *changes,
                         QString field, domain::TaskHistoryValue previous,
                         domain::TaskHistoryValue current);

// The caller owns the transaction that records this history entry.
bool insertTaskHistory(QSqlDatabase &database, qint64 taskId,
                       domain::TaskHistoryEventType type,
                       std::optional<qint64> taskRevision,
                       const QString &taskTitle,
                       const QVector<domain::TaskHistoryChange> &changes,
                       domain::AppError *error);

} // namespace something::storage::repository_detail
