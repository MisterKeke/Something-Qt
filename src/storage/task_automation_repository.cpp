#include "task_automation_repository.h"
#include "repository_sql_helpers_p.h"

#include "../domain/task_rules.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <optional>
#include <utility>

namespace something::storage {

using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;

TaskAutomationRepository::TaskAutomationRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<std::optional<TaskAutomation>> TaskAutomationRepository::getForTask(
    qint64 taskId) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (taskId <= 0)
        return failure<std::optional<TaskAutomation>>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "SELECT a.id,a.task_id,a.enabled,a.trigger_type,a.action_type,a.target_id,a.url,"
        "a.notification_message,a.delay_ms,a.revision,a.created_at,a.updated_at,"
        "COALESCE((SELECT e.status FROM automation_executions e JOIN automation_rules r "
        "ON r.id=e.rule_id WHERE r.source_task_id=a.task_id ORDER BY e.rowid DESC LIMIT 1),"
        "(SELECT e.status FROM task_automation_executions e WHERE e.task_id=a.task_id "
        "ORDER BY e.rowid DESC LIMIT 1),''),"
        "COALESCE((SELECT e.error_message FROM automation_executions e JOIN automation_rules r "
        "ON r.id=e.rule_id WHERE r.source_task_id=a.task_id ORDER BY e.rowid DESC LIMIT 1),"
        "(SELECT e.error_message FROM task_automation_executions e WHERE e.task_id=a.task_id "
        "ORDER BY e.rowid DESC LIMIT 1),''),"
        "COALESCE((SELECT e.finished_at_utc FROM automation_executions e JOIN automation_rules r "
        "ON r.id=e.rule_id WHERE r.source_task_id=a.task_id ORDER BY e.rowid DESC LIMIT 1),"
        "(SELECT e.executed_at_utc FROM task_automation_executions e WHERE e.task_id=a.task_id "
        "ORDER BY e.rowid DESC LIMIT 1),'') "
        "FROM task_automations a WHERE a.task_id=?"));
    query.addBindValue(taskId);
    if (!query.exec())
        return failure<std::optional<TaskAutomation>>(queryFailure(query));
    RepositoryResult<std::optional<TaskAutomation>> result;
    if (query.next()) {
        TaskAutomation automation;
        automation.id = query.value(0).toLongLong();
        automation.taskId = query.value(1).toLongLong();
        automation.enabled = query.value(2).toBool();
        automation.triggerType = query.value(3).toString();
        automation.actionType = query.value(4).toString();
        automation.targetId = query.value(5).toLongLong();
        automation.url = query.value(6).toString();
        automation.notificationMessage = query.value(7).toString();
        automation.delayMs = query.value(8).toInt();
        automation.revision = query.value(9).toLongLong();
        automation.createdAt = query.value(10).toString();
        automation.updatedAt = query.value(11).toString();
        automation.latestExecutionStatus = query.value(12).toString();
        automation.latestExecutionError = query.value(13).toString();
        automation.latestExecutionAt = query.value(14).toString();
        result.value = std::move(automation);
    }
    return result;
}

