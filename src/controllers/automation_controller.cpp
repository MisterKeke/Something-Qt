#include "automation_controller.h"

#include "../application/operation_coordinator.h"
#include "../storage/repositories.h"
#include "background_controller.h"

#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QThread>
#include <QUuid>
#include <algorithm>

namespace something::controllers {
namespace {
using namespace something;

QString usageIdentityForPath(const QString &path)
{
    if (path.trimmed().isEmpty()) return {};
    const QString normalized = QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toCaseFolded();
    return QStringLiteral("path:") + normalized;
}
}

AutomationController::AutomationController(
    application::ApplicationServiceGraph *graph,
    services::ApplicationMutationWorkflow *mutations,
    services::ApplicationUsageService *usage,
    platform::DesktopApplicationsPlatform *desktopPlatform,
    BackgroundController *background, QObject *parent,
    std::function<bool(const QUrl &)> openUrl, const domain::Clock *clock)
    : QObject(parent), m_graph(graph), m_mutations(mutations), m_usage(usage),
      m_clock(clock), m_actionDispatcher(&m_executionService)
{
    Q_ASSERT(m_graph);
    if (!openUrl) openUrl = [](const QUrl &url) { return QDesktopServices::openUrl(url); };

    const auto mayContinue = [this](const domain::AutomationRule &rule) {
        const auto current = m_rules.constFind(rule.id);
        return !m_stopping && !m_paused && !m_profileMaintenance
            && current != m_rules.cend() && current->enabled
            && current->revision == rule.revision;
    };
    services::AutomationActionDispatcher::Ports dispatchPorts;
    dispatchPorts.desktopPlatform = desktopPlatform;
    dispatchPorts.mayContinue = mayContinue;
    dispatchPorts.openUrl = std::move(openUrl);
    QPointer<BackgroundController> guardedBackground(background);
    dispatchPorts.showNotification = [guardedBackground](const QString &title,
                                                          const QString &message) {
        services::AutomationActionDispatcher::NotificationPresentation presentation;
        const quint64 previousSequence = guardedBackground
            ? guardedBackground->notificationSequence() : 0;
        presentation.shown = guardedBackground
            && guardedBackground->showAutomationNotification(title, message);
        presentation.queuedForInAppDelivery = presentation.shown && guardedBackground
            && guardedBackground->notificationSequence() != previousSequence;
        return presentation;
    };
    dispatchPorts.lookupTarget = [this](storage::StorageCommand command, QString purpose,
        services::AutomationActionDispatcher::LookupCompletion completed) {
        submitStorage(std::move(command), std::move(completed), std::move(purpose));
    };
    dispatchPorts.submitLaunch = [this](services::BoundedWorkerPool::ValueWork work,
        QString purpose, services::AutomationActionDispatcher::ValueCompletion completed) {
        submitValue(std::move(work), std::move(completed), std::move(purpose));
    };
    dispatchPorts.recordLaunchTargets = [this](
        const services::AutomationActionDispatcher::ActionRequest &request,
        const QVariantMap &targetValues, bool setup) {
        noteAutomatedLaunchTargets(request, targetValues, setup);
    };
    m_actionDispatcher.setPorts(std::move(dispatchPorts));

    services::AutomationExecutionService::Ports executionPorts;
    executionPorts.utcNow = [] {
        return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    };
    executionPorts.mayContinue = mayContinue;
    executionPorts.executeAction = [this](
        const services::AutomationExecutionService::ActionRequest &request) {
        m_actionDispatcher.dispatch(request);
    };
    executionPorts.saveActionResult = [this](
        const services::AutomationExecutionService::ActionResultRequest &request,
        services::AutomationExecutionService::PersistenceCompletion completed) {
        persistActionResult(request, std::move(completed));
    };
    executionPorts.saveExecutionFinish = [this](
        const services::AutomationExecutionService::FinishRequest &request) {
        persistExecutionFinish(request);
    };
    m_executionService.setPorts(std::move(executionPorts));
    m_profileMaintenance = m_graph->isProfileMaintenance();
    connect(m_graph, &application::ApplicationServiceGraph::storageOperationFinished,
            this, &AutomationController::onStorageFinished);
    connect(m_graph, &application::ApplicationServiceGraph::profileMaintenanceChanged,
            this, &AutomationController::onProfileMaintenanceChanged);
    connect(m_graph, &application::ApplicationServiceGraph::expensiveValueJobFinished,
            this, &AutomationController::onValueFinished);
    connect(&m_graph->lifecycle(), &application::ApplicationLifecycle::stateChanged,
            this, [this](application::ApplicationLifecycle::State state) {
        if (state == application::ApplicationLifecycle::State::Running) reload();
        else if (state == application::ApplicationLifecycle::State::ShuttingDown) {
            m_stopping = true;
            m_tickTimer.stop();
        }
    });
    if (m_mutations) {
        connect(m_mutations, &services::ApplicationMutationWorkflow::taskCompletionCommitted,
                this, &AutomationController::onTaskCompletionCommitted);
    }
    if (m_usage) {
        connect(m_usage, &services::ApplicationUsageService::applicationSessionStarted,
                this, &AutomationController::onApplicationSessionStarted);
        connect(m_usage, &services::ApplicationUsageService::applicationStateChanged,
                this, &AutomationController::onApplicationStateChanged);
        connect(m_usage, &services::ApplicationUsageService::applicationSessionEnded,
                this, [this](const QString &, const QString &sessionId, const QString &, const QString &) {
            m_chainDepthBySession.remove(sessionId);
            m_foregroundBySession.remove(sessionId);
        });
    }
    m_tickTimer.setInterval(15000);
    connect(&m_tickTimer, &QTimer::timeout, this, [this] {
        const QDateTime now = QDateTime::currentDateTimeUtc();
        for (auto it = m_automatedLaunchDepthByIdentity.begin();
             it != m_automatedLaunchDepthByIdentity.end();) {
            if (!it->second.isValid() || it->second <= now) it = m_automatedLaunchDepthByIdentity.erase(it);
            else ++it;
        }
        checkOverdueTasks();
        checkScheduledRules();
    });
    if (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Running
        && !m_profileMaintenance)
        reload();
}

QVariantList AutomationController::rules() const
{
    QVector<domain::AutomationRule> sorted;
    sorted.reserve(m_rules.size());
    for (const auto &rule : m_rules) sorted.push_back(rule);
    std::sort(sorted.begin(), sorted.end(), [](const auto &left, const auto &right) {
        return QString::compare(left.name, right.name, Qt::CaseInsensitive) < 0;
    });
    QVariantList result;
    result.reserve(sorted.size());
    for (const auto &rule : sorted) result.push_back(ruleToMap(rule));
    return result;
}

void AutomationController::reload()
{
    if (m_stopping) return;
    if (m_rulesReloadPending) {
        m_ruleReloadAgain = true;
        return;
    }
    m_rulesReloadPending = true;
    const bool recover = !m_recoveryStarted;
    const QString historyCutoff = QDateTime::currentDateTimeUtc().addDays(-365)
        .toString(Qt::ISODateWithMs);
    m_recoveryStarted = true;
    submitStorage([recover, historyCutoff](storage::StorageRepositories &repositories,
                     const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        if (recover) {
            const auto recovered = repositories.automations.cancelUnfinished(utcNow());
            if (!recovered.succeeded()) return storage::StorageReply{{}, {}, recovered.error};
        }
        const auto pruned = repositories.automations.pruneHistory(historyCutoff);
        if (!pruned.succeeded()) return storage::StorageReply{{}, {}, pruned.error};
        const auto rows = repositories.automations.rules();
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        QVariantList ruleMaps;
        QVariantMap lastAttempted;
        for (const auto &rule : rows.value) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            ruleMaps.push_back(AutomationController::ruleToMap(rule));
            lastAttempted.insert(rule.id, rule.lastExecutionRequestedAtUtc);
        }
        const auto paused = repositories.preferences.get(QStringLiteral("automation.paused"));
        if (!paused.succeeded()
            && paused.error.category() != domain::ErrorCategory::NotFound)
            return storage::StorageReply{{}, {}, paused.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rules"), ruleMaps);
        reply.values.insert(QStringLiteral("lastAttempted"), lastAttempted);
        reply.values.insert(QStringLiteral("paused"),
            paused.succeeded() && paused.value == QStringLiteral("1"));
        return reply;
    }, [this, recover](const QVariantMap &values, domain::AppError error) {
        if (error.isError() || error.isCancelled()) {
            if (recover) m_recoveryStarted = false;
            m_errorMessage = QStringLiteral("Automation rules could not be loaded.");
            if (m_stopping) {
                m_rulesReloadPending = false;
                m_waitingForRules.clear();
                m_waitingForRulesIds.clear();
            } else if (m_ruleReloadAgain) {
                m_ruleReloadAgain = false;
                m_rulesReloadPending = false;
                reload();
            } else if (!m_ruleReloadRetryScheduled) {
                m_ruleReloadRetryScheduled = true;
                QTimer::singleShot(1000, this, [this] {
                    m_ruleReloadRetryScheduled = false;
                    if (!m_stopping && m_rulesReloadPending) {
                        m_rulesReloadPending = false;
                        reload();
                    }
                });
            }
            emit stateChanged();
            return;
        }
        m_rules.clear();
        for (const QVariant &value : values.value(QStringLiteral("rules")).toList()) {
            auto rule = ruleFromMap(value.toMap());
            m_rules.insert(rule.id, std::move(rule));
        }
        m_lastAttemptedByRule.clear();
        const QVariantMap attempted = values.value(QStringLiteral("lastAttempted")).toMap();
        for (auto it = attempted.cbegin(); it != attempted.cend(); ++it)
            m_lastAttemptedByRule.insert(it.key(), QDateTime::fromString(
                it.value().toString(), Qt::ISODateWithMs).toUTC());
        m_paused = values.value(QStringLiteral("paused")).toBool();
        m_ready = true;
        if (m_stopping) {
            m_rulesReloadPending = false;
            m_waitingForRules.clear();
            m_waitingForRulesIds.clear();
            emit stateChanged();
            return;
        }
        if (recover) {
            m_firstScheduleScan = true;
            m_lastScheduleMinute.clear();
        }
        m_errorMessage.clear();
        if (m_ruleReloadAgain && !m_stopping) {
            m_ruleReloadAgain = false;
            m_rulesReloadPending = false;
            reload();
            emit stateChanged();
            return;
        }
        m_rulesReloadPending = false;
        QStringList staleExecutions;
        for (const auto &execution : m_executionService.executions()) {
            if (execution.stopping) continue;
            const auto rule = m_rules.constFind(execution.rule.id);
            if (m_paused || rule == m_rules.cend() || !rule->enabled
                || rule->revision != execution.rule.revision)
                staleExecutions.push_back(execution.executionId);
        }
        for (const QString &executionId : staleExecutions)
            finishExecution(executionId, QStringLiteral("canceled"),
                            QStringLiteral("The reloaded rules no longer allow this execution."));
        if (!m_tickTimer.isActive()) m_tickTimer.start();
        drainWaitingForRules();
        emit stateChanged();
    }, QStringLiteral("load automation rules"));
}

void AutomationController::saveRule(QVariantMap map, qint64 expectedRevision)
{
    if (!m_ready || m_stopping) return;
    domain::AutomationRule rule = ruleFromMap(map);
    if (rule.sourceTaskId > 0) {
        m_errorMessage = QStringLiteral("Task-specific automations are managed from the Task Editor.");
        emit stateChanged();
        return;
    }
    submitStorage([rule = std::move(rule), expectedRevision](storage::StorageRepositories &repositories,
                    const std::function<bool()> &cancelled) mutable {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto saved = repositories.automations.saveRule(std::move(rule), expectedRevision);
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rule"), ruleToMap(saved.value));
        return reply;
    }, [this](const QVariantMap &values, domain::AppError error) {
        if (error.isError() || error.isCancelled()) {
            m_errorMessage = error.category() == domain::ErrorCategory::Conflict
                ? QStringLiteral("This rule changed elsewhere. Reload it before saving again.")
                : QStringLiteral("The automation rule could not be saved. Check its trigger and actions.");
        } else {
            auto rule = ruleFromMap(values.value(QStringLiteral("rule")).toMap());
            const QString id = rule.id;
            const qint64 revision = rule.revision;
            const bool enabled = rule.enabled;
            m_rules.insert(id, std::move(rule));
            QStringList staleExecutions;
            for (const auto &execution : m_executionService.executions()) {
                if (execution.rule.id == id
                    && (!enabled || execution.rule.revision != revision))
                    staleExecutions.push_back(execution.executionId);
            }
            for (const QString &executionId : staleExecutions)
                finishExecution(executionId, QStringLiteral("canceled"),
                    QStringLiteral("Rule was disabled or changed before the action completed."));
            m_errorMessage.clear();
            emit ruleSaved(id);
        }
        emit stateChanged();
    }, QStringLiteral("save automation rule"));
}

void AutomationController::deleteRule(const QString &ruleId)
{
    if (!m_ready || !m_rules.contains(ruleId) || m_rules.value(ruleId).sourceTaskId > 0) return;
    submitStorage([ruleId](storage::StorageRepositories &repositories,
                           const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto deleted = repositories.automations.removeRule(ruleId);
        if (!deleted.succeeded()) return storage::StorageReply{{}, {}, deleted.error};
        return storage::StorageReply{};
    }, [this, ruleId](const QVariantMap &, domain::AppError error) {
        if (error.isError()) m_errorMessage = QStringLiteral("The automation rule could not be deleted.");
        else {
            m_rules.remove(ruleId);
            for (const auto &execution : m_executionService.executions()) {
                if (execution.rule.id == ruleId)
                    finishExecution(execution.executionId, QStringLiteral("canceled"),
                                    QStringLiteral("The rule was deleted before completion."));
            }
            emit ruleDeleted(ruleId);
        }
        emit stateChanged();
    }, QStringLiteral("delete automation rule"));
}

void AutomationController::duplicateRule(const QString &ruleId)
{
    const auto it = m_rules.constFind(ruleId);
    if (it == m_rules.cend() || it->sourceTaskId > 0) return;
    auto copy = ruleToMap(it.value());
    copy.remove(QStringLiteral("id"));
    copy.insert(QStringLiteral("sourceTaskId"), 0);
    copy.insert(QStringLiteral("name"), it->name + QStringLiteral(" copy"));
    copy.insert(QStringLiteral("revision"), 0);
    QVariantList actionMaps;
    for (const QVariant &item : copy.value(QStringLiteral("actions")).toList()) {
        QVariantMap action = item.toMap();
        action.remove(QStringLiteral("id"));
        actionMaps.push_back(action);
    }
    copy.insert(QStringLiteral("actions"), actionMaps);
    saveRule(copy, 0);
}

void AutomationController::setRuleEnabled(const QString &ruleId, bool enabled)
{
    const auto it = m_rules.constFind(ruleId);
    if (it == m_rules.cend() || it->sourceTaskId > 0 || it->enabled == enabled) return;
    QVariantMap map = ruleToMap(it.value());
    map.insert(QStringLiteral("enabled"), enabled);
    saveRule(map, it->revision);
}

void AutomationController::setPaused(bool paused)
{
    if (m_paused == paused || m_stopping) return;
    submitStorage([paused](storage::StorageRepositories &repositories,
                           const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto saved = repositories.preferences.set(QStringLiteral("automation.paused"),
            paused ? QStringLiteral("1") : QStringLiteral("0"));
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        return storage::StorageReply{};
    }, [this, paused](const QVariantMap &, domain::AppError error) {
        if (error.isError()) m_errorMessage = QStringLiteral("The automation pause state could not be saved.");
        else {
            m_paused = paused;
            m_errorMessage.clear();
            if (paused) {
                const QStringList running = m_executionService.executionIds();
                for (const QString &executionId : running)
                    finishExecution(executionId, QStringLiteral("canceled"),
                                    QStringLiteral("Automations were paused."));
            }
        }
        emit stateChanged();
    }, QStringLiteral("save automation pause state"));
}

void AutomationController::prepareShutdown()
{
    if (m_shutdownPreparing) return;
    m_shutdownPreparing = true;
    m_stopping = true;
    m_tickTimer.stop();
    m_admissionQueue.clear();
    m_pendingClaimKeys.clear();
    m_waitingForRules.clear();
    m_waitingForRulesIds.clear();
    const QStringList executionIds = m_executionService.executionIds();
    for (const QString &executionId : executionIds)
        finishExecution(executionId, QStringLiteral("canceled"),
                        QStringLiteral("Application is shutting down."));
    maybeFinishShutdownPreparation();
}

void AutomationController::maybeFinishShutdownPreparation()
{
    if (!m_shutdownPreparing || m_shutdownPreparationReported
        || m_claimsPending > 0 || m_shutdownStatusWrites > 0 || m_pendingActionResultWrites > 0
        || m_executionService.hasActiveExecutions()) return;
    m_shutdownPreparationReported = true;
    QString diagnostic;
    if (m_shutdownStatusWritesFailed) {
        diagnostic = QStringLiteral("One or more automation execution statuses could not be saved.");
    } else if (m_shutdownActionResultsFailed) {
        diagnostic = QStringLiteral("One or more automation action results could not be saved.");
    }
    emit shutdownPreparationFinished(diagnostic.isEmpty(), diagnostic);
}

void AutomationController::loadHistory(const QString &ruleId, const QString &status,
    const QString &triggerType, int offset, const QString &startDate, const QString &endDate)
{
    const quint64 generation = ++m_historyRequestGeneration;
    const QDate start = startDate.isEmpty() ? QDate{} : QDate::fromString(startDate, Qt::ISODate);
    const QDate end = endDate.isEmpty() ? QDate{} : QDate::fromString(endDate, Qt::ISODate);
    if ((!startDate.isEmpty() && !start.isValid()) || (!endDate.isEmpty() && !end.isValid())
        || (start.isValid() && end.isValid() && start > end)) {
        m_history.clear();
        m_historyHasMore = false;
        m_errorMessage = QStringLiteral("Enter a valid local date range in YYYY-MM-DD format.");
        emit stateChanged();
        return;
    }
    const QString startUtc = start.isValid()
        ? QDateTime(start, QTime(0, 0)).toUTC().toString(Qt::ISODateWithMs) : QString();
    const QString endExclusiveUtc = end.isValid()
        ? QDateTime(end.addDays(1), QTime(0, 0)).toUTC().toString(Qt::ISODateWithMs) : QString();
    submitStorage([ruleId, status, triggerType, offset, startUtc, endExclusiveUtc](storage::StorageRepositories &repositories,
                    const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto page = repositories.automations.history(ruleId, status, triggerType,
            startUtc, endExclusiveUtc, 50, offset);
        if (!page.succeeded()) return storage::StorageReply{{}, {}, page.error};
        storage::StorageReply reply; reply.values.insert(QStringLiteral("history"), page.value); return reply;
    }, [this, offset, generation](const QVariantMap &values, domain::AppError error) {
        if (generation != m_historyRequestGeneration) return;
        if (error.isError()) m_errorMessage = QStringLiteral("Automation execution history could not be loaded.");
        else {
            const QVariantList page = values.value(QStringLiteral("history")).toList();
            if (offset == 0) m_history = page;
            else m_history.append(page);
            while (m_history.size() > 500) m_history.removeFirst();
            m_historyHasMore = page.size() == 50;
            m_errorMessage.clear();
        }
        emit stateChanged();
    }, QStringLiteral("load automation execution history"));
}

void AutomationController::clearMessages()
{
    m_errorMessage.clear(); m_notification.clear(); emit stateChanged();
}

bool AutomationController::submitStorage(storage::StorageCommand command,
    std::function<void(const QVariantMap &, domain::AppError)> completed, QString purpose,
    bool allowDuringShutdown)
{
    if (m_stopping && !allowDuringShutdown) return false;
    const auto operation = m_graph->beginOperation(std::move(purpose));
    if (!operation.isValid()) {
        if (completed) completed({}, domain::AppError(domain::ErrorCategory::Busy));
        return false;
    }
    const quint64 id = operation.id.value;
    m_operations.insert(id, {operation, std::move(completed)});
    if (m_graph->submitStorage(operation, std::move(command))) return true;
    auto pending = m_operations.take(id);
    if (pending.completed) pending.completed({}, domain::AppError(domain::ErrorCategory::Busy));
    return false;
}

bool AutomationController::submitValue(services::BoundedWorkerPool::ValueWork work,
    std::function<void(const QVariantMap &, domain::AppError)> completed, QString purpose)
{
    if (m_stopping) return false;
    const auto operation = m_graph->beginOperation(std::move(purpose));
    if (!operation.isValid()) {
        if (completed) completed({}, domain::AppError(domain::ErrorCategory::Busy));
        return false;
    }
    const quint64 id = operation.id.value;
    m_valueOperations.insert(id, std::move(completed));
    if (m_graph->submitExpensiveValue(operation, std::move(work))) return true;
    auto callback = m_valueOperations.take(id);
    if (callback) callback({}, domain::AppError(domain::ErrorCategory::Busy));
    return false;
}

void AutomationController::onStorageFinished(quint64 operationId,
    const QVariantMap &values, domain::AppError error)
{
    auto it = m_operations.find(operationId);
    if (it == m_operations.end()) return;
    auto callback = std::move(it->completed);
    m_operations.erase(it);
    if (callback) callback(values, error);
}

void AutomationController::onValueFinished(quint64 operationId,
    const QVariantMap &values, domain::AppError error)
{
    auto it = m_valueOperations.find(operationId);
    if (it == m_valueOperations.end()) return;
    auto callback = std::move(it.value());
    m_valueOperations.erase(it);
    if (callback) callback(values, error);
}

void AutomationController::receiveEvent(domain::AutomationEvent event,
                                        const QStringList &claimedRuleIds)
{
    if (m_stopping || domain::AutomationRules::validateEvent(event).isError()) return;
    if (m_paused) return;
    if (!m_ready || m_rulesReloadPending || m_profileMaintenance) {
        queueUntilRulesReady(std::move(event));
        return;
    }
    QVector<domain::AutomationRule> matchingRules;
    for (const auto &rule : m_rules) {
        if (claimedRuleIds.contains(rule.id)) continue;
        if (!domain::AutomationRules::triggerMatches(rule, event)
            || !domain::AutomationRules::conditionsMatch(rule, event)) continue;
        if (rule.enabled) matchingRules.push_back(rule);
    }
    std::sort(matchingRules.begin(), matchingRules.end(), [](const auto &left, const auto &right) {
        return left.id < right.id;
    });
    for (const auto &rule : matchingRules) enqueueAdmission(rule, event);
    pumpAdmissionQueue();
}

void AutomationController::queueUntilRulesReady(domain::AutomationEvent event)
{
    if (m_waitingForRulesIds.contains(event.id)) return;
    constexpr qsizetype maximumWaitingEvents = 256;
    if (m_waitingForRules.size() >= maximumWaitingEvents) {
        const QString message = QStringLiteral(
            "Automation rules are loading or profile maintenance is active; the waiting event limit was reached.");
        if (m_errorMessage != message) {
            m_errorMessage = message;
            emit stateChanged();
        }
        return;
    }
    m_waitingForRulesIds.insert(event.id);
    m_waitingForRules.enqueue(std::move(event));
}

void AutomationController::drainWaitingForRules()
{
    if (m_rulesReloadPending || !m_ready || m_stopping || m_profileMaintenance) return;
    while (!m_waitingForRules.isEmpty()) {
        domain::AutomationEvent event = m_waitingForRules.dequeue();
        m_waitingForRulesIds.remove(event.id);
        receiveEvent(std::move(event));
    }
}

void AutomationController::onProfileMaintenanceChanged(bool active)
{
    if (m_profileMaintenance == active) return;
    m_profileMaintenance = active;
    if (active) {
        m_tickTimer.stop();
        const QStringList running = m_executionService.executionIds();
        for (const QString &executionId : running)
            finishExecution(executionId, QStringLiteral("canceled"),
                QStringLiteral("Profile maintenance began before the action completed."));
        while (!m_admissionQueue.isEmpty()) {
            AdmissionCandidate candidate = m_admissionQueue.dequeue();
            m_pendingClaimKeys.remove(candidate.key);
            queueUntilRulesReady(candidate.event);
        }
        return;
    }

    if (m_stopping) return;
    reload();
    while (!m_maintenanceClaims.isEmpty()) {
        const DeferredMaintenanceClaim claim = m_maintenanceClaims.dequeue();
        finishClaimAsSkipped(claim.executionId, claim.candidate.rule,
            claim.candidate.event, QStringLiteral("canceled"),
            QStringLiteral("Profile maintenance began before the action could start."));
    }
}

void AutomationController::enqueueAdmission(const domain::AutomationRule &rule,
    const domain::AutomationEvent &event)
{
    QString key = rule.id;
    key.append(QChar(0x1f));
    key.append(event.id);
    if (m_pendingClaimKeys.contains(key)) return;
    constexpr int maximumQueuedClaims = 256;
    if (m_admissionQueue.size() + m_claimsPending >= maximumQueuedClaims) {
        m_errorMessage = QStringLiteral("Automation admission is busy; some new events were not queued.");
        emit stateChanged();
        return;
    }
    m_pendingClaimKeys.insert(key);
    m_admissionQueue.enqueue({key, rule, event});
}

void AutomationController::pumpAdmissionQueue()
{
    if (m_stopping || m_profileMaintenance) return;
    constexpr int maximumClaimsInFlight = 32;
    while (m_claimsPending < maximumClaimsInFlight && !m_admissionQueue.isEmpty()) {
        AdmissionCandidate candidate = m_admissionQueue.dequeue();
        claimExecution(std::move(candidate));
    }
}

void AutomationController::claimExecution(AdmissionCandidate candidate)
{
    ++m_claimsPending;
    const QString executionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString requestedAt = utcNow();
    const domain::AutomationRule rule = candidate.rule;
    const domain::AutomationEvent event = candidate.event;
    submitStorage([executionId, rule, event, requestedAt](storage::StorageRepositories &repositories,
                    const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto inserted = repositories.automations.insertExecution(
            executionId, rule.id, rule.name, event, requestedAt);
        if (!inserted.succeeded()) return storage::StorageReply{{}, {}, inserted.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("inserted"), inserted.value);
        return reply;
    }, [this, candidate = std::move(candidate), executionId, rule, event]
       (const QVariantMap &values, domain::AppError error) {
        m_claimsPending = qMax(0, m_claimsPending - 1);
        if (error.isError() && error.category() == domain::ErrorCategory::Busy && !m_stopping) {
            if (m_profileMaintenance) {
                m_pendingClaimKeys.remove(candidate.key);
                queueUntilRulesReady(candidate.event);
                maybeFinishShutdownPreparation();
                return;
            }
            m_admissionQueue.prepend(candidate);
            if (!m_admissionRetryScheduled) {
                m_admissionRetryScheduled = true;
                QTimer::singleShot(250, this, [this] {
                    m_admissionRetryScheduled = false;
                    pumpAdmissionQueue();
                });
            }
            return;
        }
        m_pendingClaimKeys.remove(candidate.key);
        if (error.isError() || error.isCancelled() || !values.value(QStringLiteral("inserted")).toBool()) {
            maybeFinishShutdownPreparation();
            pumpAdmissionQueue();
            return;
        }
        if (m_stopping) {
            const QString finishedAt = utcNow();
            ++m_shutdownStatusWrites;
            submitStorage([executionId, finishedAt](storage::StorageRepositories &repositories,
                            const std::function<bool()> &cancelled) {
                if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
                const auto result = repositories.automations.updateExecution(executionId,
                    QStringLiteral("canceled"), {}, finishedAt,
                    QStringLiteral("Application shut down before the action started."));
                if (!result.succeeded()) return storage::StorageReply{{}, {}, result.error};
                return storage::StorageReply{};
            }, [this](const QVariantMap &, domain::AppError saveError) {
                --m_shutdownStatusWrites;
                if (saveError.isError()) m_shutdownStatusWritesFailed = true;
                maybeFinishShutdownPreparation();
            }, QStringLiteral("cancel unstarted automation on shutdown"), true);
            maybeFinishShutdownPreparation();
            return;
        }
        if (m_profileMaintenance) {
            m_maintenanceClaims.enqueue({executionId, candidate});
            maybeFinishShutdownPreparation();
            return;
        }
        const auto current = m_rules.constFind(rule.id);
        if (current == m_rules.cend() || !current->enabled || current->revision != rule.revision) {
            finishClaimAsSkipped(executionId, rule, event, QStringLiteral("canceled"),
                QStringLiteral("Rule changed or was disabled before the action started."));
            pumpAdmissionQueue();
            return;
        }
        if (m_paused) {
            finishClaimAsSkipped(executionId, rule, event, QStringLiteral("skipped"),
                                 QStringLiteral("Automations are paused."));
            pumpAdmissionQueue();
            return;
        }
        int cooldown = rule.cooldownSeconds;
        if (rule.triggerType == QStringLiteral("application.foreground_entered"))
            cooldown = qMax(cooldown, 5);
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const QDateTime last = m_lastAttemptedByRule.value(rule.id);
        QString blockedReason;
        if (cooldown > 0 && last.isValid() && last.secsTo(now) < cooldown)
            blockedReason = QStringLiteral("Rule cooldown is active.");
        else if (event.chainDepth >= 5)
            blockedReason = QStringLiteral("Automation chain depth limit reached.");
        else if (m_executionService.activeCount() + m_claimsPending >= 100)
            blockedReason = QStringLiteral("Maximum pending automation executions reached.");
        while (!m_executionRateWindow.isEmpty()
               && m_executionRateWindow.head().secsTo(now) >= 60)
            m_executionRateWindow.dequeue();
        if (blockedReason.isEmpty() && m_executionRateWindow.size() >= 20)
            blockedReason = QStringLiteral("Automation rate limit reached.");
        if (!blockedReason.isEmpty()) {
            finishClaimAsSkipped(executionId, rule, event, QStringLiteral("skipped"), blockedReason);
            pumpAdmissionQueue();
            return;
        }

        m_executionRateWindow.enqueue(now);
        m_lastAttemptedByRule.insert(rule.id, now);
        auto currentRule = m_rules.find(rule.id);
        if (currentRule != m_rules.end())
            currentRule->lastExecutionRequestedAtUtc = now.toString(Qt::ISODateWithMs);
        const bool executionStarted = m_executionService.start(executionId, rule, event);
        Q_ASSERT(executionStarted);
        Q_UNUSED(executionStarted);
        const QString startedAt = utcNow();
        submitStorage([executionId, startedAt](storage::StorageRepositories &repositories,
                        const std::function<bool()> &cancelled) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto result = repositories.automations.updateExecution(
                executionId, QStringLiteral("running"), startedAt, {}, {});
            if (!result.succeeded()) return storage::StorageReply{{}, {}, result.error};
            return storage::StorageReply{};
        }, [this, executionId, startedAt](const QVariantMap &, domain::AppError updateError) {
            if (updateError.isError()) finishExecution(executionId, QStringLiteral("failed"),
                QStringLiteral("Execution could not be started in history."));
            else {
                const auto execution = m_executionService.execution(executionId);
                if (!execution) return;
                auto rule = m_rules.find(execution->rule.id);
                if (rule != m_rules.end()) {
                    rule->lastExecutionAtUtc = startedAt;
                    rule->lastExecutionStatus = QStringLiteral("running");
                    rule->lastExecutionError.clear();
                }
                emit executionChanged(execution->rule.sourceTaskId,
                                      QStringLiteral("running"), {}, startedAt);
                emit stateChanged();
                m_executionService.runNextAction(executionId);
            }
        }, QStringLiteral("start automation execution"));
        pumpAdmissionQueue();
    }, QStringLiteral("claim automation execution"));
}

