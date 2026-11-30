#include "automation_controller.h"

#include <utility>

namespace something::controllers {

domain::AutomationRule AutomationController::ruleFromMap(const QVariantMap &map)
{
    domain::AutomationRule rule;
    rule.id = map.value(QStringLiteral("id")).toString();
    rule.sourceTaskId = map.value(QStringLiteral("sourceTaskId")).toLongLong();
    rule.name = map.value(QStringLiteral("name")).toString();
    rule.description = map.value(QStringLiteral("description")).toString();
    rule.triggerType = map.value(QStringLiteral("triggerType")).toString();
    rule.triggerConfig = map.value(QStringLiteral("triggerConfig")).toMap();
    rule.enabled = map.value(QStringLiteral("enabled"), true).toBool();
    rule.cooldownSeconds = map.value(QStringLiteral("cooldownSeconds")).toInt();
    rule.revision = map.value(QStringLiteral("revision"), 1).toLongLong();
    rule.createdAtUtc = map.value(QStringLiteral("createdAtUtc")).toString();
    rule.updatedAtUtc = map.value(QStringLiteral("updatedAtUtc")).toString();
    rule.lastExecutionRequestedAtUtc = map.value(QStringLiteral("lastExecutionRequestedAtUtc")).toString();
    rule.lastExecutionAtUtc = map.value(QStringLiteral("lastExecutionAtUtc")).toString();
    rule.lastExecutionStatus = map.value(QStringLiteral("lastExecutionStatus")).toString();
    rule.lastExecutionError = map.value(QStringLiteral("lastExecutionError")).toString();
    for (const QVariant &item : map.value(QStringLiteral("conditions")).toList()) {
        const QVariantMap condition = item.toMap();
        rule.conditions.push_back({condition.value(QStringLiteral("type")).toString(),
                                   condition.value(QStringLiteral("operand")).toString(),
                                   condition.value(QStringLiteral("operator")).toString()});
    }
    for (const QVariant &item : map.value(QStringLiteral("actions")).toList()) {
        const QVariantMap value = item.toMap();
        domain::AutomationAction action;
        action.id = value.value(QStringLiteral("id")).toString();
        action.type = value.value(QStringLiteral("type")).toString();
        action.targetId = value.value(QStringLiteral("targetId")).toLongLong();
        action.url = value.value(QStringLiteral("url")).toString();
        action.message = value.value(QStringLiteral("message")).toString();
        action.delayMs = value.value(QStringLiteral("delayMs")).toInt();
        action.order = value.value(QStringLiteral("order")).toInt();
        action.enabled = value.value(QStringLiteral("enabled"), true).toBool();
        rule.actions.push_back(std::move(action));
    }
    return rule;
}

QVariantMap AutomationController::ruleToMap(const domain::AutomationRule &rule)
{
    QVariantList conditions;
    for (const auto &condition : rule.conditions)
        conditions.push_back(QVariantMap{{QStringLiteral("type"), condition.type},
            {QStringLiteral("operand"), condition.operand},
            {QStringLiteral("operator"), condition.op}});
    QVariantList actions;
    for (const auto &action : rule.actions)
        actions.push_back(QVariantMap{{QStringLiteral("id"), action.id},
            {QStringLiteral("type"), action.type}, {QStringLiteral("targetId"), action.targetId},
            {QStringLiteral("url"), action.url}, {QStringLiteral("message"), action.message},
            {QStringLiteral("delayMs"), action.delayMs}, {QStringLiteral("order"), action.order},
            {QStringLiteral("enabled"), action.enabled}});
    return {{QStringLiteral("id"), rule.id}, {QStringLiteral("sourceTaskId"), rule.sourceTaskId},
        {QStringLiteral("name"), rule.name},
        {QStringLiteral("description"), rule.description},
        {QStringLiteral("triggerType"), rule.triggerType},
        {QStringLiteral("triggerConfig"), rule.triggerConfig},
        {QStringLiteral("conditions"), conditions}, {QStringLiteral("actions"), actions},
        {QStringLiteral("enabled"), rule.enabled},
        {QStringLiteral("cooldownSeconds"), rule.cooldownSeconds},
        {QStringLiteral("revision"), rule.revision},
        {QStringLiteral("createdAtUtc"), rule.createdAtUtc},
        {QStringLiteral("updatedAtUtc"), rule.updatedAtUtc},
        {QStringLiteral("lastExecutionRequestedAtUtc"), rule.lastExecutionRequestedAtUtc},
        {QStringLiteral("lastExecutionAtUtc"), rule.lastExecutionAtUtc},
        {QStringLiteral("lastExecutionStatus"), rule.lastExecutionStatus},
        {QStringLiteral("lastExecutionError"), rule.lastExecutionError},
        {QStringLiteral("conditionSummary"), domain::AutomationRules::conditionSummary(rule)},
        {QStringLiteral("actionSummary"), domain::AutomationRules::actionSummary(rule)}};
}

AutomationController::ExecutionResult AutomationController::projectExecutionResult(
    const QString &status, const QString &message, domain::AppError persistenceError)
{
    if (persistenceError.isError())
        return {QStringLiteral("failed"), QStringLiteral("Execution finished, but its result could not be saved.")};
    return {status, message};
}

} // namespace something::controllers
