#include "tasks_controller.h"

#include <QMetaType>

#include <utility>

namespace something::controllers {

QStringList TasksController::stringList(const QVariant &value)
{
    if (value.metaType().id() == QMetaType::QStringList) return value.toStringList();
    if (value.metaType().id() == QMetaType::QVariantList) {
        QStringList result;
        for (const QVariant &item : value.toList()) result.push_back(item.toString());
        return result;
    }
    const QString text = value.toString();
    if (text.isEmpty()) return {};
    QStringList result;
    for (const QString &part : text.split(QLatin1Char(','))) result.push_back(part.trimmed());
    return result;
}

storage::TaskInput TasksController::taskInput(const QVariantMap &draft)
{
    storage::TaskInput input;
    input.title = draft.value(QStringLiteral("title")).toString();
    input.description = draft.value(QStringLiteral("description")).toString();
    input.dueDate = draft.value(QStringLiteral("dueDate")).toString();
    input.priority = draft.value(QStringLiteral("priority")).toString();
    if (draft.contains(QStringLiteral("difficulty")))
        input.difficulty = draft.value(QStringLiteral("difficulty")).toString();
    if (draft.contains(QStringLiteral("tags")))
        input.tags = stringList(draft.value(QStringLiteral("tags")));
    if (draft.contains(QStringLiteral("subtasks"))) {
        QVector<storage::SubtaskInput> subtasks;
        for (const QVariant &value : draft.value(QStringLiteral("subtasks")).toList()) {
            const QVariantMap row = value.toMap();
            subtasks.push_back({row.value(QStringLiteral("id")).toLongLong(),
                                row.value(QStringLiteral("title")).toString(),
                                row.value(QStringLiteral("completed"), row.value(QStringLiteral("done"))).toBool()});
        }
        input.subtasks = std::move(subtasks);
    }
    if (draft.contains(QStringLiteral("automation"))) {
        const QVariantMap value = draft.value(QStringLiteral("automation")).toMap();
        storage::TaskAutomationInput automation;
        automation.configured = value.value(QStringLiteral("configured")).toBool();
        automation.enabled = value.value(QStringLiteral("enabled")).toBool();
        automation.triggerType = value.value(QStringLiteral("triggerType"),
            QStringLiteral("task_completed")).toString();
        automation.actionType = value.value(QStringLiteral("actionType")).toString();
        automation.targetId = value.value(QStringLiteral("targetId")).toLongLong();
        automation.url = value.value(QStringLiteral("url")).toString();
        automation.notificationMessage = value.value(QStringLiteral("notificationMessage")).toString();
        automation.delayMs = value.value(QStringLiteral("delayMs")).toInt();
        input.automation = std::move(automation);
    }
    return input;
}

} // namespace something::controllers