void AutomationController::finishClaimAsSkipped(const QString &executionId,
    const domain::AutomationRule &rule, const domain::AutomationEvent &event,
    const QString &status, const QString &reason)
{
    const QString finishedAt = utcNow();
    submitStorage([executionId, status, reason, finishedAt]
        (storage::StorageRepositories &repositories, const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto updated = repositories.automations.updateExecution(
            executionId, status, {}, finishedAt, reason);
        if (!updated.succeeded()) return storage::StorageReply{{}, {}, updated.error};
        return storage::StorageReply{};
    }, [this, rule, event, status, reason, finishedAt]
       (const QVariantMap &, domain::AppError error) {
        const QString resultStatus = error.isError() ? QStringLiteral("failed") : status;
        const QString resultError = error.isError()
            ? QStringLiteral("The admission decision could not be saved.") : reason;
        auto current = m_rules.find(rule.id);
        if (current != m_rules.end()) {
            current->lastExecutionAtUtc = finishedAt;
            current->lastExecutionStatus = resultStatus;
            current->lastExecutionError = resultError;
        }
        if (error.isError()) {
            m_errorMessage = resultError;
            m_notification = QStringLiteral("Automation admission history could not be saved.");
        }
        emit executionChanged(rule.sourceTaskId, resultStatus, resultError, finishedAt);
        emit stateChanged();
    }, QStringLiteral("record automation admission decision"));
    Q_UNUSED(event);
}

