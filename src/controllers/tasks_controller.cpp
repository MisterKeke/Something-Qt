#include "tasks_controller.h"

#include "../application/application_lifecycle.h"
#include "../services/task_service.h"
#include "../domain/task_rules.h"

#include <QDate>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace something::controllers {
namespace {

QVariantMap taskMapFrom(const QVariantMap &values)
{
    return values.value(QStringLiteral("task")).toMap();
}

} // namespace

TasksController::TasksController(application::ApplicationServiceGraph *graph,
                                 const domain::Clock *clock,
                                 services::ApplicationMutationWorkflow *mutations,
                                 QObject *parent)
    : QObject(parent)
    , m_graph(graph)
    , m_clock(clock)
    , m_mutations(mutations)
    , m_model()
    , m_observedLocalDate(m_clock ? m_clock->localDate() : QDate())
{
    Q_ASSERT(m_graph && m_clock && m_mutations);
    Q_ASSERT(QThread::currentThread() == thread());
    m_model.setToday(m_observedLocalDate);
    m_filterTimer.setSingleShot(true);
    m_filterTimer.setInterval(180);
    connect(&m_filterTimer, &QTimer::timeout, this, &TasksController::refresh);
    m_localDateTimer.setInterval(60000);
    connect(&m_localDateTimer, &QTimer::timeout, this, [this] {
        const QDate today = m_clock->localDate();
        if (today == m_observedLocalDate) return;
        m_observedLocalDate = today;
        m_model.setToday(today);
        emit stateChanged();
        const QString mode = m_filters.value(QStringLiteral("dateMode")).toString();
        if (mode == QStringLiteral("today") || mode == QStringLiteral("tomorrow")
            || mode == QStringLiteral("next7") || mode == QStringLiteral("overdue")) {
            refresh();
        }
    });
    connect(m_graph, &application::ApplicationServiceGraph::storageOperationFinished,
            this, &TasksController::onStorageFinished);
    connect(m_mutations, &services::ApplicationMutationWorkflow::requestFinished,
            this, &TasksController::onSharedMutationFinished);
    connect(m_mutations, &services::ApplicationMutationWorkflow::taskCommitted,
            this, &TasksController::onSharedTaskCommitted);
    connect(&m_graph->lifecycle(), &application::ApplicationLifecycle::stateChanged,
            this, &TasksController::onLifecycleChanged);
    if (auto *guiApplication = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(guiApplication, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                m_localDateTimer.stop();
                return;
            }
            if (!m_pageVisible || !m_ready) return;
            m_localDateTimer.start();
            const QDate today = m_clock->localDate();
            m_observedLocalDate = today;
            m_model.setToday(today);
            const QString mode = m_filters.value(QStringLiteral("dateMode")).toString();
            if (mode == QStringLiteral("today") || mode == QStringLiteral("tomorrow")
                || mode == QStringLiteral("next7") || mode == QStringLiteral("overdue"))
                refresh();
            emit stateChanged();
        });
    }
    m_filters = {
        {QStringLiteral("query"), QString()},
        {QStringLiteral("dateMode"), QStringLiteral("any")},
        {QStringLiteral("exactDate"), QString()},
        {QStringLiteral("dueFrom"), QString()},
        {QStringLiteral("dueTo"), QString()},
        {QStringLiteral("completion"), QStringLiteral("all")},
        {QStringLiteral("priority"), QString()},
        {QStringLiteral("difficulty"), QString()},
        {QStringLiteral("tags"), QStringList{}},
        {QStringLiteral("sort"), QStringLiteral("created_at")},
        {QStringLiteral("direction"), QStringLiteral("desc")},
    };
    onLifecycleChanged(m_graph->lifecycle().state());
}

void TasksController::onLifecycleChanged(application::ApplicationLifecycle::State state)
{
    const bool nowReady = state == application::ApplicationLifecycle::State::Running;
    if (m_ready != nowReady) {
        m_ready = nowReady;
        emit stateChanged();
    }
    if (state == application::ApplicationLifecycle::State::Failed) {
        setError(m_graph->lifecycle().startupError().userMessage());
    }
    if (nowReady && m_pageVisible) m_localDateTimer.start();
    else m_localDateTimer.stop();
    if (nowReady && m_model.count() == 0) refresh();
}

