#pragma once

#include "../application/application_service_graph.h"
#include "../domain/automation_rules.h"
#include "../domain/clock.h"
#include "../platform/desktop_applications_platform.h"
#include "../services/application_mutation_workflow.h"
#include "../services/application_usage_service.h"
#include "../services/automation_action_dispatcher.h"
#include "../services/automation_execution_service.h"
#include "../services/bounded_worker_pool.h"

#include <QObject>
#include <QHash>
#include <QQueue>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <QPointer>
#include <QUrl>

#include <functional>

namespace something::controllers {
class BackgroundController;
}

namespace something::controllers {

class AutomationController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY stateChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY stateChanged)
    Q_PROPERTY(QString notification READ notification NOTIFY stateChanged)
    Q_PROPERTY(QVariantList rules READ rules NOTIFY stateChanged)
    Q_PROPERTY(QVariantList history READ history NOTIFY stateChanged)
    Q_PROPERTY(bool historyHasMore READ historyHasMore NOTIFY stateChanged)

public:
    AutomationController(application::ApplicationServiceGraph *graph,
        services::ApplicationMutationWorkflow *mutations,
        services::ApplicationUsageService *usage,
        platform::DesktopApplicationsPlatform *desktopPlatform,
        BackgroundController *background,
        QObject *parent = nullptr,
        std::function<bool(const QUrl &)> openUrl = {},
        const domain::Clock *clock = nullptr);

    bool ready() const noexcept { return m_ready; }
    bool paused() const noexcept { return m_paused; }
    QString errorMessage() const { return m_errorMessage; }
    QString notification() const { return m_notification; }
    QVariantList rules() const;
    QVariantList history() const { return m_history; }
    bool historyHasMore() const noexcept { return m_historyHasMore; }

    Q_INVOKABLE void reload();
    Q_INVOKABLE void saveRule(QVariantMap rule, qint64 expectedRevision = 0);
    Q_INVOKABLE void deleteRule(const QString &ruleId);
    Q_INVOKABLE void duplicateRule(const QString &ruleId);
    Q_INVOKABLE void setRuleEnabled(const QString &ruleId, bool enabled);
    Q_INVOKABLE void setPaused(bool paused);
    Q_INVOKABLE void loadHistory(const QString &ruleId = {}, const QString &status = {},
                                 const QString &triggerType = {}, int offset = 0,
                                 const QString &startDate = {}, const QString &endDate = {});
    Q_INVOKABLE void clearMessages();
    void prepareShutdown();

    void onTaskCompletionCommitted(const QString &eventId, const QVariantMap &task,
                                   bool previousCompleted, bool currentCompleted);
    void onApplicationSessionStarted(const QString &applicationId, const QString &sessionId,
                                     const QString &timestampUtc);
    void onApplicationStateChanged(const QString &applicationId, const QString &sessionId,
                                   const QString &state, const QString &timestampUtc);
    void onSteamPriceRefreshCommitted(const QVariantMap &previous, const QVariantMap &current);
    void onSteamReleaseRefreshCommitted(const QVariantMap &previous, const QVariantMap &current);
    void onSteamNewsRefreshCommitted(quint32 appId, const QVariantList &newArticles,
                                     const QString &timestampUtc);

signals:
    void stateChanged();
    void ruleSaved(const QString &ruleId);
    void ruleDeleted(const QString &ruleId);
    void executionChanged(qint64 taskId, const QString &status,
                          const QString &errorMessage, const QString &timestampUtc);
    void shutdownPreparationFinished(bool success, QString diagnostic);