void AutomationController::noteAutomatedLaunchTargets(
    const services::AutomationExecutionService::ActionRequest &request,
    const QVariantMap &targetValues, bool setup)
{
    const int nextDepth = request.event.chainDepth + 1;
    const QDateTime expiry = QDateTime::currentDateTimeUtc().addSecs(120);
    const auto recordPath = [this, nextDepth, &expiry](const QString &path) {
        const QString identity = usageIdentityForPath(path);
        if (identity.isEmpty()) return;
        const auto previousDepth = m_automatedLaunchDepthByIdentity.value(identity);
        m_automatedLaunchDepthByIdentity.insert(identity,
            {qMax(nextDepth, previousDepth.first), expiry});
    };
    if (setup) {
        for (const QVariant &value : targetValues.value(QStringLiteral("applications")).toList())
            recordPath(value.toMap().value(QStringLiteral("executablePath")).toString());
    } else {
        recordPath(targetValues.value(QStringLiteral("application")).toMap()
            .value(QStringLiteral("executablePath")).toString());
    }
}
void AutomationController::persistActionResult(
    const services::AutomationExecutionService::ActionResultRequest &request,
    services::AutomationExecutionService::PersistenceCompletion completed)
{
    if (m_stopping && !m_shutdownPreparing) return;
    const QString executionId = request.action.executionId;
    const domain::AutomationAction action = request.action.action;
    const QString startedAt = request.action.startedAtUtc;
    const QString finishedAt = request.finishedAtUtc;
    const QString status = request.status;
    const QString errorMessage = request.errorMessage;
    ++m_pendingActionResultWrites;
    submitStorage([executionId, action, startedAt, finishedAt, status, errorMessage]
        (storage::StorageRepositories &repositories, const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto saved = repositories.automations.recordActionResult(
            executionId, action, startedAt, finishedAt, status, errorMessage);
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        return storage::StorageReply{};
    }, [this, completed = std::move(completed)]
       (const QVariantMap &, domain::AppError error) {
        // Cancellation can retire the execution while this write is pending.
        if (m_shutdownPreparing && error.isError()) m_shutdownActionResultsFailed = true;
        if (completed) completed(error);
        --m_pendingActionResultWrites;
        maybeFinishShutdownPreparation();
    }, QStringLiteral("save automation action result"), m_shutdownPreparing);
}

