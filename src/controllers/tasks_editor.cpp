#include "tasks_controller.h"

#include "../services/task_service.h"

#include <utility>

namespace something::controllers {

namespace {

QString userError(domain::AppError error)
{
    if (error.category() == domain::ErrorCategory::Conflict)
        return QStringLiteral("This task changed elsewhere. Keep your draft or load the latest task.");
    return error.userMessage();
}

} // namespace

void TasksController::loadTaskForEditor(qint64 id)
{
    if (!m_ready || id <= 0) {
        emit editorTaskLoadFailed(id, QStringLiteral("Task automation settings could not be loaded."));
        return;
    }
    const auto operation = m_graph->beginOperation(QStringLiteral("load task editor details"));
    if (!operation.isValid()) {
        emit editorTaskLoadFailed(id, QStringLiteral("Task automation settings could not be loaded."));
        return;
    }
    m_pending.insert(operation.id.value, {Action::EditorLoad, id});
    if (!m_graph->submitStorage(operation, services::TaskService::get(id))
        && m_pending.remove(operation.id.value) > 0) {
        emit editorTaskLoadFailed(id, QStringLiteral("Task automation settings could not be loaded."));
    }
}

void TasksController::reloadConflictTask()
{
    if (!m_ready || !m_editorConflict || m_conflictTaskId <= 0 || m_conflictReloading) return;
    m_conflictReloading = true;
    m_conflictReloadAvailable = false;
    m_conflictReloadMessage.clear();
    emit stateChanged();
    const auto operation = m_graph->beginOperation(QStringLiteral("reload conflicting task"));
    if (!operation.isValid()) { m_conflictReloading = false; emit stateChanged(); return; }
    m_pending.insert(operation.id.value, {Action::ReloadConflict, m_conflictTaskId});
    if (!m_graph->submitStorage(operation, services::TaskService::get(m_conflictTaskId))
        && m_pending.contains(operation.id.value)) {
        m_pending.remove(operation.id.value);
        m_conflictReloading = false;
        m_conflictReloadMessage = QStringLiteral("The latest task could not be loaded.");
        emit stateChanged();
    }
}

void TasksController::clearEditorState()
{
    if (m_editorSaving) return;
    setEditorError({});
    m_editorConflict = false;
    m_conflictReloading = false;
    m_conflictReloadAvailable = false;
    m_conflictReloadMessage.clear();
    m_conflictTaskId = 0;
    emit stateChanged();
}

void TasksController::handleMutationError(const PendingAction &action, domain::AppError error)
{
    const bool editorAction = action.action == Action::Create || action.action == Action::Update;
    if (editorAction) {
        setEditorError(userError(error));
        if (action.action == Action::Update && error.category() == domain::ErrorCategory::Conflict) {
            m_editorConflict = true;
            m_conflictTaskId = action.taskId;
            m_conflictReloadAvailable = false;
            m_conflictReloadMessage.clear();
        }
    } else {
        setError(userError(error));
        if (error.category() == domain::ErrorCategory::Conflict) {
            m_reconcileNextList = true;
            refresh();
        }
    }
}

void TasksController::handleConflictReload(const QVariantMap &values, domain::AppError error)
{
    m_conflictReloading = false;
    if (error.isError()) {
        m_conflictReloadAvailable = false;
        m_conflictReloadMessage = error.category() == domain::ErrorCategory::NotFound
            ? QStringLiteral("This task was deleted. Your draft is still available.")
            : QStringLiteral("The latest task could not be loaded. Your draft is still available.");
    } else if (!error.isCancelled()) {
        m_conflictReloadAvailable = true;
        m_conflictReloadMessage = QStringLiteral("The latest version is ready. Choose whether to replace your draft.");
        emit conflictTaskLoaded(values.value(QStringLiteral("task")).toMap());
    }
    emit stateChanged();
}

void TasksController::handleEditorLoad(qint64 taskId, const QVariantMap &values,
    domain::AppError error)
{
    if (error.isError())
        emit editorTaskLoadFailed(taskId, error.category() == domain::ErrorCategory::NotFound
            ? QStringLiteral("This task is no longer available.")
            : QStringLiteral("Task automation settings could not be loaded."));
    else if (!error.isCancelled())
        emit editorTaskLoaded(values.value(QStringLiteral("task")).toMap());
}

} // namespace something::controllers
