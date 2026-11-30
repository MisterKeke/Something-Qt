#include "automation_execution_service.h"

#include <QDateTime>
#include <QPointer>
#include <QTimer>

#include <utility>

namespace something::services {

AutomationExecutionService::AutomationExecutionService(QObject *parent)
    : QObject(parent)
{
}

void AutomationExecutionService::setPorts(Ports ports)
{
    m_ports = std::move(ports);
}

bool AutomationExecutionService::start(const QString &executionId,
    const domain::AutomationRule &rule, const domain::AutomationEvent &event)
{
    if (executionId.isEmpty() || m_running.contains(executionId)) return false;
    RunningExecution execution;
    execution.rule = rule;
    execution.event = event;
    m_running.insert(executionId, std::move(execution));
    return true;
}

QStringList AutomationExecutionService::executionIds() const
{
    return m_running.keys();
}

QVector<AutomationExecutionService::ExecutionSnapshot>
AutomationExecutionService::executions() const
{
    QVector<ExecutionSnapshot> result;
    result.reserve(m_running.size());
    for (auto it = m_running.cbegin(); it != m_running.cend(); ++it) {
        result.push_back({it.key(), it->rule, it->event, it->stopping,
                          it->launchInFlight});
    }
    return result;
}

std::optional<AutomationExecutionService::ExecutionSnapshot>
AutomationExecutionService::execution(const QString &executionId) const
{
    const auto it = m_running.constFind(executionId);
    if (it == m_running.cend()) return std::nullopt;
    return ExecutionSnapshot{executionId, it->rule, it->event, it->stopping,
                             it->launchInFlight};
}

void AutomationExecutionService::runNextAction(const QString &executionId)
{
    auto it = m_running.find(executionId);
    if (it == m_running.end()) return;
    if (it->stopping) {
        finish(executionId,
            it->requestedFinalStatus.isEmpty() ? QStringLiteral("canceled")
                                               : it->requestedFinalStatus,
            it->requestedFinalError);
        return;
    }
    if (!mayContinue(it->rule)) {
        finish(executionId, QStringLiteral("canceled"),
            QStringLiteral("Rule was disabled, changed, or paused before the action ran."));
        return;
    }
    while (it->nextAction < it->rule.actions.size()
           && !it->rule.actions.at(it->nextAction).enabled) {
        const auto action = it->rule.actions.at(it->nextAction++);
        const ActionRequest request = prepareAction(executionId, *it, action);
        completeAction(request, QStringLiteral("skipped"),
                       QStringLiteral("Action is disabled."));
        return;
    }
    if (it->nextAction >= it->rule.actions.size()) {
        finish(executionId, QStringLiteral("succeeded"), {});
        return;
    }
    const int delay = it->rule.actions.at(it->nextAction).delayMs;
    if (delay > 0) {
        QTimer::singleShot(delay, this, [this, executionId] {
            executeCurrentAction(executionId);
        });
    } else {
        executeCurrentAction(executionId);
    }
}

void AutomationExecutionService::executeCurrentAction(const QString &executionId)
{
    auto it = m_running.find(executionId);
    if (it == m_running.end()) return;
    if (it->stopping || !mayContinue(it->rule)) {
        finish(executionId, QStringLiteral("canceled"),
            QStringLiteral("Execution was canceled before the delayed action ran."));
        return;
    }
    const domain::AutomationAction action = it->rule.actions.at(it->nextAction++);
    const ActionRequest request = prepareAction(executionId, *it, action);
    it->actionDispatchInFlight = true;
    if (m_ports.executeAction) {
        m_ports.executeAction(request);
        // An adapter may be asynchronous. Keep the dispatch marked in flight only
        // until the adapter returns; completeAction clears it for synchronous replies.
        auto current = m_running.find(executionId);
        if (current != m_running.end()
            && current->currentAction.sequence == request.sequence)
            current->actionDispatchInFlight = false;
    } else {
        completeAction(request, QStringLiteral("failed"),
                        QStringLiteral("Automation action execution is unavailable."));
    }
}

void AutomationExecutionService::completeAction(const ActionRequest &request,
    QString status, QString errorMessage, bool persistIfRetired)
{
    auto it = m_running.find(request.executionId);
    if (it == m_running.end()) {
        if (persistIfRetired) {
            persistActionResult(request, std::move(status), std::move(errorMessage));
        }
        return;
    }
    if (it->currentAction.sequence != request.sequence || it->actionResultPending) return;
    it->actionDispatchInFlight = false;
    it->launchInFlight = false;
    it->actionResultPending = true;
    persistActionResult(request, std::move(status), std::move(errorMessage));
}

void AutomationExecutionService::requestFinish(const QString &executionId,
    QString status, QString errorMessage)
{
    auto it = m_running.find(executionId);
    if (it == m_running.end()) return;
    if ((it->launchInFlight || it->actionDispatchInFlight)
        && status == QStringLiteral("canceled")) {
        it->stopping = true;
        it->requestedFinalStatus = std::move(status);
        it->requestedFinalError = std::move(errorMessage);
        it->launchCancellation.requestCancellation();
        return;
    }
    finish(executionId, std::move(status), std::move(errorMessage));
}

std::optional<application::CancellationSource>
AutomationExecutionService::beginCancellableLaunch(const QString &executionId)
{
    auto it = m_running.find(executionId);
    if (it == m_running.end()) return std::nullopt;
    it->launchInFlight = true;
    return it->launchCancellation;
}

QString AutomationExecutionService::utcNow() const
{
    if (m_ports.utcNow) return m_ports.utcNow();
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

bool AutomationExecutionService::mayContinue(const domain::AutomationRule &rule) const
{
    return !m_ports.mayContinue || m_ports.mayContinue(rule);
}

AutomationExecutionService::ActionRequest AutomationExecutionService::prepareAction(
    const QString &executionId, RunningExecution &execution,
    const domain::AutomationAction &action)
{
    ActionRequest request;
    request.executionId = executionId;
    request.rule = execution.rule;
    request.event = execution.event;
    request.action = action;
    request.startedAtUtc = utcNow();
    request.sequence = ++m_nextActionSequence;
    execution.currentAction = request;
    execution.actionResultPending = false;
    return request;
}

void AutomationExecutionService::persistActionResult(const ActionRequest &request,
    QString status, QString errorMessage)
{
    ActionResultRequest result;
    result.action = request;
    result.finishedAtUtc = utcNow();
    result.status = std::move(status);
    result.errorMessage = std::move(errorMessage);
    if (!m_ports.saveActionResult) {
        actionResultPersisted(result,
            domain::AppError(domain::ErrorCategory::Storage));
        return;
    }

    QPointer<AutomationExecutionService> guard(this);
    m_ports.saveActionResult(result, [guard, result](domain::AppError error) {
        if (guard) guard->actionResultPersisted(result, error);
    });
}

void AutomationExecutionService::actionResultPersisted(
    const ActionResultRequest &request, domain::AppError error)
{
    auto it = m_running.find(request.action.executionId);
    if (it == m_running.end()
        || it->currentAction.sequence != request.action.sequence
        || !it->actionResultPending)
        return;
    it->actionResultPending = false;
    if (error.isError()) {
        finish(request.action.executionId, QStringLiteral("failed"),
               QStringLiteral("Action result could not be saved."));
        return;
    }
    if (request.status != QStringLiteral("succeeded")
        && request.status != QStringLiteral("skipped")) {
        finish(request.action.executionId, request.status, request.errorMessage);
        return;
    }
    runNextAction(request.action.executionId);
}

void AutomationExecutionService::finish(const QString &executionId,
    QString status, QString errorMessage)
{
    auto it = m_running.find(executionId);
    if (it == m_running.end()) return;
    if (it->stopping && !it->requestedFinalStatus.isEmpty()) {
        status = it->requestedFinalStatus;
        errorMessage = it->requestedFinalError;
    }
    FinishRequest request;
    request.executionId = executionId;
    request.rule = it->rule;
    request.event = it->event;
    request.status = std::move(status);
    request.errorMessage = std::move(errorMessage);
    request.finishedAtUtc = utcNow();
    it->launchCancellation.requestCancellation();
    m_running.erase(it);
    if (m_ports.saveExecutionFinish) m_ports.saveExecutionFinish(request);
}

} // namespace something::services
