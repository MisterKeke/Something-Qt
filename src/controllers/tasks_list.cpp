#include "tasks_controller.h"

#include "../services/task_service.h"

#include <utility>

namespace something::controllers {

void TasksController::refresh()
{
    m_filterTimer.stop();
    if (!m_ready || m_graph->lifecycle().state() != application::ApplicationLifecycle::State::Running)
        return;
    if (m_listOperationId != 0) {
        m_graph->cancelOperation({m_listOperationId});
        m_pending.remove(m_listOperationId);
        m_listOperationId = 0;
    }
    const auto operation = m_graph->beginOperation(QStringLiteral("load tasks"),
                                                    QStringLiteral("task-list"));
    if (!operation.isValid()) return;
    m_listOperationId = operation.id.value;
    m_pending.insert(operation.id.value, {Action::List, 0});
    m_loading = true;
    setError({});
    emit stateChanged();
    const bool submitted = m_graph->submitStorage(operation,
        services::TaskService::list(currentFilter(), m_pageSize));
    if (!submitted && m_pending.contains(operation.id.value)) {
        m_pending.remove(operation.id.value);
        m_listOperationId = 0;
        m_loading = false;
        setError(QStringLiteral("Tasks could not be loaded."));
        emit stateChanged();
    }
}

void TasksController::setFilters(const QVariantMap &filters)
{
    if (m_listOperationId != 0) {
        m_graph->cancelOperation({m_listOperationId});
        m_pending.remove(m_listOperationId);
        m_listOperationId = 0;
        m_loading = false;
    }
    m_filters = filters;
    m_pageOffset = 0;
    m_hasMore = false;
    m_reconcileNextList = false;
    emit filtersChanged();
    emit stateChanged();
    m_filterTimer.start();
}

void TasksController::clearFilters()
{
    setFilters({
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
    });
}

void TasksController::nextPage()
{
    if (!m_hasMore || m_loading) return;
    m_pageOffset += m_pageSize;
    emit stateChanged();
    refresh();
}

void TasksController::previousPage()
{
    if (m_pageOffset <= 0 || m_loading) return;
    m_pageOffset = std::max(0, m_pageOffset - m_pageSize);
    emit stateChanged();
    refresh();
}

storage::TaskFilter TasksController::currentFilter() const
{
    storage::TaskFilter filter;
    filter.query = m_filters.value(QStringLiteral("query")).toString();
    filter.completion = m_filters.value(QStringLiteral("completion"), QStringLiteral("all")).toString();
    filter.priority = m_filters.value(QStringLiteral("priority")).toString();
    filter.difficulty = m_filters.value(QStringLiteral("difficulty")).toString();
    filter.tags = stringList(m_filters.value(QStringLiteral("tags")));
    filter.sort = m_filters.value(QStringLiteral("sort"), QStringLiteral("created_at")).toString();
    filter.direction = m_filters.value(QStringLiteral("direction"), QStringLiteral("desc")).toString();
    filter.limit = m_pageSize + 1;
    filter.offset = m_pageOffset;
    const QString dateMode = m_filters.value(QStringLiteral("dateMode"), QStringLiteral("any")).toString();
    const QDate today = m_clock->localDate();
    if (dateMode == QStringLiteral("exact")) {
        filter.dueDate = m_filters.value(QStringLiteral("exactDate")).toString();
    } else if (dateMode == QStringLiteral("range")) {
        filter.dueFrom = m_filters.value(QStringLiteral("dueFrom")).toString();
        filter.dueTo = m_filters.value(QStringLiteral("dueTo")).toString();
    } else if (dateMode == QStringLiteral("overdue")) {
        filter.overdue = true;
    } else if (dateMode == QStringLiteral("undated")) {
        filter.undated = true;
    } else if (dateMode == QStringLiteral("today")) {
        filter.dueDate = today.toString(Qt::ISODate);
    } else if (dateMode == QStringLiteral("tomorrow")) {
        filter.dueDate = today.addDays(1).toString(Qt::ISODate);
    } else if (dateMode == QStringLiteral("next7")) {
        filter.dueFrom = today.toString(Qt::ISODate);
        filter.dueTo = today.addDays(6).toString(Qt::ISODate);
    }
    return filter;
}

void TasksController::handleListResult(quint64 operationId, const QVariantMap &values,
    domain::AppError error)
{
    if (m_listOperationId == operationId) m_listOperationId = 0;
    m_loading = false;
    if (error.isError()) {
        setError(error.userMessage());
    } else if (!error.isCancelled()) {
        QVector<domain::Task> rows;
        const QVariantList taskRows = values.value(QStringLiteral("tasks")).toList();
        rows.reserve(taskRows.size());
        for (const QVariant &row : taskRows)
            rows.push_back(services::TaskService::fromVariantMap(row.toMap()));
        m_model.setToday(m_clock->localDate());
        if (m_reconcileNextList) m_model.reconcilePage(std::move(rows));
        else m_model.replacePage(std::move(rows));
        m_reconcileNextList = false;
        m_hasMore = values.value(QStringLiteral("hasMore")).toBool();
        setError({});
    }
    emit stateChanged();
}

} // namespace something::controllers