void TasksController::setPageVisible(bool visible)
{
    if (m_pageVisible == visible) return;
    m_pageVisible = visible;
    if (!visible) {
        m_localDateTimer.stop();
        return;
    }
    if (!m_ready) return;
    if (m_externalMutationWhileHidden) {
        m_externalMutationWhileHidden = false;
        refreshAfterMutation();
    }
    m_localDateTimer.start();
    const QDate today = m_clock->localDate();
    if (today == m_observedLocalDate) return;
    m_observedLocalDate = today;
    m_model.setToday(today);
    const QString mode = m_filters.value(QStringLiteral("dateMode")).toString();
    if (mode == QStringLiteral("today") || mode == QStringLiteral("tomorrow")
        || mode == QStringLiteral("next7") || mode == QStringLiteral("overdue")) {
        refresh();
    }
    emit stateChanged();
}

void TasksController::toggleTask(qint64 id, bool completed)
{
    if (!m_ready || m_mutationBusy) {
        setError(QStringLiteral("Task completion could not be accepted right now."));
        return;
    }
    const domain::Task *task = m_model.taskById(id);
    if (!task) {
        setError(QStringLiteral("The task is no longer available in the current view."));
        return;
    }
    setTaskCompleted(id, task->revision, completed);
}

void TasksController::toggleTaskFromView(qint64 id, qint64 revision, bool completed)
{
    setTaskCompleted(id, revision, completed);
}

void TasksController::setTaskCompleted(qint64 id, qint64 revision, bool completed)
{
    if (!m_ready || m_mutationBusy || id <= 0 || revision <= 0) {
        setError(QStringLiteral("Task completion could not be accepted right now."));
        return;
    }
    m_mutationBusy = true;
    setError({});
    emit stateChanged();
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_sharedPending.insert(requestId, {Action::Complete, id});
    const auto admission = m_mutations->completeTask(requestId, id, revision, completed, [this] {
        emit stateChanged();
    });
    if (!admission.accepted && m_sharedPending.remove(requestId) > 0) {
        m_mutationBusy = false;
        setError(admission.message);
        emit stateChanged();
    }
}