void AutomationController::persistExecutionFinish(
    const services::AutomationExecutionService::FinishRequest &request)
{
    const QString executionId = request.executionId;
    const QString ruleId = request.rule.id;
    const qint64 taskId = request.rule.sourceTaskId;
    const QString eventId = request.event.id;
    const QString status = request.status;
    const QString errorMessage = request.errorMessage;
    const QString finishedAt = request.finishedAtUtc;
    auto rule = m_rules.find(ruleId);
    if (rule != m_rules.end()) {
        rule->lastExecutionAtUtc = finishedAt;
        rule->lastExecutionStatus = status;
        rule->lastExecutionError = errorMessage;
    }
    const bool trackShutdownWrite = m_shutdownPreparing;
    if (trackShutdownWrite) ++m_shutdownStatusWrites;
    submitStorage([executionId, status, errorMessage, finishedAt]
        (storage::StorageRepositories &repositories, const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto saved = repositories.automations.updateExecution(
            executionId, status, {}, finishedAt, errorMessage);
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        return storage::StorageReply{};
    }, [this, ruleId, taskId, eventId, status, errorMessage, finishedAt,
        trackShutdownWrite](const QVariantMap &, domain::AppError error) {
        if (trackShutdownWrite) {
            --m_shutdownStatusWrites;
            if (error.isError()) m_shutdownStatusWritesFailed = true;
        }
        const auto [visibleStatus, visibleError] = projectExecutionResult(status, errorMessage, error);
        if (error.isError()) {
            auto current = m_rules.find(ruleId);
            if (current != m_rules.end()) {
                current->lastExecutionStatus = visibleStatus;
                current->lastExecutionError = visibleError;
            }
        }
        emit executionChanged(taskId, visibleStatus, visibleError, finishedAt);
        if (!visibleError.isEmpty()) {
            m_errorMessage = visibleError;
            m_notification = QStringLiteral("Automation execution failed.");
        }
        emit stateChanged();
        Q_UNUSED(eventId);
        maybeFinishShutdownPreparation();
    }, QStringLiteral("finish automation execution"), trackShutdownWrite);
}