private:
    struct PendingOperation final {
        application::OperationContext operation;
        std::function<void(const QVariantMap &, domain::AppError)> completed;
    };
    struct AdmissionCandidate final {
        QString key;
        domain::AutomationRule rule;
        domain::AutomationEvent event;
    };
    struct DeferredMaintenanceClaim final {
        QString executionId;
        AdmissionCandidate candidate;
    };

    bool submitStorage(storage::StorageCommand command,
                       std::function<void(const QVariantMap &, domain::AppError)> completed,
                       QString purpose, bool allowDuringShutdown = false);
    bool submitValue(services::BoundedWorkerPool::ValueWork work,
                     std::function<void(const QVariantMap &, domain::AppError)> completed,
                     QString purpose);
    void onStorageFinished(quint64 operationId, const QVariantMap &values,
                           domain::AppError error);
    void onValueFinished(quint64 operationId, const QVariantMap &values,
                         domain::AppError error);
    void receiveEvent(domain::AutomationEvent event, const QStringList &claimedRuleIds = {});
    void queueUntilRulesReady(domain::AutomationEvent event);
    void drainWaitingForRules();
    void onProfileMaintenanceChanged(bool active);
    void enqueueAdmission(const domain::AutomationRule &rule,
                          const domain::AutomationEvent &event);
    void pumpAdmissionQueue();
    void claimExecution(AdmissionCandidate candidate);
    void finishClaimAsSkipped(const QString &executionId,
        const domain::AutomationRule &rule, const domain::AutomationEvent &event,
        const QString &status, const QString &reason);
    void noteAutomatedLaunchTargets(
        const services::AutomationExecutionService::ActionRequest &request,
        const QVariantMap &targetValues, bool setup);
    void persistActionResult(
        const services::AutomationExecutionService::ActionResultRequest &request,
        services::AutomationExecutionService::PersistenceCompletion completed);
    void persistExecutionFinish(
        const services::AutomationExecutionService::FinishRequest &request);
    void finishExecution(const QString &executionId, QString status, QString errorMessage = {});
    void scheduleTick();
    void maybeFinishShutdownPreparation();
    static domain::AutomationRule ruleFromMap(const QVariantMap &map);
    static QVariantMap ruleToMap(const domain::AutomationRule &rule);

    struct ExecutionResult {
        QString status;
        QString errorMessage;
    };
    static ExecutionResult projectExecutionResult(
        const QString &status, const QString &message, domain::AppError persistenceError);
    static domain::AutomationEvent taskEvent(const QString &eventId,
        const QVariantMap &task, const QString &type, const QDateTime &occurredAtUtc);
    static QDateTime taskEventTime(const QString &timestampUtc);
    static QString utcNow();

private slots:
    void checkOverdueTasks();
    void checkScheduledRules();

private:
    application::ApplicationServiceGraph *m_graph{nullptr};
    QPointer<services::ApplicationMutationWorkflow> m_mutations;
    QPointer<services::ApplicationUsageService> m_usage;
    const domain::Clock *m_clock{nullptr};
    QHash<quint64, PendingOperation> m_operations;
    QHash<quint64, std::function<void(const QVariantMap &, domain::AppError)>> m_valueOperations;
    QHash<QString, domain::AutomationRule> m_rules;
    services::AutomationExecutionService m_executionService;
    services::AutomationActionDispatcher m_actionDispatcher;
    QHash<QString, QDateTime> m_lastAttemptedByRule;
    QHash<QString, QPair<int, QDateTime>> m_automatedLaunchDepthByIdentity;
    QHash<QString, int> m_chainDepthBySession;
    QHash<QString, bool> m_foregroundBySession;
    QQueue<QDateTime> m_executionRateWindow;
    QQueue<AdmissionCandidate> m_admissionQueue;
    QQueue<domain::AutomationEvent> m_waitingForRules;
    QQueue<DeferredMaintenanceClaim> m_maintenanceClaims;
    QSet<QString> m_pendingClaimKeys;
    QSet<QString> m_waitingForRulesIds;
    QTimer m_tickTimer;
    QVariantList m_history;
    bool m_historyHasMore{false};
    QString m_errorMessage;
    QString m_notification;
    QString m_lastScheduleMinute;
    bool m_ready{false};
    bool m_paused{false};
    bool m_profileMaintenance{false};
    bool m_stopping{false};
    bool m_firstScheduleScan{true};
    bool m_overdueQueryPending{false};
    bool m_recoveryStarted{false};
    QString m_overdueDueDate;
    qint64 m_overdueTaskId{0};
    int m_claimsPending{0};
    int m_shutdownStatusWrites{0};
    int m_pendingActionResultWrites{0};
    quint64 m_historyRequestGeneration{0};
    bool m_shutdownPreparing{false};
    bool m_shutdownPreparationReported{false};
    bool m_shutdownStatusWritesFailed{false};
    bool m_shutdownActionResultsFailed{false};
    bool m_admissionRetryScheduled{false};
    bool m_rulesReloadPending{false};
    bool m_ruleReloadAgain{false};
    bool m_ruleReloadRetryScheduled{false};
};

} // namespace something::controllers