void TasksController::cyclePriority(qint64 id)
{
    if (!m_ready || m_mutationBusy) return;
    const domain::Task *task = m_model.taskById(id);
    if (!task) return;
    const QStringList order{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")};
    const QString currentPriority = task->priority.isEmpty()
        ? QStringLiteral("medium") : task->priority.toLower();
    const int current = order.indexOf(currentPriority);
    const QString next = order.at((current < 0 ? 0 : current + 1) % order.size());
    storage::TaskInput input;
    input.title = task->title;
    input.description = task->description;
    input.dueDate = task->dueDate;
    input.priority = next;
    // Omitted difficulty, tags and subtasks preserve those parts of the task.
    m_mutationBusy = true;
    setError({});
    emit stateChanged();
    const auto operation = m_graph->beginOperation(QStringLiteral("change task priority"));
    if (!operation.isValid()) { m_mutationBusy = false; emit stateChanged(); return; }
    m_pending.insert(operation.id.value, {Action::Priority, id});
    if (!m_graph->submitStorage(operation,
            services::TaskService::update(id, task->revision, std::move(input)))) {
        if (m_pending.contains(operation.id.value)) {
            m_pending.remove(operation.id.value);
            m_mutationBusy = false;
            setError(QStringLiteral("Task priority could not be updated."));
            emit stateChanged();
        }
    }
}

void TasksController::toggleSubtask(qint64 taskId, qint64 subtaskId, bool completed)
{
    if (!m_ready || m_mutationBusy) return;
    const domain::Task *task = m_model.taskById(taskId);
    if (!task) return;
    setSubtaskCompleted(taskId, subtaskId, task->revision, completed);
}

void TasksController::toggleSubtaskFromView(qint64 taskId, qint64 subtaskId,
                                             qint64 revision, bool completed)
{
    setSubtaskCompleted(taskId, subtaskId, revision, completed);
}

void TasksController::setSubtaskCompleted(qint64 taskId, qint64 subtaskId,
                                          qint64 revision, bool completed)
{
    if (!m_ready || m_mutationBusy || taskId <= 0 || subtaskId <= 0 || revision <= 0) return;
    m_mutationBusy = true;
    setError({});
    emit stateChanged();
    const auto operation = m_graph->beginOperation(QStringLiteral("change subtask completion"));
    if (!operation.isValid()) { m_mutationBusy = false; emit stateChanged(); return; }
    m_pending.insert(operation.id.value, {Action::Subtask, taskId});
    if (!m_graph->submitStorage(operation, services::TaskService::setSubtaskCompleted(
            taskId, subtaskId, revision, completed))) {
        if (m_pending.contains(operation.id.value)) {
            m_pending.remove(operation.id.value);
            m_mutationBusy = false;
            setError(QStringLiteral("Subtask could not be updated."));
            emit stateChanged();
        }
    }
}

void TasksController::saveTask(const QVariantMap &draft)
{
    if (!m_ready || m_mutationBusy) {
        setEditorError(QStringLiteral("Task changes could not be accepted right now."));
        return;
    }
    const qint64 id = draft.value(QStringLiteral("id")).toLongLong();
    storage::TaskInput input = taskInput(draft);
    if (id <= 0 && !input.difficulty) input.difficulty = QString{};
    // Validate omitted child metadata against the existing task's effective
    // difficulty, while leaving the field omitted for the repository merge.
    const bool preserveDifficulty = id > 0 && !input.difficulty;
    if (preserveDifficulty) {
        if (const domain::Task *current = m_model.taskById(id))
            input.difficulty = current->difficulty;
    }
    if (id <= 0) {
        m_mutationBusy = true;
        m_editorSaving = true;
        m_editorConflict = false;
        m_conflictReloadAvailable = false;
        m_conflictReloadMessage.clear();
        m_conflictTaskId = 0;
        setEditorError({});
        setError({});
        emit stateChanged();
        const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_sharedPending.insert(requestId, {Action::Create, 0});
        const auto admission = m_mutations->addTask(requestId, std::move(input), [this] {
            emit stateChanged();
        });
        if (!admission.accepted && m_sharedPending.remove(requestId) > 0) {
            m_mutationBusy = false;
            m_editorSaving = false;
            setEditorError(admission.message);
            emit stateChanged();
        }
        return;
    }
    const domain::AppError validation = domain::normalizeTaskInput(input);
    if (validation.isError()) {
        setEditorError(validation.userMessage());
        emit stateChanged();
        return;
    }
    if (preserveDifficulty) input.difficulty.reset();
    m_mutationBusy = true;
    m_editorSaving = true;
    m_editorConflict = false;
    m_conflictReloadAvailable = false;
    m_conflictReloadMessage.clear();
    m_conflictTaskId = id;
    setEditorError({});
    setError({});
    emit stateChanged();
    const auto operation = m_graph->beginOperation(
        id > 0 ? QStringLiteral("update task") : QStringLiteral("create task"));
    if (!operation.isValid()) { m_mutationBusy = false; m_editorSaving = false; emit stateChanged(); return; }
    const Action action = Action::Update;
    m_pending.insert(operation.id.value, {action, id});
    const auto command = services::TaskService::update(
        id, draft.value(QStringLiteral("revision")).toLongLong(), std::move(input));
    if (!m_graph->submitStorage(operation, command)
        && m_pending.contains(operation.id.value)) {
        m_pending.remove(operation.id.value);
        m_mutationBusy = false;
        m_editorSaving = false;
        setEditorError(QStringLiteral("The task could not be saved."));
        emit stateChanged();
    }
}

void TasksController::onSharedTaskCommitted(const QString &requestId,
                                            const QVariantMap &taskMap, bool created)
{
    const bool guiRequest = m_sharedPending.contains(requestId);
    const domain::Task task = services::TaskService::fromVariantMap(taskMap);
    m_model.applyTask(task); // update an already visible row; do not inject a filtered-out row
    emit taskMutationCommitted(task.id, taskMap, false);
    if (guiRequest) return; // The GUI request refreshes after its correlated final result.
    if (m_pageVisible) refreshAfterMutation();
    else m_externalMutationWhileHidden = true;
    Q_UNUSED(created);
}

void TasksController::onSharedMutationFinished(const services::MutationResult &result)
{
    auto found = m_sharedPending.find(result.requestId);
    if (result.state == QStringLiteral("cancelled")
        && result.kind.startsWith(QStringLiteral("task-"))) {
        emit taskMutationMayHaveCommitted();
        if (m_pageVisible) refreshAfterMutation();
        else m_externalMutationWhileHidden = true;
    }
    if (found == m_sharedPending.end()) return;
    const PendingAction action = found.value();
    m_sharedPending.erase(found);
    m_mutationBusy = false;
    if (action.action == Action::Create) m_editorSaving = false;
    if (result.state != QStringLiteral("succeeded")) {
        const QString message = result.message.isEmpty()
            ? QStringLiteral("The operation did not complete.") : result.message;
        if (action.action == Action::Create) setEditorError(message);
        else setError(message);
        if (result.errorCode == QStringLiteral("conflict")) {
            m_reconcileNextList = true;
            refreshAfterMutation();
        }
        emit stateChanged();
        return;
    }
    if (action.action == Action::Create) {
        m_pageOffset = 0;
        emit editorSaveSucceeded();
        setEditorError({});
        m_editorConflict = false;
        m_conflictReloadAvailable = false;
        setNotification(QStringLiteral("Task added."));
    } else {
        setNotification(QStringLiteral("Task completed."));
    }
    refreshAfterMutation();
    emit stateChanged();
}

void TasksController::deleteTask(qint64 id)
{
    if (!m_ready || m_mutationBusy) return;
    const domain::Task *task = m_model.taskById(id);
    if (!task) return;
    m_mutationBusy = true;
    setError({});
    emit stateChanged();
    const auto operation = m_graph->beginOperation(QStringLiteral("delete task"));
    if (!operation.isValid()) { m_mutationBusy = false; emit stateChanged(); return; }
    m_pending.insert(operation.id.value, {Action::Delete, id});
    if (!m_graph->submitStorage(operation,
            services::TaskService::remove(id, task->revision))) {
        if (m_pending.contains(operation.id.value)) {
            m_pending.remove(operation.id.value);
            m_mutationBusy = false;
            setError(QStringLiteral("Task could not be deleted."));
            emit stateChanged();
        }
    }
}

void TasksController::onStorageFinished(quint64 operationId, const QVariantMap &values,
                                        domain::AppError error)
{
    const auto it = m_pending.find(operationId);
    if (it == m_pending.end()) return;
    const PendingAction action = it.value();
    m_pending.erase(it);
    if (action.action == Action::List) {
        handleListResult(operationId, values, error);
        return;
    }

    if (action.action == Action::ReloadConflict) {
        handleConflictReload(values, error);
        return;
    }

    if (action.action == Action::EditorLoad) {
        handleEditorLoad(action.taskId, values, error);
        return;
    }

    m_mutationBusy = false;
    if (action.action == Action::Create || action.action == Action::Update)
        m_editorSaving = false;
    if (error.isError()) {
        handleMutationError(action, error);
        emit stateChanged();
        return;
    }
    if (error.isCancelled()) {
        emit stateChanged();
        return;
    }

    if (action.action == Action::Delete) {
        m_model.removeTask(action.taskId);
        emit taskMutationCommitted(action.taskId, {}, true);
        setNotification(QStringLiteral("Task deleted."));
    } else {
        const QVariantMap taskMap = taskMapFrom(values);
        const domain::Task task = services::TaskService::fromVariantMap(taskMap);
        m_model.applyTask(task);
        emit taskMutationCommitted(task.id, taskMap, false);
        if (action.action == Action::Create || action.action == Action::Update) {
            if (action.action == Action::Create) m_pageOffset = 0;
            emit editorSaveSucceeded();
            setEditorError({});
            m_editorConflict = false;
            m_conflictReloadAvailable = false;
            setNotification(action.action == Action::Create
                ? QStringLiteral("Task added.") : QStringLiteral("Task saved."));
        } else if (action.action == Action::Priority) {
            setNotification(QStringLiteral("Priority updated."));
        }
    }
    refreshAfterMutation();
    emit stateChanged();
}

void TasksController::refreshAfterMutation()
{
    m_reconcileNextList = true;
    m_filterTimer.start(0);
}

void TasksController::setError(QString message)
{
    if (m_errorMessage == message) return;
    m_errorMessage = std::move(message);
    emit stateChanged();
}

void TasksController::setEditorError(QString message)
{
    if (m_editorErrorMessage == message) return;
    m_editorErrorMessage = std::move(message);
    emit stateChanged();
}

void TasksController::setNotification(QString message)
{
    if (m_notification == message) return;
    m_notification = std::move(message);
    emit notificationChanged();
    emit stateChanged();
}

void TasksController::clearNotification()
{
    setNotification({});
}

} // namespace something::controllers
