#pragma once

#include "../application/cancellation_token.h"
#include "../domain/automation_rules.h"
#include "../domain/app_error.h"

#include <QHash>
#include <QObject>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace something::services {

// Owns one admitted global automation's action cursor, delayed steps, and
// cancellation state. Rule matching/admission and durable history remain with
// the application controller and storage repository respectively.
class AutomationExecutionService final : public QObject {
public:
    struct ExecutionSnapshot final {
        QString executionId;
        domain::AutomationRule rule;
        domain::AutomationEvent event;
        bool stopping{false};
        bool launchInFlight{false};
    };

    struct ActionRequest final {
        QString executionId;
        domain::AutomationRule rule;
        domain::AutomationEvent event;
        domain::AutomationAction action;
        QString startedAtUtc;
        quint64 sequence{0};
    };

    struct ActionResultRequest final {
        ActionRequest action;
        QString finishedAtUtc;
        QString status;
        QString errorMessage;
    };

    struct FinishRequest final {
        QString executionId;
        domain::AutomationRule rule;
        domain::AutomationEvent event;
        QString status;
        QString errorMessage;
        QString finishedAtUtc;
    };

    using PersistenceCompletion = std::function<void(domain::AppError)>;

    struct Ports final {
        std::function<QString()> utcNow;
        std::function<bool(const domain::AutomationRule &)> mayContinue;
        std::function<void(const ActionRequest &)> executeAction;
        std::function<void(const ActionResultRequest &, PersistenceCompletion)> saveActionResult;
        std::function<void(const FinishRequest &)> saveExecutionFinish;
    };

    explicit AutomationExecutionService(QObject *parent = nullptr);

    void setPorts(Ports ports);
    bool start(const QString &executionId, const domain::AutomationRule &rule,
               const domain::AutomationEvent &event);
    int activeCount() const noexcept { return m_running.size(); }
    bool hasActiveExecutions() const noexcept { return !m_running.isEmpty(); }
    QStringList executionIds() const;
    QVector<ExecutionSnapshot> executions() const;
    std::optional<ExecutionSnapshot> execution(const QString &executionId) const;

    void runNextAction(const QString &executionId);
    void completeAction(const ActionRequest &request, QString status,
                        QString errorMessage, bool persistIfRetired = false);
    void requestFinish(const QString &executionId, QString status,
                       QString errorMessage = {});
    std::optional<application::CancellationSource> beginCancellableLaunch(
        const QString &executionId);

private:
    struct RunningExecution final {
        domain::AutomationRule rule;
        domain::AutomationEvent event;
        int nextAction{0};
        bool stopping{false};
        bool actionDispatchInFlight{false};
        bool launchInFlight{false};
        bool actionResultPending{false};
        application::CancellationSource launchCancellation;
        QString requestedFinalStatus;
        QString requestedFinalError;
        ActionRequest currentAction;
    };

    QString utcNow() const;
    bool mayContinue(const domain::AutomationRule &rule) const;
    ActionRequest prepareAction(const QString &executionId,
                               RunningExecution &execution,
                               const domain::AutomationAction &action);
    void executeCurrentAction(const QString &executionId);
    void persistActionResult(const ActionRequest &request, QString status,
                             QString errorMessage);
    void actionResultPersisted(const ActionResultRequest &request,
                               domain::AppError error);
    void finish(const QString &executionId, QString status, QString errorMessage);

    Ports m_ports;
    QHash<QString, RunningExecution> m_running;
    quint64 m_nextActionSequence{0};
};

} // namespace something::services