RepositoryResult<TaskAutomation> TaskAutomationRepository::saveForTask(
    qint64 taskId, const TaskAutomationInput &requested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (taskId <= 0) return failure<TaskAutomation>(domain::ErrorCategory::Validation);
    TaskAutomationInput input = requested;
    if (domain::normalizeTaskAutomation(input).isError() || !input.configured)
        return failure<TaskAutomation>(domain::ErrorCategory::Validation);

    const auto previous = getForTask(taskId);
    if (!previous.succeeded()) return failure<TaskAutomation>(previous.error.category());
    if (previous.value) {
        const TaskAutomation &saved = *previous.value;
        if (saved.enabled == input.enabled && saved.triggerType == input.triggerType
            && saved.actionType == input.actionType && saved.targetId == input.targetId
            && saved.url == input.url
            && saved.notificationMessage == input.notificationMessage
            && saved.delayMs == input.delayMs) {
            QSqlQuery refreshMirrorName(m_database);
            refreshMirrorName.prepare(QStringLiteral(
                "UPDATE automation_rules SET name=(SELECT substr(title,1,88)||' automation' FROM tasks WHERE id=?) "
                "WHERE source_task_id=? AND name<>(SELECT substr(title,1,88)||' automation' FROM tasks WHERE id=?)"));
            refreshMirrorName.addBindValue(taskId);
            refreshMirrorName.addBindValue(taskId);
            refreshMirrorName.addBindValue(taskId);
            if (!refreshMirrorName.exec())
                return failure<TaskAutomation>(queryFailure(refreshMirrorName));
            RepositoryResult<TaskAutomation> unchanged;
            unchanged.value = saved;
            return unchanged;
        }
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO task_automations(task_id,enabled,trigger_type,action_type,target_id,url,"
        "notification_message,delay_ms,revision) VALUES(?,?,?,?,?,?,?,?,1) "
        "ON CONFLICT(task_id) DO UPDATE SET enabled=excluded.enabled,"
        "trigger_type=excluded.trigger_type,action_type=excluded.action_type,"
        "target_id=excluded.target_id,url=excluded.url,"
        "notification_message=excluded.notification_message,delay_ms=excluded.delay_ms,"
        "revision=task_automations.revision+1,updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(taskId);
    query.addBindValue(input.enabled);
    query.addBindValue(input.triggerType);
    query.addBindValue(input.actionType);
    query.addBindValue(input.targetId > 0 ? QVariant(input.targetId) : QVariant());
    query.addBindValue(input.url.isEmpty() ? QVariant() : QVariant(input.url));
    query.addBindValue(input.notificationMessage.isEmpty()
        ? QStringLiteral("") : input.notificationMessage);
    query.addBindValue(input.delayMs);
    if (!query.exec()) return failure<TaskAutomation>(queryFailure(query));

    QSqlQuery mirrorRule(m_database);
    mirrorRule.prepare(QStringLiteral(
        "INSERT INTO automation_rules(id,source_task_id,name,description,trigger_type,"
        "trigger_config_json,enabled,cooldown_seconds,revision,created_at_utc,updated_at_utc) "
        "SELECT 'task-'||a.task_id,a.task_id,substr(t.title,1,88)||' automation','Managed from the Task Editor.',"
        "'task.completed','{\"taskId\":'||a.task_id||'}',a.enabled,0,a.revision,"
        "strftime('%Y-%m-%dT%H:%M:%fZ',a.created_at),strftime('%Y-%m-%dT%H:%M:%fZ',a.updated_at) "
        "FROM task_automations a JOIN tasks t ON t.id=a.task_id WHERE a.task_id=? "
        "ON CONFLICT(source_task_id) DO UPDATE SET name=excluded.name,description=excluded.description,"
        "trigger_type=excluded.trigger_type,trigger_config_json=excluded.trigger_config_json,"
        "enabled=excluded.enabled,revision=excluded.revision,updated_at_utc=excluded.updated_at_utc"));
    mirrorRule.addBindValue(taskId);
    if (!mirrorRule.exec()) return failure<TaskAutomation>(queryFailure(mirrorRule));
    QSqlQuery ruleId(m_database);
    ruleId.prepare(QStringLiteral("SELECT id FROM automation_rules WHERE source_task_id=?"));
    ruleId.addBindValue(taskId);
    if (!ruleId.exec() || !ruleId.next()) return failure<TaskAutomation>(queryFailure(ruleId));
    const QString globalRuleId = ruleId.value(0).toString();
    QSqlQuery clearActions(m_database);
    clearActions.prepare(QStringLiteral("DELETE FROM automation_actions WHERE rule_id=?"));
    clearActions.addBindValue(globalRuleId);
    if (!clearActions.exec()) return failure<TaskAutomation>(queryFailure(clearActions));
    QSqlQuery action(m_database);
    action.prepare(QStringLiteral(
        "INSERT INTO automation_actions(action_id,rule_id,execution_order,action_type,target_id,"
        "url,message,delay_ms,enabled) SELECT 'task-action-'||task_id,?,0,action_type,target_id,"
        "url,notification_message,delay_ms,1 FROM task_automations WHERE task_id=?"));
    action.addBindValue(globalRuleId);
    action.addBindValue(taskId);
    if (!action.exec()) return failure<TaskAutomation>(queryFailure(action));
    const auto saved = getForTask(taskId);
    if (!saved.succeeded()) return failure<TaskAutomation>(saved.error.category());
    if (!saved.value) return failure<TaskAutomation>(domain::ErrorCategory::Storage);
    RepositoryResult<TaskAutomation> result;
    result.value = *saved.value;
    return result;
}

RepositoryResult<void> TaskAutomationRepository::removeForTask(qint64 taskId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (taskId <= 0) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM task_automations WHERE task_id=?"));
    query.addBindValue(taskId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    QSqlQuery removeRule(m_database);
    removeRule.prepare(QStringLiteral("DELETE FROM automation_rules WHERE source_task_id=?"));
    removeRule.addBindValue(taskId);
    if (!removeRule.exec()) return failureVoid(queryFailure(removeRule));
    return {};
}

RepositoryResult<bool> TaskAutomationRepository::insertExecution(
    const TaskAutomationExecution &execution)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    static const QSet<QString> actions{
        QStringLiteral("launch_application"), QStringLiteral("launch_setup"),
        QStringLiteral("open_url"), QStringLiteral("show_notification")};
    if (execution.executionId.isEmpty() || execution.automationId <= 0
        || execution.taskId <= 0 || execution.completionEventId.isEmpty()
        || execution.targetReference.isEmpty() || !actions.contains(execution.actionType)
        || execution.configurationRevision <= 0)
        return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO task_automation_executions(execution_id,automation_id,task_id,"
        "completion_event_id,action_type,target_reference,requested_at_utc,status,error_message,"
        "configuration_revision) VALUES(?,?,?,?,?,?,?,'pending','',?) "
        "ON CONFLICT(completion_event_id) DO NOTHING"));
    query.addBindValue(execution.executionId);
    query.addBindValue(execution.automationId);
    query.addBindValue(execution.taskId);
    query.addBindValue(execution.completionEventId);
    query.addBindValue(execution.actionType);
    query.addBindValue(execution.targetReference);
    query.addBindValue(execution.requestedAtUtc);
    query.addBindValue(execution.configurationRevision);
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.numRowsAffected() == 1;
    return result;
}

RepositoryResult<void> TaskAutomationRepository::updateExecution(
    const QString &executionId, QString status, QString executedAtUtc, QString errorMessage)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    static const QSet<QString> statuses{
        QStringLiteral("pending"), QStringLiteral("running"), QStringLiteral("succeeded"),
        QStringLiteral("failed"), QStringLiteral("canceled"), QStringLiteral("skipped")};
    if (executionId.isEmpty() || !statuses.contains(status))
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE task_automation_executions SET status=?,executed_at_utc=?,error_message=? "
        "WHERE execution_id=?"));
    query.addBindValue(status);
    query.addBindValue(executedAtUtc.isEmpty() ? QVariant() : QVariant(executedAtUtc));
    query.addBindValue(errorMessage.isEmpty() ? QStringLiteral("") : errorMessage);
    query.addBindValue(executionId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    if (query.numRowsAffected() != 1) return failureVoid(domain::ErrorCategory::NotFound);
    return {};
}

RepositoryResult<int> TaskAutomationRepository::cancelUnfinished(QString executedAtUtc)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE task_automation_executions SET status='canceled',executed_at_utc=?,"
        "error_message='Application exited before the action result could be confirmed; the action was not resumed.' "
        "WHERE status IN ('pending','running')"));
    query.addBindValue(executedAtUtc);
    if (!query.exec()) return failure<int>(queryFailure(query));
    RepositoryResult<int> result;
    result.value = query.numRowsAffected();
    return result;
}

} // namespace something::storage