void AutomationController::finishExecution(const QString &executionId,
    QString status, QString errorMessage)
{
    m_executionService.requestFinish(executionId, std::move(status),
                                     std::move(errorMessage));
}

void AutomationController::scheduleTick()
{
    if (!m_stopping && !m_tickTimer.isActive()) m_tickTimer.start();
}

void AutomationController::checkOverdueTasks()
{
    if (!m_ready || m_stopping || m_paused || m_rulesReloadPending
        || m_profileMaintenance || m_overdueQueryPending) return;
    bool hasRules = false;
    for (const auto &rule : m_rules)
        if (rule.enabled && rule.triggerType == QStringLiteral("task.overdue")) { hasRules = true; break; }
    if (!hasRules) return;
    m_overdueQueryPending = true;
    submitStorage([startDueDate = m_overdueDueDate, startId = m_overdueTaskId]
                    (storage::StorageRepositories &repositories,
                     const std::function<bool()> &cancelled) {
        constexpr int batchSize = storage::TaskRepository::OverdueAutomationBatchSize;
        QString afterDueDate = startDueDate;
        qint64 afterId = startId;
        QVariantList rows;
        for (int page = 0; page < 5; ++page) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto tasks = repositories.tasks.overdueForAutomation(afterDueDate, afterId, batchSize);
            if (!tasks.succeeded()) return storage::StorageReply{{}, {}, tasks.error};

            QStringList eventIds;
            eventIds.reserve(tasks.value.size());
            for (const auto &task : tasks.value)
                eventIds.push_back(QStringLiteral("task:overdue:%1:%2").arg(task.id).arg(task.dueDate));
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto claims = repositories.automations.claimedOverdueRules(eventIds);
            if (!claims.succeeded()) return storage::StorageReply{{}, {}, claims.error};
            for (qsizetype i = 0; i < tasks.value.size(); ++i) {
                const auto &task = tasks.value[i];
                const auto &eventId = eventIds.at(i);
                rows.push_back(QVariantMap{{QStringLiteral("id"), task.id},
                    {QStringLiteral("title"), task.title}, {QStringLiteral("dueDate"), task.dueDate},
                    {QStringLiteral("priority"), task.priority}, {QStringLiteral("tags"), task.tags},
                    {QStringLiteral("eventId"), eventId},
                    {QStringLiteral("claimedRuleIds"), claims.value.value(eventId)}});
            }
            // Resume after the last key even if that task is completed or moves. Wrap at the end
            // to revisit tasks that became overdue or moved before the cursor.
            if (tasks.value.size() < batchSize) {
                afterDueDate.clear();
                afterId = 0;
                break;
            }
            afterDueDate = tasks.value.back().dueDate;
            afterId = tasks.value.back().id;
        }
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("tasks"), rows);
        reply.values.insert(QStringLiteral("nextDueDate"), afterDueDate);
        reply.values.insert(QStringLiteral("nextTaskId"), afterId);
        return reply;
    }, [this](const QVariantMap &values, domain::AppError error) {
        m_overdueQueryPending = false;
        if (error.isError() || error.isCancelled() || m_stopping || m_paused
            || m_rulesReloadPending || m_profileMaintenance) return;
        m_overdueDueDate = values.value(QStringLiteral("nextDueDate")).toString();
        m_overdueTaskId = values.value(QStringLiteral("nextTaskId")).toLongLong();
        for (const QVariant &item : values.value(QStringLiteral("tasks")).toList()) {
            const QVariantMap task = item.toMap();
            receiveEvent(taskEvent(task.value(QStringLiteral("eventId")).toString(),
                task, QStringLiteral("task.overdue"), taskEventTime(utcNow())),
                task.value(QStringLiteral("claimedRuleIds")).toStringList());
        }
    }, QStringLiteral("check overdue automation tasks"));
}

QString AutomationController::utcNow()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

} // namespace something::controllers
